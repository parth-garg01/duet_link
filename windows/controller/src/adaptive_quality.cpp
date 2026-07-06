#include "ipd/controller/adaptive_quality.h"

#include <algorithm>

#include "ipd/common/log.h"

namespace ipd::controller {
namespace {

constexpr const char* kSubsystem = "quality";

// A change is not made more often than this many evaluations, so the encoder is
// not reconfigured several times a second.
constexpr int kMinEvaluationsBetweenChanges = 2;

// How many consecutive healthy evaluations are needed before quality is raised.
constexpr int kHealthyStreakToRaise = 6;

float LossRate(const QualityInputs& inputs) {
  const std::uint32_t total = inputs.frames_received_delta + inputs.frames_incomplete_delta;
  if (total == 0) return 0.0f;
  return static_cast<float>(inputs.frames_incomplete_delta) / static_cast<float>(total);
}

}  // namespace

const char* NetworkGradeName(NetworkGrade grade) {
  switch (grade) {
    case NetworkGrade::kExcellent: return "excellent";
    case NetworkGrade::kGood: return "good";
    case NetworkGrade::kFair: return "fair";
    case NetworkGrade::kPoor: return "poor";
    case NetworkGrade::kUnusable: return "unusable";
  }
  return "unknown";
}

NetworkGrade AdaptiveQualityController::Grade(const QualityInputs& inputs) {
  const float loss = LossRate(inputs);

  // Incomplete frames matter far more than round trip time. A frame that never
  // fully arrives is a visible glitch; two extra milliseconds of latency is not.
  if (loss > 0.20f || inputs.rtt_ms > 150.0f) return NetworkGrade::kUnusable;
  if (loss > 0.08f || inputs.rtt_ms > 80.0f) return NetworkGrade::kPoor;
  if (loss > 0.02f || inputs.rtt_ms > 30.0f) return NetworkGrade::kFair;
  if (loss > 0.005f || inputs.rtt_ms > 12.0f) return NetworkGrade::kGood;
  return NetworkGrade::kExcellent;
}

void AdaptiveQualityController::Configure(const Limits& limits,
                                          std::uint32_t starting_bitrate_kbps) {
  limits_ = limits;
  current_bitrate_kbps_ =
      std::clamp(starting_bitrate_kbps, limits.min_bitrate_kbps, limits.max_bitrate_kbps);
  current_frame_rate_ = limits.target_frame_rate;
  Reset();
}

void AdaptiveQualityController::Reset() {
  healthy_streak_ = 0;
  degraded_streak_ = 0;
  evaluations_since_change_ = 0;
  grade_ = NetworkGrade::kGood;
}

QualityDecision AdaptiveQualityController::Evaluate(const QualityInputs& inputs) {
  QualityDecision decision;
  ++evaluations_since_change_;

  grade_ = Grade(inputs);
  decision.grade = grade_;

  const float loss = LossRate(inputs);

  // Loss always earns a keyframe request, regardless of any rate change. The
  // client cannot recover a corrupted reference frame on its own.
  if (inputs.frames_incomplete_delta > 0) {
    decision.request_keyframe = true;
  }

  const bool degraded = grade_ == NetworkGrade::kPoor || grade_ == NetworkGrade::kUnusable;
  const bool healthy = grade_ == NetworkGrade::kExcellent || grade_ == NetworkGrade::kGood;

  if (degraded) {
    ++degraded_streak_;
    healthy_streak_ = 0;
  } else if (healthy) {
    ++healthy_streak_;
    degraded_streak_ = 0;
  } else {
    // Fair. Neither direction: hold what we have.
    healthy_streak_ = 0;
    degraded_streak_ = 0;
  }

  if (evaluations_since_change_ < kMinEvaluationsBetweenChanges) return decision;

  if (degraded) {
    // Drop fast. A network that is losing frames now will keep losing them, and
    // the cost of reacting late is a visibly broken picture.
    const std::uint32_t factor = grade_ == NetworkGrade::kUnusable ? 2 : 4;  // halve or take 3/4
    const std::uint32_t proposed =
        grade_ == NetworkGrade::kUnusable ? current_bitrate_kbps_ / factor
                                          : (current_bitrate_kbps_ * 3) / factor;
    const std::uint32_t clamped = std::max(proposed, limits_.min_bitrate_kbps);

    if (clamped < current_bitrate_kbps_) {
      current_bitrate_kbps_ = clamped;
      decision.change_bitrate = true;
      decision.bitrate_kbps = clamped;
      decision.reason = "loss " + std::to_string(static_cast<int>(loss * 100.0f)) + " percent, rtt " +
                        std::to_string(static_cast<int>(inputs.rtt_ms)) + " ms";
      evaluations_since_change_ = 0;
      IPD_INFO(kSubsystem, "network %s, bitrate down to %u kbps (%s)", NetworkGradeName(grade_),
               clamped, decision.reason.c_str());
      return decision;
    }

    // Already at the floor. The next lever is frame rate, then resolution.
    if (current_frame_rate_ > limits_.min_frame_rate) {
      current_frame_rate_ = limits_.min_frame_rate;
      decision.change_frame_rate = true;
      decision.frame_rate = current_frame_rate_;
      decision.reason = "at the minimum bitrate and still losing frames";
      evaluations_since_change_ = 0;
      IPD_INFO(kSubsystem, "frame rate down to %u (%s)", current_frame_rate_,
               decision.reason.c_str());
      return decision;
    }

    // Bitrate and frame rate are both at the floor and it is still not enough.
    // Resolution is the only remaining lever, and it is recommended rather than
    // applied here because it restarts the encoder.
    if (degraded_streak_ >= 4 && limits_.height > 1080) {
      decision.recommend_resolution_change = true;
      decision.recommended_width = 1920;
      decision.recommended_height = 1080;
      decision.reason = "the link cannot carry this resolution even at the lowest settings";
      evaluations_since_change_ = 0;
      IPD_WARN(kSubsystem, "recommending 1920x1080: %s", decision.reason.c_str());
    }
    return decision;
  }

  if (healthy && healthy_streak_ >= kHealthyStreakToRaise) {
    // Climb back slowly. A ten percent step is small enough that overshooting
    // costs one evaluation to correct rather than a visible stall.
    if (current_frame_rate_ < limits_.target_frame_rate) {
      current_frame_rate_ = limits_.target_frame_rate;
      decision.change_frame_rate = true;
      decision.frame_rate = current_frame_rate_;
      decision.reason = "the link has been stable, restoring the target frame rate";
      healthy_streak_ = 0;
      evaluations_since_change_ = 0;
      IPD_INFO(kSubsystem, "frame rate back to %u", current_frame_rate_);
      return decision;
    }

    if (current_bitrate_kbps_ < limits_.max_bitrate_kbps) {
      const std::uint32_t proposed = current_bitrate_kbps_ + current_bitrate_kbps_ / 10;
      const std::uint32_t clamped = std::min(proposed, limits_.max_bitrate_kbps);
      if (clamped > current_bitrate_kbps_) {
        current_bitrate_kbps_ = clamped;
        decision.change_bitrate = true;
        decision.bitrate_kbps = clamped;
        decision.reason = "the link has been stable";
        healthy_streak_ = 0;
        evaluations_since_change_ = 0;
        IPD_DEBUG(kSubsystem, "network %s, bitrate up to %u kbps", NetworkGradeName(grade_),
                  clamped);
      }
    }
  }

  return decision;
}

}  // namespace ipd::controller
