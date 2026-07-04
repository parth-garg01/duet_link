#include "ipd/capture/frame_source.h"

#include "ipd/capture/synthetic_frame_source.h"
#include "ipd/common/log.h"

#if defined(IPD_HAVE_D3D11)
#include "ipd/capture/duplication_frame_source.h"
#include "ipd/capture/iddcx_frame_source.h"
#endif

namespace ipd::capture {
namespace {
constexpr const char* kSubsystem = "capture";
}

std::unique_ptr<FrameSource> CreateFrameSource(const std::string& backend_name) {
  if (backend_name == "synthetic") {
    return std::make_unique<SyntheticFrameSource>();
  }

#if defined(IPD_HAVE_D3D11)
  if (backend_name == "iddcx") {
    return std::make_unique<IddcxFrameSource>();
  }
  if (backend_name == "duplication") {
    return std::make_unique<DuplicationFrameSource>();
  }
#else
  if (backend_name == "iddcx" || backend_name == "duplication") {
    // Saying which backend is missing and why beats a generic failure, because
    // the fix is specific: install the Windows SDK and rebuild.
    IPD_ERROR(kSubsystem,
              "the %s backend needs Direct3D 11, which this build was configured without. "
              "Install the Windows SDK and rebuild to capture a real display.",
              backend_name.c_str());
    return nullptr;
  }
#endif

  IPD_ERROR(kSubsystem, "unknown capture backend '%s'", backend_name.c_str());
  return nullptr;
}

std::vector<std::string> AvailableFrameSourceBackends() {
  std::vector<std::string> backends;
#if defined(IPD_HAVE_D3D11)
  backends.emplace_back("iddcx");
  backends.emplace_back("duplication");
#endif
  backends.emplace_back("synthetic");
  return backends;
}

}  // namespace ipd::capture
