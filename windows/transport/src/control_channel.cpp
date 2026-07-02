#include "ipd/transport/control_channel.h"

#include <algorithm>
#include <cstring>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::transport {
namespace {

constexpr const char* kSubsystem = "control";
constexpr std::size_t kReadChunkBytes = 8192;

// The receive buffer is compacted rather than grown without limit. Its ceiling
// is one maximum sized message plus one header, which is all that can ever be
// legitimately in flight before a message becomes deliverable.
constexpr std::size_t kMaxBufferBytes =
    protocol::kMaxControlPayloadBytes + protocol::kControlHeaderBytes + kReadChunkBytes;

}  // namespace

const char* ChannelErrorName(ChannelError error) {
  switch (error) {
    case ChannelError::kNone: return "none";
    case ChannelError::kPeerClosed: return "peer closed the connection";
    case ChannelError::kSocketError: return "socket error";
    case ChannelError::kMalformedMessage: return "malformed message";
    case ChannelError::kMessageTooLarge: return "message too large";
    case ChannelError::kTimeout: return "timeout";
    case ChannelError::kLocalShutdown: return "closed locally";
  }
  return "unknown";
}

ControlChannel::ControlChannel(TcpSocket socket) : socket_(std::move(socket)) {
  peer_ = socket_.peer();
  socket_.SetNoDelay(true);
  socket_.SetKeepAlive(true);
  receive_buffer_.reserve(kReadChunkBytes * 2);
}

ControlChannel::~ControlChannel() { Close(); }

void ControlChannel::Close() {
  if (!connected_.exchange(false)) return;
  socket_.Close();
}
