#include "ipd/protocol/messages.h"

namespace ipd::protocol {

const char* ControlTypeName(ControlType type) {
  switch (type) {
    case ControlType::kInvalid: return "INVALID";
    case ControlType::kHello: return "HELLO";
    case ControlType::kHelloAck: return "HELLO_ACK";
    case ControlType::kCapabilities: return "CAPABILITIES";
    case ControlType::kPairRequest: return "PAIR_REQUEST";
    case ControlType::kPairResult: return "PAIR_RESULT";
    case ControlType::kAuthChallenge: return "AUTH_CHALLENGE";
    case ControlType::kAuthResponse: return "AUTH_RESPONSE";
    case ControlType::kAuthResult: return "AUTH_RESULT";
    case ControlType::kDisplayConfig: return "DISPLAY_CONFIG";
    case ControlType::kDisplayConfigAck: return "DISPLAY_CONFIG_ACK";
    case ControlType::kStartStream: return "START_STREAM";
    case ControlType::kStopStream: return "STOP_STREAM";
    case ControlType::kPing: return "PING";
    case ControlType::kPong: return "PONG";
    case ControlType::kDisconnect: return "DISCONNECT";
    case ControlType::kTelemetryReport: return "TELEMETRY_REPORT";
    case ControlType::kKeyframeRequest: return "KEYFRAME_REQUEST";
    case ControlType::kStreamParameters: return "STREAM_PARAMETERS";
  }
  return "UNKNOWN";
}

bool IsKnownControlType(std::uint16_t raw) {
  return raw >= static_cast<std::uint16_t>(ControlType::kHello) &&
         raw <= static_cast<std::uint16_t>(ControlType::kStreamParameters);
}

const char* DisconnectReasonName(DisconnectReason reason) {
  switch (reason) {
    case DisconnectReason::kNormal: return "NORMAL";
    case DisconnectReason::kProtocolVersionMismatch: return "PROTOCOL_VERSION_MISMATCH";
    case DisconnectReason::kAuthenticationFailed: return "AUTHENTICATION_FAILED";
    case DisconnectReason::kTimeout: return "TIMEOUT";
    case DisconnectReason::kMalformedMessage: return "MALFORMED_MESSAGE";
    case DisconnectReason::kDisplayCreationFailed: return "DISPLAY_CREATION_FAILED";
    case DisconnectReason::kEncoderFailed: return "ENCODER_FAILED";
    case DisconnectReason::kServerShuttingDown: return "SERVER_SHUTTING_DOWN";
    case DisconnectReason::kReplacedBySession: return "REPLACED_BY_SESSION";
    case DisconnectReason::kUserCancelled: return "USER_CANCELLED";
    case DisconnectReason::kInternalError: return "INTERNAL_ERROR";
  }
  return "UNKNOWN";
}

const char* CodecName(CodecId codec) {
  switch (codec) {
    case CodecId::kNone: return "NONE";
    case CodecId::kH264: return "H.264";
    case CodecId::kHevc: return "H.265";
  }
  return "UNKNOWN";
}

namespace {

bool IsKnownCodec(std::uint16_t raw) {
  return raw <= static_cast<std::uint16_t>(CodecId::kHevc);
}

bool IsKnownReason(std::uint16_t raw) {
  return raw <= static_cast<std::uint16_t>(DisconnectReason::kInternalError);
}

// Modes are validated at decode time rather than at use time so an out of range
// geometry never reaches the display or encoder layers at all.
bool ReadMode(ByteReader& r, DisplayMode& mode) {
  mode.width = r.U32();
  mode.height = r.U32();
  mode.refresh_hz = r.U32();
  if (!r.ok()) return false;
  if (mode.width < kMinDisplayWidth || mode.width > kMaxDisplayWidth ||
      mode.height < kMinDisplayHeight || mode.height > kMaxDisplayHeight ||
      mode.refresh_hz < kMinRefreshHz || mode.refresh_hz > kMaxRefreshHz) {
    r.Fail();
    return false;
  }
  return true;
}

void WriteMode(ByteWriter& w, const DisplayMode& mode) {
  w.U32(mode.width);
  w.U32(mode.height);
  w.U32(mode.refresh_hz);
}

}  // namespace

// ---------------------------------------------------------------------------
// Header
// ---------------------------------------------------------------------------

void ControlHeader::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U32(magic);
  w.U16(version);
  w.U16(static_cast<std::uint16_t>(type));
  w.U32(payload_length);
  w.U32(sequence);
}

std::optional<ControlHeader> ControlHeader::Decode(const std::uint8_t* data, std::size_t len) {
  if (len < kControlHeaderBytes) return std::nullopt;
  ByteReader r(data, kControlHeaderBytes);
  ControlHeader h;
  h.magic = r.U32();
  h.version = r.U16();
  const std::uint16_t raw_type = r.U16();
  h.payload_length = r.U32();
  h.sequence = r.U32();
  if (!r.ok()) return std::nullopt;
  if (h.magic != kControlMagic) return std::nullopt;
  if (h.version < kMinimumSupportedVersion || h.version > kProtocolVersion) return std::nullopt;
  if (!IsKnownControlType(raw_type)) return std::nullopt;
  if (h.payload_length > kMaxControlPayloadBytes) return std::nullopt;
  h.type = static_cast<ControlType>(raw_type);
  return h;
}

std::vector<std::uint8_t> BuildControlFrame(ControlType type, std::uint32_t sequence,
                                            const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> frame;
  frame.reserve(kControlHeaderBytes + payload.size());
  ControlHeader h;
  h.type = type;
  h.sequence = sequence;
  h.payload_length = static_cast<std::uint32_t>(payload.size());
  h.Encode(frame);
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}
