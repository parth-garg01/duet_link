#include "ipd/transport/media_sender.h"

#include "ipd/common/log.h"
#include "ipd/common/time.h"
#include "ipd/protocol/buffer.h"

namespace ipd::transport {
namespace {

constexpr const char* kSubsystem = "media-tx";

// Large enough to absorb a keyframe burst without the kernel dropping writes,
// small enough that a backlog cannot build into a latency problem.
constexpr int kSendBufferBytes = 4 * 1024 * 1024;

}  // namespace

MediaSender::MediaSender() = default;

MediaSender::~MediaSender() { Close(); }

bool MediaSender::Open(std::uint16_t local_port) {
  if (!socket_.Bind(local_port)) return false;
  if (!socket_.SetSendBufferSize(kSendBufferBytes)) {
    IPD_WARN(kSubsystem, "could not enlarge the send buffer; keyframe bursts may be dropped");
  }
  socket_.SetReceiveBufferSize(256 * 1024);
  IPD_INFO(kSubsystem, "media socket bound port=%u", socket_.local_port());
  return true;
}

void MediaSender::SetDestination(const Endpoint& destination, std::uint32_t media_token) {
  destination_ = destination;
  media_token_.store(media_token);
  has_destination_.store(true);
  last_send_us_ = 0;
  IPD_INFO(kSubsystem, "media destination set peer=%s", destination.ToString().c_str());
}

void MediaSender::ClearDestination() {
  has_destination_.store(false);
  media_token_.store(0);
}

void MediaSender::SetPacingRate(std::uint64_t bytes_per_second) {
  pacing_bytes_per_second_.store(bytes_per_second);
}

void MediaSender::PaceBeforeSend(std::size_t datagram_bytes) {
  const std::uint64_t rate = pacing_bytes_per_second_.load();
  if (rate == 0) return;

  const std::uint64_t now = ipd::common::NowMicros();
  if (last_send_us_ == 0) {
    last_send_us_ = now;
    return;
  }

  // How long this datagram is allowed to take at the target rate.
  const std::uint64_t budget_us = (static_cast<std::uint64_t>(datagram_bytes) * 1000000ull) / rate;
  const std::uint64_t elapsed = now - last_send_us_;

  if (elapsed < budget_us) {
    const std::uint64_t deficit = budget_us - elapsed;
    // Sleeping for a few microseconds costs more in scheduler overhead than it
    // saves, so small deficits are accumulated and paid off in one go.
    pacing_credit_us_ += deficit;
    if (pacing_credit_us_ >= 500) {
      ipd::common::SleepMicros(pacing_credit_us_);
      pacing_credit_us_ = 0;
    }
  } else {
    pacing_credit_us_ = 0;
  }
  last_send_us_ = ipd::common::NowMicros();
}

bool MediaSender::SendFrame(std::uint32_t frame_id, std::uint64_t capture_us, bool keyframe,
                            bool has_parameter_sets, const std::uint8_t* data, std::size_t len) {
  if (!has_destination_.load() || !socket_.valid()) return false;
  if (data == nullptr || len == 0) return false;

  const auto datagrams = protocol::FragmentFrame(media_token_.load(), frame_id, capture_us,
                                                 keyframe, has_parameter_sets, data, len);
  if (datagrams.empty()) {
    IPD_ERROR(kSubsystem, "frame %u is too large to fragment bytes=%zu", frame_id, len);
    frames_dropped_.fetch_add(1);
    return false;
  }

  bool all_sent = true;
  for (const auto& datagram : datagrams) {
    PaceBeforeSend(datagram.size());
    const int sent = socket_.SendTo(datagram.data(), datagram.size(), destination_);
    if (sent != static_cast<int>(datagram.size())) {
      send_failures_.fetch_add(1);
      all_sent = false;
      // One failed datagram does not justify abandoning the rest of the frame.
      // The receiver will either reassemble what arrives or drop the frame.
      continue;
    }
    datagrams_sent_.fetch_add(1);
    bytes_sent_.fetch_add(datagram.size());
  }

  throughput_.Add(ipd::common::NowMicros(), len);
  frames_sent_.fetch_add(1);
  if (!all_sent) {
    IPD_DEBUG(kSubsystem, "frame %u sent with losses fragments=%zu", frame_id, datagrams.size());
  }
  return all_sent;
}

void MediaSender::Close() {
  has_destination_.store(false);
  socket_.Close();
}

MediaSenderStats MediaSender::stats() const {
  MediaSenderStats s;
  s.frames_sent = frames_sent_.load();
  s.datagrams_sent = datagrams_sent_.load();
  s.bytes_sent = bytes_sent_.load();
  s.send_failures = send_failures_.load();
  s.frames_dropped_socket_full = frames_dropped_.load();
  s.megabits_per_second = throughput_.megabits_per_second();
  return s;
}

void EncodeMediaFeedback(const MediaFeedback& feedback, std::vector<std::uint8_t>& out) {
  protocol::ByteWriter w(out);
  w.U32(feedback.last_frame_id);
  w.U32(feedback.frames_received);
  w.U32(feedback.frames_incomplete);
  w.U32(feedback.packets_lost);
  w.U32(feedback.jitter_us);
  w.U64(feedback.client_time_us);
}

bool DecodeMediaFeedback(const std::uint8_t* payload, std::size_t len, MediaFeedback& out) {
  protocol::ByteReader r(payload, len);
  out.last_frame_id = r.U32();
  out.frames_received = r.U32();
  out.frames_incomplete = r.U32();
  out.packets_lost = r.U32();
  out.jitter_us = r.U32();
  out.client_time_us = r.U64();
  return r.ok();
}

}  // namespace ipd::transport
