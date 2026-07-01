// Control channel message definitions.
//
// Control messages travel over TCP as a 16 byte header followed by a payload.
// The header is fixed size so a reader always learns how many more bytes it
// needs without guessing.
//
//   offset  size  field
//   0       4     magic (IPDC)
//   4       2     version
//   6       2     type
//   8       4     payload_length
//   12      4     sequence
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ipd/protocol/buffer.h"
#include "ipd/protocol/version.h"

namespace ipd::protocol {

enum class ControlType : std::uint16_t {
  kInvalid = 0,
  kHello = 1,
  kHelloAck = 2,
  kCapabilities = 3,
  kPairRequest = 4,
  kPairResult = 5,
  kAuthChallenge = 6,
  kAuthResponse = 7,
  kAuthResult = 8,
  kDisplayConfig = 9,
  kDisplayConfigAck = 10,
  kStartStream = 11,
  kStopStream = 12,
  kPing = 13,
  kPong = 14,
  kDisconnect = 15,
  kTelemetryReport = 16,
  kKeyframeRequest = 17,
  kStreamParameters = 18,
};

const char* ControlTypeName(ControlType type);
bool IsKnownControlType(std::uint16_t raw);

inline constexpr std::size_t kControlHeaderBytes = 16;

struct ControlHeader {
  std::uint32_t magic = kControlMagic;
  std::uint16_t version = kProtocolVersion;
  ControlType type = ControlType::kInvalid;
  std::uint32_t payload_length = 0;
  std::uint32_t sequence = 0;

  void Encode(std::vector<std::uint8_t>& out) const;

  // Returns nullopt when the buffer is short, the magic is wrong, the version
  // is unsupported, the type is unknown, or the declared payload exceeds the
  // protocol limit. Callers must never allocate based on an unvalidated header.
  static std::optional<ControlHeader> Decode(const std::uint8_t* data, std::size_t len);
};

// Reason codes carried by kDisconnect and kAuthResult.
enum class DisconnectReason : std::uint16_t {
  kNormal = 0,
  kProtocolVersionMismatch = 1,
  kAuthenticationFailed = 2,
  kTimeout = 3,
  kMalformedMessage = 4,
  kDisplayCreationFailed = 5,
  kEncoderFailed = 6,
  kServerShuttingDown = 7,
  kReplacedBySession = 8,
  kUserCancelled = 9,
  kInternalError = 10,
};

const char* DisconnectReasonName(DisconnectReason reason);

// ---------------------------------------------------------------------------
// Payloads
// ---------------------------------------------------------------------------

// Client to server. Opens the conversation and states who is calling.
struct HelloMessage {
  std::uint16_t protocol_version = kProtocolVersion;
  std::string device_id;    // stable per install, never a hardware serial
  std::string device_name;  // human readable, shown in the pairing prompt
  std::string os_version;
  std::string app_version;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, HelloMessage& out);
};

// Server to client. Confirms the negotiated version and identifies the host.
struct HelloAckMessage {
  std::uint16_t protocol_version = kProtocolVersion;
  std::string session_id;  // UUID string, new for every accepted connection
  std::string host_name;
  std::string host_version;
  bool pairing_required = true;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, HelloAckMessage& out);
};

struct DisplayMode {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t refresh_hz = 0;

  bool operator==(const DisplayMode& o) const {
    return width == o.width && height == o.height && refresh_hz == o.refresh_hz;
  }
};

enum class CodecId : std::uint16_t {
  kNone = 0,
  kH264 = 1,
  kHevc = 2,
};

const char* CodecName(CodecId codec);

// Client to server. What the iPad can actually decode and display.
struct CapabilitiesMessage {
  std::vector<DisplayMode> supported_modes;
  std::vector<CodecId> supported_codecs;
  float scale_factor = 2.0f;  // points to pixels on the client panel
  std::uint32_t max_bitrate_kbps = 0;
  bool supports_hardware_decode = false;
  bool supports_touch = false;
  bool supports_pencil = false;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, CapabilitiesMessage& out);
};

// Client to server. Carries the short code the user read off the host screen.
struct PairRequestMessage {
  std::string device_id;
  std::string pairing_code;  // digits only, fixed length, never logged

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, PairRequestMessage& out);
};

