#include "ipd/controller/session_state.h"

#include "ipd/common/log.h"

namespace ipd::controller {
namespace {
constexpr const char* kSubsystem = "session";
}

const char* SessionStateName(SessionState state) {
  switch (state) {
    case SessionState::kDisconnected: return "DISCONNECTED";
    case SessionState::kDiscovering: return "DISCOVERING";
    case SessionState::kConnecting: return "CONNECTING";
    case SessionState::kAuthenticating: return "AUTHENTICATING";
    case SessionState::kConnected: return "CONNECTED";
    case SessionState::kStreaming: return "STREAMING";
    case SessionState::kDisconnecting: return "DISCONNECTING";
  }
  return "UNKNOWN";
}

bool SessionStateMachine::IsTransitionAllowed(SessionState from, SessionState to) {
  if (from == to) return false;

  // Failure can happen at any point, so tearing down is always legal from an
  // active state.
  if (to == SessionState::kDisconnecting) return from != SessionState::kDisconnected;

  // The teardown path only ever ends at DISCONNECTED. It never resumes.
  if (from == SessionState::kDisconnecting) return to == SessionState::kDisconnected;

  switch (from) {
    case SessionState::kDisconnected:
      // Discovery is skippable when the user typed the host address, so a
      // direct move to CONNECTING is legitimate.
      return to == SessionState::kDiscovering || to == SessionState::kConnecting;

    case SessionState::kDiscovering:
      return to == SessionState::kConnecting;

    case SessionState::kConnecting:
      return to == SessionState::kAuthenticating;

    case SessionState::kAuthenticating:
      return to == SessionState::kConnected;

    case SessionState::kConnected:
      return to == SessionState::kStreaming;

    case SessionState::kStreaming:
      // Streaming can be stopped without dropping the control connection, which
      // is what happens when the iPad app goes to the background.
      return to == SessionState::kConnected;

    case SessionState::kDisconnecting:
      return false;  // handled above
  }
  return false;
}

bool SessionStateMachine::TransitionTo(SessionState next, const std::string& reason) {
  StateChangeCallback callback;
  SessionState previous;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!IsTransitionAllowed(state_, next)) {
      IPD_WARN(kSubsystem, "refused transition %s to %s reason=%s", SessionStateName(state_),
               SessionStateName(next), reason.empty() ? "-" : reason.c_str());
      return false;
    }
    previous = state_;
    state_ = next;
    history_.emplace_back(std::string(SessionStateName(previous)) + " -> " +
                          SessionStateName(next) + (reason.empty() ? "" : " (" + reason + ")"));
    callback = callback_;
  }

  IPD_INFO(kSubsystem, "%s -> %s%s%s", SessionStateName(previous), SessionStateName(next),
           reason.empty() ? "" : " reason=", reason.c_str());

  // The callback runs outside the lock. Calling into the controller while
  // holding this mutex is how a deadlock gets built.
  if (callback) callback(previous, next, reason);
  return true;
}

void SessionStateMachine::Fail(protocol::DisconnectReason reason, const std::string& detail) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // The first failure is the interesting one. A later cascade of errors
    // should not overwrite the reason the session actually ended.
    if (disconnect_reason_ == protocol::DisconnectReason::kNormal) {
      disconnect_reason_ = reason;
      disconnect_detail_ = detail;
      record_.disconnect_reason = reason;
      record_.disconnect_detail = detail;
    }
    ++record_.errors;
  }

  IPD_WARN(kSubsystem, "session failing reason=%s detail=%s",
           protocol::DisconnectReasonName(reason), detail.c_str());
  TransitionTo(SessionState::kDisconnecting, protocol::DisconnectReasonName(reason));
}

SessionState SessionStateMachine::state() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return state_;
}

bool SessionStateMachine::IsActive() const {
  return state() != SessionState::kDisconnected;
}

bool SessionStateMachine::CanStream() const {
  const SessionState current = state();
  return current == SessionState::kConnected || current == SessionState::kStreaming;
}

bool SessionStateMachine::IsAuthenticated() const {
  const SessionState current = state();
  return current == SessionState::kConnected || current == SessionState::kStreaming ||
         current == SessionState::kDisconnecting;
}

void SessionStateMachine::SetStateChangeCallback(StateChangeCallback callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  callback_ = std::move(callback);
}

bool SessionStateMachine::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != SessionState::kDisconnected) {
    IPD_WARN(kSubsystem, "refusing to reset while the session is %s", SessionStateName(state_));
    return false;
  }
  disconnect_reason_ = protocol::DisconnectReason::kNormal;
  disconnect_detail_.clear();
  record_ = SessionRecord();
  history_.clear();
  return true;
}

protocol::DisconnectReason SessionStateMachine::disconnect_reason() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return disconnect_reason_;
}

std::string SessionStateMachine::disconnect_detail() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return disconnect_detail_;
}

std::vector<std::string> SessionStateMachine::history() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return history_;
}

}  // namespace ipd::controller
