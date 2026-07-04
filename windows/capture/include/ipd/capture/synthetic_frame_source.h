// Generated test pattern source.
//
// This is not a screen capture and is never presented as one. It exists to make
// the rest of the pipeline measurable on its own: with a known input, the
// latency and loss reported end to end belong entirely to encode, transport,
// decode and render.
//
// The pattern is chosen to be hard on an encoder in a useful way rather than an
// unrealistic way. It contains a moving high contrast edge (motion), a static
// text-like block (fine detail that must stay sharp), a smooth gradient
// (banding shows up here first) and a per frame binary counter that a test
// harness can read back from the decoded image to verify frame ordering and
// measure true glass to glass latency.
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "ipd/capture/frame_source.h"
#include "ipd/common/metrics.h"

namespace ipd::capture {

class SyntheticFrameSource final : public FrameSource {
 public:
  SyntheticFrameSource();
  ~SyntheticFrameSource() override;

  bool Start(const FrameSourceConfig& config) override;
  void Stop() override;
  bool AcquireFrame(Frame& out, std::uint32_t timeout_ms) override;

  FrameSourceStats stats() const override;
  const char* name() const override { return "synthetic"; }
  bool running() const override { return running_.load(); }

  // Reads the frame counter back out of a decoded image. Used by the end to end
  // latency test to match a rendered frame to the frame that produced it.
  static bool ReadEmbeddedFrameId(const std::uint8_t* bgra, std::uint32_t width,
                                  std::uint32_t height, std::uint32_t pitch,
                                  std::uint32_t& frame_id);

 private:
  void RenderPattern(std::vector<std::uint8_t>& pixels, std::uint32_t frame_id) const;
  void EmbedFrameId(std::vector<std::uint8_t>& pixels, std::uint32_t frame_id) const;

  FrameSourceConfig config_;
  std::atomic<bool> running_{false};
  std::uint32_t next_frame_id_ = 1;
  std::uint64_t next_frame_due_us_ = 0;
  std::uint64_t frame_interval_us_ = 16667;
  std::vector<std::uint8_t> scratch_;

  std::atomic<std::uint64_t> frames_acquired_{0};
  std::atomic<std::uint64_t> acquire_timeouts_{0};
  ipd::common::LatencyTracker generate_latency_;
};

}  // namespace ipd::capture
