// Video encoder abstraction.
//
// The interface is deliberately narrow: configure once, push frames, receive
// encoded packets through a callback. Everything latency sensitive is expressed
// here rather than left to the implementation to decide.
//
// Two properties matter more than anything else for this product:
//
//   No frame reordering. B-frames improve compression and destroy latency,
//   because the encoder cannot emit a frame until it has seen a later one. Every
//   implementation of this interface must run with zero lookahead.
//
//   One frame in, one packet out. An encoder that buffers several frames before
//   emitting the first adds that buffer directly to end to end latency. The
//   low latency mode of each backend exists precisely to disable that.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ipd/capture/frame.h"
#include "ipd/protocol/messages.h"

namespace ipd::encoder {

struct EncodedPacket {
  std::uint32_t frame_id = 0;

  // Copied from the frame that produced this packet, so the receiver can
  // measure the full path rather than only the network hop.
  std::uint64_t capture_us = 0;

  // Host monotonic time at which the encoder emitted this packet. The gap
  // between this and capture_us is the encoder's contribution to latency.
  std::uint64_t encoded_us = 0;

  bool keyframe = false;
  bool contains_parameter_sets = false;  // SPS and PPS are prefixed to the data
  std::vector<std::uint8_t> data;        // Annex B byte stream
};

using EncodedPacketCallback = std::function<void(EncodedPacket&&)>;

struct EncoderConfig {
  std::uint32_t width = 1920;
  std::uint32_t height = 1080;
  std::uint32_t frame_rate = 60;
  std::uint32_t bitrate_kbps = 30000;
  std::uint32_t max_bitrate_kbps = 60000;

  // Zero means keyframes are sent only on request. A long interval saves a lot
  // of bandwidth; recovery then depends on the client asking, which it does.
  std::uint32_t keyframe_interval_frames = 120;

  protocol::CodecId codec = protocol::CodecId::kH264;
  bool prefer_hardware = true;

  // The Direct3D device that owns the incoming textures. Supplying it lets the
  // encoder consume frames on the GPU with no copy to system memory.
  void* d3d_device = nullptr;
};

struct EncoderStats {
  std::uint64_t frames_submitted = 0;
  std::uint64_t frames_encoded = 0;
  std::uint64_t frames_dropped = 0;
  std::uint64_t keyframes_emitted = 0;
  std::uint64_t bytes_emitted = 0;
  std::uint64_t errors = 0;
  double average_encode_us = 0.0;
  double p95_encode_us = 0.0;
  double average_bitrate_kbps = 0.0;
  bool hardware_accelerated = false;
  std::string implementation_name;
};

class Encoder {
 public:
  virtual ~Encoder() = default;

  virtual bool Open(const EncoderConfig& config, EncodedPacketCallback on_packet) = 0;
  virtual void Close() = 0;

  // Submits one frame. Returns false when the frame was rejected, which the
  // caller should treat as a dropped frame rather than a fatal error.
  virtual bool Encode(const capture::Frame& frame) = 0;

  // Requests that the next encoded frame be a keyframe. Called when the client
  // reports loss or when a new client attaches mid stream.
  virtual void RequestKeyframe() = 0;

  // Changes the target bitrate without restarting the encoder. The adaptive
  // quality controller calls this several times a second under poor conditions.
  virtual bool SetBitrate(std::uint32_t bitrate_kbps) = 0;

  virtual EncoderStats stats() const = 0;
  virtual bool is_open() const = 0;
  virtual const char* name() const = 0;

  // The parameter sets for the current stream, so a client that joins after the
  // first keyframe can be given them without waiting for the next one.
  virtual std::vector<std::uint8_t> parameter_sets() const { return {}; }
};

// Picks the best available encoder for the configuration. Prefers a hardware
// H.264 encoder, and reports in the log which one was chosen and why.
std::unique_ptr<Encoder> CreateEncoder(const EncoderConfig& config);

struct EncoderCapability {
  std::string name;
  bool hardware = false;
  protocol::CodecId codec = protocol::CodecId::kH264;
  std::uint32_t max_width = 0;
  std::uint32_t max_height = 0;
};

// Everything this machine can actually encode with. Used by the diagnostics
// view and by the startup log, so a support conversation starts with facts.
std::vector<EncoderCapability> EnumerateEncoders();

}  // namespace ipd::encoder
