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
