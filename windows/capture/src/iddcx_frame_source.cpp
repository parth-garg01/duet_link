#include "ipd/capture/iddcx_frame_source.h"

#if defined(IPD_HAVE_D3D11)

#include <windows.h>

// OpenSharedResourceByName lives on ID3D11Device1, which is the 11.1 interface.
#include <d3d11_1.h>

#include <string>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::capture {
namespace {

constexpr const char* kSubsystem = "capture";

// Keyed mutex keys. The driver holds 0 while writing and hands over 1 when the
// frame is complete. This side does the reverse.
constexpr std::uint64_t kKeyDriverOwns = 0;
constexpr std::uint64_t kKeyConsumerOwns = 1;

std::wstring SurfaceName(std::uint32_t instance) {
  return L"Global\\iPadDisplaySurface" + std::to_wstring(instance);
}

std::wstring ControlName(std::uint32_t instance) {
  return L"Global\\iPadDisplayControl" + std::to_wstring(instance);
}

std::wstring FrameEventName(std::uint32_t instance) {
  return L"Global\\iPadDisplayFrame" + std::to_wstring(instance);
}

std::int64_t QpcFrequency() {
  LARGE_INTEGER f{};
  QueryPerformanceFrequency(&f);
  return static_cast<std::int64_t>(f.QuadPart);
}
