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

// ---------------------------------------------------------------------------
// HELLO
// ---------------------------------------------------------------------------

void HelloMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U16(protocol_version);
  w.String(device_id);
  w.String(device_name);
  w.String(os_version);
  w.String(app_version);
}

bool HelloMessage::Decode(ByteReader& r, HelloMessage& out) {
  out.protocol_version = r.U16();
  out.device_id = r.String(kMaxStringBytes);
  out.device_name = r.String(kMaxStringBytes);
  out.os_version = r.String(kMaxStringBytes);
  out.app_version = r.String(kMaxStringBytes);
  if (!r.ok()) return false;
  // A device with no identity cannot be paired or remembered.
  if (out.device_id.empty()) return false;
  return true;
}

void HelloAckMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U16(protocol_version);
  w.String(session_id);
  w.String(host_name);
  w.String(host_version);
  w.U8(pairing_required ? 1 : 0);
}

bool HelloAckMessage::Decode(ByteReader& r, HelloAckMessage& out) {
  out.protocol_version = r.U16();
  out.session_id = r.String(kMaxStringBytes);
  out.host_name = r.String(kMaxStringBytes);
  out.host_version = r.String(kMaxStringBytes);
  out.pairing_required = r.U8() != 0;
  return r.ok() && !out.session_id.empty();
}

// ---------------------------------------------------------------------------
// CAPABILITIES
// ---------------------------------------------------------------------------

void CapabilitiesMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U32(static_cast<std::uint32_t>(supported_modes.size()));
  for (const auto& m : supported_modes) WriteMode(w, m);
  w.U32(static_cast<std::uint32_t>(supported_codecs.size()));
  for (const auto c : supported_codecs) w.U16(static_cast<std::uint16_t>(c));
  w.F32(scale_factor);
  w.U32(max_bitrate_kbps);
  w.U8(supports_hardware_decode ? 1 : 0);
  w.U8(supports_touch ? 1 : 0);
  w.U8(supports_pencil ? 1 : 0);
}

bool CapabilitiesMessage::Decode(ByteReader& r, CapabilitiesMessage& out) {
  const std::uint32_t mode_count = r.Count(kMaxArrayElements);
  if (!r.ok()) return false;
  out.supported_modes.clear();
  out.supported_modes.reserve(mode_count);
  for (std::uint32_t i = 0; i < mode_count; ++i) {
    DisplayMode m;
    if (!ReadMode(r, m)) return false;
    out.supported_modes.push_back(m);
  }
  const std::uint32_t codec_count = r.Count(kMaxArrayElements);
  if (!r.ok()) return false;
  out.supported_codecs.clear();
  out.supported_codecs.reserve(codec_count);
  for (std::uint32_t i = 0; i < codec_count; ++i) {
    const std::uint16_t raw = r.U16();
    if (!r.ok()) return false;
    if (!IsKnownCodec(raw)) return false;
    out.supported_codecs.push_back(static_cast<CodecId>(raw));
  }
  out.scale_factor = r.F32();
  out.max_bitrate_kbps = r.U32();
  out.supports_hardware_decode = r.U8() != 0;
  out.supports_touch = r.U8() != 0;
  out.supports_pencil = r.U8() != 0;
  if (!r.ok()) return false;
  if (!(out.scale_factor >= 0.5f && out.scale_factor <= 4.0f)) return false;
  return true;
}

// ---------------------------------------------------------------------------
// Pairing and authentication
// ---------------------------------------------------------------------------

void PairRequestMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.String(device_id);
  w.String(pairing_code);
}

bool PairRequestMessage::Decode(ByteReader& r, PairRequestMessage& out) {
  out.device_id = r.String(kMaxStringBytes);
  out.pairing_code = r.String(32);
  return r.ok() && !out.device_id.empty() && !out.pairing_code.empty();
}

void PairResultMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U8(accepted ? 1 : 0);
  w.U16(static_cast<std::uint16_t>(reason));
  w.Blob(device_secret);
  w.String(message);
}

bool PairResultMessage::Decode(ByteReader& r, PairResultMessage& out) {
  out.accepted = r.U8() != 0;
  const std::uint16_t raw_reason = r.U16();
  out.device_secret = r.Blob(64);
  out.message = r.String(kMaxStringBytes);
  if (!r.ok() || !IsKnownReason(raw_reason)) return false;
  out.reason = static_cast<DisconnectReason>(raw_reason);
  return true;
}

void AuthChallengeMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.Blob(nonce);
}

bool AuthChallengeMessage::Decode(ByteReader& r, AuthChallengeMessage& out) {
  out.nonce = r.Blob(64);
  return r.ok() && out.nonce.size() >= 16;
}

void AuthResponseMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.String(device_id);
  w.Blob(mac);
}

bool AuthResponseMessage::Decode(ByteReader& r, AuthResponseMessage& out) {
  out.device_id = r.String(kMaxStringBytes);
  out.mac = r.Blob(64);
  return r.ok() && !out.device_id.empty() && out.mac.size() == 32;
}

void AuthResultMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U8(authenticated ? 1 : 0);
  w.U16(static_cast<std::uint16_t>(reason));
  w.U32(session_ttl_seconds);
  w.U16(media_port);
  w.U32(media_token);
}

bool AuthResultMessage::Decode(ByteReader& r, AuthResultMessage& out) {
  out.authenticated = r.U8() != 0;
  const std::uint16_t raw_reason = r.U16();
  out.session_ttl_seconds = r.U32();
  out.media_port = r.U16();
  out.media_token = r.U32();
  if (!r.ok() || !IsKnownReason(raw_reason)) return false;
  if (out.authenticated && out.media_port == 0) return false;
  out.reason = static_cast<DisconnectReason>(raw_reason);
  return true;
}

