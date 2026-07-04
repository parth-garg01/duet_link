#include "ipd/encoder/mf_h264_encoder.h"

#if defined(IPD_HAVE_MEDIA_FOUNDATION) && defined(IPD_HAVE_D3D11)

#include <codecapi.h>
#include <mferror.h>
#include <mfobjects.h>

#include <atomic>
#include <cstring>

#include "ipd/common/log.h"
#include "ipd/common/time.h"

namespace ipd::encoder {
namespace {

constexpr const char* kSubsystem = "encoder";

std::atomic<bool> g_mf_initialized{false};
std::mutex g_mf_mutex;

std::string Narrow(const wchar_t* text) {
  std::string out;
  if (text == nullptr) return out;
  for (const wchar_t* p = text; *p != L'\0'; ++p) out.push_back(static_cast<char>(*p < 128 ? *p : '?'));
  return out;
}

// Sets an ICodecAPI property, logging rather than failing when the encoder does
// not support it. Vendors differ in which knobs they expose, and an unsupported
// hint is not a reason to refuse to encode.
void TrySetCodecProperty(ICodecAPI* api, const GUID& property, VARIANT value, const char* label) {
  if (api == nullptr) return;
  const HRESULT hr = api->SetValue(&property, &value);
  if (FAILED(hr)) {
    IPD_DEBUG(kSubsystem, "encoder does not support %s (%s)", label,
              ipd::common::FormatSystemError(hr).c_str());
  } else {
    IPD_DEBUG(kSubsystem, "encoder property %s applied", label);
  }
}

VARIANT MakeU32(std::uint32_t value) {
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_UI4;
  v.ulVal = value;
  return v;
}

VARIANT MakeBool(bool value) {
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_BOOL;
  v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  return v;
}

// Finds where the SPS and PPS end inside an Annex B buffer, so they can be
// cached and handed to a client that joins mid stream.
std::size_t ParameterSetPrefixLength(const std::uint8_t* data, std::size_t len) {
  std::size_t last_end = 0;
  std::size_t i = 0;
  while (i + 4 < len) {
    const bool start4 = data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1;
    const bool start3 = data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1;
    if (!start4 && !start3) {
      ++i;
      continue;
    }
    const std::size_t header = start4 ? 4 : 3;
    if (i + header >= len) break;
    const std::uint8_t nal_type = data[i + header] & 0x1F;
    // 7 is SPS, 8 is PPS. Anything else means the parameter sets are over.
    if (nal_type != 7 && nal_type != 8) break;
    i += header;
    // Walk to the next start code, which is where this parameter set ends.
    while (i + 3 < len) {
      if (data[i] == 0 && data[i + 1] == 0 && (data[i + 2] == 1 || (data[i + 2] == 0 && i + 3 < len && data[i + 3] == 1))) {
        break;
      }
      ++i;
    }
    last_end = i;
  }
  return last_end;
}

}  // namespace

bool MediaFoundationScope::Initialize() {
  std::lock_guard<std::mutex> lock(g_mf_mutex);
  if (g_mf_initialized.load()) return true;
  const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "MFStartup failed: %s", ipd::common::FormatSystemError(hr).c_str());
    return false;
  }
  g_mf_initialized.store(true);
  return true;
}

void MediaFoundationScope::Shutdown() {
  std::lock_guard<std::mutex> lock(g_mf_mutex);
  if (!g_mf_initialized.load()) return;
  MFShutdown();
  g_mf_initialized.store(false);
}

bool MediaFoundationScope::initialized() { return g_mf_initialized.load(); }

MfH264Encoder::MfH264Encoder() = default;

MfH264Encoder::~MfH264Encoder() { Close(); }

