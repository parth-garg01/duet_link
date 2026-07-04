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

bool IddcxFrameSource::OpenSharedObjects() {
  HANDLE mapping =
      OpenFileMappingW(FILE_MAP_READ, FALSE, ControlName(display_instance_).c_str());
  if (mapping == nullptr) return false;
  control_mapping_ = mapping;

  control_ = static_cast<SharedControlBlock*>(
      MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(SharedControlBlock)));
  if (control_ == nullptr) {
    CloseSharedObjects();
    return false;
  }

  if (control_->magic != kSharedControlMagic) {
    IPD_ERROR(kSubsystem, "the shared control block is not recognisable");
    CloseSharedObjects();
    return false;
  }
  if (control_->version != kSharedControlVersion) {
    // Refusing is deliberate. Reading a layout this build does not understand
    // produces corruption that would be blamed on the graphics stack.
    IPD_ERROR(kSubsystem,
              "driver protocol version %u does not match this build's %u. Install the matching "
              "driver version.",
              control_->version, kSharedControlVersion);
    fatal_error_.store(true);
    CloseSharedObjects();
    return false;
  }

  frame_event_ = OpenEventW(SYNCHRONIZE, FALSE, FrameEventName(display_instance_).c_str());
  if (frame_event_ == nullptr) {
    IPD_ERROR(kSubsystem, "cannot open the driver frame event: %s",
              ipd::common::FormatSystemError(static_cast<long>(GetLastError())).c_str());
    CloseSharedObjects();
    return false;
  }
  return true;
}

bool IddcxFrameSource::OpenSurface(std::uint32_t generation) {
  shared_texture_.Reset();

  ComRef<ID3D11Device1> device1;
  if (FAILED(context_->device()->QueryInterface(__uuidof(ID3D11Device1),
                                                reinterpret_cast<void**>(device1.GetAddressOf())))) {
    IPD_ERROR(kSubsystem, "Direct3D 11.1 is required to open the driver's shared surface");
    fatal_error_.store(true);
    return false;
  }

  const HRESULT hr = device1->OpenSharedResourceByName(
      SurfaceName(display_instance_).c_str(), DXGI_SHARED_RESOURCE_READ,
      __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(shared_texture_.GetAddressOf()));
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "cannot open the driver's shared surface: %s",
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  opened_generation_ = generation;
  D3D11_TEXTURE2D_DESC desc{};
  shared_texture_->GetDesc(&desc);
  IPD_DEBUG(kSubsystem, "opened shared surface %ux%u format=%s generation=%u", desc.Width,
            desc.Height, DxgiFormatName(desc.Format), generation);
  return true;
}

