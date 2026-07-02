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
