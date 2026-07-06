#include "ipd/controller/session_controller.h"

#include <algorithm>

#include "ipd/common/log.h"
#include "ipd/common/time.h"
#include "ipd/protocol/crypto.h"

namespace ipd::controller {
namespace {

constexpr const char* kSubsystem = "controller";
constexpr std::uint32_t kHandshakeTimeoutMs = 10000;
constexpr std::uint32_t kReceiveSliceMs = 250;
constexpr std::size_t kDeviceSecretBytes = 32;
constexpr std::size_t kAuthNonceBytes = 32;

// Modes the host is willing to drive. A client may ask for anything; it gets
// one of these or the nearest smaller one.
const protocol::DisplayMode kSupportedModes[] = {
    {1920, 1080, 60},
    {2560, 1440, 60},
    {1920, 1200, 60},
    {2732, 2048, 60},  // iPad Pro 12.9 native, kept last as it is the heaviest
};

std::string Narrow(const std::wstring& text) {
  std::string out;
  out.reserve(text.size());
  for (wchar_t c : text) out.push_back(static_cast<char>(c < 128 ? c : '?'));
  return out;
}

}  // namespace

SessionController::SessionController() = default;

SessionController::~SessionController() { Stop(); }

void SessionController::SetPairingPrompt(PairingPrompt prompt) {
  std::lock_guard<std::mutex> lock(prompt_mutex_);
  pairing_prompt_ = std::move(prompt);
}

bool SessionController::Start(const ipd::common::AppSettings& settings) {
  Stop();

  settings_ = settings;
  paired_devices_path_ = ipd::common::DefaultPairedDevicesPath();
  paired_devices_.Load(paired_devices_path_);

  if (!transport::SocketSubsystem::Initialize()) {
    IPD_FATAL(kSubsystem, "networking could not be initialized");
    return false;
  }

  if (!listener_.Listen(settings_.control_port)) {
    IPD_ERROR(kSubsystem,
              "Cannot listen on port %u.\n"
              "\n"
              "Possible causes:\n"
              "  - Another copy of iPadDisplay is already running.\n"
              "  - Another application is using this port.\n"
              "  - Windows Firewall blocked the application from accepting connections.\n"
              "\n"
              "Change control_port in the configuration file, or allow iPadDisplay through "
              "Windows Firewall on private networks, then try again.",
              settings_.control_port);
    return false;
  }

  if (!media_sender_.Open(settings_.media_port)) {
    IPD_ERROR(kSubsystem, "Cannot open the media port %u. See the note about the firewall above.",
              settings_.media_port);
    listener_.Close();
    return false;
  }

  local_address_ = transport::PreferredLocalAddress();

  // Report the driver situation once at startup rather than at the moment a
  // user is waiting for a display to appear.
  if (!VirtualDisplayManager::IsDriverInstalled()) {
    IPD_WARN(kSubsystem, "%s", VirtualDisplayManager::DriverStatusDescription().c_str());
  }

  if (settings_.enable_mdns && !StartAdvertising()) {
    IPD_WARN(kSubsystem,
             "Automatic discovery is unavailable. The iPad can still connect by entering %s "
             "manually.",
             local_address_.c_str());
  }

  running_.store(true);
  accept_thread_ = std::thread(&SessionController::AcceptLoop, this);

  IPD_INFO(kSubsystem, "listening on %s:%u, media on %u", local_address_.c_str(),
           listener_.port(), media_sender_.local_port());
  return true;
}

bool SessionController::StartAdvertising() {
  transport::MdnsServiceConfig config;
  config.instance_name =
      settings_.host_name.empty() ? transport::HostName() : settings_.host_name;
  config.host_name = transport::HostName();
  config.ipv4_address = local_address_;
  config.port = listener_.port();
  config.txt_records["txtvers"] = "1";
  config.txt_records["proto"] = std::to_string(protocol::kProtocolVersion);
  config.txt_records["mediaport"] = std::to_string(media_sender_.local_port());
  // Advertising whether a display can actually be created lets the iPad warn
  // the user before they connect rather than after.
  config.txt_records["driver"] = VirtualDisplayManager::IsDriverInstalled() ? "ok" : "missing";
  config.txt_records["busy"] = "0";
  return mdns_.Start(config);
}

void SessionController::StopAdvertising() { mdns_.Stop(); }

void SessionController::UpdateAdvertisedAvailability(bool busy) {
  mdns_.UpdateTxtRecord("busy", busy ? "1" : "0");
}

void SessionController::AcceptLoop() {
  IPD_DEBUG(kSubsystem, "accept loop started");

  while (running_.load()) {
    bool timed_out = false;
    transport::TcpSocket socket = listener_.Accept(500, timed_out);
    if (timed_out || !socket.valid()) continue;

    const transport::Endpoint peer = socket.peer();

    // Version one supports one iPad. A second connection is refused politely
    // rather than being allowed to disturb the session already running.
    if (session_active_.load()) {
      IPD_WARN(kSubsystem, "refusing a second connection from %s, a session is already active",
               peer.ToString().c_str());
      transport::ControlChannel channel(std::move(socket));
      protocol::DisconnectMessage message;
      message.reason = protocol::DisconnectReason::kReplacedBySession;
      message.detail = "This computer already has an iPad connected.";
      channel.SendMessage(protocol::ControlType::kDisconnect, message);
      channel.Close();
      continue;
    }

    IPD_INFO(kSubsystem, "connection from %s", peer.ToString().c_str());
    session_active_.store(true);
    UpdateAdvertisedAvailability(true);

    RunSession(std::move(socket));

    session_active_.store(false);
    UpdateAdvertisedAvailability(false);
  }

  IPD_DEBUG(kSubsystem, "accept loop finished");
}

void SessionController::RunSession(transport::TcpSocket socket) {
  transport::ControlChannel channel(std::move(socket));
  session_should_end_.store(false);

  session_.Reset();
  diagnostics_.Reset();
  previous_telemetry_ = ClientTelemetry();
  last_pong_us_ = ipd::common::NowMicros();

  session_.TransitionTo(SessionState::kConnecting, "client connected");
  session_.record().started_unix = ipd::common::UnixSeconds();

  protocol::HelloMessage hello;
  if (!DoHello(channel, hello)) {
    TeardownSession();
    return;
  }

  session_.TransitionTo(SessionState::kAuthenticating, "handshake accepted");

  const bool known = paired_devices_.IsPaired(hello.device_id);
  const bool authenticated = known ? DoAuthenticate(channel, hello) : DoPair(channel, hello);
  if (!authenticated) {
    TeardownSession();
    return;
  }

  session_.TransitionTo(SessionState::kConnected, "authenticated");

  if (!DoCapabilities(channel)) {
    TeardownSession();
    return;
  }
  if (!DoDisplayConfig(channel)) {
    TeardownSession();
    return;
  }
  if (!StartStreaming(channel)) {
    TeardownSession();
    return;
  }

  // Main session loop. Everything after this point is steady state: control
  // messages in, pings out, telemetry aggregated, quality adjusted.
  std::uint64_t last_ping_us = ipd::common::NowMicros();
  std::uint64_t last_telemetry_us = last_ping_us;
  std::uint64_t last_summary_us = last_ping_us;

  while (running_.load() && !session_should_end_.load() && session_.IsActive() &&
         session_.state() != SessionState::kDisconnecting) {
    transport::ControlMessage message;
    transport::ChannelError error = transport::ChannelError::kNone;

    if (channel.Receive(message, kReceiveSliceMs, error)) {
      HandleControlMessage(channel, message);
    } else if (error != transport::ChannelError::kTimeout) {
      if (error == transport::ChannelError::kPeerClosed) {
        IPD_INFO(kSubsystem, "the iPad closed the connection");
        session_.Fail(protocol::DisconnectReason::kNormal, "the client disconnected");
      } else {
        session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                      transport::ChannelErrorName(error));
      }
      break;
    }

    const std::uint64_t now = ipd::common::NowMicros();

    if (now - last_ping_us >= settings_.ping_interval_ms * 1000ull) {
      SendPing(channel);
      last_ping_us = now;
    }

    // A client that has stopped answering pings is gone even though the socket
    // has not noticed yet. Wi-Fi dropouts look exactly like this.
    if (now - last_pong_us_ > settings_.control_timeout_ms * 1000ull) {
      IPD_WARN(kSubsystem, "no response from the iPad for %u ms, ending the session",
               settings_.control_timeout_ms);
      session_.Fail(protocol::DisconnectReason::kTimeout,
                    "The iPad stopped responding. It may have left the network or gone to "
                    "sleep.");
      break;
    }

    if (now - last_telemetry_us >= 500000ull) {
      TelemetryTick(channel);
      last_telemetry_us = now;
    }

    if (now - last_summary_us >= 10000000ull) {
      // One summary line every ten seconds keeps a long session's log useful
      // without turning it into a flood.
      IPD_INFO(kSubsystem, "%s", diagnostics_.FormatSummaryLine().c_str());
      last_summary_us = now;
    }
  }