bool MfH264Encoder::Open(const EncoderConfig& config, EncodedPacketCallback on_packet) {
  Close();

  if (!MediaFoundationScope::Initialize()) return false;

  config_ = config;
  on_packet_ = std::move(on_packet);
  frames_since_keyframe_ = 0;
  keyframe_requested_.store(true);
  next_timestamp_100ns_ = 0;
  frame_duration_100ns_ = config.frame_rate > 0 ? 10000000ull / config.frame_rate : 166667ull;

  if (!SelectTransform(config)) return false;
  if (!UnlockAsyncTransform()) {
    Close();
    return false;
  }
  // The encoder needs a Direct3D device to accept GPU surfaces at all. Using
  // the capture device is always preferred; creating one is the fallback for a
  // frame source that has none, and it costs a copy across the bus per frame.
  void* device_to_use = config.d3d_device;
  if (device_to_use == nullptr) {
    owned_context_ = std::make_unique<capture::D3D11Context>();
    if (owned_context_->Create(0)) {
      device_to_use = owned_context_->device();
      IPD_DEBUG(kSubsystem,
                "no capture device was supplied, so the encoder created its own; frames will be "
                "copied through system memory");
    } else {
      owned_context_.reset();
      IPD_WARN(kSubsystem, "no Direct3D device is available, so GPU input cannot be used");
    }
  }

  if (device_to_use != nullptr && !BindToD3DDevice(device_to_use)) {
    IPD_WARN(kSubsystem,
             "the encoder could not be bound to a Direct3D device, so hardware encoding may be "
             "unavailable");
  }
  if (!ConfigureMediaTypes(config)) {
    Close();
    return false;
  }
  if (!ConfigureCodecApi(config)) {
    IPD_WARN(kSubsystem, "some low latency encoder settings could not be applied");
  }
  if (needs_colour_conversion_ && device_.Get() != nullptr && !CreateVideoProcessor(config)) {
    IPD_ERROR(kSubsystem,
              "this encoder requires NV12 input but no GPU colour converter could be created, "
              "so frames cannot be encoded");
    Close();
    return false;
  }

  HRESULT hr = transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "the encoder refused to begin streaming: %s",
              ipd::common::FormatSystemError(hr).c_str());
    Close();
    return false;
  }
  const HRESULT start_hr = transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  IPD_DEBUG(kSubsystem, "begin streaming ok, start of stream: %s",
            ipd::common::FormatSystemError(start_hr).c_str());

  if (is_async_) {
    // The event queue only exists once streaming has begun.
    if (FAILED(transform_->QueryInterface(
            __uuidof(IMFMediaEventGenerator),
            reinterpret_cast<void**>(event_generator_.GetAddressOf())))) {
      IPD_ERROR(kSubsystem,
                "this encoder reports itself asynchronous but exposes no event queue, so it "
                "cannot be driven");
      Close();
      return false;
    }
  }

  open_.store(true);

  if (is_async_) {
    // Started only after open_ is set, so the loop never runs against a
    // half configured transform.
    event_thread_running_.store(true);
    event_thread_ = std::thread(&MfH264Encoder::EventLoop, this);
  }

  IPD_INFO(kSubsystem, "%s encoder open %ux%u@%u %ukbps implementation=%s",
           hardware_.load() ? "hardware" : "software", config.width, config.height,
           config.frame_rate, config.bitrate_kbps, implementation_name_.c_str());
  return true;
}

bool MfH264Encoder::SelectTransform(const EncoderConfig& config) {
  MFT_REGISTER_TYPE_INFO output_type{MFMediaType_Video, MFVideoFormat_H264};

  // Asking for hardware first, and only then falling back, is what makes the
  // "hardware where available" requirement observable rather than assumed.
  const UINT32 hardware_flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
  const UINT32 software_flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;

  for (int attempt = 0; attempt < 2; ++attempt) {
    const bool want_hardware = (attempt == 0);
    if (want_hardware && !config.prefer_hardware) continue;

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                                 want_hardware ? hardware_flags : software_flags, nullptr,
                                 &output_type, &activates, &count);
    if (FAILED(hr) || count == 0) {
      if (activates != nullptr) CoTaskMemFree(activates);
      continue;
    }

    for (UINT32 i = 0; i < count; ++i) {
      capture::ComRef<IMFTransform> candidate;
      if (SUCCEEDED(activates[i]->ActivateObject(
              __uuidof(IMFTransform), reinterpret_cast<void**>(candidate.GetAddressOf())))) {
        wchar_t* friendly_name = nullptr;
        UINT32 name_len = 0;
        activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly_name, &name_len);
        implementation_name_ = Narrow(friendly_name);
        if (friendly_name != nullptr) CoTaskMemFree(friendly_name);

        transform_ = std::move(candidate);
        hardware_.store(want_hardware);
        break;
      }
    }

    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);

    if (transform_) {
      IPD_INFO(kSubsystem, "selected %s H.264 encoder: %s",
               want_hardware ? "hardware" : "software", implementation_name_.c_str());
      return true;
    }
  }

  IPD_ERROR(kSubsystem,
            "no H.264 encoder is available on this system. Streaming cannot start. Check that "
            "the graphics driver is installed and that Media Foundation is present.");
  return false;
}

