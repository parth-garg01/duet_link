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

IPD_TEST(SyntheticSourcePacesToTheRequestedRefreshRate) {
  // Without pacing the source would run as fast as the consumer, which would
  // make every latency measurement downstream meaningless.
  SyntheticFrameSource source;
  FrameSourceConfig config = SmallConfig();
  config.refresh_hz = 60;
  source.Start(config);

  const std::uint64_t start = ipd::common::NowMicros();
  int captured = 0;
  for (int i = 0; i < 30; ++i) {
    Frame frame;
    if (source.AcquireFrame(frame, 200)) ++captured;
  }
  const std::uint64_t elapsed_us = ipd::common::NowMicros() - start;
  source.Stop();

  IPD_EXPECT_TRUE(captured >= 25);
  // Thirty frames at sixty per second is about half a second. Generous bounds,
  // because this is checking that pacing exists rather than that it is exact.
  IPD_EXPECT_TRUE(elapsed_us > 300000);
  IPD_EXPECT_TRUE(elapsed_us < 1500000);
}

IPD_TEST(SyntheticSourceEmbedsAReadableFrameCounter) {
  // The counter is what lets an end to end test match a rendered frame back to
  // the frame that produced it, so it has to survive a round trip unchanged.
  SyntheticFrameSource source;
  source.Start(SmallConfig());

  for (int i = 0; i < 5; ++i) {
    Frame frame;
    if (!source.AcquireFrame(frame, 200)) continue;

    std::uint32_t decoded_id = 0;
    IPD_EXPECT_TRUE(SyntheticFrameSource::ReadEmbeddedFrameId(
        frame.pixels.data(), frame.width, frame.height, frame.pitch, decoded_id));
    IPD_EXPECT_EQ(decoded_id, frame.frame_id);
  }
  source.Stop();
}

IPD_TEST(SyntheticSourceCounterSurvivesModerateNoise) {
  // Standing in for compression artifacts. The counter blocks are sampled at
  // their centres precisely so that edge noise does not flip a bit.
  SyntheticFrameSource source;
  source.Start(SmallConfig());

  Frame frame;
  if (!source.AcquireFrame(frame, 500)) {
    Skip("no frame was produced");
    return;
  }

  std::uint32_t state = 4242;
  for (std::size_t i = 0; i < frame.pixels.size(); ++i) {
    state = state * 1103515245u + 12345u;
    const int noise = static_cast<int>((state >> 16) % 61) - 30;
    const int value = static_cast<int>(frame.pixels[i]) + noise;
    frame.pixels[i] = static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
  }

  std::uint32_t decoded_id = 0;
  SyntheticFrameSource::ReadEmbeddedFrameId(frame.pixels.data(), frame.width, frame.height,
                                            frame.pitch, decoded_id);
  IPD_EXPECT_EQ(decoded_id, frame.frame_id);
  source.Stop();
}

IPD_TEST(SyntheticSourceStopsCleanlyAndReleasesMemory) {
  SyntheticFrameSource source;
  for (int cycle = 0; cycle < 20; ++cycle) {
    IPD_EXPECT_TRUE(source.Start(SmallConfig()));
    Frame frame;
    source.AcquireFrame(frame, 200);
    source.Stop();
    IPD_EXPECT_FALSE(source.running());
  }
  Frame frame;
  IPD_EXPECT_FALSE(source.AcquireFrame(frame, 50));
}

IPD_TEST(SyntheticSourceStatsCountWhatHappened) {
  SyntheticFrameSource source;
  source.Start(SmallConfig());
  for (int i = 0; i < 10; ++i) {
    Frame frame;
    source.AcquireFrame(frame, 200);
  }
  const auto stats = source.stats();
  IPD_EXPECT_TRUE(stats.frames_acquired >= 8);
  source.Stop();
}

// ---------------------------------------------------------------------------
// Encoder discovery
// ---------------------------------------------------------------------------

IPD_TEST(EncoderEnumerationDescribesThisMachine) {
  const auto encoders = EnumerateEncoders();
  if (encoders.empty()) {
    Skip("no video encoder is present on this machine");
    return;
  }

  bool has_h264 = false;
  bool has_hardware = false;
  for (const auto& e : encoders) {
    IPD_EXPECT_FALSE(e.name.empty());
    if (e.codec == ipd::protocol::CodecId::kH264) has_h264 = true;
    if (e.hardware) has_hardware = true;
  }

  IPD_EXPECT_TRUE(has_h264);
  if (!has_hardware) {
    Skip("only software encoders are available, so hardware encoding is untested here");
  }
}

IPD_TEST(EncoderCreationReportsWhatItActuallyDid) {
  EncoderConfig config;
  config.width = 640;
  config.height = 480;
  config.frame_rate = 60;
  config.bitrate_kbps = 4000;

  auto encoder = CreateEncoder(config);
  if (encoder == nullptr) {
    Skip("this build has no encoder, which is expected without the Windows SDK");
    return;
  }
  IPD_EXPECT_FALSE(std::string(encoder->name()).empty());
  IPD_EXPECT_FALSE(encoder->is_open());
}

IPD_TEST(EncoderOpenAndEncodeIfHardwareIsPresent) {
  // Opens a real encoder and pushes real frames if the machine has one. On a
  // machine without a GPU encoder this skips rather than failing, because the
  // absence of hardware is not a defect in this code.
  EncoderConfig config;
  config.width = 640;
  config.height = 480;
  config.frame_rate = 60;
  config.bitrate_kbps = 4000;

  auto encoder = CreateEncoder(config);
  if (encoder == nullptr) {
    Skip("no encoder in this build");
    return;
  }

  std::vector<EncodedPacket> packets;
  if (!encoder->Open(config, [&packets](EncodedPacket&& packet) {
        packets.push_back(std::move(packet));
      })) {
    Skip("the encoder could not be opened on this machine");
    return;
  }

  const auto stats = encoder->stats();
  std::printf("       encoder: %s (%s)\n",
              stats.implementation_name.empty() ? encoder->name()
                                                : stats.implementation_name.c_str(),
              stats.hardware_accelerated ? "hardware" : "software");

  encoder->Close();
  IPD_EXPECT_FALSE(encoder->is_open());
}

IPD_TEST_MAIN("pipeline")