struct PairResultMessage {
  bool accepted = false;
  DisconnectReason reason = DisconnectReason::kNormal;
  std::vector<std::uint8_t> device_secret;  // issued once, stored in Keychain
  std::string message;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, PairResultMessage& out);
};

// Server to client. Random nonce for the HMAC challenge.
struct AuthChallengeMessage {
  std::vector<std::uint8_t> nonce;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, AuthChallengeMessage& out);
};

struct AuthResponseMessage {
  std::string device_id;
  std::vector<std::uint8_t> mac;  // HMAC-SHA256(secret, nonce || device_id)

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, AuthResponseMessage& out);
};

struct AuthResultMessage {
  bool authenticated = false;
  DisconnectReason reason = DisconnectReason::kNormal;
  std::uint32_t session_ttl_seconds = 0;
  std::uint16_t media_port = kDefaultMediaPort;
  std::uint32_t media_token = 0;  // echoed in every media datagram

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, AuthResultMessage& out);
};

enum class Orientation : std::uint8_t {
  kLandscape = 0,
  kPortrait = 1,
};

// Client to server. The mode the client would like the virtual display to use.
// The server treats every field as a request, not an instruction, and clamps it
// against both the protocol limits and its own supported mode list.
struct DisplayConfigMessage {
  DisplayMode mode;
  Orientation orientation = Orientation::kLandscape;
  float scale_factor = 2.0f;
  CodecId codec = CodecId::kH264;
  std::uint32_t target_bitrate_kbps = 30000;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, DisplayConfigMessage& out);
};

struct DisplayConfigAckMessage {
  bool accepted = false;
  DisplayMode granted_mode;
  CodecId codec = CodecId::kH264;
  std::uint32_t granted_bitrate_kbps = 0;
  std::string message;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, DisplayConfigAckMessage& out);
};

// Server to client, sent once streaming starts and again whenever the encoder
// is reconfigured by the adaptive controller.
struct StreamParametersMessage {
  DisplayMode mode;
  CodecId codec = CodecId::kH264;
  std::uint32_t bitrate_kbps = 0;
  std::uint32_t keyframe_interval_frames = 0;
  std::uint64_t base_timestamp_us = 0;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, StreamParametersMessage& out);
};

struct PingMessage {
  std::uint64_t sent_us = 0;
  std::uint32_t sequence = 0;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, PingMessage& out);
};

struct PongMessage {
  std::uint64_t original_sent_us = 0;
  std::uint64_t replied_us = 0;
  std::uint32_t sequence = 0;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, PongMessage& out);
};

struct DisconnectMessage {
  DisconnectReason reason = DisconnectReason::kNormal;
  std::string detail;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, DisconnectMessage& out);
};

// Client to server. Everything the host needs to report end to end health.
struct TelemetryReportMessage {
  float decoded_fps = 0.0f;
  float rendered_fps = 0.0f;
  float decode_ms = 0.0f;
  float render_ms = 0.0f;
  float rtt_ms = 0.0f;
  std::uint32_t frames_received = 0;
  std::uint32_t frames_dropped = 0;
  std::uint32_t frames_incomplete = 0;
  std::uint32_t packets_lost = 0;
  std::uint32_t jitter_us = 0;
  std::uint32_t bytes_received_per_second = 0;
  std::uint32_t queue_depth = 0;

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, TelemetryReportMessage& out);
};

struct KeyframeRequestMessage {
  std::uint32_t last_good_frame_id = 0;
  std::uint16_t reason = 0;  // 0 startup, 1 loss, 2 decoder reset

  void Encode(std::vector<std::uint8_t>& out) const;
  static bool Decode(ByteReader& r, KeyframeRequestMessage& out);
};

// ---------------------------------------------------------------------------
// Framing helper
// ---------------------------------------------------------------------------

// Builds header plus payload into a single buffer ready for send().
std::vector<std::uint8_t> BuildControlFrame(ControlType type, std::uint32_t sequence,
                                            const std::vector<std::uint8_t>& payload);

}  // namespace ipd::protocol
