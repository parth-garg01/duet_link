#include "ipd/transport/mdns_responder.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::transport {
namespace {

constexpr const char* kSubsystem = "mdns";
constexpr const char* kMulticastGroup = "224.0.0.251";
constexpr std::uint16_t kMdnsPort = 5353;
constexpr std::size_t kMaxPacketBytes = 9000;
constexpr std::size_t kMaxLabelBytes = 63;
constexpr std::size_t kMaxNameBytes = 255;
constexpr int kMaxCompressionJumps = 16;

// Record types used by DNS-SD.
constexpr std::uint16_t kTypeA = 1;
constexpr std::uint16_t kTypePtr = 12;
constexpr std::uint16_t kTypeTxt = 16;
constexpr std::uint16_t kTypeSrv = 33;
constexpr std::uint16_t kTypeAny = 255;
constexpr std::uint16_t kClassIn = 1;
constexpr std::uint16_t kCacheFlushBit = 0x8000;
constexpr std::uint16_t kUnicastResponseBit = 0x8000;

void PutU16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void PutU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

std::uint16_t GetU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
  if (offset + 1 >= data.size()) return 0;
  return static_cast<std::uint16_t>((data[offset] << 8) | data[offset + 1]);
}

std::string ToLower(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  return out;
}

// DNS-SD names may contain spaces and dots inside a label. The instance name is
// therefore encoded as a single label, and only the service and domain parts
// are split on dots.
void EncodeInstanceName(const std::string& instance, const std::string& rest,
                        std::vector<std::uint8_t>& out) {
  const std::size_t len = std::min(instance.size(), kMaxLabelBytes);
  out.push_back(static_cast<std::uint8_t>(len));
  out.insert(out.end(), instance.begin(), instance.begin() + static_cast<std::ptrdiff_t>(len));
  EncodeDnsName(rest, out);
}

void AppendTxtString(std::vector<std::uint8_t>& out, const std::string& text) {
  const std::size_t len = std::min(text.size(), std::size_t{255});
  out.push_back(static_cast<std::uint8_t>(len));
  out.insert(out.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(len));
}

}  // namespace

void EncodeDnsName(const std::string& name, std::vector<std::uint8_t>& out) {
  std::size_t start = 0;
  while (start < name.size()) {
    std::size_t dot = name.find('.', start);
    if (dot == std::string::npos) dot = name.size();
    const std::size_t len = std::min(dot - start, kMaxLabelBytes);
    if (len > 0) {
      out.push_back(static_cast<std::uint8_t>(len));
      out.insert(out.end(), name.begin() + static_cast<std::ptrdiff_t>(start),
                 name.begin() + static_cast<std::ptrdiff_t>(start + len));
    }
    start = dot + 1;
  }
  out.push_back(0);  // root label
}

bool DecodeDnsName(const std::vector<std::uint8_t>& packet, std::size_t offset, std::string& out,
                   std::size_t& bytes_consumed) {
  out.clear();
  bytes_consumed = 0;

  std::size_t cursor = offset;
  std::size_t total_name_bytes = 0;
  int jumps = 0;
  bool jumped = false;

  for (;;) {
    if (cursor >= packet.size()) return false;
    const std::uint8_t length = packet[cursor];

    if ((length & 0xC0) == 0xC0) {
      // Compression pointer. Bounded jumps prevent a crafted packet from
      // sending this loop around forever.
      if (cursor + 1 >= packet.size()) return false;
      if (++jumps > kMaxCompressionJumps) return false;
      const std::size_t pointer =
          static_cast<std::size_t>(((length & 0x3F) << 8) | packet[cursor + 1]);
      if (pointer >= packet.size()) return false;
      if (!jumped) {
        bytes_consumed = cursor + 2 - offset;
        jumped = true;
      }
      cursor = pointer;
      continue;
    }

    if ((length & 0xC0) != 0) return false;  // reserved label type

    if (length == 0) {
      if (!jumped) bytes_consumed = cursor + 1 - offset;
      if (!out.empty() && out.back() == '.') out.pop_back();
      return true;
    }

    if (cursor + 1 + length > packet.size()) return false;
    total_name_bytes += length + 1;
    if (total_name_bytes > kMaxNameBytes) return false;

    out.append(reinterpret_cast<const char*>(packet.data() + cursor + 1), length);
    out.push_back('.');
    cursor += 1 + length;
  }
}

MdnsResponder::MdnsResponder() = default;

MdnsResponder::~MdnsResponder() { Stop(); }

bool MdnsResponder::Start(const MdnsServiceConfig& config) {
  if (running_.load()) Stop();

  {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config_ = config;
    if (config_.instance_name.empty()) config_.instance_name = "iPadDisplay Host";
    if (config_.host_name.empty()) config_.host_name = "ipaddisplay-host";
  }

  // Port 5353 is shared by design: Windows itself, or an installed Bonjour
  // service, may already hold it, so address reuse is required rather than
  // optional here.
  if (!socket_.Bind(kMdnsPort, true)) {
    IPD_ERROR(kSubsystem,
              "cannot bind the mDNS port 5353. Windows Firewall may have blocked it. "
              "Automatic discovery is disabled; the iPad can still connect by entering "
              "the host address manually.");
    return false;
  }

  socket_.SetMulticastTtl(255);  // required by the mDNS specification
  socket_.SetMulticastLoopback(true);
  socket_.SetReceiveTimeout(500);

  std::string local_address;
  {
    std::lock_guard<std::mutex> lock(config_mutex_);
    local_address = config_.ipv4_address;
  }
  if (!socket_.JoinMulticastGroup(kMulticastGroup, local_address)) {
    IPD_WARN(kSubsystem, "could not join the mDNS multicast group on %s", local_address.c_str());
  }
  if (!local_address.empty()) socket_.SetMulticastInterface(local_address);

  running_.store(true);
  thread_ = std::thread(&MdnsResponder::ListenLoop, this);

  // The specification asks for repeated announcements so a client that missed
  // the first one still learns about the service quickly.
  for (int i = 0; i < 3; ++i) {
    SendAnnouncement(false);
    ipd::common::SleepMicros(250000);
  }

  IPD_INFO(kSubsystem, "advertising %s.%s.local on %s:%u", config.instance_name.c_str(),
           config.service_type.c_str(), config.ipv4_address.c_str(), config.port);
  return true;
}

void MdnsResponder::Stop() {
  if (!running_.exchange(false)) return;
  // Goodbye first, while the socket is still open, so clients remove the
  // service immediately rather than showing a host that has already gone.
  SendAnnouncement(true);
  socket_.Close();
  if (thread_.joinable()) thread_.join();
  IPD_INFO(kSubsystem, "stopped advertising");
}

void MdnsResponder::UpdateTxtRecord(const std::string& key, const std::string& value) {
  {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config_.txt_records[key] = value;
  }
  if (running_.load()) SendAnnouncement(false);
}