  // Tell the client why, when the socket still allows it.
  if (channel.connected()) {
    protocol::DisconnectMessage message;
    message.reason = session_.disconnect_reason();
    message.detail = session_.disconnect_detail();
    channel.SendMessage(protocol::ControlType::kDisconnect, message);
  }

  channel.Close();
  TeardownSession();
}

bool SessionController::DoHello(transport::ControlChannel& channel,
                                protocol::HelloMessage& hello) {
  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;

  if (!channel.Receive(message, kHandshakeTimeoutMs, error)) {
    session_.Fail(protocol::DisconnectReason::kTimeout,
                  "The iPad connected but never introduced itself.");
    return false;
  }
  if (message.header.type != protocol::ControlType::kHello) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The first message was not a handshake.");
    return false;
  }

  auto reader = message.reader();
  if (!protocol::HelloMessage::Decode(reader, hello)) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The handshake message could not be read.");
    return false;
  }

  // Version is checked here rather than being trusted from the header, because
  // the header version says how to parse and this says what the peer speaks.
  if (hello.protocol_version < protocol::kMinimumSupportedVersion ||
      hello.protocol_version > protocol::kProtocolVersion) {
    IPD_WARN(kSubsystem, "protocol version mismatch: client speaks %u, this host speaks %u",
             hello.protocol_version, protocol::kProtocolVersion);
    protocol::DisconnectMessage disconnect;
    disconnect.reason = protocol::DisconnectReason::kProtocolVersionMismatch;
    disconnect.detail = "The iPad app and the Windows application are different versions. "
                        "Update both to the same release.";
    channel.SendMessage(protocol::ControlType::kDisconnect, disconnect);
    session_.Fail(protocol::DisconnectReason::kProtocolVersionMismatch, disconnect.detail);
    return false;
  }

  session_id_ = protocol::GenerateUuid();
  device_id_ = hello.device_id;
  device_name_ = hello.device_name.empty() ? "iPad" : hello.device_name;

  ipd::common::SetLogSessionId(session_id_);
  ipd::common::SetLogDeviceId(device_id_);

  session_.record().session_id = session_id_;
  session_.record().device_id = device_id_;
  session_.record().device_name = device_name_;

  diagnostics_.SetSessionInfo(session_id_, device_name_, channel.peer().address,
                              ipd::common::UnixSeconds());

  IPD_INFO(kSubsystem, "hello from %s running %s, app %s", device_name_.c_str(),
           hello.os_version.c_str(), hello.app_version.c_str());

  protocol::HelloAckMessage ack;
  ack.session_id = session_id_;
  ack.host_name = settings_.host_name.empty() ? transport::HostName() : settings_.host_name;
  ack.host_version = "0.1.0";
  ack.pairing_required = !paired_devices_.IsPaired(device_id_);

  if (!channel.SendMessage(protocol::ControlType::kHelloAck, ack)) {
    session_.Fail(protocol::DisconnectReason::kInternalError, "Could not reply to the handshake.");
    return false;
  }
  return true;
}

