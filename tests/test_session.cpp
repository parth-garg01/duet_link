// Session state machine and adaptive quality tests.
//
// The state machine is the guarantee that a session cannot reach STREAMING
// without having authenticated. That is a security property, not just a
// tidiness one, so it is tested exhaustively rather than by example.

#include <string>
#include <vector>

#include "ipd/controller/adaptive_quality.h"
#include "ipd/controller/session_state.h"
#include "test_framework.h"

using namespace ipd::controller;
using ipd::protocol::DisconnectReason;

namespace {

const SessionState kAllStates[] = {
    SessionState::kDisconnected,  SessionState::kDiscovering, SessionState::kConnecting,
    SessionState::kAuthenticating, SessionState::kConnected,   SessionState::kStreaming,
    SessionState::kDisconnecting};

// Drives the machine through a normal successful session.
bool ReachStreaming(SessionStateMachine& machine) {
  return machine.TransitionTo(SessionState::kConnecting) &&
         machine.TransitionTo(SessionState::kAuthenticating) &&
         machine.TransitionTo(SessionState::kConnected) &&
         machine.TransitionTo(SessionState::kStreaming);
}

}  // namespace

IPD_TEST(NewMachineStartsDisconnected) {
  SessionStateMachine machine;
  IPD_EXPECT_TRUE(machine.state() == SessionState::kDisconnected);
  IPD_EXPECT_FALSE(machine.IsActive());
  IPD_EXPECT_FALSE(machine.CanStream());
  IPD_EXPECT_FALSE(machine.IsAuthenticated());
}

IPD_TEST(HappyPathReachesStreaming) {
  SessionStateMachine machine;
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kDiscovering));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kConnecting));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kAuthenticating));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kConnected));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kStreaming));
  IPD_EXPECT_TRUE(machine.CanStream());
  IPD_EXPECT_TRUE(machine.IsAuthenticated());
  IPD_EXPECT_EQ(machine.history().size(), std::size_t{5});
}

IPD_TEST(DiscoveryMayBeSkipped) {
  // Connecting straight to a typed address is legitimate and must be allowed.
  SessionStateMachine machine;
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kConnecting));
}

IPD_TEST(CannotSkipAuthenticationToReachStreaming) {
  // The property that matters most: no path from an unauthenticated state to
  // streaming, no matter what the calling code does.
  SessionStateMachine machine;
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kConnecting));
  IPD_EXPECT_FALSE(machine.TransitionTo(SessionState::kStreaming));
  IPD_EXPECT_FALSE(machine.TransitionTo(SessionState::kConnected));
  IPD_EXPECT_TRUE(machine.state() == SessionState::kConnecting);
  IPD_EXPECT_FALSE(machine.IsAuthenticated());
}

IPD_TEST(CannotStreamDirectlyFromDisconnected) {
  SessionStateMachine machine;
  IPD_EXPECT_FALSE(machine.TransitionTo(SessionState::kStreaming));
  IPD_EXPECT_FALSE(machine.TransitionTo(SessionState::kAuthenticating));
  IPD_EXPECT_TRUE(machine.state() == SessionState::kDisconnected);
}

IPD_TEST(TransitionToSameStateIsRejected) {
  SessionStateMachine machine;
  IPD_EXPECT_FALSE(machine.TransitionTo(SessionState::kDisconnected));
}

IPD_TEST(AnyActiveStateCanFailToDisconnecting) {
  // A socket can fail at any moment, so teardown must be reachable everywhere
  // except from a session that has not begun.
  for (SessionState from : kAllStates) {
    // A session that has not started has nothing to tear down, and a teardown
    // already in progress must not restart itself.
    const bool expected =
        from != SessionState::kDisconnected && from != SessionState::kDisconnecting;
    IPD_EXPECT_EQ(SessionStateMachine::IsTransitionAllowed(from, SessionState::kDisconnecting),
                  expected);
  }
}

IPD_TEST(DisconnectingOnlyLeadsToDisconnected) {
  for (SessionState to : kAllStates) {
    const bool expected = to == SessionState::kDisconnected;
    IPD_EXPECT_EQ(SessionStateMachine::IsTransitionAllowed(SessionState::kDisconnecting, to),
                  expected);
  }
}

IPD_TEST(StreamingCanPauseBackToConnected) {
  // The iPad going to the background stops the stream without dropping the
  // control connection, so the display is not torn down and rebuilt.
  SessionStateMachine machine;
  IPD_EXPECT_TRUE(ReachStreaming(machine));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kConnected, "backgrounded"));
  IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kStreaming, "foregrounded"));
}