// ---------------------------------------------------------------------------
// Display configuration
// ---------------------------------------------------------------------------

void DisplayConfigMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  WriteMode(w, mode);
  w.U8(static_cast<std::uint8_t>(orientation));
  w.F32(scale_factor);
  w.U16(static_cast<std::uint16_t>(codec));
  w.U32(target_bitrate_kbps);
}

bool DisplayConfigMessage::Decode(ByteReader& r, DisplayConfigMessage& out) {
  if (!ReadMode(r, out.mode)) return false;
  const std::uint8_t raw_orientation = r.U8();
  out.scale_factor = r.F32();
  const std::uint16_t raw_codec = r.U16();
  out.target_bitrate_kbps = r.U32();
  if (!r.ok()) return false;
  if (raw_orientation > static_cast<std::uint8_t>(Orientation::kPortrait)) return false;
  if (!IsKnownCodec(raw_codec) || raw_codec == 0) return false;
  if (!(out.scale_factor >= 0.5f && out.scale_factor <= 4.0f)) return false;
  // An absurd bitrate request is a protocol error, not something to clamp
  // silently, because it usually means the sender disagrees about units.
  if (out.target_bitrate_kbps == 0 || out.target_bitrate_kbps > 500000) return false;
  out.orientation = static_cast<Orientation>(raw_orientation);
  out.codec = static_cast<CodecId>(raw_codec);
  return true;
}

void DisplayConfigAckMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U8(accepted ? 1 : 0);
  WriteMode(w, granted_mode);
  w.U16(static_cast<std::uint16_t>(codec));
  w.U32(granted_bitrate_kbps);
  w.String(message);
}

bool DisplayConfigAckMessage::Decode(ByteReader& r, DisplayConfigAckMessage& out) {
  out.accepted = r.U8() != 0;
  if (!ReadMode(r, out.granted_mode)) return false;
  const std::uint16_t raw_codec = r.U16();
  out.granted_bitrate_kbps = r.U32();
  out.message = r.String(kMaxStringBytes);
  if (!r.ok() || !IsKnownCodec(raw_codec)) return false;
  out.codec = static_cast<CodecId>(raw_codec);
  return true;
}

void StreamParametersMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  WriteMode(w, mode);
  w.U16(static_cast<std::uint16_t>(codec));
  w.U32(bitrate_kbps);
  w.U32(keyframe_interval_frames);
  w.U64(base_timestamp_us);
}

bool StreamParametersMessage::Decode(ByteReader& r, StreamParametersMessage& out) {
  if (!ReadMode(r, out.mode)) return false;
  const std::uint16_t raw_codec = r.U16();
  out.bitrate_kbps = r.U32();
  out.keyframe_interval_frames = r.U32();
  out.base_timestamp_us = r.U64();
  if (!r.ok() || !IsKnownCodec(raw_codec)) return false;
  out.codec = static_cast<CodecId>(raw_codec);
  return true;
}

// ---------------------------------------------------------------------------
// Liveness
// ---------------------------------------------------------------------------

void PingMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U64(sent_us);
  w.U32(sequence);
}

bool PingMessage::Decode(ByteReader& r, PingMessage& out) {
  out.sent_us = r.U64();
  out.sequence = r.U32();
  return r.ok();
}

void PongMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U64(original_sent_us);
  w.U64(replied_us);
  w.U32(sequence);
}

bool PongMessage::Decode(ByteReader& r, PongMessage& out) {
  out.original_sent_us = r.U64();
  out.replied_us = r.U64();
  out.sequence = r.U32();
  return r.ok();
}

void DisconnectMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U16(static_cast<std::uint16_t>(reason));
  w.String(detail);
}

bool DisconnectMessage::Decode(ByteReader& r, DisconnectMessage& out) {
  const std::uint16_t raw_reason = r.U16();
  out.detail = r.String(kMaxStringBytes);
  if (!r.ok() || !IsKnownReason(raw_reason)) return false;
  out.reason = static_cast<DisconnectReason>(raw_reason);
  return true;
}

// ---------------------------------------------------------------------------
// Telemetry
// ---------------------------------------------------------------------------

void TelemetryReportMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.F32(decoded_fps);
  w.F32(rendered_fps);
  w.F32(decode_ms);
  w.F32(render_ms);
  w.F32(rtt_ms);
  w.U32(frames_received);
  w.U32(frames_dropped);
  w.U32(frames_incomplete);
  w.U32(packets_lost);
  w.U32(jitter_us);
  w.U32(bytes_received_per_second);
  w.U32(queue_depth);
}

bool TelemetryReportMessage::Decode(ByteReader& r, TelemetryReportMessage& out) {
  out.decoded_fps = r.F32();
  out.rendered_fps = r.F32();
  out.decode_ms = r.F32();
  out.render_ms = r.F32();
  out.rtt_ms = r.F32();
  out.frames_received = r.U32();
  out.frames_dropped = r.U32();
  out.frames_incomplete = r.U32();
  out.packets_lost = r.U32();
  out.jitter_us = r.U32();
  out.bytes_received_per_second = r.U32();
  out.queue_depth = r.U32();
  return r.ok();
}

void KeyframeRequestMessage::Encode(std::vector<std::uint8_t>& out) const {
  ByteWriter w(out);
  w.U32(last_good_frame_id);
  w.U16(reason);
}

bool KeyframeRequestMessage::Decode(ByteReader& r, KeyframeRequestMessage& out) {
  out.last_good_frame_id = r.U32();
  out.reason = r.U16();
  return r.ok();
}

}  // namespace ipd::protocol