bool SessionController::DoPair(transport::ControlChannel& channel,
                               const protocol::HelloMessage& hello) {
  const std::string pairing_code = protocol::GeneratePairingCode();
  if (pairing_code.empty()) {
    session_.Fail(protocol::DisconnectReason::kInternalError,
                  "The system random number generator is unavailable, so a pairing code could "
                  "not be produced.");
    return false;
  }

  // The code is shown to the user and never written to the log. Logging it
  // would defeat the point of having it.
  IPD_INFO(kSubsystem, "pairing requested by %s, waiting for the user to approve",
           device_name_.c_str());

  PairingPrompt prompt;
  {
    std::lock_guard<std::mutex> lock(prompt_mutex_);
    prompt = pairing_prompt_;
  }

  bool user_approved = false;
  if (prompt) {
    user_approved = prompt(device_name_, pairing_code);
  } else {
    // No way to ask, so no way to consent. Refusing is the only safe default:
    // silently accepting would let any device on the network attach a display.
    IPD_ERROR(kSubsystem, "no pairing prompt is available, so the request cannot be approved");
  }

  protocol::PairResultMessage result;
  if (!user_approved) {
    result.accepted = false;
    result.reason = protocol::DisconnectReason::kUserCancelled;
    result.message = "The pairing request was not approved on the Windows computer.";
    channel.SendMessage(protocol::ControlType::kPairResult, result);
    session_.Fail(protocol::DisconnectReason::kUserCancelled, result.message);
    return false;
  }

  // The client now sends the code the user read off the screen. This is what
  // proves the person holding the iPad can see this computer, rather than being
  // an arbitrary device on the same network.
  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;
  if (!channel.Receive(message, kHandshakeTimeoutMs, error) ||
      message.header.type != protocol::ControlType::kPairRequest) {
    session_.Fail(protocol::DisconnectReason::kTimeout, "The iPad never sent the pairing code.");
    return false;
  }

  protocol::PairRequestMessage request;
  auto reader = message.reader();
  if (!protocol::PairRequestMessage::Decode(reader, request)) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The pairing message could not be read.");
    return false;
  }

  const bool code_matches = protocol::ConstantTimeEquals(
      reinterpret_cast<const std::uint8_t*>(request.pairing_code.data()),
      request.pairing_code.size(),
      reinterpret_cast<const std::uint8_t*>(pairing_code.data()), pairing_code.size());

  if (!code_matches || request.device_id != hello.device_id) {
    result.accepted = false;
    result.reason = protocol::DisconnectReason::kAuthenticationFailed;
    result.message = "The code entered on the iPad did not match.";
    channel.SendMessage(protocol::ControlType::kPairResult, result);
    IPD_WARN(kSubsystem, "pairing rejected for %s: the code did not match", device_name_.c_str());
    session_.Fail(protocol::DisconnectReason::kAuthenticationFailed, result.message);
    return false;
  }

  auto secret = protocol::RandomBytes(kDeviceSecretBytes);
  if (secret.size() != kDeviceSecretBytes) {
    session_.Fail(protocol::DisconnectReason::kInternalError,
                  "A device secret could not be generated.");
    return false;
  }

  paired_devices_.Add(hello.device_id, device_name_, secret);
  if (!paired_devices_.Save(paired_devices_path_)) {
    // Saving failed, so this pairing will not survive a restart. The session
    // still works; say so rather than pretending it was persisted.
    IPD_WARN(kSubsystem,
             "the pairing could not be saved, so this iPad will need to be paired again after "
             "a restart");
  }

  result.accepted = true;
  result.device_secret = secret;
  result.message = "Paired.";
  if (!channel.SendMessage(protocol::ControlType::kPairResult, result)) {
    session_.Fail(protocol::DisconnectReason::kInternalError, "Could not confirm the pairing.");
    return false;
  }

  IPD_INFO(kSubsystem, "paired with %s", device_name_.c_str());

  // Issue the media token now that the device is trusted.
  auto token_bytes = protocol::RandomBytes(4);
  media_token_ = token_bytes.size() == 4
                     ? (static_cast<std::uint32_t>(token_bytes[0]) |
                        (static_cast<std::uint32_t>(token_bytes[1]) << 8) |
                        (static_cast<std::uint32_t>(token_bytes[2]) << 16) |
                        (static_cast<std::uint32_t>(token_bytes[3]) << 24))
                     : 0;

  protocol::AuthResultMessage auth_result;
  auth_result.authenticated = true;
  auth_result.session_ttl_seconds = settings_.session_ttl_seconds;
  auth_result.media_port = media_sender_.local_port();
  auth_result.media_token = media_token_;
  return channel.SendMessage(protocol::ControlType::kAuthResult, auth_result);
}

