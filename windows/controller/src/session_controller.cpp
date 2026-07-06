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