bool IddcxFrameSource::AcquireFrame(Frame& out, std::uint32_t timeout_ms) {
  if (!running_.load() || control_ == nullptr) return false;

  const DWORD wait = WaitForSingleObject(static_cast<HANDLE>(frame_event_), timeout_ms);
  if (wait == WAIT_TIMEOUT) {
    // No new frame. On a still desktop this is the normal case.
    acquire_timeouts_.fetch_add(1);
    return false;
  }
  if (wait != WAIT_OBJECT_0) {
    IPD_ERROR(kSubsystem, "waiting on the driver frame event failed: %s",
              ipd::common::FormatSystemError(static_cast<long>(GetLastError())).c_str());
    errors_.fetch_add(1);
    fatal_error_.store(true);
    return false;
  }

  const std::uint64_t start_us = ipd::common::NowMicros();

  // A mode change makes the driver rebuild its surface. Reopening is required
  // before the next read, otherwise this side would be reading a dead texture.
  const std::uint32_t generation = control_->surface_generation;
  if (generation != opened_generation_) {
    IPD_INFO(kSubsystem, "driver surface changed generation %u to %u, reopening",
             opened_generation_, generation);
    if (!OpenSurface(generation)) {
      errors_.fetch_add(1);
      return false;
    }
    frame_texture_.Reset();
  }

  const std::uint64_t frame_index = control_->frame_index;
  const std::uint32_t width = control_->width;
  const std::uint32_t height = control_->height;
  const std::uint64_t present_qpc = control_->present_qpc;

  if (width == 0 || height == 0) {
    errors_.fetch_add(1);
    return false;
  }

  // Frames the driver produced that this process never collected.
  std::uint32_t skipped = 0;
  if (frame_index > last_frame_index_ + 1) {
    skipped = static_cast<std::uint32_t>(frame_index - last_frame_index_ - 1);
    frames_skipped_.fetch_add(skipped);
  }
  last_frame_index_ = frame_index;

  ComRef<IDXGIKeyedMutex> keyed_mutex;
  if (FAILED(shared_texture_->QueryInterface(
          __uuidof(IDXGIKeyedMutex), reinterpret_cast<void**>(keyed_mutex.GetAddressOf())))) {
    IPD_ERROR(kSubsystem, "the driver's surface has no keyed mutex, which this protocol requires");
    errors_.fetch_add(1);
    fatal_error_.store(true);
    return false;
  }

  // A short timeout on purpose. Blocking here would hold up the encoder for a
  // frame the driver has already moved past.
  const HRESULT acquired = keyed_mutex->AcquireSync(kKeyConsumerOwns, 8);
  if (acquired != S_OK) {
    acquire_timeouts_.fetch_add(1);
    return false;
  }

  D3D11_TEXTURE2D_DESC shared_desc{};
  shared_texture_->GetDesc(&shared_desc);

  bool needs_new_texture = !frame_texture_;
  if (!needs_new_texture) {
    D3D11_TEXTURE2D_DESC existing{};
    frame_texture_->GetDesc(&existing);
    needs_new_texture = existing.Width != shared_desc.Width ||
                        existing.Height != shared_desc.Height ||
                        existing.Format != shared_desc.Format;
  }
  if (needs_new_texture &&
      !context_->CreateSharedTexture(shared_desc.Width, shared_desc.Height, shared_desc.Format,
                                     frame_texture_)) {
    keyed_mutex->ReleaseSync(kKeyDriverOwns);
    errors_.fetch_add(1);
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(context_->context_mutex());
    context_->context()->CopyResource(frame_texture_.Get(), shared_texture_.Get());
    // Flush so the copy is actually in flight before the driver is allowed to
    // overwrite the source. Without it the driver could win the race.
    context_->context()->Flush();
  }

  keyed_mutex->ReleaseSync(kKeyDriverOwns);

  out.frame_id = next_frame_id_++;
  out.width = shared_desc.Width;
  out.height = shared_desc.Height;
  out.format = FrameFormat::kBgra8;
  out.texture = frame_texture_;
  out.pixels.clear();
  out.is_duplicate = false;
  out.skipped_since_previous = skipped;

  // The driver's QPC stamp is converted with this process's frequency, which is
  // the same value system wide. Using the driver's timestamp rather than the
  // time this copy finished is what makes the reported capture latency real
  // instead of self measured.
  if (qpc_frequency_ > 0 && present_qpc > 0) {
    const std::int64_t seconds = static_cast<std::int64_t>(present_qpc) / qpc_frequency_;
    const std::int64_t remainder = static_cast<std::int64_t>(present_qpc) % qpc_frequency_;
    out.capture_us = static_cast<std::uint64_t>(seconds) * 1000000ull +
                     static_cast<std::uint64_t>((remainder * 1000000) / qpc_frequency_);
  } else {
    out.capture_us = ipd::common::NowMicros();
  }

  acquire_latency_.Add(ipd::common::NowMicros() - start_us);
  frames_acquired_.fetch_add(1);
  return true;
}

void IddcxFrameSource::CloseSharedObjects() {
  if (control_ != nullptr) {
    UnmapViewOfFile(control_);
    control_ = nullptr;
  }
  if (control_mapping_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(control_mapping_));
    control_mapping_ = nullptr;
  }
  if (frame_event_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(frame_event_));
    frame_event_ = nullptr;
  }
}

void IddcxFrameSource::Stop() {
  running_.store(false);
  shared_texture_.Reset();
  frame_texture_.Reset();
  CloseSharedObjects();
  context_.reset();
}

FrameSourceStats IddcxFrameSource::stats() const {
  FrameSourceStats s;
  s.frames_acquired = frames_acquired_.load();
  s.frames_skipped = frames_skipped_.load();
  s.acquire_timeouts = acquire_timeouts_.load();
  s.errors = errors_.load();
  s.average_acquire_us = acquire_latency_.Snapshot().mean_us;
  return s;
}

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