bool SessionController::DoAuthenticate(transport::ControlChannel& channel,
                                       const protocol::HelloMessage& hello) {
  const auto* device = paired_devices_.Find(hello.device_id);
  if (device == nullptr) return DoPair(channel, hello);

  auto nonce = protocol::RandomBytes(kAuthNonceBytes);
  if (nonce.size() != kAuthNonceBytes) {
    session_.Fail(protocol::DisconnectReason::kInternalError,
                  "A challenge could not be generated.");
    return false;
  }

  protocol::AuthChallengeMessage challenge;
  challenge.nonce = nonce;
  if (!channel.SendMessage(protocol::ControlType::kAuthChallenge, challenge)) {
    session_.Fail(protocol::DisconnectReason::kInternalError, "Could not send the challenge.");
    return false;
  }

  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;
  if (!channel.Receive(message, kHandshakeTimeoutMs, error) ||
      message.header.type != protocol::ControlType::kAuthResponse) {
    session_.Fail(protocol::DisconnectReason::kTimeout,
                  "The iPad did not answer the authentication challenge.");
    return false;
  }

  protocol::AuthResponseMessage response;
  auto reader = message.reader();
  if (!protocol::AuthResponseMessage::Decode(reader, response)) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The authentication response could not be read.");
    return false;
  }

  const auto expected_message = protocol::BuildAuthMessage(nonce, hello.device_id);
  const auto expected_mac = protocol::HmacSha256(device->secret, expected_message);

  // Constant time, so a wrong MAC leaks nothing about how wrong it was.
  if (!protocol::ConstantTimeEquals(response.mac.data(), response.mac.size(),
                                    expected_mac.data(), expected_mac.size()) ||
      response.device_id != hello.device_id) {
    protocol::AuthResultMessage result;
    result.authenticated = false;
    result.reason = protocol::DisconnectReason::kAuthenticationFailed;
    channel.SendMessage(protocol::ControlType::kAuthResult, result);
    IPD_WARN(kSubsystem, "authentication failed for device %s", device_name_.c_str());
    session_.Fail(protocol::DisconnectReason::kAuthenticationFailed,
                  "This iPad's saved pairing is no longer valid. Remove it on the Windows side "
                  "and pair again.");
    return false;
  }

  paired_devices_.TouchLastSeen(hello.device_id);
  paired_devices_.Save(paired_devices_path_);

  auto token_bytes = protocol::RandomBytes(4);
  media_token_ = token_bytes.size() == 4
                     ? (static_cast<std::uint32_t>(token_bytes[0]) |
                        (static_cast<std::uint32_t>(token_bytes[1]) << 8) |
                        (static_cast<std::uint32_t>(token_bytes[2]) << 16) |
                        (static_cast<std::uint32_t>(token_bytes[3]) << 24))
                     : 0;

  protocol::AuthResultMessage result;
  result.authenticated = true;
  result.session_ttl_seconds = settings_.session_ttl_seconds;
  result.media_port = media_sender_.local_port();
  result.media_token = media_token_;

  if (!channel.SendMessage(protocol::ControlType::kAuthResult, result)) {
    session_.Fail(protocol::DisconnectReason::kInternalError,
                  "Could not confirm authentication.");
    return false;
  }

  IPD_INFO(kSubsystem, "authenticated %s", device_name_.c_str());
  return true;
}

