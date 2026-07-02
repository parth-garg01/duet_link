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

MdnsResponder::Stats MdnsResponder::stats() const {
  Stats s;
  s.queries_received = queries_received_.load();
  s.queries_answered = queries_answered_.load();
  s.packets_malformed = packets_malformed_.load();
  s.announcements_sent = announcements_sent_.load();
  return s;
}

void MdnsResponder::ListenLoop() {
  std::vector<std::uint8_t> buffer(kMaxPacketBytes);

  while (running_.load()) {
    Endpoint source;
    const int received = socket_.ReceiveFrom(buffer.data(), buffer.size(), source);
    if (received <= 0) continue;  // timeout or a socket closed under us

    // A DNS header is 12 bytes. Anything shorter cannot be a query.
    if (received < 12) {
      packets_malformed_.fetch_add(1);
      continue;
    }

    std::vector<std::uint8_t> query(buffer.begin(),
                                    buffer.begin() + static_cast<std::ptrdiff_t>(received));

    const std::uint16_t flags = GetU16(query, 2);
    const bool is_response = (flags & 0x8000) != 0;
    if (is_response) continue;  // another responder talking, not our business

    queries_received_.fetch_add(1);

    bool unicast_requested = false;
    const auto response = BuildResponse(query, unicast_requested);
    if (response.empty()) continue;

    // A query with the unicast response bit set wants the answer sent straight
    // back, which avoids waking every other device on the network.
    const Endpoint destination =
        unicast_requested ? source : Endpoint{kMulticastGroup, kMdnsPort};
    if (socket_.SendTo(response.data(), response.size(), destination) > 0) {
      queries_answered_.fetch_add(1);
    }
  }
}

std::vector<std::uint8_t> MdnsResponder::BuildResponse(const std::vector<std::uint8_t>& query,
                                                       bool& unicast_requested) const {
  unicast_requested = false;

  const std::uint16_t question_count = GetU16(query, 4);
  // A legitimate query never carries dozens of questions. Refusing the absurd
  // ones keeps a crafted packet from driving a large amount of parsing work.
  if (question_count == 0 || question_count > 32) return {};

  MdnsServiceConfig config;
  {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config = config_;
  }

  const std::string service_full = ToLower(config.service_type + ".local");
  const std::string instance_full =
      ToLower(config.instance_name + "." + config.service_type + ".local");
  const std::string host_full = ToLower(config.host_name + ".local");
  const std::string meta_query = "_services._dns-sd._udp.local";

  bool want_ptr = false;
  bool want_srv = false;
  bool want_txt = false;
  bool want_a = false;
  bool want_meta = false;

  std::size_t offset = 12;
  for (std::uint16_t i = 0; i < question_count; ++i) {
    std::string name;
    std::size_t consumed = 0;
    if (!DecodeDnsName(query, offset, name, consumed)) {
      packets_malformed_.fetch_add(1);
      return {};
    }
    offset += consumed;
    if (offset + 4 > query.size()) {
      packets_malformed_.fetch_add(1);
      return {};
    }
    const std::uint16_t qtype = GetU16(query, offset);
    const std::uint16_t qclass = GetU16(query, offset + 2);
    offset += 4;

    if ((qclass & kUnicastResponseBit) != 0) unicast_requested = true;
    if ((qclass & 0x7FFF) != kClassIn) continue;

    const std::string lowered = ToLower(name);
    if (lowered == meta_query && (qtype == kTypePtr || qtype == kTypeAny)) {
      want_meta = true;
    } else if (lowered == service_full && (qtype == kTypePtr || qtype == kTypeAny)) {
      want_ptr = true;
    } else if (lowered == instance_full) {
      if (qtype == kTypeSrv || qtype == kTypeAny) want_srv = true;
      if (qtype == kTypeTxt || qtype == kTypeAny) want_txt = true;
    } else if (lowered == host_full && (qtype == kTypeA || qtype == kTypeAny)) {
      want_a = true;
    }
  }

  if (!want_ptr && !want_srv && !want_txt && !want_a && !want_meta) return {};

  // A PTR answer is useless on its own, so the SRV, TXT and A records are sent
  // with it. That single round trip is the difference between the iPad showing
  // the host instantly and showing it after three more queries.
  if (want_ptr) {
    want_srv = true;
    want_txt = true;
    want_a = true;
  }

  std::vector<std::uint8_t> response;
  response.reserve(512);
  PutU16(response, 0);       // transaction id, always zero in mDNS
  PutU16(response, 0x8400);  // response, authoritative
  PutU16(response, 0);       // no questions echoed
  std::uint16_t answer_count = 0;
  const std::size_t answer_count_offset = response.size();
  PutU16(response, 0);  // patched below
  PutU16(response, 0);  // authority
  PutU16(response, 0);  // additional

  const std::uint32_t ttl = config.ttl_seconds;

  auto append_record = [&](const std::string& name, bool name_is_instance,
                           const std::string& instance_label, std::uint16_t type,
                           bool cache_flush, const std::vector<std::uint8_t>& rdata) {
    if (name_is_instance) {
      EncodeInstanceName(instance_label, config.service_type + ".local", response);
    } else {
      EncodeDnsName(name, response);
    }
    PutU16(response, type);
    PutU16(response, static_cast<std::uint16_t>(kClassIn | (cache_flush ? kCacheFlushBit : 0)));
    PutU32(response, ttl);
    PutU16(response, static_cast<std::uint16_t>(rdata.size()));
    response.insert(response.end(), rdata.begin(), rdata.end());
    ++answer_count;
  };

  if (want_meta) {
    std::vector<std::uint8_t> rdata;
    EncodeDnsName(config.service_type + ".local", rdata);
    // Shared record, so no cache flush bit: other services live under this name.
    append_record(meta_query, false, "", kTypePtr, false, rdata);
  }

  if (want_ptr) {
    std::vector<std::uint8_t> rdata;
    EncodeInstanceName(config.instance_name, config.service_type + ".local", rdata);
    append_record(config.service_type + ".local", false, "", kTypePtr, false, rdata);
  }

  if (want_srv) {
    std::vector<std::uint8_t> rdata;
    PutU16(rdata, 0);  // priority
    PutU16(rdata, 0);  // weight
    PutU16(rdata, config.port);
    EncodeDnsName(config.host_name + ".local", rdata);
    append_record("", true, config.instance_name, kTypeSrv, true, rdata);
  }

  if (want_txt) {
    std::vector<std::uint8_t> rdata;
    for (const auto& [key, value] : config.txt_records) {
      AppendTxtString(rdata, key + "=" + value);
    }
    if (rdata.empty()) rdata.push_back(0);  // a TXT record is never zero length
    append_record("", true, config.instance_name, kTypeTxt, true, rdata);
  }

  if (want_a && !config.ipv4_address.empty()) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(config.ipv4_address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
      std::vector<std::uint8_t> rdata = {
          static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b),
          static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(d)};
      append_record(config.host_name + ".local", false, "", kTypeA, true, rdata);
    }
  }

  if (answer_count == 0) return {};
  response[answer_count_offset] = static_cast<std::uint8_t>((answer_count >> 8) & 0xFF);
  response[answer_count_offset + 1] = static_cast<std::uint8_t>(answer_count & 0xFF);
  return response;
}

