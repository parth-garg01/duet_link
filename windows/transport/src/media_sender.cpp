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
