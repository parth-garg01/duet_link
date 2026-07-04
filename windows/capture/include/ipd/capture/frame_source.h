// Frame acquisition interface and backend selection.
//
// Three backends exist, in order of preference:
//
//   iddcx       The indirect display driver hands over the surface it received
//               from the Windows compositor. No copy, lowest latency, and the
//               only backend that observes the virtual display directly.
//
//   duplication DXGI Desktop Duplication attached to the virtual display's own
//               DXGI output. Also a real capture of the virtual monitor, but it
//               goes through the desktop duplication path, which adds a frame of
//               latency and requires the session to be interactive. Used when
//               the driver is present but its shared surface is unavailable.
//
//   synthetic   A generated test pattern. Not a capture of anything. It exists
//               so the encoder, transport, decoder and renderer can be built and
//               measured before the driver is installed, and so latency of the
//               non display stages can be measured in isolation.
//
// The synthetic backend must never be presented to the user as a second
// monitor. It is a development and diagnostics tool, and the controller refuses
// to start a normal session with it unless it was explicitly configured.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "ipd/capture/frame.h"

namespace ipd::capture {

struct FrameSourceConfig {
  std::uint32_t width = 1920;
  std::uint32_t height = 1080;
  std::uint32_t refresh_hz = 60;

  // Identifies which virtual display to attach to. Set by the controller after
  // the software device has been created.
  std::wstring display_device_name;
  std::uint32_t display_adapter_index = 0;
  std::uint32_t display_output_index = 0;
};

struct FrameSourceStats {
  std::uint64_t frames_acquired = 0;
  std::uint64_t frames_skipped = 0;    // produced but never consumed
  std::uint64_t frames_duplicate = 0;  // nothing on the display changed
  std::uint64_t acquire_timeouts = 0;
  std::uint64_t errors = 0;
  double average_acquire_us = 0.0;
};

class FrameSource {
 public:
  virtual ~FrameSource() = default;

  virtual bool Start(const FrameSourceConfig& config) = 0;
  virtual void Stop() = 0;

  // Blocks until a frame is available or the timeout expires.
  //
  // Returns false on timeout, which is normal on a static desktop where nothing
  // has changed. The caller distinguishes that from an error through
  // last_error_is_fatal().
  virtual bool AcquireFrame(Frame& out, std::uint32_t timeout_ms) = 0;

  virtual FrameSourceStats stats() const = 0;
  virtual const char* name() const = 0;
  virtual bool running() const = 0;

  // True when the source has failed in a way that restarting the session will
  // not fix, such as the virtual display being removed underneath it.
  virtual bool last_error_is_fatal() const { return false; }

  // The device this source hands frames out on, when it has one. The encoder
  // must use the same device to avoid a cross device copy.
  virtual void* graphics_device() const { return nullptr; }
};

// Creates the requested backend. Returns nullptr when the name is unknown or
// when the backend was compiled out on this toolchain.
std::unique_ptr<FrameSource> CreateFrameSource(const std::string& backend_name);

// Lists the backends this build actually contains.
std::vector<std::string> AvailableFrameSourceBackends();

}  // namespace ipd::capture
