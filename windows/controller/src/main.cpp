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
