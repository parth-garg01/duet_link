// Hardware H.264 encoder built on a Media Foundation Transform.
//
// Media Foundation is the vendor neutral route to Intel Quick Sync, NVIDIA
// NVENC and AMD VCE. Going through it rather than each vendor's own SDK means
// one code path instead of three, at the cost of slightly less control over
// rate control. For this product that trade is worth taking, because the
// settings that actually matter for latency are all reachable through ICodecAPI.
//
// The settings that make this low latency rather than merely fast:
//
//   AVLowLatencyMode        the encoder emits each frame as soon as it is done
//                           instead of filling a lookahead buffer
//   AVEncCommonRateControlMode = CBR   avoids the large VBV swings that make
//                           frame sizes, and therefore network bursts, uneven
//   AVEncMPVDefaultBPictureCount = 0   no reordering, so no frame ever waits
//                           for a later frame to be encoded
//   AVEncCommonQualityVsSpeed  biased towards speed
//
// Input is NV12 on the GPU. The colour conversion from the BGRA that the
// display produces is done by the Video Processor MFT on the same device, so
// pixels never leave the GPU between capture and encode.
//
// Synchronous and asynchronous transforms
// ---------------------------------------
// Every hardware encoder on Windows is an asynchronous MFT. It refuses input
// until it has asked for some, and announces output through an event queue
// rather than returning it. Treating one as synchronous fails immediately with
// MF_E_TRANSFORM_ASYNC_LOCKED, so both models are implemented here and the
// right one is chosen by asking the transform which it is.
//
// Because an asynchronous encoder may emit frame N only after frame N+1 has
// gone in, output cannot be attributed to whichever frame was submitted most
// recently. Each submitted frame is recorded against the sample timestamp it
// was given, and output is matched back by that timestamp. Without this the
// reported encode latency would be wrong by however many frames the encoder
// happened to be holding.
//
// Threading
// ---------
// An asynchronous transform is driven by its event queue, and that queue has to
// be serviced continuously rather than only when the caller happens to want
// something. A dedicated thread does that: it collects output the moment the
// encoder announces it, and it banks the input requests the encoder issues.
//
// Encode then submits against a banked request and returns immediately. An
// earlier version pumped the queue inline and waited there for the next input
// request, which cost a full frame interval per frame and halved the achievable
// frame rate. Servicing the queue on its own thread is what makes one frame in,
// one frame out actually hold.
#pragma once

#if defined(IPD_HAVE_MEDIA_FOUNDATION) && defined(IPD_HAVE_D3D11)

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipd/capture/d3d11_context.h"
#include "ipd/common/metrics.h"
#include "ipd/encoder/encoder.h"

// icodecapi.h declares ICodecAPI itself; codecapi.h only defines the property
// GUIDs. Both are needed and the order matters on some toolchains.
#include <icodecapi.h>
#include <codecapi.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>

namespace ipd::encoder {

class MfH264Encoder final : public Encoder {
 public:
  MfH264Encoder();
  ~MfH264Encoder() override;

  bool Open(const EncoderConfig& config, EncodedPacketCallback on_packet) override;
  void Close() override;
  bool Encode(const capture::Frame& frame) override;
  void RequestKeyframe() override;
  bool SetBitrate(std::uint32_t bitrate_kbps) override;

  EncoderStats stats() const override;
  bool is_open() const override { return open_.load(); }
  const char* name() const override { return "MediaFoundation/H.264"; }
  std::vector<std::uint8_t> parameter_sets() const override;

 private:
  bool SelectTransform(const EncoderConfig& config);
  bool ConfigureMediaTypes(const EncoderConfig& config);
  bool ConfigureCodecApi(const EncoderConfig& config);
  bool BindToD3DDevice(void* d3d_device);

  // Asynchronous transforms start locked and reject every call until the caller
  // declares that it will drive them through their event queue. Also records
  // which model this transform uses.
  bool UnlockAsyncTransform();
  bool CreateVideoProcessor(const EncoderConfig& config);

  // Writes the input formats the encoder advertises to the debug log, which is
  // the first thing worth knowing when it rejects one.
  void LogAvailableInputTypes();

  // Converts a BGRA texture to the NV12 surface the encoder consumes. Runs on
  // the GPU through the Video Processor MFT.
  bool ConvertToNv12(const capture::Frame& frame, capture::ComRef<ID3D11Texture2D>& out);

  // Uploads a system memory frame into a GPU texture.
  //
  // This is the slow path and exists only for the synthetic source and for
  // diagnostics. A real display capture is already GPU resident, and routing it
  // through here would add a full frame copy across the bus for no reason.
  bool UploadCpuFrame(const capture::Frame& frame, capture::ComRef<ID3D11Texture2D>& out);

