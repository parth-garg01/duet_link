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

bool ControlChannel::Send(protocol::ControlType type, const std::vector<std::uint8_t>& payload) {
  if (!connected_.load()) return false;
  if (payload.size() > protocol::kMaxControlPayloadBytes) {
    // Refusing to send is correct: the peer would reject it anyway, and a
    // silent truncation would desynchronize the stream.
    IPD_ERROR(kSubsystem, "refusing to send an oversized %s message bytes=%zu",
              protocol::ControlTypeName(type), payload.size());
    return false;
  }

  const std::uint32_t sequence = send_sequence_.fetch_add(1);
  const auto frame = protocol::BuildControlFrame(type, sequence, payload);

  std::lock_guard<std::mutex> lock(send_mutex_);
  if (!socket_.SendAll(frame.data(), frame.size())) {
    IPD_WARN(kSubsystem, "send failed type=%s peer=%s error=%s",
             protocol::ControlTypeName(type), peer_.ToString().c_str(),
             SocketSubsystem::LastErrorText().c_str());
    connected_.store(false);
    return false;
  }

  messages_sent_.fetch_add(1);
  bytes_sent_.fetch_add(frame.size());
  IPD_TRACE(kSubsystem, "sent type=%s seq=%u bytes=%zu", protocol::ControlTypeName(type), sequence,
            frame.size());
  return true;
}

bool ControlChannel::FillBuffer(std::uint32_t timeout_ms, ChannelError& error) {
  socket_.SetReceiveTimeout(timeout_ms);

  const std::size_t old_size = receive_buffer_.size();
  if (old_size + kReadChunkBytes > kMaxBufferBytes) {
    // Cannot happen with a well formed peer, since a complete message would
    // have been consumed long before this point.
    error = ChannelError::kMessageTooLarge;
    return false;
  }

  receive_buffer_.resize(old_size + kReadChunkBytes);
  const int received = socket_.Receive(receive_buffer_.data() + old_size, kReadChunkBytes);
  if (received > 0) {
    receive_buffer_.resize(old_size + static_cast<std::size_t>(received));
    bytes_received_.fetch_add(static_cast<std::uint64_t>(received));
    return true;
  }

  receive_buffer_.resize(old_size);
  if (received == 0) {
    error = ChannelError::kPeerClosed;
    connected_.store(false);
    return false;
  }

#if defined(_WIN32)
  const int code = SocketSubsystem::LastError();
  if (code == WSAETIMEDOUT) {
    error = ChannelError::kTimeout;
    return false;
  }
#endif
  error = ChannelError::kSocketError;
  connected_.store(false);
  return false;
}
