#include "ipd/controller/virtual_display.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::controller {
namespace {

constexpr const char* kSubsystem = "display";

// The hardware id declared by the driver INF. Windows matches the software
// device against this to decide which driver to load.
constexpr wchar_t kHardwareId[] = L"Root\\iPadDisplay";
constexpr wchar_t kEnumeratorName[] = L"iPadDisplayEnumerator";
constexpr wchar_t kInstanceId[] = L"iPadDisplayVirtualMonitor";

// ---------------------------------------------------------------------------
// Software device API, declared here because swdevice.h is not present in
// every toolchain used to build this project. The layouts match the SDK.
// ---------------------------------------------------------------------------

using HSWDEVICE = void*;

enum SW_DEVICE_CAPABILITIES_LOCAL {
  SWDeviceCapabilitiesNone = 0x00000000,
  SWDeviceCapabilitiesRemovable = 0x00000001,
  SWDeviceCapabilitiesSilentInstall = 0x00000002,
  SWDeviceCapabilitiesNoDisplayInUI = 0x00000004,
  SWDeviceCapabilitiesDriverRequired = 0x00000008,
};

struct SW_DEVICE_CREATE_INFO_LOCAL {
  ULONG cbSize;
  PCWSTR pszInstanceId;
  PCWSTR pszzHardwareIds;
  PCWSTR pszzCompatibleIds;
  const GUID* pContainerId;
  ULONG CapabilityFlags;
  PCWSTR pszDeviceDescription;
  PCWSTR pszDeviceLocation;
  const SECURITY_DESCRIPTOR* pSecurityDescriptor;
};

using SW_DEVICE_CREATE_CALLBACK_LOCAL = void(CALLBACK*)(HSWDEVICE swDevice, HRESULT createResult,
                                                        PVOID context, PCWSTR instanceId);

using SwDeviceCreateFn = HRESULT(WINAPI*)(PCWSTR, PCWSTR, const SW_DEVICE_CREATE_INFO_LOCAL*,
                                          ULONG, const void*, SW_DEVICE_CREATE_CALLBACK_LOCAL,
                                          PVOID, HSWDEVICE*);
using SwDeviceCloseFn = void(WINAPI*)(HSWDEVICE);

HMODULE Cfgmgr32() {
  static HMODULE module = LoadLibraryW(L"cfgmgr32.dll");
  return module;
}

SwDeviceCreateFn CreateFn() {
  static SwDeviceCreateFn fn = [] {
    HMODULE m = Cfgmgr32();
    return m ? reinterpret_cast<SwDeviceCreateFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "SwDeviceCreate")))
             : nullptr;
  }();
  return fn;
}

SwDeviceCloseFn CloseFn() {
  static SwDeviceCloseFn fn = [] {
    HMODULE m = Cfgmgr32();
    return m ? reinterpret_cast<SwDeviceCloseFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "SwDeviceClose")))
             : nullptr;
  }();
  return fn;
}

struct CreationContext {
  HANDLE event = nullptr;
  HRESULT result = E_FAIL;
};

void CALLBACK OnDeviceCreated(HSWDEVICE, HRESULT create_result, PVOID context, PCWSTR) {
  auto* ctx = static_cast<CreationContext*>(context);
  if (ctx == nullptr) return;
  ctx->result = create_result;
  if (ctx->event != nullptr) SetEvent(ctx->event);
}

std::string Narrow(const std::wstring& text) {
  std::string out;
  out.reserve(text.size());
  for (wchar_t c : text) out.push_back(static_cast<char>(c < 128 ? c : '?'));
  return out;
}