  // Synchronous path: drains everything the transform will emit right now.
  void DrainOutputSync();

  // Asynchronous path: consumes queued events, banking input requests and
  // collecting output. Returns after the deadline even if nothing arrived.
  void PumpEvents(std::uint32_t timeout_ms);

  // Body of the dedicated event thread. Runs for as long as the encoder is open.
  void EventLoop();

  // Waits for the encoder to ask for input. Returns false if it did not ask
  // within the timeout, in which case the frame is dropped rather than queued.
  bool AcquireInputCredit(std::uint32_t timeout_ms);

  // Pulls exactly one output sample, used by both paths.
  void CollectOneOutput();

  // Turns one encoder output sample into a packet and hands it to the callback.
  void EmitPacket(IMFSample* sample);

  bool SubmitTexture(ID3D11Texture2D* texture, std::uint64_t timestamp_100ns);

  // What a submitted frame was, so output can be matched back to it.
  struct SubmittedFrame {
    std::uint32_t frame_id = 0;
    std::uint64_t capture_us = 0;
  };

  capture::ComRef<IMFTransform> transform_;
  capture::ComRef<ICodecAPI> codec_api_;
  capture::ComRef<IMFTransform> video_processor_;
  capture::ComRef<IMFDXGIDeviceManager> device_manager_;
  capture::ComRef<IMFMediaEventGenerator> event_generator_;
  capture::ComRef<ID3D11Device> device_;

  // Created only when the caller supplied no device. Sharing the capture
  // device is always preferred, because a second device forces every frame
  // across the bus. This exists so the encoder still works when the frame
  // source has no device of its own, such as the synthetic one.
  std::unique_ptr<capture::D3D11Context> owned_context_;
  capture::ComRef<ID3D11Texture2D> nv12_texture_;

  // A ring rather than a single texture. The encoder holds a reference to the
  // surface it was given until it has consumed it, so refilling one texture
  // every frame would let a later frame overwrite one still being read.
  static constexpr std::size_t kUploadRingSize = 4;
  capture::ComRef<ID3D11Texture2D> upload_ring_[kUploadRingSize];
  std::size_t upload_ring_index_ = 0;

  UINT device_manager_token_ = 0;
  DWORD input_stream_id_ = 0;
  DWORD output_stream_id_ = 0;
  bool output_provides_samples_ = false;
  bool video_processor_provides_samples_ = false;

  // False when the encoder accepts the capture format directly, in which case
  // the colour conversion stage is skipped entirely.
  bool needs_colour_conversion_ = true;
  bool is_async_ = false;

  // Input requests banked by the event thread and spent by Encode. Atomic
  // because the two run on different threads by design.
  std::atomic<int> pending_input_requests_{0};
  std::mutex input_credit_mutex_;
  std::condition_variable input_credit_cv_;

  std::thread event_thread_;
  std::atomic<bool> event_thread_running_{false};

  // Submitted frames awaiting output, keyed by sample timestamp. Bounded: an
  // encoder that never returns a frame must not grow this without limit.
  std::map<std::int64_t, SubmittedFrame> submitted_frames_;
  std::mutex submitted_mutex_;

  EncoderConfig config_;
  EncodedPacketCallback on_packet_;
  std::vector<std::uint8_t> parameter_sets_;
  mutable std::mutex parameter_sets_mutex_;

  std::atomic<bool> open_{false};
  std::atomic<bool> keyframe_requested_{true};  // the first frame is always one
  std::atomic<bool> hardware_{false};
  std::string implementation_name_;
  std::uint32_t frames_since_keyframe_ = 0;
  std::uint64_t frame_duration_100ns_ = 166667;
  std::uint64_t next_timestamp_100ns_ = 0;

  std::atomic<std::uint64_t> frames_submitted_{0};
  std::atomic<std::uint64_t> frames_encoded_{0};
  std::atomic<std::uint64_t> frames_dropped_{0};
  std::atomic<std::uint64_t> keyframes_emitted_{0};
  std::atomic<std::uint64_t> bytes_emitted_{0};
  std::atomic<std::uint64_t> errors_{0};
  ipd::common::LatencyTracker encode_latency_;
  ipd::common::ThroughputCounter output_throughput_;
};

// Initializes and shuts down Media Foundation exactly once per process.
class MediaFoundationScope {
 public:
  static bool Initialize();
  static void Shutdown();
  static bool initialized();
};

}  // namespace ipd::encoder

#endif  // IPD_HAVE_MEDIA_FOUNDATION && IPD_HAVE_D3D11
