#include "ipd/protocol/media_packet.h"

#include <cstring>

namespace ipd::protocol {
namespace {

void PutU16(std::uint8_t* p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

void PutU32(std::uint8_t* p, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF);
}

void PutU64(std::uint8_t* p, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF);
}

std::uint16_t GetU16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0]) | static_cast<std::uint16_t>(p[1] << 8);
}

std::uint32_t GetU32(const std::uint8_t* p) {
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[i]) << (i * 8);
  return v;
}

std::uint64_t GetU64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (i * 8);
  return v;
}

// Frame ids wrap. Comparing them as plain integers would treat the wrap as a
// jump backwards by four billion, so compare the signed difference instead.
bool IsNewer(std::uint32_t a, std::uint32_t b) {
  return static_cast<std::int32_t>(a - b) > 0;
}

}  // namespace

void MediaHeader::Encode(std::uint8_t* dst) const {
  PutU32(dst + 0, magic);
  PutU16(dst + 4, version);
  PutU16(dst + 6, static_cast<std::uint16_t>(type));
  PutU32(dst + 8, media_token);
  PutU32(dst + 12, frame_id);
  PutU64(dst + 16, capture_us);
  PutU16(dst + 24, fragment_index);
  PutU16(dst + 26, fragment_count);
  PutU16(dst + 28, payload_length);
  dst[30] = flags;
  dst[31] = 0;
}

bool MediaHeader::Decode(const std::uint8_t* data, std::size_t len, MediaHeader& out) {
  if (data == nullptr || len < kMediaHeaderBytes) return false;

  out.magic = GetU32(data + 0);
  if (out.magic != kMediaMagic) return false;

  out.version = GetU16(data + 4);
  if (out.version < kMinimumSupportedVersion || out.version > kProtocolVersion) return false;

  const std::uint16_t raw_type = GetU16(data + 6);
  if (raw_type == 0 || raw_type > static_cast<std::uint16_t>(MediaType::kFeedback)) return false;
  out.type = static_cast<MediaType>(raw_type);

  out.media_token = GetU32(data + 8);
  out.frame_id = GetU32(data + 12);
  out.capture_us = GetU64(data + 16);
  out.fragment_index = GetU16(data + 24);
  out.fragment_count = GetU16(data + 26);
  out.payload_length = GetU16(data + 28);
  out.flags = data[30];

  if (out.fragment_count == 0) return false;
  if (out.fragment_count > kMaxFragmentsPerFrame) return false;
  if (out.fragment_index >= out.fragment_count) return false;
  if (out.payload_length > kMaxMediaPayloadBytes) return false;
  // The declared payload must match what actually arrived. Trusting the field
  // over the datagram length is exactly how a reader walks off the end.
  if (len != kMediaHeaderBytes + out.payload_length) return false;

  return true;
}