bool MfH264Encoder::UnlockAsyncTransform() {
  capture::ComRef<IMFAttributes> attributes;
  if (FAILED(transform_->GetAttributes(attributes.GetAddressOf())) || !attributes) {
    // No attribute store means an old style synchronous transform.
    is_async_ = false;
    return true;
  }

  UINT32 async = 0;
  if (FAILED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &async)) || async == 0) {
    is_async_ = false;
    IPD_DEBUG(kSubsystem, "the encoder is synchronous");
    return true;
  }

  // An asynchronous transform starts locked and refuses every call until the
  // caller states that it understands the asynchronous contract. Skipping this
  // is what produces MF_E_TRANSFORM_ASYNC_LOCKED from the first SetInputType.
  const HRESULT hr = attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "could not unlock the asynchronous encoder: %s",
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  is_async_ = true;
  IPD_DEBUG(kSubsystem, "the encoder is asynchronous, using the event driven path");
  return true;
}

bool MfH264Encoder::BindToD3DDevice(void* d3d_device) {
  if (d3d_device == nullptr) return false;
  device_.Attach(static_cast<ID3D11Device*>(d3d_device));
  device_->AddRef();

  HRESULT hr = MFCreateDXGIDeviceManager(&device_manager_token_, device_manager_.GetAddressOf());
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "MFCreateDXGIDeviceManager failed: %s",
             ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  hr = device_manager_->ResetDevice(device_.Get(), device_manager_token_);
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "the device manager rejected the capture device: %s",
             ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  // Handing the device manager to the transform is what lets it read the
  // capture texture in place instead of through system memory.
  hr = transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                  reinterpret_cast<ULONG_PTR>(device_manager_.Get()));
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "this encoder does not accept a Direct3D device manager: %s",
             ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  IPD_DEBUG(kSubsystem, "encoder bound to the capture device, frames stay on the GPU");
  return true;
}

