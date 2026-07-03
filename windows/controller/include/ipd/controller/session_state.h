// Session state machine.
//
// The state graph from the requirements, with the transitions made explicit so
// an illegal one is a caught error rather than a subtle bug:
//
//   DISCONNECTED -> DISCOVERING -> CONNECTING -> AUTHENTICATING -> CONNECTED
//                                                                     |
//                                                                     v
//   DISCONNECTED <- DISCONNECTING <------------------------------- STREAMING
//
// Anything can fall back to DISCONNECTING, because a socket can fail at any
// point. Nothing may skip forward: a session cannot reach STREAMING without
// having authenticated, and the machine is what guarantees that rather than
// the calling code remembering to check.
//
// This class holds no sockets, no threads and no Windows types, which is what
// makes it directly testable.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "ipd/protocol/messages.h"

namespace ipd::controller {

enum class SessionState {
  kDisconnected = 0,
  kDiscovering,
  kConnecting,
  kAuthenticating,
  kConnected,
  kStreaming,
  kDisconnecting,
};

const char* SessionStateName(SessionState state);

// A record of one session, written to the log when the session ends. This is
// what a support conversation starts from.
struct SessionRecord {
  std::string session_id;
  std::string device_id;
  std::string device_name;
  std::uint64_t started_unix = 0;
  std::uint64_t ended_unix = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t refresh_hz = 0;
  protocol::CodecId codec = protocol::CodecId::kNone;
  std::uint32_t bitrate_kbps = 0;
  std::uint64_t frames_streamed = 0;
  std::uint64_t frames_dropped = 0;
  double average_fps = 0.0;
  double average_latency_ms = 0.0;
  std::uint32_t errors = 0;
  protocol::DisconnectReason disconnect_reason = protocol::DisconnectReason::kNormal;
  std::string disconnect_detail;
};

class SessionStateMachine {
 public:
  using StateChangeCallback =
      std::function<void(SessionState from, SessionState to, const std::string& reason)>;

  SessionStateMachine() = default;

  // Returns false and changes nothing when the transition is not allowed.
  bool TransitionTo(SessionState next, const std::string& reason = "");

  // Moves towards DISCONNECTING from any state. Always legal, because a failure
  // can happen at any point.
  void Fail(protocol::DisconnectReason reason, const std::string& detail);

  SessionState state() const;
  bool IsActive() const;      // anything other than DISCONNECTED
  bool CanStream() const;     // CONNECTED or STREAMING
  bool IsAuthenticated() const;

  static bool IsTransitionAllowed(SessionState from, SessionState to);

  void SetStateChangeCallback(StateChangeCallback callback);

  // Reset for a new session. Only legal from DISCONNECTED, so a half torn down
  // session cannot be silently reused.
  bool Reset();

  SessionRecord& record() { return record_; }
  const SessionRecord& record() const { return record_; }

  protocol::DisconnectReason disconnect_reason() const;
  std::string disconnect_detail() const;

  // Every transition this session made, for the log and for tests.
  std::vector<std::string> history() const;

 private:
  mutable std::mutex mutex_;
  SessionState state_ = SessionState::kDisconnected;
  protocol::DisconnectReason disconnect_reason_ = protocol::DisconnectReason::kNormal;
  std::string disconnect_detail_;
  StateChangeCallback callback_;
  SessionRecord record_;
  std::vector<std::string> history_;
};

}  // namespace ipd::controller
