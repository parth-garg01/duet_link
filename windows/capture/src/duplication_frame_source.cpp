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