bool SessionController::DoCapabilities(transport::ControlChannel& channel) {
  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;

  if (!channel.Receive(message, kHandshakeTimeoutMs, error) ||
      message.header.type != protocol::ControlType::kCapabilities) {
    session_.Fail(protocol::DisconnectReason::kTimeout,
                  "The iPad did not report what it can display.");
    return false;
  }

  auto reader = message.reader();
  if (!protocol::CapabilitiesMessage::Decode(reader, client_capabilities_)) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The capabilities message could not be read.");
    return false;
  }

  if (client_capabilities_.supported_modes.empty() ||
      client_capabilities_.supported_codecs.empty()) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The iPad reported no usable display modes or codecs.");
    return false;
  }

  IPD_INFO(kSubsystem, "client supports %zu mode(s), %zu codec(s), hardware decode=%d",
           client_capabilities_.supported_modes.size(),
           client_capabilities_.supported_codecs.size(),
           client_capabilities_.supports_hardware_decode ? 1 : 0);

  if (!client_capabilities_.supports_hardware_decode) {
    IPD_WARN(kSubsystem,
             "this iPad reports no hardware decoding, so the frame rate and battery life will "
             "both be worse than expected");
  }
  return true;
}

protocol::DisplayMode SessionController::NegotiateMode(
    const protocol::DisplayConfigMessage& request) const {
  // Never simply grant what was asked for. The request has already passed range
  // validation in the decoder, but it still has to be something this host is
  // prepared to drive and the client said it can show.
  auto client_supports = [this](const protocol::DisplayMode& mode) {
    for (const auto& m : client_capabilities_.supported_modes) {
      if (m == mode) return true;
    }
    return false;
  };

  for (const auto& mode : kSupportedModes) {
    if (mode == request.mode && client_supports(mode)) return mode;
  }

  // No exact match. Take the largest supported mode that both sides can handle
  // and that is no larger than what was requested.
  protocol::DisplayMode best{};
  std::uint64_t best_pixels = 0;
  for (const auto& mode : kSupportedModes) {
    if (!client_supports(mode)) continue;
    if (mode.width > request.mode.width || mode.height > request.mode.height) continue;
    const std::uint64_t pixels = static_cast<std::uint64_t>(mode.width) * mode.height;
    if (pixels > best_pixels) {
      best = mode;
      best_pixels = pixels;
    }
  }
  if (best_pixels > 0) return best;

  // Nothing matched at all. Fall back to the configured default, which is a
  // mode this host is known to be able to drive.
  return protocol::DisplayMode{settings_.default_width, settings_.default_height,
                               settings_.default_refresh_hz};
}

