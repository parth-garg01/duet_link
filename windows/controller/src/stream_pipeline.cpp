#include "ipd/controller/stream_pipeline.h"

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::controller {
namespace {

constexpr const char* kSubsystem = "pipeline";

// How long the capture thread waits for a frame before looping. Short enough
// that a stop request is acted on promptly, long enough not to spin.
constexpr std::uint32_t kCaptureTimeoutMs = 100;
constexpr std::uint32_t kSlotWaitMs = 100;

}  // namespace

StreamPipeline::StreamPipeline() = default;

StreamPipeline::~StreamPipeline() { Stop(); }

bool StreamPipeline::Start(const PipelineConfig& config, transport::MediaSender* sender) {
  Stop();

  config_ = config;
  sender_ = sender;
  stopping_.store(false);
  frame_slot_.Reopen();
  current_bitrate_kbps_.store(config.bitrate_kbps);

  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    last_error_.clear();
  }

  source_ = capture::CreateFrameSource(config.capture_backend);
  if (!source_) {
    ReportError(protocol::DisconnectReason::kInternalError,
                "The capture backend '" + config.capture_backend + "' is not available.");
    return false;
  }

  capture::FrameSourceConfig source_config;
  source_config.width = config.width;
  source_config.height = config.height;
  source_config.refresh_hz = config.refresh_hz;
  source_config.display_device_name = config.display_device_name;

  if (!source_->Start(source_config)) {
    ReportError(protocol::DisconnectReason::kDisplayCreationFailed,
                "Frames could not be acquired from the virtual display. The display exists but "
                "the capture backend could not attach to it.");
    source_.reset();
    return false;
  }

  encoder::EncoderConfig encoder_config;
  encoder_config.width = config.width;
  encoder_config.height = config.height;
  encoder_config.frame_rate = config.refresh_hz;
  encoder_config.bitrate_kbps = config.bitrate_kbps;
  encoder_config.max_bitrate_kbps = config.max_bitrate_kbps;
  encoder_config.keyframe_interval_frames = config.keyframe_interval_frames;
  encoder_config.codec = config.codec;
  encoder_config.prefer_hardware = config.prefer_hardware_encoder;
  // Sharing the capture device is what keeps frames on the GPU from acquisition
  // through to encode.
  encoder_config.d3d_device = source_->graphics_device();

  encoder_ = encoder::CreateEncoder(encoder_config);
  if (!encoder_) {
    ReportError(protocol::DisconnectReason::kEncoderFailed,
                "No video encoder is available on this system.");
    source_->Stop();
    source_.reset();
    return false;
  }

  if (!encoder_->Open(encoder_config,
                      [this](encoder::EncodedPacket&& packet) { OnEncodedPacket(std::move(packet)); })) {
    ReportError(protocol::DisconnectReason::kEncoderFailed,
                "The video encoder could not be opened at " + std::to_string(config.width) + "x" +
                    std::to_string(config.height) + ".");
    encoder_.reset();
    source_->Stop();
    source_.reset();
    return false;
  }

  // Pace the socket a little above the encoder's target. Pacing exactly at the
  // target would starve the burst that follows a keyframe; pacing far above it
  // would defeat the purpose.
  if (sender_ != nullptr) {
    const std::uint64_t bytes_per_second =
        (static_cast<std::uint64_t>(config.bitrate_kbps) * 1000ull / 8ull) * 3ull / 2ull;
    sender_->SetPacingRate(bytes_per_second);
  }

  running_.store(true);
  capture_thread_ = std::thread(&StreamPipeline::CaptureLoop, this);
  encode_thread_ = std::thread(&StreamPipeline::EncodeLoop, this);

  IPD_INFO(kSubsystem, "pipeline started backend=%s %ux%u@%u %ukbps encoder=%s",
           source_->name(), config.width, config.height, config.refresh_hz, config.bitrate_kbps,
           encoder_->name());
  return true;
}

void StreamPipeline::CaptureLoop() {
  IPD_DEBUG(kSubsystem, "capture thread started");

  while (running_.load() && !stopping_.load()) {
    capture::Frame frame;
    if (!source_->AcquireFrame(frame, kCaptureTimeoutMs)) {
      // A timeout means nothing on the display changed, which is normal and
      // costs no bandwidth. A fatal error means the display is gone.
      if (source_->last_error_is_fatal()) {
        ReportError(protocol::DisconnectReason::kDisplayCreationFailed,
                    "The virtual display went away while streaming.");
        break;
      }
      continue;
    }

    const std::uint64_t now = ipd::common::NowMicros();
    capture_latency_.Add(now > frame.capture_us ? now - frame.capture_us : 0);
    capture_rate_.Tick(now);

    if (frame.skipped_since_previous > 0) {
      frames_dropped_source_.fetch_add(frame.skipped_since_previous);
    }

    PendingFrame pending;
    pending.queued_us = now;
    pending.frame = std::move(frame);

    // Storing over an unconsumed frame is the intended behaviour, not a fault.
    // LatestSlot counts it so the diagnostics can show how often the encoder
    // fell behind.
    frame_slot_.Store(std::move(pending));
  }

  IPD_DEBUG(kSubsystem, "capture thread finished");
}

void StreamPipeline::EncodeLoop() {
  IPD_DEBUG(kSubsystem, "encode thread started");

  while (running_.load() && !stopping_.load()) {
    auto pending = frame_slot_.WaitAndTake(kSlotWaitMs);
    if (!pending.has_value()) continue;

    const std::uint64_t start = ipd::common::NowMicros();
    if (!encoder_->Encode(pending->frame)) {
      errors_.fetch_add(1);
      continue;
    }
    encode_latency_.Add(ipd::common::NowMicros() - start);
    encode_rate_.Tick(ipd::common::NowMicros());
  }

  IPD_DEBUG(kSubsystem, "encode thread finished");
}

