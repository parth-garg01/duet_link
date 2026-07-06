// Diagnostics aggregation and reporting.
//
// Produces the report described in section 10 of the requirements. Every number
// is measured somewhere in the pipeline and carried here; nothing is estimated,
// and where a value is not available it is shown as unknown rather than as zero.
//
// The split between host and client matters and is preserved in the output.
// The host can measure capture, encode and send. Only the client can measure
// network, decode and render. The end to end figure is the sum, and it is
// labelled as such so nobody reads it as a single directly observed number.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "ipd/controller/adaptive_quality.h"
#include "ipd/controller/session_state.h"
#include "ipd/controller/stream_pipeline.h"
#include "ipd/protocol/messages.h"

namespace ipd::controller {

struct ClientTelemetry {
  bool valid = false;
  float decoded_fps = 0.0f;
  float rendered_fps = 0.0f;
  float decode_ms = 0.0f;
  float render_ms = 0.0f;
  float rtt_ms = 0.0f;
  std::uint32_t frames_received = 0;
  std::uint32_t frames_dropped = 0;
  std::uint32_t frames_incomplete = 0;
  std::uint32_t packets_lost = 0;
  std::uint32_t jitter_us = 0;
  std::uint32_t bytes_received_per_second = 0;
  std::uint32_t queue_depth = 0;
  std::uint64_t received_at_us = 0;
};

struct DiagnosticsSnapshot {
  // Connection
  SessionState state = SessionState::kDisconnected;
  std::string device_name;
  std::string device_address;
  std::string session_id;
  float rtt_ms = 0.0f;
  NetworkGrade grade = NetworkGrade::kGood;
  std::uint64_t session_duration_seconds = 0;

  // Display
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t refresh_hz = 0;
  std::string virtual_display_status;
  std::string display_device_name;

  // Video
  protocol::CodecId codec = protocol::CodecId::kNone;
  std::uint32_t bitrate_kbps = 0;
  double actual_megabits_per_second = 0.0;
  std::string encoder_name;
  bool encoder_is_hardware = false;
  bool decoder_is_hardware = false;
  std::string capture_backend;

  // Rates
  double host_capture_fps = 0.0;
  double host_encoded_fps = 0.0;
  float client_decoded_fps = 0.0f;
  float client_rendered_fps = 0.0f;

  // Latency, milliseconds. Host side measured here, client side reported back.
  double capture_ms = 0.0;
  double encode_ms = 0.0;
  double send_ms = 0.0;
  double host_total_ms = 0.0;
  double host_total_p95_ms = 0.0;
  double network_ms = 0.0;  // derived from round trip time, halved
  float decode_ms = 0.0f;
  float render_ms = 0.0f;
  double estimated_end_to_end_ms = 0.0;
  bool client_latency_available = false;

  // Frames
  std::uint64_t frames_captured = 0;
  std::uint64_t frames_encoded = 0;
  std::uint64_t frames_sent = 0;
  std::uint32_t frames_received_by_client = 0;
  std::uint64_t frames_dropped_in_slot = 0;
  std::uint64_t frames_dropped_by_source = 0;
  std::uint32_t frames_incomplete_at_client = 0;
  std::uint64_t keyframes = 0;
  std::uint64_t errors = 0;
};

class Diagnostics {
 public:
  void SetSessionInfo(const std::string& session_id, const std::string& device_name,
                      const std::string& device_address, std::uint64_t started_unix);
  void SetDisplayInfo(std::uint32_t width, std::uint32_t height, std::uint32_t refresh_hz,
                      const std::string& virtual_display_status,
                      const std::string& display_device_name);
  void SetCodec(protocol::CodecId codec);
  void SetState(SessionState state);
  void SetGrade(NetworkGrade grade);
  void UpdatePipeline(const PipelineStats& stats);
  void UpdateClientTelemetry(const ClientTelemetry& telemetry);
  void SetRoundTripMs(float rtt_ms);
  void Reset();

  DiagnosticsSnapshot Snapshot() const;

  // The human readable report. Used by the console view, the tray tooltip and
  // the support bundle.
  std::string FormatReport() const;

  // A single line suitable for logging once a second during a long session.
  std::string FormatSummaryLine() const;

  ClientTelemetry last_client_telemetry() const;

 private:
  mutable std::mutex mutex_;
  DiagnosticsSnapshot snapshot_;
  ClientTelemetry client_;
  std::uint64_t session_started_unix_ = 0;
};

}  // namespace ipd::controller
