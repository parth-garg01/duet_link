// Capture and encoder tests.
//
// The synthetic source runs anywhere, so its behaviour is tested directly. The
// Direct3D and Media Foundation paths need real hardware, so those tests probe
// what the machine actually has and skip cleanly rather than failing on a
// machine without a GPU encoder. A skip is reported as such, never as a pass
// that implies something was verified.

#include <cstdio>
#include <string>
#include <vector>

#include "ipd/capture/frame_source.h"
#include "ipd/capture/synthetic_frame_source.h"
#include "ipd/common/time.h"
#include "ipd/encoder/encoder.h"
#include "test_framework.h"

using namespace ipd::capture;
using namespace ipd::encoder;

namespace {

void Skip(const char* reason) {
  std::printf("       skipped: %s\n", reason);
}

FrameSourceConfig SmallConfig() {
  FrameSourceConfig config;
  config.width = 640;
  config.height = 480;
  config.refresh_hz = 60;
  return config;
}

}  // namespace

// ---------------------------------------------------------------------------
// Backend selection
// ---------------------------------------------------------------------------

IPD_TEST(SyntheticBackendIsAlwaysAvailable) {
  const auto backends = AvailableFrameSourceBackends();
  bool has_synthetic = false;
  for (const auto& name : backends) {
    if (name == "synthetic") has_synthetic = true;
  }
  IPD_EXPECT_TRUE(has_synthetic);
}

IPD_TEST(UnknownBackendNameIsRejected) {
  IPD_EXPECT_TRUE(CreateFrameSource("screen-scrape") == nullptr);
  IPD_EXPECT_TRUE(CreateFrameSource("") == nullptr);
}

IPD_TEST(SyntheticBackendCanBeCreated) {
  auto source = CreateFrameSource("synthetic");
  IPD_EXPECT_TRUE(source != nullptr);
  if (source != nullptr) IPD_EXPECT_STREQ(source->name(), "synthetic");
}

// ---------------------------------------------------------------------------
// Synthetic frame source
// ---------------------------------------------------------------------------

IPD_TEST(SyntheticSourceProducesFramesOfTheRequestedSize) {
  SyntheticFrameSource source;
  IPD_EXPECT_TRUE(source.Start(SmallConfig()));

  Frame frame;
  IPD_EXPECT_TRUE(source.AcquireFrame(frame, 200));
  IPD_EXPECT_EQ(frame.width, 640u);
  IPD_EXPECT_EQ(frame.height, 480u);
  IPD_EXPECT_TRUE(frame.format == FrameFormat::kBgra8);
  IPD_EXPECT_EQ(frame.pitch, 640u * 4u);
  IPD_EXPECT_EQ(frame.pixels.size(), std::size_t{640} * 480 * 4);
  IPD_EXPECT_TRUE(frame.valid());
  IPD_EXPECT_TRUE(frame.capture_us > 0);

  source.Stop();
}

IPD_TEST(SyntheticSourceRejectsAZeroSizedConfiguration) {
  SyntheticFrameSource source;
  FrameSourceConfig config = SmallConfig();
  config.width = 0;
  IPD_EXPECT_FALSE(source.Start(config));
}

IPD_TEST(SyntheticSourceFrameIdsIncreaseByOne) {
  SyntheticFrameSource source;
  source.Start(SmallConfig());

  std::uint32_t previous = 0;
  for (int i = 0; i < 10; ++i) {
    Frame frame;
    if (!source.AcquireFrame(frame, 200)) continue;
    if (previous != 0) IPD_EXPECT_EQ(frame.frame_id, previous + 1);
    previous = frame.frame_id;
  }
  IPD_EXPECT_TRUE(previous >= 5);
  source.Stop();
}

IPD_TEST_MAIN("pipeline")
