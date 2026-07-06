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