std::wstring Widen(const std::string& text) {
  std::wstring out;
  out.reserve(text.size());
  for (char c : text) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace

const char* VirtualDisplayStatusName(VirtualDisplayStatus status) {
  switch (status) {
    case VirtualDisplayStatus::kNotCreated: return "not created";
    case VirtualDisplayStatus::kCreating: return "creating";
    case VirtualDisplayStatus::kActive: return "active";
    case VirtualDisplayStatus::kDriverNotInstalled: return "driver not installed";
    case VirtualDisplayStatus::kCreationFailed: return "creation failed";
    case VirtualDisplayStatus::kRemoved: return "removed";
  }
  return "unknown";
}

VirtualDisplayManager::VirtualDisplayManager() = default;

VirtualDisplayManager::~VirtualDisplayManager() { Remove(); }

std::vector<std::wstring> VirtualDisplayManager::EnumerateDisplayDeviceNames() {
  std::vector<std::wstring> names;
  DISPLAY_DEVICEW device{};
  device.cb = sizeof(device);
  for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
    // Only monitors Windows has actually attached to the desktop count. An
    // inactive adapter entry is not a display the user can drag a window onto.
    if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0) {
      names.emplace_back(device.DeviceName);
    }
    device.cb = sizeof(device);
  }
  return names;
}

bool VirtualDisplayManager::IsDriverInstalled() {
  // The driver registers a device interface class when installed. Looking for
  // the driver's own service key is the cheapest reliable check that does not
  // need SetupAPI enumeration.
  HKEY key = nullptr;
  const LSTATUS status =
      RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\iPadDisplayIdd", 0,
                    KEY_READ, &key);
  if (status == ERROR_SUCCESS) {
    RegCloseKey(key);
    return true;
  }
  return false;
}

std::string VirtualDisplayManager::DriverStatusDescription() {
  if (CreateFn() == nullptr) {
    return "This version of Windows does not provide the software device API, which is "
           "required to create a virtual display. Windows 10 version 1607 or later is needed.";
  }
  if (!IsDriverInstalled()) {
    return "The iPadDisplay indirect display driver is not installed, so Windows has no way to "
           "create a second monitor. Run tools/install_driver.ps1 as an administrator, then "
           "start the application again. Until then the iPad can connect but no display will "
           "appear.";
  }
  return "The indirect display driver is installed.";
}