bool SessionController::DoDisplayConfig(transport::ControlChannel& channel) {
  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;

  if (!channel.Receive(message, kHandshakeTimeoutMs, error) ||
      message.header.type != protocol::ControlType::kDisplayConfig) {
    session_.Fail(protocol::DisconnectReason::kTimeout,
                  "The iPad did not ask for a display configuration.");
    return false;
  }

  protocol::DisplayConfigMessage request;
  auto reader = message.reader();
  if (!protocol::DisplayConfigMessage::Decode(reader, request)) {
    session_.Fail(protocol::DisconnectReason::kMalformedMessage,
                  "The display configuration could not be read.");
    return false;
  }

  granted_mode_ = NegotiateMode(request);

  const std::uint32_t granted_bitrate =
      std::clamp(request.target_bitrate_kbps, settings_.min_bitrate_kbps,
                 std::min(settings_.max_bitrate_kbps,
                          client_capabilities_.max_bitrate_kbps > 0
                              ? client_capabilities_.max_bitrate_kbps
                              : settings_.max_bitrate_kbps));

  IPD_INFO(kSubsystem, "requested %ux%u@%u, granting %ux%u@%u at %u kbps", request.mode.width,
           request.mode.height, request.mode.refresh_hz, granted_mode_.width, granted_mode_.height,
           granted_mode_.refresh_hz, granted_bitrate);

  // Creating the display is the step that either works or does not. Everything
  // before this was negotiation; this is where Windows gains a monitor.
  VirtualDisplayConfig display_config;
  display_config.width = granted_mode_.width;
  display_config.height = granted_mode_.height;
  display_config.refresh_hz = granted_mode_.refresh_hz;
  display_config.friendly_name = "iPadDisplay (" + device_name_ + ")";

  protocol::DisplayConfigAckMessage ack;
  ack.granted_mode = granted_mode_;
  ack.codec = protocol::CodecId::kH264;
  ack.granted_bitrate_kbps = granted_bitrate;

  if (!display_.Create(display_config)) {
    ack.accepted = false;
    ack.message = display_.last_error();
    channel.SendMessage(protocol::ControlType::kDisplayConfigAck, ack);
    session_.Fail(protocol::DisconnectReason::kDisplayCreationFailed, display_.last_error());
    return false;
  }

  ack.accepted = true;
  ack.message = "Display created.";

  session_.record().width = granted_mode_.width;
  session_.record().height = granted_mode_.height;
  session_.record().refresh_hz = granted_mode_.refresh_hz;
  session_.record().codec = protocol::CodecId::kH264;
  session_.record().bitrate_kbps = granted_bitrate;

  diagnostics_.SetDisplayInfo(granted_mode_.width, granted_mode_.height, granted_mode_.refresh_hz,
                              VirtualDisplayStatusName(display_.status()),
                              Narrow(display_.display_device_name()));
  diagnostics_.SetCodec(protocol::CodecId::kH264);

  return channel.SendMessage(protocol::ControlType::kDisplayConfigAck, ack);
}

bool SessionController::StartStreaming(transport::ControlChannel& channel) {
  transport::ControlMessage message;
  transport::ChannelError error = transport::ChannelError::kNone;

  if (!channel.Receive(message, kHandshakeTimeoutMs, error) ||
      message.header.type != protocol::ControlType::kStartStream) {
    session_.Fail(protocol::DisconnectReason::kTimeout, "The iPad never asked to start the stream.");
    return false;
  }

  // The client's media endpoint is its control address paired with the port it
  // reported. Taking the address from the socket rather than from the message
  // means a client cannot direct the stream at a third party.
  transport::Endpoint destination{channel.peer().address, protocol::kDefaultMediaPort};
  media_sender_.SetDestination(destination, media_token_);

  PipelineConfig pipeline_config;
  pipeline_config.capture_backend = settings_.capture_backend;
  pipeline_config.display_device_name = display_.display_device_name();
  pipeline_config.width = granted_mode_.width;
  pipeline_config.height = granted_mode_.height;
  pipeline_config.refresh_hz = granted_mode_.refresh_hz;
  pipeline_config.bitrate_kbps = session_.record().bitrate_kbps;
  pipeline_config.min_bitrate_kbps = settings_.min_bitrate_kbps;
  pipeline_config.max_bitrate_kbps = settings_.max_bitrate_kbps;
  pipeline_config.keyframe_interval_frames = settings_.keyframe_interval_frames;
  pipeline_config.prefer_hardware_encoder = settings_.prefer_hardware_encoder;

  pipeline_.SetErrorCallback([this](protocol::DisconnectReason reason, const std::string& detail) {
    session_.Fail(reason, detail);
    session_should_end_.store(true);
  });

  if (!pipeline_.Start(pipeline_config, &media_sender_)) {
    protocol::DisconnectMessage disconnect;
    disconnect.reason = protocol::DisconnectReason::kEncoderFailed;
    disconnect.detail = pipeline_.last_error();
    channel.SendMessage(protocol::ControlType::kDisconnect, disconnect);
    session_.Fail(protocol::DisconnectReason::kEncoderFailed, pipeline_.last_error());
    return false;
  }

  AdaptiveQualityController::Limits limits;
  limits.min_bitrate_kbps = settings_.min_bitrate_kbps;
  limits.max_bitrate_kbps = settings_.max_bitrate_kbps;
  limits.target_frame_rate = granted_mode_.refresh_hz;
  limits.width = granted_mode_.width;
  limits.height = granted_mode_.height;
  quality_.Configure(limits, session_.record().bitrate_kbps);

  protocol::StreamParametersMessage parameters;
  parameters.mode = granted_mode_;
  parameters.codec = protocol::CodecId::kH264;
  parameters.bitrate_kbps = session_.record().bitrate_kbps;
  parameters.keyframe_interval_frames = settings_.keyframe_interval_frames;
  parameters.base_timestamp_us = ipd::common::NowMicros();
  channel.SendMessage(protocol::ControlType::kStreamParameters, parameters);

  session_.TransitionTo(SessionState::kStreaming, "pipeline started");
  diagnostics_.SetState(SessionState::kStreaming);
  return true;
}

