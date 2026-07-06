// iPadDisplay Windows host.
//
// Runs as a console application that stays resident. It listens for an iPad,
// creates a virtual display when one connects, streams it, and removes the
// display when the iPad goes away.
//
// Command line:
//   --config <path>      use a specific configuration file
//   --log-level <level>  trace, debug, info, warn, error, fatal
//   --backend <name>     iddcx, duplication, or synthetic
//   --diagnostics        print the diagnostics report every second
//   --check              print the system report and exit without listening
//   --list-devices       list paired devices and exit
//   --forget <id>        remove a paired device and exit

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include "ipd/capture/frame_source.h"
#include "ipd/common/config.h"
#include "ipd/common/log.h"
#include "ipd/common/time.h"
#include "ipd/controller/session_controller.h"
#include "ipd/controller/virtual_display.h"
#include "ipd/encoder/encoder.h"
#include "ipd/transport/socket.h"

namespace {

constexpr const char* kSubsystem = "main";

std::atomic<bool> g_should_exit{false};
ipd::controller::SessionController* g_controller = nullptr;

// Ctrl+C, console close, logoff and shutdown all land here. Every one of them
// has to remove the virtual display, because a display left behind survives
// this process and the user would have to remove it by hand.
BOOL WINAPI ConsoleHandler(DWORD signal) {
  switch (signal) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
      std::printf("\nShutting down, removing the virtual display...\n");
      g_should_exit.store(true);
      if (g_controller != nullptr) g_controller->Stop();
      // Windows gives a close handler only a few seconds. Sleeping briefly
      // gives the teardown a chance to finish before the process is killed.
      ipd::common::SleepMicros(500000);
      return TRUE;
    default:
      return FALSE;
  }
}

struct Options {
  std::string config_path;
  std::string log_level;
  std::string backend;
  bool show_diagnostics = false;
  bool check_only = false;
  bool list_devices = false;
  std::string forget_device;
};

Options ParseCommandLine(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto next = [&](std::string& target) {
      if (i + 1 < argc) target = argv[++i];
    };
    if (arg == "--config") next(options.config_path);
    else if (arg == "--log-level") next(options.log_level);
    else if (arg == "--backend") next(options.backend);
    else if (arg == "--diagnostics") options.show_diagnostics = true;
    else if (arg == "--check") options.check_only = true;
    else if (arg == "--list-devices") options.list_devices = true;
    else if (arg == "--forget") next(options.forget_device);
    else if (arg == "--help" || arg == "-h") {
      std::printf(
          "iPadDisplay Windows host\n\n"
          "  --config <path>      configuration file to use\n"
          "  --log-level <level>  trace, debug, info, warn, error, fatal\n"
          "  --backend <name>     iddcx, duplication, or synthetic\n"
          "  --diagnostics        print the diagnostics report every second\n"
          "  --check              print a system report and exit\n"
          "  --list-devices       list paired devices and exit\n"
          "  --forget <id>        remove a paired device and exit\n");
      std::exit(0);
    }
  }
  return options;
}

// Everything a support conversation needs, printed in one place.
void PrintSystemReport(const ipd::common::AppSettings& settings) {
  std::printf("iPadDisplay system report\n");
  std::printf("=========================\n\n");

  std::printf("Virtual display driver\n");
  std::printf("  %s\n\n", ipd::controller::VirtualDisplayManager::DriverStatusDescription().c_str());

  std::printf("Capture backends available in this build\n");
  for (const auto& backend : ipd::capture::AvailableFrameSourceBackends()) {
    const char* note = "";
    if (backend == "synthetic") note = "  (generated test pattern, not a display capture)";
    if (backend == "iddcx") note = "  (preferred)";
    std::printf("  %s%s\n", backend.c_str(), note);
  }
  std::printf("  configured: %s\n\n", settings.capture_backend.c_str());

  std::printf("Video encoders on this machine\n");
  const auto encoders = ipd::encoder::EnumerateEncoders();
  if (encoders.empty()) {
    std::printf("  none found. Streaming will not work.\n");
  } else {
    for (const auto& e : encoders) {
      std::printf("  %-9s %-6s %s\n", ipd::protocol::CodecName(e.codec),
                  e.hardware ? "hw" : "sw", e.name.c_str());
    }
  }
  std::printf("\n");

  std::printf("Displays currently attached\n");
  for (const auto& name : ipd::controller::VirtualDisplayManager::EnumerateDisplayDeviceNames()) {
    std::string narrow;
    for (wchar_t c : name) narrow.push_back(static_cast<char>(c < 128 ? c : '?'));
    std::printf("  %s\n", narrow.c_str());
  }
  std::printf("\n");

  std::printf("Network interfaces\n");
  for (const auto& info : ipd::transport::EnumerateLocalInterfaces()) {
    std::printf("  %-18s %-16s %s\n", info.address.c_str(), info.is_wireless ? "wireless" : "wired",
                info.name.c_str());
  }
  std::printf("  the iPad should be told to look for %s\n\n",
              ipd::transport::PreferredLocalAddress().c_str());

  std::printf("Ports\n");
  std::printf("  control %u (TCP), media %u (UDP), discovery 5353 (UDP multicast)\n",
              settings.control_port, settings.media_port);
  std::printf(
      "  If the iPad cannot find or reach this computer, allow iPadDisplay through Windows\n"
      "  Firewall on private networks. No inbound rule is needed on public networks, and the\n"
      "  application never asks for one.\n");
}