bool VirtualDisplayManager::Create(const VirtualDisplayConfig& config, std::uint32_t timeout_ms) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sw_device_handle_ != nullptr) {
      IPD_WARN(kSubsystem, "a virtual display already exists, removing it first");
    }
    config_ = config;
    last_error_.clear();
  }
  Remove();

  auto create_fn = CreateFn();
  if (create_fn == nullptr) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = DriverStatusDescription();
    status_.store(VirtualDisplayStatus::kDriverNotInstalled);
    IPD_ERROR(kSubsystem, "%s", last_error_.c_str());
    return false;
  }

  if (!IsDriverInstalled()) {
    // Reported before attempting creation, because the failure mode otherwise
    // is a device node with no driver, which is far harder to diagnose.
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = DriverStatusDescription();
    status_.store(VirtualDisplayStatus::kDriverNotInstalled);
    IPD_ERROR(kSubsystem, "%s", last_error_.c_str());
    return false;
  }

  status_.store(VirtualDisplayStatus::kCreating);
  const auto displays_before = EnumerateDisplayDeviceNames();

  CreationContext context;
  context.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (context.event == nullptr) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = "Could not create a synchronization event.";
    status_.store(VirtualDisplayStatus::kCreationFailed);
    return false;
  }

  const std::wstring description = Widen(config.friendly_name);

  // Multi strings are double null terminated. Building this by hand is
  // error prone, so it is done in one place with the terminator explicit.
  std::vector<wchar_t> hardware_ids;
  hardware_ids.insert(hardware_ids.end(), kHardwareId, kHardwareId + wcslen(kHardwareId));
  hardware_ids.push_back(L'\0');
  hardware_ids.push_back(L'\0');

  SW_DEVICE_CREATE_INFO_LOCAL info{};
  info.cbSize = sizeof(info);
  info.pszInstanceId = kInstanceId;
  info.pszzHardwareIds = hardware_ids.data();
  info.pszzCompatibleIds = hardware_ids.data();
  info.pContainerId = nullptr;
  // DriverRequired is deliberate. Without it Windows would happily create a
  // device node with no driver, no monitor would appear, and the failure would
  // look like a graphics problem instead of a missing driver.
  info.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesSilentInstall |
                         SWDeviceCapabilitiesDriverRequired;
  info.pszDeviceDescription = description.c_str();

  HSWDEVICE handle = nullptr;
  const HRESULT hr = create_fn(kEnumeratorName, L"HTREE\\ROOT\\0", &info, 0, nullptr,
                               OnDeviceCreated, &context, &handle);

  if (FAILED(hr)) {
    CloseHandle(context.event);
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = "SwDeviceCreate failed: " + ipd::common::FormatSystemError(hr);
    status_.store(VirtualDisplayStatus::kCreationFailed);
    IPD_ERROR(kSubsystem, "%s", last_error_.c_str());
    return false;
  }

  const DWORD waited = WaitForSingleObject(context.event, timeout_ms);
  CloseHandle(context.event);

  if (waited != WAIT_OBJECT_0 || FAILED(context.result)) {
    if (CloseFn() != nullptr && handle != nullptr) CloseFn()(handle);
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ = waited != WAIT_OBJECT_0
                      ? "Windows did not finish creating the virtual display device in time."
                      : "Windows reported a device creation failure: " +
                            ipd::common::FormatSystemError(context.result);
    status_.store(VirtualDisplayStatus::kCreationFailed);
    IPD_ERROR(kSubsystem, "%s", last_error_.c_str());
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    sw_device_handle_ = handle;
  }

  // The device existing is not the same as the monitor existing. Windows loads
  // the driver, the driver reports a monitor, and only then does the display
  // appear. Claiming success before that would be exactly the sort of false
  // claim the requirements forbid.
  if (!WaitForNewDisplay(displays_before, timeout_ms)) {
    Remove();
    std::lock_guard<std::mutex> lock(mutex_);
    last_error_ =
        "The virtual display device was created but Windows never reported a new monitor. The "
        "indirect display driver may have failed to start. Check Device Manager under Display "
        "adapters for a warning on the iPadDisplay device.";
    status_.store(VirtualDisplayStatus::kCreationFailed);
    IPD_ERROR(kSubsystem, "%s", last_error_.c_str());
    return false;
  }

  status_.store(VirtualDisplayStatus::kActive);
  IPD_INFO(kSubsystem, "virtual display active device=%s %ux%u@%uHz",
           Narrow(display_device_name()).c_str(), config.width, config.height, config.refresh_hz);
  return true;
}

bool VirtualDisplayManager::WaitForNewDisplay(const std::vector<std::wstring>& before,
                                              std::uint32_t timeout_ms) {
  const std::uint64_t deadline = ipd::common::NowMicros() + timeout_ms * 1000ull;

  while (ipd::common::NowMicros() < deadline) {
    const auto now = EnumerateDisplayDeviceNames();
    for (const auto& name : now) {
      if (std::find(before.begin(), before.end(), name) == before.end()) {
        std::lock_guard<std::mutex> lock(mutex_);
        display_device_name_ = name;
        return true;
      }
    }
    ipd::common::SleepMicros(100000);
  }
  return false;
}

void VirtualDisplayManager::Remove() {
  void* handle = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    handle = sw_device_handle_;
    sw_device_handle_ = nullptr;
  }
  if (handle == nullptr) return;

  auto close_fn = CloseFn();
  if (close_fn != nullptr) {
    // Closing the handle destroys the software device, which unloads the driver
    // instance and removes the monitor. Windows moves any windows that were on
    // it back to the primary display on its own.
    close_fn(handle);
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    display_device_name_.clear();
  }
  status_.store(VirtualDisplayStatus::kRemoved);
  IPD_INFO(kSubsystem, "virtual display removed");
}

std::wstring VirtualDisplayManager::display_device_name() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return display_device_name_;
}

VirtualDisplayConfig VirtualDisplayManager::config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

std::string VirtualDisplayManager::last_error() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return last_error_;
}

}  // namespace ipd::controller
