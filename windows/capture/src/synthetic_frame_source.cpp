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
