#include "ipd/capture/duplication_frame_source.h"

#if defined(IPD_HAVE_D3D11)

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::capture {
namespace {

constexpr const char* kSubsystem = "capture";

std::string Narrow(const std::wstring& text) {
  std::string out;
  out.reserve(text.size());
  for (wchar_t c : text) out.push_back(static_cast<char>(c < 128 ? c : '?'));
  return out;
}

}  // namespace

DuplicationFrameSource::DuplicationFrameSource() = default;

DuplicationFrameSource::~DuplicationFrameSource() { Stop(); }

void* DuplicationFrameSource::graphics_device() const {
  return context_ ? static_cast<void*>(context_->device()) : nullptr;
}

bool DuplicationFrameSource::Start(const FrameSourceConfig& config) {
  Stop();
  config_ = config;
  fatal_error_.store(false);

  if (config.display_device_name.empty()) {
    IPD_ERROR(kSubsystem,
              "no display device name was given, so there is no way to know which monitor to "
              "capture. The virtual display must be created first.");
    return false;
  }

  if (!D3D11Context::FindOutputByDeviceName(config.display_device_name, output_)) {
    IPD_ERROR(kSubsystem, "display %s is not present, so there is nothing to capture",
              Narrow(config.display_device_name).c_str());
    return false;
  }

  context_ = std::make_unique<D3D11Context>();
  // Capture has to run on the adapter that owns the output. Any other adapter
  // would force a cross device copy of every frame.
  if (!context_->Create(output_.adapter_index)) {
    context_.reset();
    return false;
  }

  if (!RecreateDuplication()) {
    context_.reset();
    return false;
  }

  next_frame_id_ = 1;
  consecutive_timeouts_ = 0;
  running_.store(true);

  IPD_INFO(kSubsystem, "duplication capture started display=%s %ux%u adapter=%u output=%u",
           Narrow(output_.device_name).c_str(), output_.width, output_.height,
           output_.adapter_index, output_.output_index);
  return true;
}

bool DuplicationFrameSource::RecreateDuplication() {
  duplication_.Reset();

  ComRef<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                reinterpret_cast<void**>(factory.GetAddressOf())))) {
    return false;
  }

  ComRef<IDXGIAdapter1> adapter;
  if (FAILED(factory->EnumAdapters1(output_.adapter_index, adapter.GetAddressOf()))) {
    IPD_ERROR(kSubsystem, "adapter %u has gone", output_.adapter_index);
    fatal_error_.store(true);
    return false;
  }

  ComRef<IDXGIOutput> output;
  if (FAILED(adapter->EnumOutputs(output_.output_index, output.GetAddressOf()))) {
    // The output disappearing is how the removal of the virtual display shows
    // up here. It is fatal for this source and the session should end.
    IPD_ERROR(kSubsystem, "display output %u has gone, the virtual display was probably removed",
              output_.output_index);
    fatal_error_.store(true);
    return false;
  }

  ComRef<IDXGIOutput1> output1;
  if (FAILED(output->QueryInterface(__uuidof(IDXGIOutput1),
                                    reinterpret_cast<void**>(output1.GetAddressOf())))) {
    IPD_ERROR(kSubsystem, "this display output does not support desktop duplication");
    fatal_error_.store(true);
    return false;
  }

  const HRESULT hr =
      output1->DuplicateOutput(context_->device(), duplication_.GetAddressOf());
  if (FAILED(hr)) {
    if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) {
      IPD_ERROR(kSubsystem,
                "desktop duplication is already in use by another application on this display, "
                "or the maximum number of duplications is reached");
    } else if (hr == E_ACCESSDENIED) {
      IPD_ERROR(kSubsystem,
                "access to the desktop was denied. This usually means the session is on the "
                "lock screen or a secure desktop. Capture resumes once the desktop returns.");
    } else {
      IPD_ERROR(kSubsystem, "DuplicateOutput failed: %s",
                ipd::common::FormatSystemError(hr).c_str());
    }
    return false;
  }

  DXGI_OUTDUPL_DESC desc{};
  duplication_->GetDesc(&desc);
  IPD_DEBUG(kSubsystem, "duplication ready %ux%u desktop_image_in_system_memory=%d",
            desc.ModeDesc.Width, desc.ModeDesc.Height,
            desc.DesktopImageInSystemMemory ? 1 : 0);
  return true;
}

