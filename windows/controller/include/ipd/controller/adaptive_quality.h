// Adaptive quality control.
//
// Reacts to what the client actually reports rather than to what the host
// hopes is happening. The inputs are round trip time, packet loss, incomplete
// frames and the client's decoded frame rate, all of which come back over the
// control channel.
//
// The controller is deliberately asymmetric: it drops quality quickly and
// raises it slowly. A network that just started losing packets will keep losing
// them, so reacting fast is right. A network that looks healthy for one second
// might not be, so climbing back has to be cautious or the result is a
// sawtooth that looks worse than simply staying low.
//
// Resolution is only changed as a last resort, because a resolution change
// restarts the encoder and costs a visible glitch. Bitrate first, frame rate
// second, resolution last.
#pragma once

#include <cstdint>
#include <string>

#include "ipd/protocol/messages.h"

namespace ipd::controller {

struct QualityInputs {
  float rtt_ms = 0.0f;
  float client_decoded_fps = 0.0f;
  std::uint32_t packets_lost_delta = 0;
  std::uint32_t frames_incomplete_delta = 0;
  std::uint32_t frames_received_delta = 0;
  std::uint32_t client_queue_depth = 0;
  double host_encode_ms = 0.0;
  double achieved_megabits_per_second = 0.0;
};

enum class NetworkGrade {
  kExcellent,
  kGood,
  kFair,
  kPoor,
  kUnusable,
};

const char* NetworkGradeName(NetworkGrade grade);

struct QualityDecision {
  bool change_bitrate = false;
  std::uint32_t bitrate_kbps = 0;

  bool change_frame_rate = false;
  std::uint32_t frame_rate = 0;

  bool request_keyframe = false;

  // Set only when the controller has concluded that no bitrate will work at the
  // current resolution. Acting on it restarts the encoder, so it is rare.
  bool recommend_resolution_change = false;
  std::uint32_t recommended_width = 0;
  std::uint32_t recommended_height = 0;

  NetworkGrade grade = NetworkGrade::kGood;
  std::string reason;
};

class AdaptiveQualityController {
 public:
  struct Limits {
    std::uint32_t min_bitrate_kbps = 6000;
    std::uint32_t max_bitrate_kbps = 80000;
    std::uint32_t target_frame_rate = 60;
    std::uint32_t min_frame_rate = 30;
    std::uint32_t width = 1920;
    std::uint32_t height = 1080;
  };

  void Configure(const Limits& limits, std::uint32_t starting_bitrate_kbps);

  // Called once per telemetry report, roughly twice a second.
  QualityDecision Evaluate(const QualityInputs& inputs);

  void Reset();

  std::uint32_t current_bitrate_kbps() const { return current_bitrate_kbps_; }
  std::uint32_t current_frame_rate() const { return current_frame_rate_; }
  NetworkGrade grade() const { return grade_; }

  // Grading is exposed on its own so the diagnostics view can show the same
  // judgement the controller is acting on.
  static NetworkGrade Grade(const QualityInputs& inputs);

 private:
  Limits limits_;
  std::uint32_t current_bitrate_kbps_ = 30000;
  std::uint32_t current_frame_rate_ = 60;
  NetworkGrade grade_ = NetworkGrade::kGood;

  // Consecutive healthy evaluations. Raising quality requires several in a row,
  // which is what stops the sawtooth.
  int healthy_streak_ = 0;
  int degraded_streak_ = 0;
  int evaluations_since_change_ = 0;
};

}  // namespace ipd::controller