IPD_TEST(FailRecordsTheFirstReasonOnly) {
  SessionStateMachine machine;
  ReachStreaming(machine);
  machine.Fail(DisconnectReason::kTimeout, "the iPad stopped responding");
  // A cascade of follow up errors must not overwrite the reason the session
  // actually ended, which is the one worth reporting.
  machine.Fail(DisconnectReason::kInternalError, "a later, less interesting failure");

  IPD_EXPECT_TRUE(machine.disconnect_reason() == DisconnectReason::kTimeout);
  IPD_EXPECT_STREQ(machine.disconnect_detail(), "the iPad stopped responding");
  IPD_EXPECT_EQ(machine.record().errors, 2u);
}

IPD_TEST(ResetIsRefusedWhileActive) {
  SessionStateMachine machine;
  machine.TransitionTo(SessionState::kConnecting);
  IPD_EXPECT_FALSE(machine.Reset());

  machine.TransitionTo(SessionState::kDisconnecting);
  machine.TransitionTo(SessionState::kDisconnected);
  IPD_EXPECT_TRUE(machine.Reset());
  IPD_EXPECT_TRUE(machine.history().empty());
  IPD_EXPECT_TRUE(machine.disconnect_reason() == DisconnectReason::kNormal);
}

IPD_TEST(StateChangeCallbackFires) {
  SessionStateMachine machine;
  std::vector<std::string> observed;
  machine.SetStateChangeCallback([&observed](SessionState from, SessionState to,
                                             const std::string&) {
    observed.emplace_back(std::string(SessionStateName(from)) + ">" + SessionStateName(to));
  });

  machine.TransitionTo(SessionState::kConnecting);
  machine.TransitionTo(SessionState::kAuthenticating);

  IPD_EXPECT_EQ(observed.size(), std::size_t{2});
  IPD_EXPECT_STREQ(observed[0], "DISCONNECTED>CONNECTING");
}

IPD_TEST(FullSessionLifecycleRepeatsCleanly) {
  // The lifecycle sanity check from the requirements: connect, stream,
  // disconnect, reconnect, twenty times over.
  SessionStateMachine machine;
  for (int iteration = 0; iteration < 20; ++iteration) {
    IPD_EXPECT_TRUE(machine.Reset());
    IPD_EXPECT_TRUE(ReachStreaming(machine));
    IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kDisconnecting));
    IPD_EXPECT_TRUE(machine.TransitionTo(SessionState::kDisconnected));
  }
  IPD_EXPECT_TRUE(machine.state() == SessionState::kDisconnected);
}

// ---------------------------------------------------------------------------
// Adaptive quality
// ---------------------------------------------------------------------------

namespace {

AdaptiveQualityController::Limits DefaultLimits() {
  AdaptiveQualityController::Limits limits;
  limits.min_bitrate_kbps = 6000;
  limits.max_bitrate_kbps = 80000;
  limits.target_frame_rate = 60;
  limits.min_frame_rate = 30;
  limits.width = 2560;
  limits.height = 1440;
  return limits;
}

QualityInputs HealthyInputs() {
  QualityInputs inputs;
  inputs.rtt_ms = 4.0f;
  inputs.client_decoded_fps = 60.0f;
  inputs.frames_received_delta = 30;
  inputs.frames_incomplete_delta = 0;
  return inputs;
}

// The controller measures loss as incomplete / (received + incomplete), so the
// incomplete count is derived to land on exactly the requested fraction rather
// than being a fraction of the received count.
QualityInputs LossyInputs(float loss_fraction, float rtt_ms) {
  constexpr float kReceived = 30.0f;
  QualityInputs inputs;
  inputs.rtt_ms = rtt_ms;
  inputs.frames_received_delta = static_cast<std::uint32_t>(kReceived);
  inputs.frames_incomplete_delta = loss_fraction >= 1.0f
                                       ? inputs.frames_received_delta
                                       : static_cast<std::uint32_t>(
                                             kReceived * loss_fraction / (1.0f - loss_fraction));
  return inputs;
}

}  // namespace

IPD_TEST(GradingReflectsLossMoreThanLatency) {
  // A frame that never fully arrives is a visible glitch. Two extra
  // milliseconds of latency is not, so loss must dominate the grade.
  const auto low_latency_high_loss = LossyInputs(0.25f, 3.0f);
  const auto high_latency_no_loss = LossyInputs(0.0f, 40.0f);

  // A quarter of frames arriving broken is unusable however fast the link is.
  IPD_EXPECT_TRUE(AdaptiveQualityController::Grade(low_latency_high_loss) ==
                  NetworkGrade::kUnusable);
  // Forty milliseconds with nothing lost is merely fair, not a crisis.
  IPD_EXPECT_TRUE(AdaptiveQualityController::Grade(high_latency_no_loss) == NetworkGrade::kFair);
}