bool MfH264Encoder::ConfigureMediaTypes(const EncoderConfig& config) {
  DWORD input_count = 0;
  DWORD output_count = 0;
  if (SUCCEEDED(transform_->GetStreamCount(&input_count, &output_count)) && input_count > 0 &&
      output_count > 0) {
    DWORD input_ids[8] = {};
    DWORD output_ids[8] = {};
    if (SUCCEEDED(transform_->GetStreamIDs(input_count > 8 ? 8 : input_count, input_ids,
                                           output_count > 8 ? 8 : output_count, output_ids))) {
      input_stream_id_ = input_ids[0];
      output_stream_id_ = output_ids[0];
    }
  }

  // The output type has to be set before the input type. Media Foundation
  // encoders reject the reverse order.
  capture::ComRef<IMFMediaType> output_type;
  HRESULT hr = MFCreateMediaType(output_type.GetAddressOf());
  if (FAILED(hr)) return false;

  output_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  output_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  output_type->SetUINT32(MF_MT_AVG_BITRATE, config.bitrate_kbps * 1000);
  MFSetAttributeSize(output_type.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
  MFSetAttributeRatio(output_type.Get(), MF_MT_FRAME_RATE, config.frame_rate, 1);
  MFSetAttributeRatio(output_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  output_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  // Baseline would be simpler but High profile costs nothing on any iPad that
  // can run this and gives noticeably better quality at the same bitrate.
  output_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);

  hr = transform_->SetOutputType(output_stream_id_, output_type.Get(), 0);
  if (FAILED(hr)) {
    // Retry at Main profile, which older integrated encoders are happier with.
    output_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    hr = transform_->SetOutputType(output_stream_id_, output_type.Get(), 0);
  }
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "the encoder rejected the output format %ux%u: %s", config.width,
              config.height, ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  // Ask the encoder which input formats it will take rather than assuming.
  //
  // If it accepts BGRA directly, the colour conversion stage disappears
  // entirely, which removes both a GPU pass and a source of failure. Most
  // hardware encoders want NV12, so that is the fallback and the reason the
  // video processor exists at all.
  LogAvailableInputTypes();

  struct InputCandidate {
    const GUID& subtype;
    bool needs_conversion;
    const char* name;
  };
  // BGRA first. The display pipeline produces BGRA, so an encoder that takes it
  // directly removes a whole GPU pass and its failure modes. NV12 is the
  // fallback for encoders that will not, and it is the reason the video
  // processor exists.
  const InputCandidate candidates[] = {
      {MFVideoFormat_ARGB32, false, "BGRA"},
      {MFVideoFormat_RGB32, false, "RGB32"},
      {MFVideoFormat_NV12, true, "NV12"},
  };

  bool input_set = false;
  for (const auto& candidate : candidates) {
    capture::ComRef<IMFMediaType> input_type;
    if (FAILED(MFCreateMediaType(input_type.GetAddressOf()))) continue;

    input_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    input_type->SetGUID(MF_MT_SUBTYPE, candidate.subtype);
    MFSetAttributeSize(input_type.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
    MFSetAttributeRatio(input_type.Get(), MF_MT_FRAME_RATE, config.frame_rate, 1);
    MFSetAttributeRatio(input_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    input_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    hr = transform_->SetInputType(input_stream_id_, input_type.Get(), 0);
    if (SUCCEEDED(hr)) {
      needs_colour_conversion_ = candidate.needs_conversion;
      IPD_INFO(kSubsystem, "encoder input format %s, colour conversion %s", candidate.name,
               candidate.needs_conversion ? "required" : "not needed");
      input_set = true;
      break;
    }
    IPD_DEBUG(kSubsystem, "encoder rejected %s input: %s", candidate.name,
              ipd::common::FormatSystemError(hr).c_str());
  }

  if (!input_set) {
    IPD_ERROR(kSubsystem,
              "the encoder accepted none of the input formats this build can produce (NV12, "
              "BGRA, RGB32)");
    return false;
  }

  MFT_OUTPUT_STREAM_INFO info{};
  if (SUCCEEDED(transform_->GetOutputStreamInfo(output_stream_id_, &info))) {
    output_provides_samples_ =
        (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
  }
  return true;
}

void MfH264Encoder::LogAvailableInputTypes() {
  // Printed at debug level because the first question when an encoder refuses
  // every format is what it was actually willing to take.
  for (DWORD index = 0; index < 16; ++index) {
    capture::ComRef<IMFMediaType> type;
    if (FAILED(transform_->GetInputAvailableType(input_stream_id_, index,
                                                 type.GetAddressOf()))) {
      break;
    }
    GUID subtype{};
    if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) continue;

    const char* name = "other";
    if (subtype == MFVideoFormat_NV12) name = "NV12";
    else if (subtype == MFVideoFormat_ARGB32) name = "BGRA";
    else if (subtype == MFVideoFormat_RGB32) name = "RGB32";
    else if (subtype == MFVideoFormat_YUY2) name = "YUY2";
    else if (subtype == MFVideoFormat_P010) name = "P010";
    IPD_DEBUG(kSubsystem, "encoder offers input format %lu: %s (%08lx)",
              static_cast<unsigned long>(index), name,
              static_cast<unsigned long>(subtype.Data1));
  }
}

bool MfH264Encoder::ConfigureCodecApi(const EncoderConfig& config) {
  if (FAILED(transform_->QueryInterface(__uuidof(ICodecAPI),
                                        reinterpret_cast<void**>(codec_api_.GetAddressOf())))) {
    IPD_WARN(kSubsystem, "this encoder exposes no ICodecAPI, so latency tuning is unavailable");
    return false;
  }

  ICodecAPI* api = codec_api_.Get();

  // The single most important setting in this file. Without it the encoder is
  // free to hold several frames before emitting the first, which shows up as a
  // fixed tens of milliseconds added to every measurement.
  TrySetCodecProperty(api, CODECAPI_AVLowLatencyMode, MakeBool(true), "low latency mode");

  // Constant bitrate keeps frame sizes even. Variable rate control produces
  // large keyframes and small inter frames, and the resulting bursts are what
  // fill the Wi-Fi queue and add jitter.
  TrySetCodecProperty(api, CODECAPI_AVEncCommonRateControlMode,
                      MakeU32(eAVEncCommonRateControlMode_CBR), "CBR rate control");
  TrySetCodecProperty(api, CODECAPI_AVEncCommonMeanBitRate, MakeU32(config.bitrate_kbps * 1000),
                      "mean bitrate");
  TrySetCodecProperty(api, CODECAPI_AVEncCommonMaxBitRate, MakeU32(config.max_bitrate_kbps * 1000),
                      "peak bitrate");

  // Zero B-frames means no reordering, so a frame never waits for a later one.
  TrySetCodecProperty(api, CODECAPI_AVEncMPVDefaultBPictureCount, MakeU32(0), "no B-frames");

  // Bias towards speed. Quality is bounded by the bitrate anyway, and the extra
  // search time buys very little at 60 frames per second.
  TrySetCodecProperty(api, CODECAPI_AVEncCommonQualityVsSpeed, MakeU32(30), "speed bias");

  TrySetCodecProperty(api, CODECAPI_AVEncMPVGOPSize, MakeU32(config.keyframe_interval_frames),
                      "keyframe interval");

  // Slice based output lets some encoders emit part of a frame before the whole
  // frame is done, shaving a further millisecond or two where supported.
  TrySetCodecProperty(api, CODECAPI_AVEncVideoOutputScanType,
                      MakeU32(eAVEncVideoOutputScan_Progressive), "progressive output");

  return true;
}

bool MfH264Encoder::CreateVideoProcessor(const EncoderConfig& config) {
  // The Video Processor MFT converts BGRA to NV12 on the GPU. Doing this on the
  // CPU for a 1440p frame costs several milliseconds and a lot of memory
  // bandwidth, every frame.
  HRESULT hr = CoCreateInstance(CLSID_VideoProcessorMFT, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IMFTransform),
                                reinterpret_cast<void**>(video_processor_.GetAddressOf()));
  if (FAILED(hr)) return false;

  if (device_manager_) {
    video_processor_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                     reinterpret_cast<ULONG_PTR>(device_manager_.Get()));
  }

  capture::ComRef<IMFMediaType> in_type;
  if (FAILED(MFCreateMediaType(in_type.GetAddressOf()))) return false;
  in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_ARGB32);
  MFSetAttributeSize(in_type.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
  MFSetAttributeRatio(in_type.Get(), MF_MT_FRAME_RATE, config.frame_rate, 1);
  in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  if (FAILED(video_processor_->SetInputType(0, in_type.Get(), 0))) return false;

  capture::ComRef<IMFMediaType> out_type;
  if (FAILED(MFCreateMediaType(out_type.GetAddressOf()))) return false;
  out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  MFSetAttributeSize(out_type.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
  MFSetAttributeRatio(out_type.Get(), MF_MT_FRAME_RATE, config.frame_rate, 1);
  out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  if (FAILED(video_processor_->SetOutputType(0, out_type.Get(), 0))) return false;

  MFT_OUTPUT_STREAM_INFO vp_info{};
  if (SUCCEEDED(video_processor_->GetOutputStreamInfo(0, &vp_info))) {
    video_processor_provides_samples_ =
        (vp_info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                            MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
  }

  video_processor_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  video_processor_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  IPD_DEBUG(kSubsystem, "GPU colour conversion ready, BGRA to NV12, processor allocates=%d",
            video_processor_provides_samples_ ? 1 : 0);
  return true;
}

bool MfH264Encoder::ConvertToNv12(const capture::Frame& frame,
                                  capture::ComRef<ID3D11Texture2D>& out) {
  if (!video_processor_ || !frame.is_gpu_resident()) return false;

  capture::ComRef<IMFMediaBuffer> input_buffer;
  HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), frame.texture.Get(), 0, FALSE,
                                         input_buffer.GetAddressOf());
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "colour conversion: wrapping the input surface failed: %s",
             ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  capture::ComRef<IMFSample> input_sample;
  if (FAILED(MFCreateSample(input_sample.GetAddressOf()))) return false;
  input_sample->AddBuffer(input_buffer.Get());

  hr = video_processor_->ProcessInput(0, input_sample.Get(), 0);
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "colour conversion: ProcessInput failed: %s",
             ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  MFT_OUTPUT_DATA_BUFFER data{};
  data.dwStreamID = 0;

  capture::ComRef<IMFSample> supplied_sample;
  if (!video_processor_provides_samples_) {
    // The processor expects the caller to provide the destination surface.
    if (!nv12_texture_) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = frame.width;
      desc.Height = frame.height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_NV12;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      if (FAILED(device_->CreateTexture2D(&desc, nullptr, nv12_texture_.GetAddressOf()))) {
        return false;
      }
    }

    capture::ComRef<IMFMediaBuffer> output_buffer;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12_texture_.Get(), 0, FALSE,
                                         output_buffer.GetAddressOf()))) {
      return false;
    }
    if (FAILED(MFCreateSample(supplied_sample.GetAddressOf()))) return false;
    supplied_sample->AddBuffer(output_buffer.Get());
    data.pSample = supplied_sample.Get();
  }
  // When the processor allocates its own surfaces, pSample must be left null.
  // Passing one anyway is what E_INVALIDARG from ProcessOutput means here.

  DWORD status = 0;
  hr = video_processor_->ProcessOutput(0, 1, &data, &status);
  if (data.pEvents != nullptr) data.pEvents->Release();
  if (FAILED(hr)) {
    IPD_WARN(kSubsystem, "colour conversion: ProcessOutput failed: %s",
             ipd::common::FormatSystemError(hr).c_str());
    if (video_processor_provides_samples_ && data.pSample != nullptr) data.pSample->Release();
    return false;
  }

  if (!video_processor_provides_samples_) {
    out = nv12_texture_;
    return true;
  }

  // The processor allocated the surface, so the texture has to be recovered
  // from the sample it handed back, and the sample released afterwards.
  capture::ComRef<IMFSample> produced;
  produced.Attach(data.pSample);
  if (!produced) return false;

  capture::ComRef<IMFMediaBuffer> produced_buffer;
  if (FAILED(produced->GetBufferByIndex(0, produced_buffer.GetAddressOf()))) return false;

  capture::ComRef<IMFDXGIBuffer> dxgi_buffer;
  if (FAILED(produced_buffer->QueryInterface(__uuidof(IMFDXGIBuffer),
                                             reinterpret_cast<void**>(dxgi_buffer.GetAddressOf())))) {
    return false;
  }

  capture::ComRef<ID3D11Texture2D> texture;
  if (FAILED(dxgi_buffer->GetResource(__uuidof(ID3D11Texture2D),
                                      reinterpret_cast<void**>(texture.GetAddressOf())))) {
    return false;
  }

  // Held so the surface outlives the sample, which goes away at the end of
  // this scope while the encoder still has to read from it.
  nv12_texture_ = texture;
  out = nv12_texture_;
  return true;
}

