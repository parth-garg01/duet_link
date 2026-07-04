#include "ipd/encoder/encoder.h"

#include "ipd/common/log.h"

#if defined(IPD_HAVE_MEDIA_FOUNDATION) && defined(IPD_HAVE_D3D11)
#include "ipd/encoder/mf_h264_encoder.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#endif

namespace ipd::encoder {
namespace {
constexpr const char* kSubsystem = "encoder";
}

std::unique_ptr<Encoder> CreateEncoder(const EncoderConfig& config) {
#if defined(IPD_HAVE_MEDIA_FOUNDATION) && defined(IPD_HAVE_D3D11)
  if (config.codec == protocol::CodecId::kH264) {
    auto encoder = std::make_unique<MfH264Encoder>();
    return encoder;
  }
  if (config.codec == protocol::CodecId::kHevc) {
    // HEVC is on the roadmap after the H.264 path is stable. Saying so and
    // falling back is better than pretending to honour the request.
    IPD_WARN(kSubsystem, "HEVC is not implemented yet, using H.264 instead");
    return std::make_unique<MfH264Encoder>();
  }
  IPD_ERROR(kSubsystem, "no encoder for codec %s", protocol::CodecName(config.codec));
  return nullptr;
#else
  (void)config;
  IPD_ERROR(kSubsystem,
            "this build has no video encoder. Media Foundation and Direct3D 11 headers were "
            "not available at configure time. Install the Windows SDK and rebuild.");
  return nullptr;
#endif
}

std::vector<EncoderCapability> EnumerateEncoders() {
  std::vector<EncoderCapability> result;

#if defined(IPD_HAVE_MEDIA_FOUNDATION) && defined(IPD_HAVE_D3D11)
  if (!MediaFoundationScope::Initialize()) return result;

  struct Query {
    const GUID& subtype;
    protocol::CodecId codec;
  };
  const Query queries[] = {{MFVideoFormat_H264, protocol::CodecId::kH264},
                           {MFVideoFormat_HEVC, protocol::CodecId::kHevc}};

  for (const auto& query : queries) {
    for (int pass = 0; pass < 2; ++pass) {
      const bool hardware = (pass == 0);
      MFT_REGISTER_TYPE_INFO output_type{MFMediaType_Video, query.subtype};
      IMFActivate** activates = nullptr;
      UINT32 count = 0;
      const UINT32 flags =
          (hardware ? MFT_ENUM_FLAG_HARDWARE : MFT_ENUM_FLAG_SYNCMFT) | MFT_ENUM_FLAG_SORTANDFILTER;

      if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &output_type, &activates,
                           &count))) {
        continue;
      }

      for (UINT32 i = 0; i < count; ++i) {
        wchar_t* friendly_name = nullptr;
        UINT32 name_len = 0;
        activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly_name, &name_len);

        EncoderCapability capability;
        capability.hardware = hardware;
        capability.codec = query.codec;
        if (friendly_name != nullptr) {
          for (UINT32 c = 0; c < name_len; ++c) {
            capability.name.push_back(
                static_cast<char>(friendly_name[c] < 128 ? friendly_name[c] : '?'));
          }
          CoTaskMemFree(friendly_name);
        }
        result.push_back(std::move(capability));
        activates[i]->Release();
      }
      if (activates != nullptr) CoTaskMemFree(activates);
    }
  }
#endif

  return result;
}

}  // namespace ipd::encoder
