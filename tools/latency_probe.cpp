// Measures the host side of the display pipeline with real hardware.
//
// What this measures
// ------------------
// Frame generation, GPU upload, colour conversion, hardware H.264 encode,
// fragmentation, UDP send over the loopback interface, receive, and
// reassembly. Every number printed is timed with QueryPerformanceCounter on
// this machine, using the same encoder the product uses.
//
// What this does not measure
// --------------------------
// Real display capture, real Wi-Fi, VideoToolbox decode, and Metal render.
// Those need the driver, a wireless link and an iPad respectively. The report
// says so explicitly rather than presenting a partial figure as an end to end
// result.
//
// Loopback is faster than Wi-Fi, so the transport number here is a floor, not a
// prediction. Its value is that it isolates the cost of fragmentation and
// reassembly from the cost of the network.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "ipd/capture/synthetic_frame_source.h"
#include "ipd/common/log.h"
#include "ipd/common/metrics.h"
#include "ipd/common/time.h"
#include "ipd/encoder/encoder.h"
#include "ipd/protocol/media_packet.h"
#include "ipd/transport/media_sender.h"
#include "ipd/transport/socket.h"

using namespace ipd;

namespace {

struct ProbeOptions {
  std::uint32_t width = 2560;
  std::uint32_t height = 1440;
  std::uint32_t frame_rate = 60;
  std::uint32_t bitrate_kbps = 40000;
  int frames = 600;
  bool software_encoder = false;
};

void PrintSummary(const char* label, const common::LatencyTracker& tracker, const char* note) {
  const auto s = tracker.Snapshot();
  if (s.count == 0) {
    std::printf("  %-22s no samples\n", label);
    return;
  }
  std::printf("  %-22s mean %7.2f ms   p95 %7.2f ms   p99 %7.2f ms   max %7.2f ms   %s\n", label,
              s.mean_us / 1000.0, static_cast<double>(s.p95_us) / 1000.0,
              static_cast<double>(s.p99_us) / 1000.0, static_cast<double>(s.max_us) / 1000.0,
              note);
}

}  // namespace

