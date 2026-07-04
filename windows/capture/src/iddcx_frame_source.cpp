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

}  // namespace

IddcxFrameSource::IddcxFrameSource() { qpc_frequency_ = QpcFrequency(); }

IddcxFrameSource::~IddcxFrameSource() { Stop(); }

void* IddcxFrameSource::graphics_device() const {
  return context_ ? static_cast<void*>(context_->device()) : nullptr;
}

bool IddcxFrameSource::IsDriverPublishing(std::uint32_t display_instance) {
  HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, ControlName(display_instance).c_str());
  if (mapping == nullptr) return false;

  auto* block = static_cast<SharedControlBlock*>(
      MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedControlBlock)));
  bool publishing = false;
  if (block != nullptr) {
    publishing = block->magic == kSharedControlMagic && block->version == kSharedControlVersion &&
                 block->width > 0 && block->height > 0;
    UnmapViewOfFile(block);
  }
  CloseHandle(mapping);
  return publishing;
}

bool IddcxFrameSource::Start(const FrameSourceConfig& config) {
  Stop();
  config_ = config;
  display_instance_ = 0;
  fatal_error_.store(false);

  if (!OpenSharedObjects()) {
    IPD_ERROR(kSubsystem,
              "the indirect display driver is not publishing frames. Confirm the driver is "
              "installed and the virtual display was created, or set capture_backend to "
              "duplication in the configuration file.");
    return false;
  }

  context_ = std::make_unique<D3D11Context>();
  if (!context_->Create(0)) {
    CloseSharedObjects();
    return false;
  }

  if (!OpenSurface(control_->surface_generation)) {
    CloseSharedObjects();
    context_.reset();
    return false;
  }

  last_frame_index_ = control_->frame_index;
  next_frame_id_ = 1;
  running_.store(true);

  IPD_INFO(kSubsystem, "iddcx capture started %ux%u@%uHz generation=%u", control_->width,
           control_->height, control_->refresh_hz, control_->surface_generation);
  return true;
}
