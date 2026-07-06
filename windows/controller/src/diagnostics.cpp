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

DiagnosticsSnapshot Diagnostics::Snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  DiagnosticsSnapshot copy = snapshot_;
  if (session_started_unix_ > 0) {
    const std::uint64_t now = ipd::common::UnixSeconds();
    copy.session_duration_seconds = now > session_started_unix_ ? now - session_started_unix_ : 0;
  }
  return copy;
}

ClientTelemetry Diagnostics::last_client_telemetry() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return client_;
}

std::string Diagnostics::FormatReport() const {
  const DiagnosticsSnapshot s = Snapshot();
  std::ostringstream out;

  out << "Connection\n";
  out << "--------------------------------------------------\n";
  out << "  State        : " << SessionStateName(s.state) << "\n";
  out << "  Device       : " << (s.device_name.empty() ? "none" : s.device_name) << "\n";
  out << "  Address      : " << (s.device_address.empty() ? "none" : s.device_address) << "\n";
  out << "  Transport    : Wi-Fi, local network only\n";
  out << "  Link quality : " << NetworkGradeName(s.grade) << "\n";
  out << "  Round trip   : " << FormatMs(static_cast<double>(s.rtt_ms), s.rtt_ms > 0.0f) << "\n";
  out << "  Duration     : " << s.session_duration_seconds << " s\n";
  out << "\n";

  out << "Display\n";
  out << "--------------------------------------------------\n";
  out << "  Virtual display : " << (s.virtual_display_status.empty() ? "unknown"
                                                                    : s.virtual_display_status)
      << "\n";
  out << "  Device name     : "
      << (s.display_device_name.empty() ? "none" : s.display_device_name) << "\n";
  out << "  Resolution      : " << s.width << " x " << s.height << "\n";
  out << "  Refresh         : " << s.refresh_hz << " Hz\n";
  out << "  Capture backend : " << (s.capture_backend.empty() ? "none" : s.capture_backend)
      << "\n";
  out << "\n";

  out << "Video\n";
  out << "--------------------------------------------------\n";
  out << "  Codec        : " << protocol::CodecName(s.codec) << "\n";
  out << "  Target rate  : " << s.bitrate_kbps << " kbps\n";
  char bandwidth[32];
  std::snprintf(bandwidth, sizeof(bandwidth), "%.1f Mbps", s.actual_megabits_per_second);
  out << "  Actual rate  : " << bandwidth << "\n";
  out << "  Encoder      : " << (s.encoder_name.empty() ? "none" : s.encoder_name) << " ("
      << (s.encoder_is_hardware ? "hardware" : "software") << ")\n";
  out << "  Decoder      : "
      << (s.client_latency_available ? (s.decoder_is_hardware ? "hardware" : "software")
                                     : "not reported")
      << "\n";
  out << "\n";

  out << "Frame rate\n";
  out << "--------------------------------------------------\n";
  out << "  Captured     : " << FormatFps(s.host_capture_fps) << " fps\n";
  out << "  Encoded      : " << FormatFps(s.host_encoded_fps) << " fps\n";
  out << "  Decoded      : "
      << (s.client_latency_available ? FormatFps(s.client_decoded_fps) : std::string("unknown"))
      << " fps\n";
  out << "  Rendered     : "
      << (s.client_latency_available ? FormatFps(s.client_rendered_fps) : std::string("unknown"))
      << " fps\n";
  out << "\n";

  out << "Latency (mean)\n";
  out << "--------------------------------------------------\n";
  out << "  Capture      : " << FormatMs(s.capture_ms) << "   measured on this host\n";
  out << "  Encode       : " << FormatMs(s.encode_ms) << "   measured on this host\n";
  out << "  Send         : " << FormatMs(s.send_ms) << "   measured on this host\n";
  out << "  Host subtotal: " << FormatMs(s.host_total_ms)
      << "   capture to last byte on the wire\n";
  out << "  Host p95     : " << FormatMs(s.host_total_p95_ms) << "\n";
  out << "  Network      : " << FormatMs(s.network_ms, s.rtt_ms > 0.0f)
      << "   estimated as half the round trip\n";
  out << "  Decode       : " << FormatMs(static_cast<double>(s.decode_ms), s.client_latency_available)
      << "   reported by the client\n";
  out << "  Render       : " << FormatMs(static_cast<double>(s.render_ms), s.client_latency_available)
      << "   reported by the client\n";
  out << "  End to end   : "
      << FormatMs(s.estimated_end_to_end_ms, s.client_latency_available && s.rtt_ms > 0.0f)
      << "   sum of the above, not a single measurement\n";
  out << "\n";

  out << "Frames\n";
  out << "--------------------------------------------------\n";
  out << "  Captured           : " << s.frames_captured << "\n";
  out << "  Encoded            : " << s.frames_encoded << "\n";
  out << "  Sent               : " << s.frames_sent << "\n";
  out << "  Received by client : "
      << (s.client_latency_available ? std::to_string(s.frames_received_by_client)
                                     : std::string("unknown"))
      << "\n";
  out << "  Keyframes          : " << s.keyframes << "\n";
  out << "  Superseded in slot : " << s.frames_dropped_in_slot
      << "   newer frame arrived before the encoder took this one\n";
  out << "  Skipped by source  : " << s.frames_dropped_by_source << "\n";
  out << "  Incomplete at client: "
      << (s.client_latency_available ? std::to_string(s.frames_incomplete_at_client)
                                     : std::string("unknown"))
      << "\n";
  out << "  Errors             : " << s.errors << "\n";

  return out.str();
}

std::string Diagnostics::FormatSummaryLine() const {
  const DiagnosticsSnapshot s = Snapshot();
  char buffer[512];
  std::snprintf(buffer, sizeof(buffer),
                "state=%s fps_cap=%.1f fps_enc=%.1f fps_dec=%.1f host_ms=%.1f rtt_ms=%.1f "
                "mbps=%.1f dropped_slot=%llu incomplete=%u grade=%s",
                SessionStateName(s.state), s.host_capture_fps, s.host_encoded_fps,
                static_cast<double>(s.client_decoded_fps), s.host_total_ms,
                static_cast<double>(s.rtt_ms), s.actual_megabits_per_second,
                static_cast<unsigned long long>(s.frames_dropped_in_slot),
                s.frames_incomplete_at_client, NetworkGradeName(s.grade));
  return std::string(buffer);
}

}  // namespace ipd::controller
