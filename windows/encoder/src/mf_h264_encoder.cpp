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
