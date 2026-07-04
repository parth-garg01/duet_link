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