void StreamPipeline::OnEncodedPacket(encoder::EncodedPacket&& packet) {
  if (sender_ == nullptr || packet.data.empty()) return;

  const std::uint64_t send_start = ipd::common::NowMicros();
  const bool sent = sender_->SendFrame(packet.frame_id, packet.capture_us, packet.keyframe,
                                       packet.contains_parameter_sets, packet.data.data(),
                                       packet.data.size());
  const std::uint64_t send_end = ipd::common::NowMicros();

  send_latency_.Add(send_end - send_start);

  // Capture timestamp to the last byte leaving this host. This is everything
  // the host is responsible for; network, decode and render are measured on the
  // client and reported back through telemetry.
  if (send_end > packet.capture_us) {
    host_total_latency_.Add(send_end - packet.capture_us);
  }

  if (sent) {
    frames_sent_.fetch_add(1);
  } else {
    errors_.fetch_add(1);
  }
}

void StreamPipeline::RequestKeyframe() {
  if (encoder_) encoder_->RequestKeyframe();
}

bool StreamPipeline::SetBitrate(std::uint32_t bitrate_kbps) {
  if (!encoder_) return false;
  if (bitrate_kbps < config_.min_bitrate_kbps) bitrate_kbps = config_.min_bitrate_kbps;
  if (bitrate_kbps > config_.max_bitrate_kbps) bitrate_kbps = config_.max_bitrate_kbps;

  if (!encoder_->SetBitrate(bitrate_kbps)) return false;
  current_bitrate_kbps_.store(bitrate_kbps);

  if (sender_ != nullptr) {
    const std::uint64_t bytes_per_second =
        (static_cast<std::uint64_t>(bitrate_kbps) * 1000ull / 8ull) * 3ull / 2ull;
    sender_->SetPacingRate(bytes_per_second);
  }
  return true;
}

void StreamPipeline::Stop() {
  if (!running_.exchange(false)) {
    // Still tear down anything a failed Start left behind.
    if (encoder_) {
      encoder_->Close();
      encoder_.reset();
    }
    if (source_) {
      source_->Stop();
      source_.reset();
    }
    return;
  }

  stopping_.store(true);
  // Closing the slot wakes the encode thread out of its wait so it can exit
  // instead of blocking for the full timeout.
  frame_slot_.Close();

  if (capture_thread_.joinable()) capture_thread_.join();
  if (encode_thread_.joinable()) encode_thread_.join();

  if (encoder_) {
    encoder_->Close();
    encoder_.reset();
  }
  if (source_) {
    source_->Stop();
    source_.reset();
  }
  sender_ = nullptr;

  IPD_INFO(kSubsystem, "pipeline stopped frames_sent=%llu dropped_in_slot=%llu errors=%llu",
           static_cast<unsigned long long>(frames_sent_.load()),
           static_cast<unsigned long long>(frame_slot_.dropped()),
           static_cast<unsigned long long>(errors_.load()));
}

void StreamPipeline::ReportError(protocol::DisconnectReason reason, const std::string& detail) {
  ErrorCallback callback;
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    last_error_ = detail;
    callback = error_callback_;
  }
  errors_.fetch_add(1);
  IPD_ERROR(kSubsystem, "%s", detail.c_str());
  if (callback) callback(reason, detail);
}

void StreamPipeline::SetErrorCallback(ErrorCallback callback) {
  std::lock_guard<std::mutex> lock(error_mutex_);
  error_callback_ = std::move(callback);
}

std::string StreamPipeline::last_error() const {
  std::lock_guard<std::mutex> lock(error_mutex_);
  return last_error_;
}

std::vector<std::uint8_t> StreamPipeline::parameter_sets() const {
  return encoder_ ? encoder_->parameter_sets() : std::vector<std::uint8_t>();
}

PipelineStats StreamPipeline::stats() const {
  PipelineStats s;

  const auto capture_summary = capture_latency_.Snapshot();
  const auto encode_summary = encode_latency_.Snapshot();
  const auto send_summary = send_latency_.Snapshot();
  const auto total_summary = host_total_latency_.Snapshot();

  s.capture_us = capture_summary.mean_us;
  s.encode_us = encode_summary.mean_us;
  s.send_us = send_summary.mean_us;
  s.host_total_us = total_summary.mean_us;
  s.p95_host_total_us = static_cast<double>(total_summary.p95_us);
  s.p99_host_total_us = static_cast<double>(total_summary.p99_us);

  s.capture_fps = capture_rate_.rate();
  s.encoded_fps = encode_rate_.rate();
  s.frames_captured = capture_rate_.total();
  s.frames_sent = frames_sent_.load();
  s.frames_dropped_slot = frame_slot_.dropped();
  s.frames_dropped_source = frames_dropped_source_.load();
  s.errors = errors_.load();
  s.current_bitrate_kbps = current_bitrate_kbps_.load();
  s.capture_backend = source_ ? source_->name() : "none";

  if (encoder_) {
    const auto encoder_stats = encoder_->stats();
    s.frames_encoded = encoder_stats.frames_encoded;
    s.keyframes = encoder_stats.keyframes_emitted;
    s.encoder_is_hardware = encoder_stats.hardware_accelerated;
    s.encoder_name = encoder_stats.implementation_name.empty() ? encoder_->name()
                                                              : encoder_stats.implementation_name;
  }

  if (sender_ != nullptr) {
    s.sent_megabits_per_second = sender_->stats().megabits_per_second;
  }
  return s;
}

}  // namespace ipd::controller