bool MfH264Encoder::UploadCpuFrame(const capture::Frame& frame,
                                   capture::ComRef<ID3D11Texture2D>& out) {
  if (!device_ || frame.pixels.empty() || frame.pitch == 0) return false;

  // Rotate through the ring so the surface handed to the encoder for this
  // frame is not the one refilled for the next. The encoder keeps a reference
  // until it has consumed the frame, and overwriting underneath it produces
  // torn output that looks like a decoder bug.
  const std::size_t slot = upload_ring_index_;
  upload_ring_index_ = (upload_ring_index_ + 1) % kUploadRingSize;

  if (!upload_ring_[slot]) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = frame.width;
    desc.Height = frame.height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    // Default usage rather than dynamic. A dynamic texture can only be filled
    // through Map, and neither the video processor nor the encoder will accept
    // one as input, so the upload would succeed and the encode would not.
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = 0;

    const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, upload_ring_[slot].GetAddressOf());
    if (FAILED(hr)) {
      IPD_ERROR(kSubsystem, "could not create the upload texture: %s",
                ipd::common::FormatSystemError(hr).c_str());
      return false;
    }
  }

  capture::ComRef<ID3D11DeviceContext> context;
  device_->GetImmediateContext(context.GetAddressOf());
  if (!context) return false;

  // UpdateSubresource copies the whole image in one call and handles the row
  // pitch difference itself, which is both simpler and faster than mapping.
  context->UpdateSubresource(upload_ring_[slot].Get(), 0, nullptr, frame.pixels.data(),
                             frame.pitch, 0);

  out = upload_ring_[slot];
  return true;
}

