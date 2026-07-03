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
