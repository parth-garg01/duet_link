// Media channel packet format.
//
// Encoded frames travel over UDP. A frame larger than one datagram is split
// into fragments that each carry enough context to be reassembled or discarded
// on their own, because UDP gives no ordering and no delivery guarantee.
//
// Fixed 32 byte header:
//
//   offset  size  field
//   0       4     magic (IPDV)
//   4       2     version
//   6       2     type
//   8       4     media_token   issued at authentication
//   12      4     frame_id      monotonic per session
//   16      8     capture_us    host monotonic clock at capture
//   24      2     fragment_index
//   26      2     fragment_count
//   28      2     payload_length
//   30      1     flags
//   31      1     reserved
#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include "ipd/protocol/version.h"

namespace ipd::protocol {

enum class MediaType : std::uint16_t {
  kInvalid = 0,
  kVideoFragment = 1,
  kInputEvent = 2,
  kFeedback = 3,  // client to server loss and pacing feedback
};

enum MediaFlags : std::uint8_t {
  kFlagNone = 0,
  kFlagKeyframe = 1 << 0,
  kFlagFrameStart = 1 << 1,
  kFlagFrameEnd = 1 << 2,
  kFlagParameterSets = 1 << 3,  // fragment carries SPS and PPS
};

inline constexpr std::size_t kMediaHeaderBytes = 32;

struct MediaHeader {
  std::uint32_t magic = kMediaMagic;
  std::uint16_t version = kProtocolVersion;
  MediaType type = MediaType::kInvalid;
  std::uint32_t media_token = 0;
  std::uint32_t frame_id = 0;
  std::uint64_t capture_us = 0;
  std::uint16_t fragment_index = 0;
  std::uint16_t fragment_count = 0;
  std::uint16_t payload_length = 0;
  std::uint8_t flags = kFlagNone;

  void Encode(std::uint8_t* dst) const;  // writes exactly kMediaHeaderBytes

  // Validates magic, version, type, fragment bounds and payload length against
  // the actual datagram size. Returns false for anything inconsistent so a
  // malformed datagram is dropped before it can drive an allocation.
  static bool Decode(const std::uint8_t* data, std::size_t len, MediaHeader& out);
};

// Splits an encoded frame into datagrams that fit inside the MTU budget.
// Each returned buffer is a complete datagram: header followed by payload.
std::vector<std::vector<std::uint8_t>> FragmentFrame(std::uint32_t media_token,
                                                     std::uint32_t frame_id,
                                                     std::uint64_t capture_us,
                                                     bool keyframe,
                                                     bool has_parameter_sets,
                                                     const std::uint8_t* data,
                                                     std::size_t len);

// Rebuilds frames from datagrams that may arrive out of order, duplicated, or
// not at all.
//
// The reassembler holds a small, bounded window of partial frames. Anything
// older than the window is abandoned rather than waited for, because a stale
// frame is worth less than the latency it would cost to wait for it.
class FrameReassembler {
 public:
  struct CompletedFrame {
    std::uint32_t frame_id = 0;
    std::uint64_t capture_us = 0;
    bool keyframe = false;
    std::vector<std::uint8_t> data;
  };

  struct Stats {
    std::uint64_t frames_completed = 0;
    std::uint64_t frames_abandoned = 0;  // gave up before all fragments arrived
    std::uint64_t fragments_received = 0;
    std::uint64_t fragments_duplicate = 0;
    std::uint64_t fragments_rejected = 0;  // failed validation
    std::uint64_t frames_out_of_order = 0;
  };

  explicit FrameReassembler(std::size_t window_frames = 4)
      : window_frames_(window_frames == 0 ? 1 : window_frames) {}

  // Feeds one datagram. Returns true and fills out when a frame is complete.
  bool Push(const std::uint8_t* datagram, std::size_t len, std::uint32_t expected_token,
            CompletedFrame& out);

  void Reset();

  const Stats& stats() const { return stats_; }
  std::size_t pending_frames() const { return pending_.size(); }
  std::uint32_t last_completed_frame_id() const { return last_completed_frame_id_; }

 private:
  struct Partial {
    std::uint64_t capture_us = 0;
    bool keyframe = false;
    std::uint16_t fragment_count = 0;
    std::uint16_t fragments_present = 0;
    std::vector<std::vector<std::uint8_t>> fragments;
  };

  void EvictOldFrames(std::uint32_t newest_frame_id);

  std::size_t window_frames_;
  std::map<std::uint32_t, Partial> pending_;
  std::uint32_t last_completed_frame_id_ = 0;
  bool have_completed_ = false;
  Stats stats_;
};

}  // namespace ipd::protocol