bool MfH264Encoder::SubmitTexture(ID3D11Texture2D* texture, std::uint64_t timestamp_100ns) {
  capture::ComRef<IMFMediaBuffer> buffer;
  HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), texture, 0, FALSE,
                                         buffer.GetAddressOf());
  if (FAILED(hr)) return false;

  capture::ComRef<IMFSample> sample;
  if (FAILED(MFCreateSample(sample.GetAddressOf()))) return false;
  sample->AddBuffer(buffer.Get());
  sample->SetSampleTime(static_cast<LONGLONG>(timestamp_100ns));
  sample->SetSampleDuration(static_cast<LONGLONG>(frame_duration_100ns_));

  if (keyframe_requested_.exchange(false)) {
    sample->SetUINT32(MFSampleExtension_CleanPoint, 1);
    if (codec_api_) {
      // Ask the encoder for an immediate IDR rather than waiting for the GOP.
      VARIANT v = MakeU32(1);
      const GUID force_keyframe = CODECAPI_AVEncVideoForceKeyFrame;
      codec_api_->SetValue(&force_keyframe, &v);
    }
    frames_since_keyframe_ = 0;
  }

  hr = transform_->ProcessInput(input_stream_id_, sample.Get(), 0);
  if (hr == MF_E_NOTACCEPTING) {
    // The encoder still has output pending. Draining and retrying once is the
    // correct response; dropping immediately would lose a frame unnecessarily.
    return false;
  }
  return SUCCEEDED(hr);
}