void MdnsResponder::SendAnnouncement(bool goodbye) {
  if (!socket_.valid()) return;

  MdnsServiceConfig config;
  {
    std::lock_guard<std::mutex> lock(config_mutex_);
    config = config_;
  }
  // A goodbye is an ordinary announcement with a zero TTL, which tells every
  // listener to discard the record now.
  const std::uint32_t ttl = goodbye ? 0 : config.ttl_seconds;

  std::vector<std::uint8_t> packet;
  packet.reserve(512);
  PutU16(packet, 0);
  PutU16(packet, 0x8400);
  PutU16(packet, 0);
  std::uint16_t answer_count = 0;
  const std::size_t answer_count_offset = packet.size();
  PutU16(packet, 0);
  PutU16(packet, 0);
  PutU16(packet, 0);

  auto append = [&](const std::vector<std::uint8_t>& name_bytes, std::uint16_t type,
                    bool cache_flush, const std::vector<std::uint8_t>& rdata) {
    packet.insert(packet.end(), name_bytes.begin(), name_bytes.end());
    PutU16(packet, type);
    PutU16(packet, static_cast<std::uint16_t>(kClassIn | (cache_flush ? kCacheFlushBit : 0)));
    PutU32(packet, ttl);
    PutU16(packet, static_cast<std::uint16_t>(rdata.size()));
    packet.insert(packet.end(), rdata.begin(), rdata.end());
    ++answer_count;
  };

  std::vector<std::uint8_t> service_name;
  EncodeDnsName(config.service_type + ".local", service_name);
  std::vector<std::uint8_t> instance_name;
  EncodeInstanceName(config.instance_name, config.service_type + ".local", instance_name);
  std::vector<std::uint8_t> host_name;
  EncodeDnsName(config.host_name + ".local", host_name);

  {
    std::vector<std::uint8_t> rdata;
    EncodeInstanceName(config.instance_name, config.service_type + ".local", rdata);
    append(service_name, kTypePtr, false, rdata);
  }
  {
    std::vector<std::uint8_t> rdata;
    PutU16(rdata, 0);
    PutU16(rdata, 0);
    PutU16(rdata, config.port);
    EncodeDnsName(config.host_name + ".local", rdata);
    append(instance_name, kTypeSrv, true, rdata);
  }
  {
    std::vector<std::uint8_t> rdata;
    for (const auto& [key, value] : config.txt_records) AppendTxtString(rdata, key + "=" + value);
    if (rdata.empty()) rdata.push_back(0);
    append(instance_name, kTypeTxt, true, rdata);
  }
  if (!config.ipv4_address.empty()) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(config.ipv4_address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
      const std::vector<std::uint8_t> rdata = {
          static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b),
          static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(d)};
      append(host_name, kTypeA, true, rdata);
    }
  }

  packet[answer_count_offset] = static_cast<std::uint8_t>((answer_count >> 8) & 0xFF);
  packet[answer_count_offset + 1] = static_cast<std::uint8_t>(answer_count & 0xFF);

  if (socket_.SendTo(packet.data(), packet.size(), Endpoint{kMulticastGroup, kMdnsPort}) > 0) {
    announcements_sent_.fetch_add(1);
  }
}

}  // namespace ipd::transport