bool DuplicationFrameSource::AcquireFrame(Frame& out, std::uint32_t timeout_ms) {
  if (!running_.load() || !duplication_) return false;

  // The previous frame has to be released before the next can be acquired.
  // Holding one open blocks the compositor, so this happens as early as
  // possible rather than at the end of the previous call.
  if (holding_frame_) {
    duplication_->ReleaseFrame();
    holding_frame_ = false;
  }

  const std::uint64_t start_us = ipd::common::NowMicros();

  DXGI_OUTDUPL_FRAME_INFO info{};
  ComRef<IDXGIResource> resource;
  HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &info, resource.GetAddressOf());

  if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
    // Nothing on the display changed. Not an error: a still desktop produces no
    // frames, and sending one anyway would waste bandwidth.
    acquire_timeouts_.fetch_add(1);
    ++consecutive_timeouts_;
    return false;
  }

  if (hr == DXGI_ERROR_ACCESS_LOST) {
    IPD_WARN(kSubsystem, "duplication access was lost, recreating it");
    if (!RecreateDuplication()) {
      errors_.fetch_add(1);
      return false;
    }
    return false;  // caller retries on the next iteration
  }

  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "AcquireNextFrame failed: %s",
              ipd::common::FormatSystemError(hr).c_str());
    errors_.fetch_add(1);
    return false;
  }

  holding_frame_ = true;
  consecutive_timeouts_ = 0;

  // LastPresentTime of zero means only the mouse pointer moved. The desktop
  // image is unchanged, so there is nothing worth encoding.
  if (info.LastPresentTime.QuadPart == 0) {
    frames_duplicate_.fetch_add(1);
    duplication_->ReleaseFrame();
    holding_frame_ = false;
    return false;
  }

  ComRef<ID3D11Texture2D> acquired;
  hr = resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                reinterpret_cast<void**>(acquired.GetAddressOf()));
  if (FAILED(hr)) {
    errors_.fetch_add(1);
    duplication_->ReleaseFrame();
    holding_frame_ = false;
    return false;
  }

  D3D11_TEXTURE2D_DESC desc{};
  acquired->GetDesc(&desc);

  // The acquired texture belongs to the duplication and becomes invalid the
  // moment ReleaseFrame is called. It is copied into a texture this source owns
  // so the encoder can read it on its own schedule. This is a GPU to GPU copy
  // on the same device: no system memory round trip.
  if (!frame_texture_ || [&] {
        D3D11_TEXTURE2D_DESC existing{};
        frame_texture_->GetDesc(&existing);
        return existing.Width != desc.Width || existing.Height != desc.Height ||
               existing.Format != desc.Format;
      }()) {
    if (!context_->CreateSharedTexture(desc.Width, desc.Height, desc.Format, frame_texture_)) {
      errors_.fetch_add(1);
      duplication_->ReleaseFrame();
      holding_frame_ = false;
      return false;
    }
  }

  {
    std::lock_guard<std::mutex> lock(context_->context_mutex());
    context_->context()->CopyResource(frame_texture_.Get(), acquired.Get());
  }

  duplication_->ReleaseFrame();
  holding_frame_ = false;

  out.frame_id = next_frame_id_++;
  out.width = desc.Width;
  out.height = desc.Height;
  out.format = FrameFormat::kBgra8;
  out.capture_us = ipd::common::NowMicros();
  out.texture = frame_texture_;
  out.is_duplicate = false;
  // AccumulatedFrames counts how many presents happened since the last acquire.
  // Anything above one means frames were composited that this pipeline never
  // saw, which is exactly the drop count the diagnostics should report.
  out.skipped_since_previous =
      info.AccumulatedFrames > 1 ? static_cast<std::uint32_t>(info.AccumulatedFrames - 1) : 0;
  out.pixels.clear();

  acquire_latency_.Add(out.capture_us - start_us);
  frames_acquired_.fetch_add(1);
  return true;
}

void DuplicationFrameSource::Stop() {
  running_.store(false);
  if (holding_frame_ && duplication_) {
    duplication_->ReleaseFrame();
    holding_frame_ = false;
  }
  duplication_.Reset();
  frame_texture_.Reset();
  context_.reset();
}

FrameSourceStats DuplicationFrameSource::stats() const {
  FrameSourceStats s;
  s.frames_acquired = frames_acquired_.load();
  s.frames_duplicate = frames_duplicate_.load();
  s.acquire_timeouts = acquire_timeouts_.load();
  s.errors = errors_.load();
  s.average_acquire_us = acquire_latency_.Snapshot().mean_us;
  return s;
}

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
