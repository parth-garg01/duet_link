// Framed control message channel over TCP.
//
// TCP is a byte stream, so a message boundary only exists because the protocol
// defines one. This class owns that boundary: it accumulates bytes until a full
// header plus payload is present, then hands the caller exactly one message.
//
// Every limit is enforced here rather than in the session logic above, so a
// hostile or broken peer cannot reach the state machine at all.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipd/protocol/messages.h"
#include "ipd/transport/socket.h"

namespace ipd::transport {

struct ControlMessage {
  protocol::ControlHeader header;
  std::vector<std::uint8_t> payload;

  // Convenience reader positioned at the start of the payload.
  protocol::ByteReader reader() const {
    return protocol::ByteReader(payload.data(), payload.size());
  }
};

enum class ChannelError {
  kNone,
  kPeerClosed,
  kSocketError,
  kMalformedMessage,
  kMessageTooLarge,
  kTimeout,
  kLocalShutdown,
};

const char* ChannelErrorName(ChannelError error);

// A message oriented view of one accepted TCP connection.
//
// Receive is blocking with a timeout so the owning thread stays responsive to
// shutdown. Sends are serialized by a mutex so any thread may send.
class ControlChannel {
 public:
  explicit ControlChannel(TcpSocket socket);
  ~ControlChannel();

  ControlChannel(const ControlChannel&) = delete;
  ControlChannel& operator=(const ControlChannel&) = delete;

  // Blocks until a whole message arrives, the timeout expires, or the channel
  // fails. On timeout it returns false with error set to kTimeout, which the
  // caller should treat as normal idling rather than as a fault.
  bool Receive(ControlMessage& out, std::uint32_t timeout_ms, ChannelError& error);

  bool Send(protocol::ControlType type, const std::vector<std::uint8_t>& payload);

  // Sends a message whose payload object knows how to encode itself.
  template <typename Message>
  bool SendMessage(protocol::ControlType type, const Message& message) {
    std::vector<std::uint8_t> payload;
    message.Encode(payload);
    return Send(type, payload);
  }

  // Sends a message that carries no payload, such as START_STREAM.
  bool SendEmpty(protocol::ControlType type) { return Send(type, {}); }

  void Close();
  bool connected() const { return connected_.load(); }
  Endpoint peer() const { return peer_; }

  std::uint64_t messages_sent() const { return messages_sent_.load(); }
  std::uint64_t messages_received() const { return messages_received_.load(); }
  std::uint64_t bytes_sent() const { return bytes_sent_.load(); }
  std::uint64_t bytes_received() const { return bytes_received_.load(); }

 private:
  // Pulls at least one more chunk from the socket into the receive buffer.
  bool FillBuffer(std::uint32_t timeout_ms, ChannelError& error);

  TcpSocket socket_;
  Endpoint peer_;
  std::mutex send_mutex_;
  std::vector<std::uint8_t> receive_buffer_;
  std::size_t receive_offset_ = 0;
  std::atomic<bool> connected_{true};
  std::atomic<std::uint32_t> send_sequence_{0};
  std::atomic<std::uint64_t> messages_sent_{0};
  std::atomic<std::uint64_t> messages_received_{0};
  std::atomic<std::uint64_t> bytes_sent_{0};
  std::atomic<std::uint64_t> bytes_received_{0};
};

}  // namespace ipd::transport