int main(int argc, char** argv) {
  ProbeOptions options;
  bool verbose = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--1080p") {
      options.width = 1920;
      options.height = 1080;
    } else if (arg == "--1440p") {
      options.width = 2560;
      options.height = 1440;
    } else if (arg == "--verbose") {
      verbose = true;
    } else if (arg == "--software") {
      options.software_encoder = true;
    } else if (arg == "--frames" && i + 1 < argc) {
      options.frames = std::atoi(argv[++i]);
    } else if (arg == "--bitrate" && i + 1 < argc) {
      options.bitrate_kbps = static_cast<std::uint32_t>(std::atoi(argv[++i]));
    } else if (arg == "--help") {
      std::printf(
          "latency_probe [--1080p|--1440p] [--software] [--frames N] [--bitrate KBPS]\n");
      return 0;
    }
  }

  common::LogOptions log_options;
  // --verbose raises this; the default keeps the report readable.
  log_options.level = verbose ? common::LogLevel::kDebug : common::LogLevel::kWarn;
  log_options.to_console = true;
  common::InitLogging(log_options);

  common::ScopedTimerResolution timer_resolution;
  transport::SocketSubsystem::Initialize();

  std::printf("\niPadDisplay latency probe\n");
  std::printf("=========================\n\n");
  std::printf("  resolution   %u x %u at %u fps\n", options.width, options.height,
              options.frame_rate);
  std::printf("  bitrate      %u kbps\n", options.bitrate_kbps);
  std::printf("  frames       %d\n", options.frames);
  std::printf("  timer at 1ms %s\n\n", timer_resolution.active() ? "yes" : "no");

  // ---------------------------------------------------------------------
  // Receiver. A real UDP socket and a real reassembler, running on its own
  // thread exactly as the iPad client would.
  // ---------------------------------------------------------------------
  transport::UdpSocket receiver;
  if (!receiver.Bind(0)) {
    std::printf("  could not open a receive socket\n");
    return 1;
  }
  receiver.SetReceiveTimeout(200);
  receiver.SetReceiveBufferSize(16 * 1024 * 1024);

  constexpr std::uint32_t kMediaToken = 0x5A5A1234;

  common::LatencyTracker wire_latency;         // capture stamp to reassembled
  common::LatencyTracker reassembly_latency;   // first fragment to last fragment
  std::atomic<bool> receiving{true};
  std::atomic<std::uint64_t> frames_reassembled{0};
  std::atomic<std::uint64_t> bytes_received{0};

  std::thread receive_thread([&] {
    protocol::FrameReassembler reassembler(4);
    protocol::FrameReassembler::CompletedFrame completed;
    std::vector<std::uint8_t> buffer(2048);
    std::uint32_t current_frame = 0;
    std::uint64_t first_fragment_us = 0;

    while (receiving.load()) {
      transport::Endpoint source;
      const int received = receiver.ReceiveFrom(buffer.data(), buffer.size(), source);
      if (received <= 0) continue;
      bytes_received.fetch_add(static_cast<std::uint64_t>(received));

      protocol::MediaHeader header;
      if (protocol::MediaHeader::Decode(buffer.data(), static_cast<std::size_t>(received),
                                        header)) {
        if (header.frame_id != current_frame) {
          current_frame = header.frame_id;
          first_fragment_us = common::NowMicros();
        }
      }

      if (reassembler.Push(buffer.data(), static_cast<std::size_t>(received), kMediaToken,
                           completed)) {
        const std::uint64_t now = common::NowMicros();
        if (now > completed.capture_us) wire_latency.Add(now - completed.capture_us);
        if (first_fragment_us > 0 && now > first_fragment_us) {
          reassembly_latency.Add(now - first_fragment_us);
        }
        frames_reassembled.fetch_add(1);
      }
    }

    const auto stats = reassembler.stats();
    std::printf("\nReassembler\n");
    std::printf("  frames completed   %llu\n",
                static_cast<unsigned long long>(stats.frames_completed));
    std::printf("  frames abandoned   %llu\n",
                static_cast<unsigned long long>(stats.frames_abandoned));
    std::printf("  fragments received %llu\n",
                static_cast<unsigned long long>(stats.fragments_received));
    std::printf("  fragments rejected %llu\n",
                static_cast<unsigned long long>(stats.fragments_rejected));
  });

  transport::MediaSender sender;
  if (!sender.Open(0)) {
    std::printf("  could not open a send socket\n");
    receiving.store(false);
    receive_thread.join();
    return 1;
  }
  sender.SetDestination(transport::Endpoint{"127.0.0.1", receiver.local_port()}, kMediaToken);
  sender.SetPacingRate((static_cast<std::uint64_t>(options.bitrate_kbps) * 1000ull / 8ull) * 3ull /
                       2ull);

  // ---------------------------------------------------------------------
  // Source and encoder
  // ---------------------------------------------------------------------
  capture::SyntheticFrameSource source;
  capture::FrameSourceConfig source_config;
  source_config.width = options.width;
  source_config.height = options.height;
  source_config.refresh_hz = options.frame_rate;
  if (!source.Start(source_config)) {
    std::printf("  the frame source refused to start\n");
    receiving.store(false);
    receive_thread.join();
    return 1;
  }

  encoder::EncoderConfig encoder_config;
  encoder_config.width = options.width;
  encoder_config.height = options.height;
  encoder_config.frame_rate = options.frame_rate;
  encoder_config.bitrate_kbps = options.bitrate_kbps;
  encoder_config.max_bitrate_kbps = options.bitrate_kbps * 2;
  encoder_config.keyframe_interval_frames = 120;
  encoder_config.prefer_hardware = !options.software_encoder;

  auto video_encoder = encoder::CreateEncoder(encoder_config);
  if (video_encoder == nullptr) {
    std::printf("  no encoder is available in this build\n");
    receiving.store(false);
    receive_thread.join();
    return 1;
  }

  common::LatencyTracker encode_latency;
  common::LatencyTracker send_latency;
  common::LatencyTracker host_total_latency;
  common::RateCounter encoded_rate;
  std::atomic<std::uint64_t> bytes_encoded{0};
  std::atomic<std::uint64_t> keyframes{0};

  const bool opened = video_encoder->Open(
      encoder_config, [&](encoder::EncodedPacket&& packet) {
        if (packet.encoded_us > packet.capture_us) {
          encode_latency.Add(packet.encoded_us - packet.capture_us);
        }
        bytes_encoded.fetch_add(packet.data.size());
        if (packet.keyframe) keyframes.fetch_add(1);
        encoded_rate.Tick(packet.encoded_us);

        const std::uint64_t send_start = common::NowMicros();
        sender.SendFrame(packet.frame_id, packet.capture_us, packet.keyframe,
                         packet.contains_parameter_sets, packet.data.data(), packet.data.size());
        const std::uint64_t send_end = common::NowMicros();

        send_latency.Add(send_end - send_start);
        if (send_end > packet.capture_us) host_total_latency.Add(send_end - packet.capture_us);
      });

  if (!opened) {
    std::printf("  the encoder could not be opened at this resolution\n");
    receiving.store(false);
    receive_thread.join();
    return 1;
  }

  const auto encoder_stats_early = video_encoder->stats();
  std::printf("  encoder      %s (%s)\n\n",
              encoder_stats_early.implementation_name.empty()
                  ? video_encoder->name()
                  : encoder_stats_early.implementation_name.c_str(),
              encoder_stats_early.hardware_accelerated ? "hardware" : "software");
  std::printf("  running...\n");
  std::fflush(stdout);

  // ---------------------------------------------------------------------
  // Run
  // ---------------------------------------------------------------------
  common::LatencyTracker generate_latency;
  const std::uint64_t run_start = common::NowMicros();
  int captured = 0;

  for (int i = 0; i < options.frames; ++i) {
    capture::Frame frame;
    const std::uint64_t before = common::NowMicros();
    if (!source.AcquireFrame(frame, 200)) continue;
    generate_latency.Add(common::NowMicros() - before);
    ++captured;
    video_encoder->Encode(frame);
  }

  const std::uint64_t run_elapsed_us = common::NowMicros() - run_start;

  // Give the last few frames time to traverse the socket before the receiver
  // is torn down, otherwise the tail would look like loss that did not happen.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  video_encoder->Close();
  source.Stop();
  receiving.store(false);
  receive_thread.join();

  // ---------------------------------------------------------------------
  // Report
  // ---------------------------------------------------------------------
  const auto encoder_stats = video_encoder->stats();
  const auto sender_stats = sender.stats();

  std::printf("\nThroughput\n");
  std::printf("  frames generated   %d in %.2f s\n", captured,
              static_cast<double>(run_elapsed_us) / 1000000.0);
  std::printf("  frames submitted   %llu\n",
              static_cast<unsigned long long>(encoder_stats.frames_submitted));
  std::printf("  frames encoded     %llu\n",
              static_cast<unsigned long long>(encoder_stats.frames_encoded));
  std::printf("  frames dropped     %llu\n",
              static_cast<unsigned long long>(encoder_stats.frames_dropped));
  std::printf("  encoder errors     %llu\n",
              static_cast<unsigned long long>(encoder_stats.errors));
  std::printf("  frames reassembled %llu\n",
              static_cast<unsigned long long>(frames_reassembled.load()));
  std::printf("  keyframes          %llu\n",
              static_cast<unsigned long long>(keyframes.load()));
  std::printf("  encoded rate       %.1f fps\n", encoded_rate.rate());
  std::printf("  encoded bitrate    %.1f Mbps\n",
              static_cast<double>(bytes_encoded.load()) * 8.0 /
                  (static_cast<double>(run_elapsed_us) / 1000000.0) / 1000000.0);
  std::printf("  datagrams sent     %llu\n",
              static_cast<unsigned long long>(sender_stats.datagrams_sent));
  std::printf("  send failures      %llu\n",
              static_cast<unsigned long long>(sender_stats.send_failures));

  std::printf("\nLatency, measured on this machine\n");
  PrintSummary("frame generation", generate_latency, "synthetic source only");
  PrintSummary("capture to encoded", encode_latency, "upload, convert, hardware encode");
  PrintSummary("fragment and send", send_latency, "including pacing");
  PrintSummary("host subtotal", host_total_latency, "capture stamp to last byte sent");
  PrintSummary("to reassembled", wire_latency, "adds loopback and reassembly");
  PrintSummary("reassembly window", reassembly_latency, "first fragment to last");

  std::printf("\nNot measured here\n");
  std::printf("  display capture   needs the indirect display driver installed\n");
  std::printf("  wireless network  loopback is used, so the figures above are a floor\n");
  std::printf("  decode and render need an iPad running VideoToolbox and Metal\n");

  std::printf("\nAgainst the latency budget\n");
  const auto host = host_total_latency.Snapshot();
  std::printf("  host stages come to %.2f ms mean, %.2f ms at p95.\n", host.mean_us / 1000.0,
              static_cast<double>(host.p95_us) / 1000.0);
  std::printf("  The 30 ms end to end target leaves %.2f ms for network, decode and render.\n",
              30.0 - host.mean_us / 1000.0);

  common::ShutdownLogging();
  return 0;
}
