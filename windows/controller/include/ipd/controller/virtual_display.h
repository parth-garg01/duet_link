// Virtual display lifecycle.
//
// This is what makes Windows believe there is a second monitor. It creates a
// software device instance of the indirect display driver, which causes the
// driver to be loaded and to report a new monitor to the graphics stack. From
// that moment Windows Display Settings shows a second display, the user can set
// "Extend these displays", and windows can be dragged onto it. Removing the
// software device removes the monitor.
//
// Honest statement of what this class can and cannot do
// -----------------------------------------------------
// Creating the software device only works when the iPadDisplay indirect display
// driver is installed and signed. Without it SwDeviceCreate succeeds in
// creating the device node but Windows finds no driver to load, no monitor
// appears, and this class reports that clearly rather than claiming success.
//
// There is no way to conjure a real Windows monitor without a driver, and this
// code does not pretend otherwise. If the driver is missing the session fails
// with a message naming the driver as the cause.
//
// SwDeviceCreate lives in cfgmgr32.dll. It is resolved at run time so this
// builds on toolchains that ship no swdevice.h.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "ipd/protocol/messages.h"

namespace ipd::controller {

struct VirtualDisplayConfig {
  std::uint32_t width = 1920;
  std::uint32_t height = 1080;
  std::uint32_t refresh_hz = 60;
  std::string friendly_name = "iPadDisplay";
};

enum class VirtualDisplayStatus {
  kNotCreated,
  kCreating,
  kActive,
  kDriverNotInstalled,
  kCreationFailed,
  kRemoved,
};

const char* VirtualDisplayStatusName(VirtualDisplayStatus status);

class VirtualDisplayManager {
 public:
  VirtualDisplayManager();
  ~VirtualDisplayManager();

  VirtualDisplayManager(const VirtualDisplayManager&) = delete;
  VirtualDisplayManager& operator=(const VirtualDisplayManager&) = delete;

  // True when the indirect display driver is installed on this machine. Checked
  // before a session starts so the failure is reported up front with a specific
  // remedy rather than halfway through connecting.
  static bool IsDriverInstalled();

  // Human readable explanation of why the driver is unavailable, suitable for
  // showing to a user.
  static std::string DriverStatusDescription();

  // Creates the software device and waits for Windows to report the new
  // monitor. Returns false if the monitor does not appear within the timeout,
  // which is a real failure and not something to paper over.
  bool Create(const VirtualDisplayConfig& config, std::uint32_t timeout_ms = 5000);

  // Removes the software device. The monitor disappears from Windows Display
  // Settings and any windows on it are moved back to the primary display by
  // Windows itself.
  void Remove();

  VirtualDisplayStatus status() const { return status_.load(); }
  bool active() const { return status_.load() == VirtualDisplayStatus::kActive; }

  // The display device name Windows assigned, for example \\.\DISPLAY3. The
  // capture stage needs this to attach to the right output.
  std::wstring display_device_name() const;

  VirtualDisplayConfig config() const;

  // The reason the last Create failed, for the log and the user facing error.
  std::string last_error() const;

  // Display device names present right now. Used to work out which one is new
  // after the software device is created.
  static std::vector<std::wstring> EnumerateDisplayDeviceNames();

 private:
  bool WaitForNewDisplay(const std::vector<std::wstring>& before, std::uint32_t timeout_ms);

  void* sw_device_handle_ = nullptr;  // HSWDEVICE
  void* creation_event_ = nullptr;    // HANDLE, signalled by the creation callback
  std::atomic<VirtualDisplayStatus> status_{VirtualDisplayStatus::kNotCreated};
  std::wstring display_device_name_;
  VirtualDisplayConfig config_;
  std::string last_error_;
  mutable std::mutex mutex_;
};

}  // namespace ipd::controller