void MfH264Encoder::PumpEvents(std::uint32_t timeout_ms) {
  if (!event_generator_) return;

  const std::uint64_t deadline_us =
      ipd::common::NowMicros() + static_cast<std::uint64_t>(timeout_ms) * 1000ull;

  for (;;) {
    capture::ComRef<IMFMediaEvent> event;
    // Never a blocking GetEvent. Blocking here would tie the encode thread to
    // an encoder that has stopped producing, and a stalled thread looks exactly
    // like a hang to the user.
    const HRESULT hr = event_generator_->GetEvent(MF_EVENT_FLAG_NO_WAIT, event.GetAddressOf());

    if (hr == MF_E_NO_EVENTS_AVAILABLE) {
      if (ipd::common::NowMicros() >= deadline_us) return;
      ipd::common::SleepMicros(200);
      continue;
    }
    if (FAILED(hr)) {
      IPD_DEBUG(kSubsystem, "GetEvent failed: %s", ipd::common::FormatSystemError(hr).c_str());
      return;
    }

    MediaEventType type = MEUnknown;
    if (FAILED(event->GetType(&type))) continue;

    switch (type) {
      case METransformNeedInput:
        pending_input_requests_.fetch_add(1);
        input_credit_cv_.notify_one();
        break;
      case METransformHaveOutput:
        CollectOneOutput();
        break;
      case METransformDrainComplete:
        return;
      case MEError:
        IPD_WARN(kSubsystem, "the encoder reported an error event");
        errors_.fetch_add(1);
        break;
      default:
        IPD_DEBUG(kSubsystem, "encoder event %lu", static_cast<unsigned long>(type));
        break;
    }

    if (ipd::common::NowMicros() >= deadline_us) return;
  }
}

void MfH264Encoder::EventLoop() {
  IPD_DEBUG(kSubsystem, "encoder event thread started");

  while (event_thread_running_.load()) {
    // A short slice rather than an indefinite wait, so shutdown is prompt.
    // PumpEvents does the real work: banking input requests and collecting
    // output the moment the encoder announces it.
    PumpEvents(5);
  }

  IPD_DEBUG(kSubsystem, "encoder event thread finished");
}

bool MfH264Encoder::AcquireInputCredit(std::uint32_t timeout_ms) {
  // The fast path: the event thread has already banked a request.
  int available = pending_input_requests_.load();
  while (available > 0) {
    if (pending_input_requests_.compare_exchange_weak(available, available - 1)) return true;
  }

  // Nothing banked yet. Wait briefly rather than either spinning or giving up
  // at once: the encoder usually asks for the next frame within a millisecond
  // of taking the previous one.
  std::unique_lock<std::mutex> lock(input_credit_mutex_);
  const bool signalled = input_credit_cv_.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [this] { return pending_input_requests_.load() > 0 || !event_thread_running_.load(); });
  if (!signalled) return false;

  available = pending_input_requests_.load();
  while (available > 0) {
    if (pending_input_requests_.compare_exchange_weak(available, available - 1)) return true;
  }
  return false;
}
