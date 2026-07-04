// Frame acquisition through DXGI Desktop Duplication, bound to one output.
//
// This is a real capture of a real Windows display. It is pointed at the DXGI
// output that belongs to the virtual monitor, so it observes exactly the pixels
// Windows composited for that monitor and nothing else. It is not a screenshot
// of the primary display, and it cannot be used to fake a second monitor: if no
// virtual display exists there is no output to attach to and Start fails.
//
// Compared to taking the surface directly from the indirect display driver this
// costs roughly one extra frame of latency, because duplication delivers a
// frame only after the desktop compositor has finished presenting it. It is the
// fallback path, used when the driver is installed but its shared surface is
// not available, and it is useful on its own for bringing the pipeline up
// before the driver has been signed and installed.
//
// Known limitations, stated rather than worked around:
//   - Requires an interactive desktop session. It stops at the lock screen and
//     resumes when the desktop returns.
//   - A display mode change invalidates the duplication and it must be recreated.
//   - Secure desktop transitions (UAC prompts) produce an access lost error.
#pragma once

#if defined(IPD_HAVE_D3D11)

#include <atomic>
#include <cstdint>
#include <memory>

#include "ipd/capture/d3d11_context.h"
#include "ipd/capture/frame_source.h"
#include "ipd/common/metrics.h"

#include <dxgi1_2.h>

namespace ipd::capture {

class DuplicationFrameSource final : public FrameSource {
 public:
  DuplicationFrameSource();
  ~DuplicationFrameSource() override;

  bool Start(const FrameSourceConfig& config) override;
  void Stop() override;
  bool AcquireFrame(Frame& out, std::uint32_t timeout_ms) override;

  FrameSourceStats stats() const override;
  const char* name() const override { return "duplication"; }
  bool running() const override { return running_.load(); }
  bool last_error_is_fatal() const override { return fatal_error_.load(); }
  void* graphics_device() const override;

  D3D11Context* d3d_context() { return context_.get(); }

 private:
  // Recreates the duplication after DXGI_ERROR_ACCESS_LOST, which happens on a
  // mode change, a UAC prompt, or a driver reset. Returns false when the output
  // itself has gone, which means the virtual display was removed.
  bool RecreateDuplication();

  std::unique_ptr<D3D11Context> context_;
  ComRef<IDXGIOutputDuplication> duplication_;
  ComRef<ID3D11Texture2D> frame_texture_;
  AdapterOutput output_;
  FrameSourceConfig config_;

  std::atomic<bool> running_{false};
  std::atomic<bool> fatal_error_{false};
  std::uint32_t next_frame_id_ = 1;
  std::uint32_t consecutive_timeouts_ = 0;
  bool holding_frame_ = false;

  std::atomic<std::uint64_t> frames_acquired_{0};
  std::atomic<std::uint64_t> frames_duplicate_{0};
  std::atomic<std::uint64_t> acquire_timeouts_{0};
  std::atomic<std::uint64_t> errors_{0};
  ipd::common::LatencyTracker acquire_latency_;
};

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
