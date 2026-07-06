#include "ipd/controller/diagnostics.h"

#include <cstdio>
#include <sstream>

#include "ipd/common/time.h"

namespace ipd::controller {
namespace {

std::string FormatMs(double value, bool available = true) {
  if (!available) return "unknown";
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f ms", value);
  return std::string(buffer);
}

std::string FormatFps(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f", value);
  return std::string(buffer);
}

}  // namespace

void Diagnostics::SetSessionInfo(const std::string& session_id, const std::string& device_name,
                                 const std::string& device_address, std::uint64_t started_unix) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.session_id = session_id;
  snapshot_.device_name = device_name;
  snapshot_.device_address = device_address;
  session_started_unix_ = started_unix;
}

void Diagnostics::SetDisplayInfo(std::uint32_t width, std::uint32_t height,
                                 std::uint32_t refresh_hz,
                                 const std::string& virtual_display_status,
                                 const std::string& display_device_name) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.width = width;
  snapshot_.height = height;
  snapshot_.refresh_hz = refresh_hz;
  snapshot_.virtual_display_status = virtual_display_status;
  snapshot_.display_device_name = display_device_name;
}

void Diagnostics::SetCodec(protocol::CodecId codec) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.codec = codec;
}

void Diagnostics::SetState(SessionState state) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.state = state;
}

void Diagnostics::SetGrade(NetworkGrade grade) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.grade = grade;
}

void Diagnostics::SetRoundTripMs(float rtt_ms) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.rtt_ms = rtt_ms;
  // The network contribution to one way latency is half the round trip. This is
  // an estimate and is labelled as one in the report, because an asymmetric
  // link would make it wrong in a way this cannot detect.
  snapshot_.network_ms = static_cast<double>(rtt_ms) / 2.0;
}

void Diagnostics::UpdatePipeline(const PipelineStats& stats) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.capture_ms = stats.capture_us / 1000.0;
  snapshot_.encode_ms = stats.encode_us / 1000.0;
  snapshot_.send_ms = stats.send_us / 1000.0;
  snapshot_.host_total_ms = stats.host_total_us / 1000.0;
  snapshot_.host_total_p95_ms = stats.p95_host_total_us / 1000.0;

  snapshot_.host_capture_fps = stats.capture_fps;
  snapshot_.host_encoded_fps = stats.encoded_fps;
  snapshot_.actual_megabits_per_second = stats.sent_megabits_per_second;
  snapshot_.bitrate_kbps = stats.current_bitrate_kbps;

  snapshot_.frames_captured = stats.frames_captured;
  snapshot_.frames_encoded = stats.frames_encoded;
  snapshot_.frames_sent = stats.frames_sent;
  snapshot_.frames_dropped_in_slot = stats.frames_dropped_slot;
  snapshot_.frames_dropped_by_source = stats.frames_dropped_source;
  snapshot_.keyframes = stats.keyframes;
  snapshot_.errors = stats.errors;

  snapshot_.encoder_name = stats.encoder_name;
  snapshot_.encoder_is_hardware = stats.encoder_is_hardware;
  snapshot_.capture_backend = stats.capture_backend;

  snapshot_.estimated_end_to_end_ms = snapshot_.host_total_ms + snapshot_.network_ms +
                                      static_cast<double>(snapshot_.decode_ms) +
                                      static_cast<double>(snapshot_.render_ms);
}

void Diagnostics::UpdateClientTelemetry(const ClientTelemetry& telemetry) {
  std::lock_guard<std::mutex> lock(mutex_);
  client_ = telemetry;
  snapshot_.client_decoded_fps = telemetry.decoded_fps;
  snapshot_.client_rendered_fps = telemetry.rendered_fps;
  snapshot_.decode_ms = telemetry.decode_ms;
  snapshot_.render_ms = telemetry.render_ms;
  snapshot_.frames_received_by_client = telemetry.frames_received;
  snapshot_.frames_incomplete_at_client = telemetry.frames_incomplete;
  snapshot_.client_latency_available = telemetry.valid;

  if (telemetry.rtt_ms > 0.0f) {
    snapshot_.rtt_ms = telemetry.rtt_ms;
    snapshot_.network_ms = static_cast<double>(telemetry.rtt_ms) / 2.0;
  }

  snapshot_.estimated_end_to_end_ms = snapshot_.host_total_ms + snapshot_.network_ms +
                                      static_cast<double>(snapshot_.decode_ms) +
                                      static_cast<double>(snapshot_.render_ms);
}

void Diagnostics::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_ = DiagnosticsSnapshot();
  client_ = ClientTelemetry();
  session_started_unix_ = 0;
}
