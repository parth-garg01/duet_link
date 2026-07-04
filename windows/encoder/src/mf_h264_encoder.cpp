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
