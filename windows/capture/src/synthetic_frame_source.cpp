#include "ipd/capture/synthetic_frame_source.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::capture {
namespace {

constexpr const char* kSubsystem = "capture";

// The frame counter is drawn as a row of large blocks along the top edge, one
// per bit. Blocks are big enough to survive chroma subsampling and moderate
// quantization, which is what makes the counter readable after a round trip
// through H.264.
constexpr std::uint32_t kCounterBits = 24;
constexpr std::uint32_t kCounterBlockSize = 16;

inline void SetPixel(std::uint8_t* row, std::uint32_t x, std::uint8_t b, std::uint8_t g,
                     std::uint8_t r) {
  row[x * 4 + 0] = b;
  row[x * 4 + 1] = g;
  row[x * 4 + 2] = r;
  row[x * 4 + 3] = 255;
}

}  // namespace

SyntheticFrameSource::SyntheticFrameSource() = default;

SyntheticFrameSource::~SyntheticFrameSource() { Stop(); }

bool SyntheticFrameSource::Start(const FrameSourceConfig& config) {
  if (config.width == 0 || config.height == 0) return false;
  config_ = config;
  const std::uint32_t hz = config.refresh_hz == 0 ? 60 : config.refresh_hz;
  frame_interval_us_ = 1000000ull / hz;
  next_frame_id_ = 1;
  next_frame_due_us_ = ipd::common::NowMicros();
  scratch_.assign(static_cast<std::size_t>(config.width) * config.height * 4, 0);
  running_.store(true);

  IPD_WARN(kSubsystem,
           "using the synthetic frame source: this is a generated test pattern, not a capture "
           "of a Windows display %ux%u@%uHz",
           config.width, config.height, hz);
  return true;
}

void SyntheticFrameSource::Stop() {
  running_.store(false);
  scratch_.clear();
  scratch_.shrink_to_fit();
}

bool SyntheticFrameSource::AcquireFrame(Frame& out, std::uint32_t timeout_ms) {
  if (!running_.load()) return false;

  // Pace to the nominal refresh rate. Without this the source would run as fast
  // as the encoder can consume, which would make every latency measurement
  // downstream meaningless.
  const std::uint64_t now = ipd::common::NowMicros();
  if (now < next_frame_due_us_) {
    const std::uint64_t wait_us = next_frame_due_us_ - now;
    if (wait_us > static_cast<std::uint64_t>(timeout_ms) * 1000ull) {
      acquire_timeouts_.fetch_add(1);
      return false;
    }
    ipd::common::SleepMicros(wait_us);
  }

  const std::uint64_t start = ipd::common::NowMicros();

  out.frame_id = next_frame_id_;
  out.width = config_.width;
  out.height = config_.height;
  out.format = FrameFormat::kBgra8;
  out.pitch = config_.width * 4;
  out.is_duplicate = false;
  out.skipped_since_previous = 0;

  RenderPattern(scratch_, next_frame_id_);
  EmbedFrameId(scratch_, next_frame_id_);
  out.pixels = scratch_;

  // The timestamp is taken after generation, so it marks when the frame became
  // available rather than when work on it began. That is the same point the
  // real backends timestamp, which keeps the numbers comparable.
  out.capture_us = ipd::common::NowMicros();
  generate_latency_.Add(out.capture_us - start);

  ++next_frame_id_;
  next_frame_due_us_ += frame_interval_us_;
  // If generation fell far behind, resynchronize rather than trying to catch up
  // by emitting a burst of stale frames.
  const std::uint64_t after = ipd::common::NowMicros();
  if (next_frame_due_us_ + frame_interval_us_ < after) next_frame_due_us_ = after;

  frames_acquired_.fetch_add(1);
  return true;
}

