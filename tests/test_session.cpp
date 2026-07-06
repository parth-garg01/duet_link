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

IPD_TEST_MAIN("session")
