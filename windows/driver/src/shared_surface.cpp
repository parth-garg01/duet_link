#include "shared_surface.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <sddl.h>

#include <string>

namespace ipd::driver {
namespace {

std::wstring& NameBuffer() {
  static thread_local std::wstring buffer;
  return buffer;
}

// Only the interactive user and the local system may open these objects.
// Without this the default descriptor lets any process on the machine open the
// surface by name and read whatever is on the virtual display.
//
//   D:            discretionary ACL
//   (A;;GA;;;SY)  allow the local system full access
//   (A;;GA;;;IU)  allow the interactive user full access
constexpr const wchar_t* kSecurityDescriptor = L"D:(A;;GA;;;SY)(A;;GA;;;IU)";

}  // namespace

const wchar_t* SurfaceName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplaySurface" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

const wchar_t* ControlName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplayControl" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

const wchar_t* FrameEventName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplayFrame" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

SharedSurfacePublisher::~SharedSurfacePublisher() { Shutdown(); }

bool SharedSurfacePublisher::BuildSecurityAttributes(SECURITY_ATTRIBUTES& attributes,
                                                     PSECURITY_DESCRIPTOR& descriptor) {
  descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(kSecurityDescriptor,
                                                            SDDL_REVISION_1, &descriptor,
                                                            nullptr)) {
    return false;
  }
  attributes.nLength = sizeof(SECURITY_ATTRIBUTES);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  return true;
}