void SyntheticFrameSource::RenderPattern(std::vector<std::uint8_t>& pixels,
                                         std::uint32_t frame_id) const {
  const std::uint32_t width = config_.width;
  const std::uint32_t height = config_.height;
  const std::uint32_t pitch = width * 4;

  // A vertical bar sweeping left to right, one full pass every two seconds.
  const double phase = static_cast<double>(frame_id % 120) / 120.0;
  const std::uint32_t bar_x = static_cast<std::uint32_t>(phase * static_cast<double>(width));
  const std::uint32_t bar_width = std::max<std::uint32_t>(width / 40, 8);

  for (std::uint32_t y = 0; y < height; ++y) {
    std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * pitch;

    // Vertical gradient in the background. Banding artifacts from an
    // over aggressive encoder show up here before anywhere else.
    const std::uint8_t base =
        static_cast<std::uint8_t>((static_cast<std::uint32_t>(y) * 200) / (height ? height : 1) + 20);

    for (std::uint32_t x = 0; x < width; ++x) {
      SetPixel(row, x, base, static_cast<std::uint8_t>(base / 2), 30);
    }

    // A static checkerboard block in the middle, standing in for fine detail
    // such as text. Any smearing here is immediately visible.
    if (y > height / 3 && y < (height * 2) / 3) {
      const std::uint32_t block_start = width / 3;
      const std::uint32_t block_end = (width * 2) / 3;
      for (std::uint32_t x = block_start; x < block_end && x < width; ++x) {
        const bool light = (((x / 4) + (y / 4)) % 2) == 0;
        const std::uint8_t v = light ? 235 : 20;
        SetPixel(row, x, v, v, v);
      }
    }

    // The moving bar, drawn last so it sits on top.
    for (std::uint32_t x = bar_x; x < bar_x + bar_width && x < width; ++x) {
      SetPixel(row, x, 40, 230, 90);
    }
  }
}

void SyntheticFrameSource::EmbedFrameId(std::vector<std::uint8_t>& pixels,
                                        std::uint32_t frame_id) const {
  const std::uint32_t width = config_.width;
  const std::uint32_t pitch = width * 4;

  for (std::uint32_t bit = 0; bit < kCounterBits; ++bit) {
    const bool set = ((frame_id >> bit) & 1u) != 0;
    const std::uint8_t value = set ? 255 : 0;
    const std::uint32_t x0 = bit * kCounterBlockSize;
    if (x0 + kCounterBlockSize > width) break;

    for (std::uint32_t y = 0; y < kCounterBlockSize; ++y) {
      std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * pitch;
      for (std::uint32_t x = x0; x < x0 + kCounterBlockSize; ++x) {
        SetPixel(row, x, value, value, value);
      }
    }
  }
}

bool SyntheticFrameSource::ReadEmbeddedFrameId(const std::uint8_t* bgra, std::uint32_t width,
                                               std::uint32_t height, std::uint32_t pitch,
                                               std::uint32_t& frame_id) {
  if (bgra == nullptr || height < kCounterBlockSize) return false;

  frame_id = 0;
  for (std::uint32_t bit = 0; bit < kCounterBits; ++bit) {
    const std::uint32_t x0 = bit * kCounterBlockSize;
    if (x0 + kCounterBlockSize > width) break;

    // Sample the centre of each block. The edges are where compression
    // artifacts land, so reading the middle is what makes this survive H.264.
    const std::uint32_t sample_x = x0 + kCounterBlockSize / 2;
    const std::uint32_t sample_y = kCounterBlockSize / 2;
    const std::uint8_t* pixel = bgra + static_cast<std::size_t>(sample_y) * pitch + sample_x * 4;
    const int luminance = (pixel[0] + pixel[1] + pixel[2]) / 3;
    if (luminance > 128) frame_id |= (1u << bit);
  }
  return true;
}

FrameSourceStats SyntheticFrameSource::stats() const {
  FrameSourceStats s;
  s.frames_acquired = frames_acquired_.load();
  s.acquire_timeouts = acquire_timeouts_.load();
  s.average_acquire_us = generate_latency_.Snapshot().mean_us;
  return s;
}

}  // namespace ipd::capture