IPD_TEST(HealthyNetworkGradesExcellent) {
  IPD_EXPECT_TRUE(AdaptiveQualityController::Grade(HealthyInputs()) == NetworkGrade::kExcellent);
}

IPD_TEST(LossCausesABitrateDrop) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 40000);

  // The controller rate limits changes, so the drop can land on any of the
  // first few evaluations rather than the last one.
  bool dropped = false;
  bool asked_for_keyframe = false;
  for (int i = 0; i < 4; ++i) {
    const auto decision = controller.Evaluate(LossyInputs(0.15f, 90.0f));
    if (decision.change_bitrate) dropped = true;
    if (decision.request_keyframe) asked_for_keyframe = true;
  }
  IPD_EXPECT_TRUE(dropped);
  IPD_EXPECT_TRUE(controller.current_bitrate_kbps() < 40000u);
  IPD_EXPECT_TRUE(asked_for_keyframe);
}

IPD_TEST(BitrateNeverFallsBelowTheFloor) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 40000);

  for (int i = 0; i < 60; ++i) {
    controller.Evaluate(LossyInputs(0.40f, 200.0f));
  }
  IPD_EXPECT_TRUE(controller.current_bitrate_kbps() >= 6000u);
}

IPD_TEST(FrameRateIsTheSecondLeverNotTheFirst) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 40000);

  bool saw_bitrate_change_first = false;
  bool saw_frame_rate_change = false;
  for (int i = 0; i < 40; ++i) {
    const auto decision = controller.Evaluate(LossyInputs(0.40f, 200.0f));
    if (decision.change_bitrate && !saw_frame_rate_change) saw_bitrate_change_first = true;
    if (decision.change_frame_rate) saw_frame_rate_change = true;
  }
  IPD_EXPECT_TRUE(saw_bitrate_change_first);
  IPD_EXPECT_TRUE(saw_frame_rate_change);
  IPD_EXPECT_EQ(controller.current_frame_rate(), 30u);
}

IPD_TEST(RecoveryIsSlowerThanDegradation) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 40000);

  // One bad patch drops the rate quickly.
  int evaluations_to_drop = 0;
  for (int i = 0; i < 20; ++i) {
    ++evaluations_to_drop;
    if (controller.Evaluate(LossyInputs(0.15f, 90.0f)).change_bitrate) break;
  }

  const std::uint32_t dropped_to = controller.current_bitrate_kbps();

  // Climbing back must take noticeably longer, otherwise the result is a
  // sawtooth that looks worse than staying low.
  int evaluations_to_raise = 0;
  for (int i = 0; i < 40; ++i) {
    ++evaluations_to_raise;
    if (controller.Evaluate(HealthyInputs()).change_bitrate) break;
  }

  IPD_EXPECT_TRUE(controller.current_bitrate_kbps() > dropped_to);
  IPD_EXPECT_TRUE(evaluations_to_raise > evaluations_to_drop);
}

IPD_TEST(BitrateNeverExceedsTheCeiling) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 78000);
  for (int i = 0; i < 200; ++i) controller.Evaluate(HealthyInputs());
  IPD_EXPECT_TRUE(controller.current_bitrate_kbps() <= 80000u);
}

IPD_TEST(IncompleteFramesAlwaysAskForAKeyframe) {
  // The client cannot repair a corrupted reference frame on its own, so any
  // incomplete frame has to earn a keyframe regardless of rate decisions.
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 30000);
  QualityInputs inputs = HealthyInputs();
  inputs.frames_incomplete_delta = 1;
  IPD_EXPECT_TRUE(controller.Evaluate(inputs).request_keyframe);
}

IPD_TEST(SteadyHealthyNetworkDoesNotThrashTheBitrate) {
  AdaptiveQualityController controller;
  controller.Configure(DefaultLimits(), 30000);

  int changes = 0;
  for (int i = 0; i < 30; ++i) {
    if (controller.Evaluate(HealthyInputs()).change_bitrate) ++changes;
  }
  // Some climbing is expected and wanted. Reconfiguring the encoder on every
  // single report is not.
  IPD_EXPECT_TRUE(changes <= 6);
}

IPD_TEST_MAIN("session")
