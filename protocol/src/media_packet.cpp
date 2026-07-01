#include "ipd/protocol/media_packet.h"

#include <cstring>

namespace ipd::protocol {
namespace {

void PutU16(std::uint8_t* p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

void PutU32(std::uint8_t* p, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF);
}

void PutU64(std::uint8_t* p, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF);
}

std::uint16_t GetU16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0]) | static_cast<std::uint16_t>(p[1] << 8);
}

std::uint32_t GetU32(const std::uint8_t* p) {
  std::uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[i]) << (i * 8);
  return v;
}

std::uint64_t GetU64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (i * 8);
  return v;
}

// Frame ids wrap. Comparing them as plain integers would treat the wrap as a
// jump backwards by four billion, so compare the signed difference instead.
bool IsNewer(std::uint32_t a, std::uint32_t b) {
  return static_cast<std::int32_t>(a - b) > 0;
}

}  // namespace

void MediaHeader::Encode(std::uint8_t* dst) const {
  PutU32(dst + 0, magic);
  PutU16(dst + 4, version);
  PutU16(dst + 6, static_cast<std::uint16_t>(type));
  PutU32(dst + 8, media_token);
  PutU32(dst + 12, frame_id);
  PutU64(dst + 16, capture_us);
  PutU16(dst + 24, fragment_index);
  PutU16(dst + 26, fragment_count);
  PutU16(dst + 28, payload_length);
  dst[30] = flags;
  dst[31] = 0;
}

bool MediaHeader::Decode(const std::uint8_t* data, std::size_t len, MediaHeader& out) {
  if (data == nullptr || len < kMediaHeaderBytes) return false;

  out.magic = GetU32(data + 0);
  if (out.magic != kMediaMagic) return false;

  out.version = GetU16(data + 4);
  if (out.version < kMinimumSupportedVersion || out.version > kProtocolVersion) return false;

  const std::uint16_t raw_type = GetU16(data + 6);
  if (raw_type == 0 || raw_type > static_cast<std::uint16_t>(MediaType::kFeedback)) return false;
  out.type = static_cast<MediaType>(raw_type);

  out.media_token = GetU32(data + 8);
  out.frame_id = GetU32(data + 12);
  out.capture_us = GetU64(data + 16);
  out.fragment_index = GetU16(data + 24);
  out.fragment_count = GetU16(data + 26);
  out.payload_length = GetU16(data + 28);
  out.flags = data[30];

  if (out.fragment_count == 0) return false;
  if (out.fragment_count > kMaxFragmentsPerFrame) return false;
  if (out.fragment_index >= out.fragment_count) return false;
  if (out.payload_length > kMaxMediaPayloadBytes) return false;
  // The declared payload must match what actually arrived. Trusting the field
  // over the datagram length is exactly how a reader walks off the end.
  if (len != kMediaHeaderBytes + out.payload_length) return false;

  return true;
}

std::vector<std::vector<std::uint8_t>> FragmentFrame(std::uint32_t media_token,
                                                     std::uint32_t frame_id,
                                                     std::uint64_t capture_us, bool keyframe,
                                                     bool has_parameter_sets,
                                                     const std::uint8_t* data, std::size_t len) {
  std::vector<std::vector<std::uint8_t>> out;
  if (len == 0 || data == nullptr) return out;

  const std::size_t chunk = kMaxMediaPayloadBytes;
  const std::size_t count = (len + chunk - 1) / chunk;
  if (count > kMaxFragmentsPerFrame) return out;  // frame too large to send

  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t offset = i * chunk;
    const std::size_t this_len = (len - offset < chunk) ? (len - offset) : chunk;

    MediaHeader h;
    h.type = MediaType::kVideoFragment;
    h.media_token = media_token;
    h.frame_id = frame_id;
    h.capture_us = capture_us;
    h.fragment_index = static_cast<std::uint16_t>(i);
    h.fragment_count = static_cast<std::uint16_t>(count);
    h.payload_length = static_cast<std::uint16_t>(this_len);
    h.flags = kFlagNone;
    if (keyframe) h.flags |= kFlagKeyframe;
    if (i == 0) h.flags |= kFlagFrameStart;
    if (i + 1 == count) h.flags |= kFlagFrameEnd;
    if (has_parameter_sets && i == 0) h.flags |= kFlagParameterSets;

    std::vector<std::uint8_t> datagram(kMediaHeaderBytes + this_len);
    h.Encode(datagram.data());
    std::memcpy(datagram.data() + kMediaHeaderBytes, data + offset, this_len);
    out.push_back(std::move(datagram));
  }
  return out;
}

