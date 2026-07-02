// Encoded frame transport over UDP.
//
// Video does not want retransmission. By the time a lost packet could be resent
// the frame it belongs to is already stale, and the next keyframe fixes the
// picture faster than a repair would. So this channel is deliberately
// unreliable: it fragments, it paces, and it reports loss, but it never resends.
//
// Pacing matters more than it looks. Emitting a 1.5 MB keyframe as a single
// burst of a thousand datagrams overruns the socket send buffer and the Wi-Fi
// queue, and the loss that follows costs more than the microseconds saved.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "ipd/common/metrics.h"
#include "ipd/protocol/media_packet.h"
#include "ipd/transport/socket.h"

namespace ipd::transport {

struct MediaSenderStats {
  std::uint64_t frames_sent = 0;
  std::uint64_t datagrams_sent = 0;
  std::uint64_t bytes_sent = 0;
  std::uint64_t send_failures = 0;
  std::uint64_t frames_dropped_socket_full = 0;
  double megabits_per_second = 0.0;
};

class MediaSender {
 public:
  MediaSender();
  ~MediaSender();

  // Binds the local media socket. Port 0 lets the system choose.
  bool Open(std::uint16_t local_port);

  // Sets where frames go and which token they carry. Called once the client has
  // authenticated and reported the port it is listening on.
  void SetDestination(const Endpoint& destination, std::uint32_t media_token);
  void ClearDestination();

  // Fragments and sends one encoded frame. Returns false when the frame could
  // not be fully written to the socket.
  bool SendFrame(std::uint32_t frame_id, std::uint64_t capture_us, bool keyframe,
                 bool has_parameter_sets, const std::uint8_t* data, std::size_t len);

  void Close();

  // Bytes per second the pacer will not exceed. Zero disables pacing.
  void SetPacingRate(std::uint64_t bytes_per_second);

  MediaSenderStats stats() const;
  bool has_destination() const { return has_destination_.load(); }
  std::uint16_t local_port() const { return socket_.local_port(); }

 private:
  void PaceBeforeSend(std::size_t datagram_bytes);

  UdpSocket socket_;
  Endpoint destination_;
  std::atomic<bool> has_destination_{false};
  std::atomic<std::uint32_t> media_token_{0};

  std::atomic<std::uint64_t> pacing_bytes_per_second_{0};
  std::uint64_t pacing_credit_us_ = 0;
  std::uint64_t last_send_us_ = 0;

  std::atomic<std::uint64_t> frames_sent_{0};
  std::atomic<std::uint64_t> datagrams_sent_{0};
  std::atomic<std::uint64_t> bytes_sent_{0};
  std::atomic<std::uint64_t> send_failures_{0};
  std::atomic<std::uint64_t> frames_dropped_{0};
  ipd::common::ThroughputCounter throughput_;
};

// Receives the client's loss and pacing feedback on the media socket.
//
// The feedback datagram is small and arrives a few times per second. It is the
// only inbound traffic on this socket, so anything else is discarded.
struct MediaFeedback {
  std::uint32_t last_frame_id = 0;
  std::uint32_t frames_received = 0;
  std::uint32_t frames_incomplete = 0;
  std::uint32_t packets_lost = 0;
  std::uint32_t jitter_us = 0;
  std::uint64_t client_time_us = 0;
};

// Encodes and decodes the feedback payload that follows a media header of type
// kFeedback. Kept beside the sender so both ends share one definition.
void EncodeMediaFeedback(const MediaFeedback& feedback, std::vector<std::uint8_t>& out);
bool DecodeMediaFeedback(const std::uint8_t* payload, std::size_t len, MediaFeedback& out);

}  // namespace ipd::transport