void SessionController::HandleControlMessage(transport::ControlChannel& channel,
                                             const transport::ControlMessage& message) {
  switch (message.header.type) {
    case protocol::ControlType::kPong: {
      protocol::PongMessage pong;
      auto reader = message.reader();
      if (!protocol::PongMessage::Decode(reader, pong)) break;
      last_pong_us_ = ipd::common::NowMicros();
      if (last_pong_us_ > pong.original_sent_us) {
        const float rtt_ms =
            static_cast<float>(last_pong_us_ - pong.original_sent_us) / 1000.0f;
        diagnostics_.SetRoundTripMs(rtt_ms);
      }
      break;
    }

    case protocol::ControlType::kPing: {
      protocol::PingMessage ping;
      auto reader = message.reader();
      if (!protocol::PingMessage::Decode(reader, ping)) break;
      protocol::PongMessage pong;
      pong.original_sent_us = ping.sent_us;
      pong.replied_us = ipd::common::NowMicros();
      pong.sequence = ping.sequence;
      channel.SendMessage(protocol::ControlType::kPong, pong);
      last_pong_us_ = ipd::common::NowMicros();
      break;
    }

    case protocol::ControlType::kTelemetryReport: {
      protocol::TelemetryReportMessage report;
      auto reader = message.reader();
      if (!protocol::TelemetryReportMessage::Decode(reader, report)) break;

      ClientTelemetry telemetry;
      telemetry.valid = true;
      telemetry.decoded_fps = report.decoded_fps;
      telemetry.rendered_fps = report.rendered_fps;
      telemetry.decode_ms = report.decode_ms;
      telemetry.render_ms = report.render_ms;
      telemetry.rtt_ms = report.rtt_ms;
      telemetry.frames_received = report.frames_received;
      telemetry.frames_dropped = report.frames_dropped;
      telemetry.frames_incomplete = report.frames_incomplete;
      telemetry.packets_lost = report.packets_lost;
      telemetry.jitter_us = report.jitter_us;
      telemetry.bytes_received_per_second = report.bytes_received_per_second;
      telemetry.queue_depth = report.queue_depth;
      telemetry.received_at_us = ipd::common::NowMicros();

      diagnostics_.UpdateClientTelemetry(telemetry);
      last_pong_us_ = telemetry.received_at_us;  // telemetry proves liveness too

      if (settings_.adaptive_quality) {
        QualityInputs inputs;
        inputs.rtt_ms = report.rtt_ms;
        inputs.client_decoded_fps = report.decoded_fps;
        inputs.client_queue_depth = report.queue_depth;
        // Deltas, so a long session's totals do not swamp the current picture.
        inputs.packets_lost_delta =
            report.packets_lost > previous_telemetry_.packets_lost
                ? report.packets_lost - previous_telemetry_.packets_lost
                : 0;
        inputs.frames_incomplete_delta =
            report.frames_incomplete > previous_telemetry_.frames_incomplete
                ? report.frames_incomplete - previous_telemetry_.frames_incomplete
                : 0;
        inputs.frames_received_delta =
            report.frames_received > previous_telemetry_.frames_received
                ? report.frames_received - previous_telemetry_.frames_received
                : 0;

        const auto decision = quality_.Evaluate(inputs);
        diagnostics_.SetGrade(decision.grade);
        if (decision.change_bitrate) pipeline_.SetBitrate(decision.bitrate_kbps);
        if (decision.request_keyframe) pipeline_.RequestKeyframe();
      }

      previous_telemetry_ = telemetry;
      break;
    }

    case protocol::ControlType::kKeyframeRequest: {
      protocol::KeyframeRequestMessage request;
      auto reader = message.reader();
      if (!protocol::KeyframeRequestMessage::Decode(reader, request)) break;
      IPD_DEBUG(kSubsystem, "keyframe requested by the client reason=%u", request.reason);
      pipeline_.RequestKeyframe();
      break;
    }

    case protocol::ControlType::kStopStream: {
      IPD_INFO(kSubsystem, "the iPad asked to stop the stream");
      pipeline_.Stop();
      // Stopping the stream is not the same as disconnecting. The iPad going to
      // the background does this, and the display stays so windows are not
      // shuffled back and forth.
      session_.TransitionTo(SessionState::kConnected, "client stopped the stream");
      diagnostics_.SetState(SessionState::kConnected);
      break;
    }

    case protocol::ControlType::kStartStream: {
      if (session_.state() == SessionState::kConnected) {
        IPD_INFO(kSubsystem, "the iPad asked to resume the stream");
        StartStreaming(channel);
      }
      break;
    }

    case protocol::ControlType::kDisconnect: {
      protocol::DisconnectMessage disconnect;
      auto reader = message.reader();
      if (protocol::DisconnectMessage::Decode(reader, disconnect)) {
        IPD_INFO(kSubsystem, "the iPad disconnected: %s",
                 protocol::DisconnectReasonName(disconnect.reason));
      }
      session_.Fail(protocol::DisconnectReason::kNormal, "the client disconnected");
      session_should_end_.store(true);
      break;
    }

    default:
      IPD_DEBUG(kSubsystem, "ignoring an unexpected %s message in state %s",
                protocol::ControlTypeName(message.header.type),
                SessionStateName(session_.state()));
      break;
  }
}