// ---------------------------------------------------------------------------
// FrameReassembler
// ---------------------------------------------------------------------------

void FrameReassembler::Reset() {
  pending_.clear();
  last_completed_frame_id_ = 0;
  have_completed_ = false;
}

void FrameReassembler::EvictOldFrames(std::uint32_t newest_frame_id) {
  // Drop partials that fell out of the window. Waiting longer for them would
  // only add latency, and the decoder cannot use a frame that arrives after the
  // ones that follow it have already been shown.
  while (pending_.size() > window_frames_) {
    auto oldest = pending_.begin();
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
      if (IsNewer(oldest->first, it->first)) oldest = it;
    }
    if (oldest->first == newest_frame_id) break;
    pending_.erase(oldest);
    ++stats_.frames_abandoned;
  }
}

bool FrameReassembler::Push(const std::uint8_t* datagram, std::size_t len,
                            std::uint32_t expected_token, CompletedFrame& out) {
  MediaHeader h;
  if (!MediaHeader::Decode(datagram, len, h)) {
    ++stats_.fragments_rejected;
    return false;
  }
  if (h.type != MediaType::kVideoFragment) {
    ++stats_.fragments_rejected;
    return false;
  }
  // A datagram without the session token is either stale traffic from a
  // previous session or another host on the LAN. Either way it is not ours.
  if (h.media_token != expected_token) {
    ++stats_.fragments_rejected;
    return false;
  }
  // Already delivered this frame, so late fragments for it are pure noise.
  if (have_completed_ && !IsNewer(h.frame_id, last_completed_frame_id_)) {
    ++stats_.fragments_duplicate;
    return false;
  }

  ++stats_.fragments_received;

  auto it = pending_.find(h.frame_id);
  if (it == pending_.end()) {
    Partial p;
    p.capture_us = h.capture_us;
    p.keyframe = (h.flags & kFlagKeyframe) != 0;
    p.fragment_count = h.fragment_count;
    p.fragments.resize(h.fragment_count);
    it = pending_.emplace(h.frame_id, std::move(p)).first;
    if (have_completed_ && !pending_.empty()) {
      // Anything arriving before the newest pending frame is late.
      for (const auto& kv : pending_) {
        if (IsNewer(kv.first, h.frame_id)) {
          ++stats_.frames_out_of_order;
          break;
        }
      }
    }
  }

  Partial& p = it->second;
  // A peer that changes its mind about the fragment count mid frame is either
  // buggy or hostile. Drop the whole frame rather than mixing two layouts.
  if (p.fragment_count != h.fragment_count) {
    pending_.erase(it);
    ++stats_.fragments_rejected;
    return false;
  }
  if (!p.fragments[h.fragment_index].empty()) {
    ++stats_.fragments_duplicate;
    return false;
  }

  p.fragments[h.fragment_index].assign(datagram + kMediaHeaderBytes,
                                       datagram + kMediaHeaderBytes + h.payload_length);
  // A zero length fragment would leave the slot looking unfilled forever, so
  // the sender is required never to emit one and we reject it here.
  if (p.fragments[h.fragment_index].empty()) {
    pending_.erase(it);
    ++stats_.fragments_rejected;
    return false;
  }
  ++p.fragments_present;

  if (p.fragments_present < p.fragment_count) {
    EvictOldFrames(h.frame_id);
    return false;
  }

  std::size_t total = 0;
  for (const auto& f : p.fragments) total += f.size();
  if (total > kMaxEncodedFrameBytes) {
    pending_.erase(it);
    ++stats_.fragments_rejected;
    return false;
  }

  out.frame_id = h.frame_id;
  out.capture_us = p.capture_us;
  out.keyframe = p.keyframe;
  out.data.clear();
  out.data.reserve(total);
  for (const auto& f : p.fragments) out.data.insert(out.data.end(), f.begin(), f.end());

  pending_.erase(it);
  last_completed_frame_id_ = h.frame_id;
  have_completed_ = true;
  ++stats_.frames_completed;

  // Every partial older than the frame just delivered is now unusable.
  for (auto pit = pending_.begin(); pit != pending_.end();) {
    if (!IsNewer(pit->first, last_completed_frame_id_)) {
      pit = pending_.erase(pit);
      ++stats_.frames_abandoned;
    } else {
      ++pit;
    }
  }
  EvictOldFrames(h.frame_id);
  return true;
}

}  // namespace ipd::protocol
