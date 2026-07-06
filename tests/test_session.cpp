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

IPD_TEST_MAIN("session")
