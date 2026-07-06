// The capture, encode and send pipeline.
//
// Two threads, joined by a single slot that holds only the newest frame:
//
//   capture thread   acquire -> LatestSlot::Store
//   encode thread    LatestSlot::WaitAndTake -> encode -> fragment -> send
//
// The choice of a one deep slot rather than a queue is the single most
// important latency decision in this file. If the encoder falls behind, the
// correct response is to skip the frames it missed, not to work through them.
// A queue would turn a momentary stall into permanent added latency for the
// rest of the session, and the user would experience it as the picture running
// behind their mouse.
//
// Each stage timestamps its own work, so the diagnostics can attribute latency
// to capture, encode or send rather than reporting a single number that hides
// where the time went.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "ipd/capture/frame_source.h"
#include "ipd/common/bounded_queue.h"
#include "ipd/common/metrics.h"
#include "ipd/encoder/encoder.h"
#include "ipd/transport/media_sender.h"

namespace ipd::controller {

struct PipelineConfig {
  std::string capture_backend = "iddcx";
  std::wstring display_device_name;

  std::uint32_t width = 1920;
  std::uint32_t height = 1080;
  std::uint32_t refresh_hz = 60;

  std::uint32_t bitrate_kbps = 30000;
  std::uint32_t min_bitrate_kbps = 6000;
  std::uint32_t max_bitrate_kbps = 80000;
  std::uint32_t keyframe_interval_frames = 120;
  protocol::CodecId codec = protocol::CodecId::kH264;
  bool prefer_hardware_encoder = true;
};

struct PipelineStats {
  // Per stage, in microseconds. These are what the latency budget is checked
  // against, and they are measured rather than estimated.
  double capture_us = 0.0;
  double encode_us = 0.0;
  double send_us = 0.0;
  double host_total_us = 0.0;  // capture timestamp to last byte handed to the socket

  double p95_host_total_us = 0.0;
  double p99_host_total_us = 0.0;

  double capture_fps = 0.0;
  double encoded_fps = 0.0;
  double sent_megabits_per_second = 0.0;

  std::uint64_t frames_captured = 0;
  std::uint64_t frames_encoded = 0;
  std::uint64_t frames_sent = 0;
  std::uint64_t frames_dropped_slot = 0;   // superseded before the encoder saw them
  std::uint64_t frames_dropped_source = 0;  // never delivered by the source at all
  std::uint64_t keyframes = 0;
  std::uint64_t errors = 0;

  bool encoder_is_hardware = false;
  std::string encoder_name;
  std::string capture_backend;
  std::uint32_t current_bitrate_kbps = 0;
};

class StreamPipeline {
 public:
  using ErrorCallback = std::function<void(protocol::DisconnectReason, const std::string&)>;

  StreamPipeline();
  ~StreamPipeline();

  StreamPipeline(const StreamPipeline&) = delete;
  StreamPipeline& operator=(const StreamPipeline&) = delete;

  // Starts capture and encoding and begins sending to the destination already
  // set on the sender. Returns false with a specific reason on any failure.
  bool Start(const PipelineConfig& config, transport::MediaSender* sender);
  void Stop();

  bool running() const { return running_.load(); }

  void RequestKeyframe();
  bool SetBitrate(std::uint32_t bitrate_kbps);

  PipelineStats stats() const;
  std::string last_error() const;
  void SetErrorCallback(ErrorCallback callback);

  // The encoder's parameter sets, so a client that attaches mid stream can be
  // given them without waiting for the next keyframe.
  std::vector<std::uint8_t> parameter_sets() const;

 private:
  struct PendingFrame {
    capture::Frame frame;
    std::uint64_t queued_us = 0;
  };

  void CaptureLoop();
  void EncodeLoop();
  void OnEncodedPacket(encoder::EncodedPacket&& packet);
  void ReportError(protocol::DisconnectReason reason, const std::string& detail);

  PipelineConfig config_;
  std::unique_ptr<capture::FrameSource> source_;
  std::unique_ptr<encoder::Encoder> encoder_;
  transport::MediaSender* sender_ = nullptr;

  ipd::common::LatestSlot<PendingFrame> frame_slot_;

  std::thread capture_thread_;
  std::thread encode_thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stopping_{false};

  mutable std::mutex error_mutex_;
  std::string last_error_;
  ErrorCallback error_callback_;

  std::atomic<std::uint32_t> current_bitrate_kbps_{0};
  std::atomic<std::uint64_t> frames_sent_{0};
  std::atomic<std::uint64_t> errors_{0};
  std::atomic<std::uint64_t> frames_dropped_source_{0};

  ipd::common::LatencyTracker capture_latency_;
  ipd::common::LatencyTracker encode_latency_;
  ipd::common::LatencyTracker send_latency_;
  ipd::common::LatencyTracker host_total_latency_;
  ipd::common::RateCounter capture_rate_;
  ipd::common::RateCounter encode_rate_;
};

}  // namespace ipd::controller