// The console pairing prompt. A graphical build would show a dialog here; the
// contract is the same either way, and returning false rejects the device.
bool ConsolePairingPrompt(const std::string& device_name, const std::string& pairing_code) {
  std::printf("\n");
  std::printf("==================================================\n");
  std::printf("  Pairing request from: %s\n", device_name.c_str());
  std::printf("\n");
  std::printf("  Enter this code on the iPad:   %s\n", pairing_code.c_str());
  std::printf("\n");
  std::printf("  If you did not expect this, close this window.\n");
  std::printf("==================================================\n\n");
  std::fflush(stdout);
  // Showing the code is the approval. The iPad then has to send the same code
  // back, which is what proves the person holding it can see this screen.
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const Options options = ParseCommandLine(argc, argv);

  const std::string config_path =
      options.config_path.empty() ? ipd::common::DefaultConfigPath() : options.config_path;

  ipd::common::Config config;
  const bool config_existed = config.Load(config_path);
  auto settings = ipd::common::AppSettings::FromConfig(config);

  if (!options.log_level.empty()) {
    ipd::common::LogLevel level;
    if (ipd::common::ParseLogLevel(options.log_level, level)) settings.log_level = level;
  }
  if (!options.backend.empty()) settings.capture_backend = options.backend;

  const auto corrections = settings.Validate();

  ipd::common::LogOptions log_options;
  log_options.level = settings.log_level;
  log_options.to_console = true;
  log_options.file_path = settings.log_file;
  ipd::common::InitLogging(log_options);

  IPD_INFO(kSubsystem, "iPadDisplay host 0.1.0 starting, protocol version %u",
           ipd::protocol::kProtocolVersion);

  if (!config_existed) {
    IPD_INFO(kSubsystem, "no configuration file found, writing defaults to %s",
             config_path.c_str());
    settings.ApplyTo(config);
    config.Save(config_path);
  }
  for (const auto& field : corrections) {
    IPD_WARN(kSubsystem, "configuration value out of range, corrected: %s", field.c_str());
  }

  if (options.check_only) {
    PrintSystemReport(settings);
    ipd::common::ShutdownLogging();
    return 0;
  }

  // Raising the timer resolution matters here: at 60 frames per second the
  // interval is 16.6 ms, and the default 15.6 ms scheduler tick would make
  // frame pacing lumpy.
  ipd::common::ScopedTimerResolution timer_resolution;
  if (!timer_resolution.active()) {
    IPD_WARN(kSubsystem, "could not raise the timer resolution, frame pacing may be uneven");
  }

  ipd::controller::SessionController controller;
  g_controller = &controller;
  controller.SetPairingPrompt(ConsolePairingPrompt);

  if (options.list_devices) {
    for (const auto& device : controller.PairedDevices()) {
      std::printf("  %s  %s\n", device.device_id.c_str(), device.device_name.c_str());
    }
    ipd::common::ShutdownLogging();
    return 0;
  }
  if (!options.forget_device.empty()) {
    const bool removed = controller.ForgetDevice(options.forget_device);
    std::printf("%s\n", removed ? "Device removed." : "No such device.");
    ipd::common::ShutdownLogging();
    return removed ? 0 : 1;
  }

  SetConsoleCtrlHandler(ConsoleHandler, TRUE);

  if (!controller.Start(settings)) {
    IPD_FATAL(kSubsystem, "the host could not start");
    ipd::common::ShutdownLogging();
    return 1;
  }

  std::printf("\n");
  std::printf("iPadDisplay is running.\n");
  std::printf("  This computer : %s:%u\n", controller.listen_address().c_str(),
              controller.control_port());
  std::printf("  Open the iPadDisplay app on your iPad and it should appear automatically.\n");
  if (!ipd::controller::VirtualDisplayManager::IsDriverInstalled()) {
    std::printf("\n");
    std::printf("  Warning: the virtual display driver is not installed, so no second monitor\n");
    std::printf("  can be created yet. Run tools\\install_driver.ps1 as an administrator.\n");
  }
  std::printf("  Press Ctrl+C to stop.\n\n");
  std::fflush(stdout);

  std::uint64_t last_report_us = ipd::common::NowMicros();

  while (!g_should_exit.load() && controller.running()) {
    ipd::common::SleepMicros(200000);

    if (options.show_diagnostics) {
      const std::uint64_t now = ipd::common::NowMicros();
      if (now - last_report_us >= 1000000ull) {
        std::printf("\n%s\n", controller.diagnostics().FormatReport().c_str());
        std::fflush(stdout);
        last_report_us = now;
      }
    }
  }

  controller.Stop();
  g_controller = nullptr;

  IPD_INFO(kSubsystem, "iPadDisplay host stopped");
  ipd::common::ShutdownLogging();
  return 0;
}
