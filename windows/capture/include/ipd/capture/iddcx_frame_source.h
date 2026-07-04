// Frame acquisition directly from the indirect display driver.
//
// This is the preferred backend. The IddCx driver receives the surface that the
// Windows compositor rendered for the virtual monitor, and publishes it to this
// process as a shared Direct3D texture. No desktop duplication, no extra frame
// of compositor latency, and no dependency on an interactive desktop session.
//
// Handover contract between the driver and this process
// -----------------------------------------------------
// The driver publishes three named kernel objects, all suffixed with the
// display's instance number so several displays could coexist later:
//
//   Global\iPadDisplaySurface<n>   shared texture, opened by name
//   Global\iPadDisplayControl<n>   shared memory holding SharedControlBlock
//   Global\iPadDisplayFrame<n>     auto reset event, signalled per new frame
//
// The texture carries a keyed mutex. The driver takes key 0, writes, then
// releases with key 1. This process takes key 1, copies, then releases with
// key 0. That handshake is what makes a torn frame impossible without either
// side blocking on the other for longer than one frame.
//
// The control block is versioned. A mismatch between the driver's version and
// this build's is reported and refused rather than reinterpreted, because
// guessing at a shared memory layout produces corruption that looks like a
// graphics bug.
#pragma once

#if defined(IPD_HAVE_D3D11)

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "ipd/capture/d3d11_context.h"
#include "ipd/capture/frame_source.h"
#include "ipd/common/metrics.h"

namespace ipd::capture {

// Layout shared with the driver. Any change here requires the same change in
// windows/driver/src/shared_surface.h and a version bump.
inline constexpr std::uint32_t kSharedControlVersion = 1;
inline constexpr std::uint32_t kSharedControlMagic = 0x49444458u;  // IDDX

#pragma pack(push, 4)
struct SharedControlBlock {
  std::uint32_t magic;
  std::uint32_t version;

  // Bumped by the driver whenever the surface is recreated, which happens on a
  // mode change. The consumer reopens the texture when it sees this move.
  std::uint32_t surface_generation;

  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t refresh_hz;
  std::uint32_t dxgi_format;

  // Incremented once per delivered frame. The consumer uses the gap between
  // successive values to count frames it never saw.
  std::uint64_t frame_index;

  // QueryPerformanceCounter value taken by the driver at the moment the frame
  // was handed over. Converted to microseconds by the consumer using the same
  // frequency, so both sides share one timeline.
  std::uint64_t present_qpc;

  std::uint32_t driver_dropped_frames;
  std::uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(SharedControlBlock) == 52, "the driver depends on this exact layout");

class IddcxFrameSource final : public FrameSource {
 public:
  IddcxFrameSource();
  ~IddcxFrameSource() override;

  bool Start(const FrameSourceConfig& config) override;
  void Stop() override;
  bool AcquireFrame(Frame& out, std::uint32_t timeout_ms) override;

  FrameSourceStats stats() const override;
  const char* name() const override { return "iddcx"; }
  bool running() const override { return running_.load(); }
  bool last_error_is_fatal() const override { return fatal_error_.load(); }
  void* graphics_device() const override;

  // True when the driver is present and publishing. Checked before a session
  // starts so the controller can fall back with a clear reason rather than
  // failing halfway through connecting.
  static bool IsDriverPublishing(std::uint32_t display_instance = 0);

 private:
  bool OpenSharedObjects();
  bool OpenSurface(std::uint32_t generation);
  void CloseSharedObjects();

  std::unique_ptr<D3D11Context> context_;
  ComRef<ID3D11Texture2D> shared_texture_;
  ComRef<ID3D11Texture2D> frame_texture_;

  void* control_mapping_ = nullptr;   // HANDLE to the file mapping
  SharedControlBlock* control_ = nullptr;
  void* frame_event_ = nullptr;       // HANDLE to the frame event

  FrameSourceConfig config_;
  std::uint32_t display_instance_ = 0;
  std::uint32_t opened_generation_ = 0;
  std::uint64_t last_frame_index_ = 0;
  std::uint32_t next_frame_id_ = 1;
  std::int64_t qpc_frequency_ = 0;

  std::atomic<bool> running_{false};
  std::atomic<bool> fatal_error_{false};

  std::atomic<std::uint64_t> frames_acquired_{0};
  std::atomic<std::uint64_t> frames_skipped_{0};
  std::atomic<std::uint64_t> acquire_timeouts_{0};
  std::atomic<std::uint64_t> errors_{0};
  ipd::common::LatencyTracker acquire_latency_;
};

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
