#include "ipd/controller/diagnostics.h"

#include <cstdio>
#include <sstream>

#include "ipd/common/time.h"

namespace ipd::controller {
namespace {

std::string FormatMs(double value, bool available = true) {
  if (!available) return "unknown";
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f ms", value);
  return std::string(buffer);
}

std::string FormatFps(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f", value);
  return std::string(buffer);
}

}  // namespace

void Diagnostics::SetSessionInfo(const std::string& session_id, const std::string& device_name,
                                 const std::string& device_address, std::uint64_t started_unix) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.session_id = session_id;
  snapshot_.device_name = device_name;
  snapshot_.device_address = device_address;
  session_started_unix_ = started_unix;
}

void Diagnostics::SetDisplayInfo(std::uint32_t width, std::uint32_t height,
                                 std::uint32_t refresh_hz,
                                 const std::string& virtual_display_status,
                                 const std::string& display_device_name) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.width = width;
  snapshot_.height = height;
  snapshot_.refresh_hz = refresh_hz;
  snapshot_.virtual_display_status = virtual_display_status;
  snapshot_.display_device_name = display_device_name;
}

void Diagnostics::SetCodec(protocol::CodecId codec) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.codec = codec;
}

void Diagnostics::SetState(SessionState state) {
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.state = state;
}