void SessionController::SendPing(transport::ControlChannel& channel) {
  protocol::PingMessage ping;
  ping.sent_us = ipd::common::NowMicros();
  ping.sequence = ++ping_sequence_;
  channel.SendMessage(protocol::ControlType::kPing, ping);
}

void SessionController::TelemetryTick(transport::ControlChannel&) {
  diagnostics_.UpdatePipeline(pipeline_.stats());
  diagnostics_.SetState(session_.state());
}

void SessionController::TeardownSession() {
  // Order matters. The pipeline is stopped before the display is removed, so
  // the capture backend is not reading an output that is being torn down.
  pipeline_.Stop();
  media_sender_.ClearDestination();
  display_.Remove();

  const auto stats = pipeline_.stats();
  auto& record = session_.record();
  record.ended_unix = ipd::common::UnixSeconds();
  record.frames_streamed = stats.frames_sent;
  record.frames_dropped = stats.frames_dropped_slot + stats.frames_dropped_source;
  record.average_fps = stats.encoded_fps;
  record.average_latency_ms = stats.host_total_us / 1000.0;

  IPD_INFO(kSubsystem,
           "session ended id=%s device=%s duration=%llus resolution=%ux%u frames=%llu "
           "dropped=%llu reason=%s detail=%s",
           record.session_id.c_str(), record.device_name.c_str(),
           static_cast<unsigned long long>(record.ended_unix > record.started_unix
                                               ? record.ended_unix - record.started_unix
                                               : 0),
           record.width, record.height,
           static_cast<unsigned long long>(record.frames_streamed),
           static_cast<unsigned long long>(record.frames_dropped),
           protocol::DisconnectReasonName(record.disconnect_reason),
           record.disconnect_detail.empty() ? "-" : record.disconnect_detail.c_str());

  session_.TransitionTo(SessionState::kDisconnecting, "tearing down");
  session_.TransitionTo(SessionState::kDisconnected, "session over");
  diagnostics_.SetState(SessionState::kDisconnected);

  ipd::common::ClearLogContext();
  media_token_ = 0;
  session_id_.clear();
  device_id_.clear();
  device_name_.clear();
}

void SessionController::DisconnectCurrentSession(protocol::DisconnectReason reason,
                                                 const std::string& detail) {
  if (!session_active_.load()) return;
  session_.Fail(reason, detail);
  session_should_end_.store(true);
}

void SessionController::Stop() {
  if (!running_.exchange(false)) return;

  session_should_end_.store(true);
  StopAdvertising();
  listener_.Close();

  if (accept_thread_.joinable()) accept_thread_.join();

  // Belt and braces. TeardownSession has almost certainly already done this,
  // but leaving a virtual display behind on shutdown would be the single worst
  // failure this product could have.
  pipeline_.Stop();
  display_.Remove();
  media_sender_.Close();

  paired_devices_.Save(paired_devices_path_);
  IPD_INFO(kSubsystem, "controller stopped");
}

bool SessionController::ForgetDevice(const std::string& device_id) {
  if (!paired_devices_.Remove(device_id)) return false;
  paired_devices_.Save(paired_devices_path_);
  IPD_INFO(kSubsystem, "forgot device %s", device_id.c_str());
  return true;
}

std::vector<ipd::common::PairedDevice> SessionController::PairedDevices() const {
  return paired_devices_.All();
}

std::string SessionController::listen_address() const { return local_address_; }

std::uint16_t SessionController::control_port() const { return listener_.port(); }

}  // namespace ipd::controller
