// iPadDisplay indirect display driver.
//
// This is the component that makes Windows believe a second monitor exists.
// It is a UMDF driver built on IddCx, the indirect display driver model. When
// the controller creates a software device with the hardware id this driver
// claims, Windows loads it, this driver reports a monitor, and Windows Display
// Settings shows Display 2. Windows composites for that monitor exactly as it
// does for a physical one, which is why a window dragged onto it behaves
// normally rather than being mirrored or scraped.
//
// Build requirements, stated plainly
// ----------------------------------
// This file is not part of the CMake build and cannot be compiled by it. IddCx
// ships only in the Windows Driver Kit, and a driver has to be built with the
// WDK's MSBuild toolchain, then signed, before Windows will load it. See
// windows/driver/README.md for the exact steps and for what happens if the
// driver is absent: the controller detects it, says so, and refuses to claim a
// display was created.
//
// Frame flow
// ----------
//   Windows compositor
//        writes into the IddCx swap chain
//   IddCxSwapChainReleaseAndAcquireBuffer
//        hands this driver the finished surface
//   SharedSurfacePublisher::Publish
//        copies it into a named shared texture and signals the host
//   iPadDisplay host application
//        opens that texture by name and encodes it
//
// The copy is GPU to GPU on the adapter Windows chose for the display, so no
// frame passes through system memory on this path.
#pragma once

#include <windows.h>

#include <wdf.h>
#include <iddcx.h>

#include <atomic>
#include <memory>
#include <thread>

#include "shared_surface.h"

namespace ipd::driver {

// Modes this display advertises to Windows.
//
// Deliberately conservative, as the plan requires. Every mode here is one the
// encoder and a current iPad can actually sustain at 60 Hz. Advertising a mode
// that cannot be delivered would let a user select it and then wonder why the
// result stutters.
struct DisplayMode {
  UINT width;
  UINT height;
  UINT refresh_hz;
};

inline constexpr DisplayMode kSupportedModes[] = {
    {1920, 1080, 60},
    {1920, 1200, 60},
    {2560, 1440, 60},
    {2732, 2048, 60},  // iPad Pro 12.9 native
};

inline constexpr size_t kSupportedModeCount =
    sizeof(kSupportedModes) / sizeof(kSupportedModes[0]);

// Per adapter state. One of these exists for each software device the
// controller creates.
struct AdapterContext {
  IDDCX_ADAPTER adapter = nullptr;
  WDFDEVICE device = nullptr;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AdapterContext, GetAdapterContext);

// Per monitor state, including the thread that services the swap chain.
struct MonitorContext {
  IDDCX_MONITOR monitor = nullptr;
  IDDCX_ADAPTER adapter = nullptr;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MonitorContext, GetMonitorContext);

// Owns the thread that pulls frames out of an IddCx swap chain.
//
// IddCx hands over a swap chain and expects the driver to consume it on a
// dedicated thread that runs at a raised priority. Doing this work on a
// callback thread instead would hold up the compositor.
class SwapChainProcessor {
 public:
  SwapChainProcessor(IDDCX_SWAPCHAIN swap_chain, ID3D11Device* device, HANDLE new_frame_event,
                     UINT width, UINT height, UINT refresh_hz);
  ~SwapChainProcessor();

  SwapChainProcessor(const SwapChainProcessor&) = delete;
  SwapChainProcessor& operator=(const SwapChainProcessor&) = delete;

  void Start();
  void Stop();

 private:
  void Run();

  // Returns false when the swap chain has been retired, which is the normal
  // way this ends.
  bool ProcessOneFrame();

  IDDCX_SWAPCHAIN swap_chain_ = nullptr;
  ID3D11Device* device_ = nullptr;
  ID3D11DeviceContext* context_ = nullptr;
  HANDLE new_frame_event_ = nullptr;
  HANDLE terminate_event_ = nullptr;
  std::thread thread_;
  std::atomic<bool> running_{false};
  SharedSurfacePublisher publisher_;
  UINT width_ = 0;
  UINT height_ = 0;
  UINT refresh_hz_ = 0;
};

// ---------------------------------------------------------------------------
// Framework callbacks
// ---------------------------------------------------------------------------

extern "C" DRIVER_INITIALIZE DriverEntry;

EVT_WDF_DRIVER_DEVICE_ADD IpdDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY IpdDeviceD0Entry;

EVT_IDD_CX_ADAPTER_INIT_FINISHED IpdAdapterInitFinished;
EVT_IDD_CX_ADAPTER_COMMIT_MODES IpdAdapterCommitModes;
EVT_IDD_CX_PARSE_MONITOR_DESCRIPTION IpdParseMonitorDescription;
EVT_IDD_CX_MONITOR_GET_DEFAULT_DESCRIPTION_MODES IpdMonitorGetDefaultModes;
EVT_IDD_CX_MONITOR_QUERY_TARGET_MODES IpdMonitorQueryTargetModes;
EVT_IDD_CX_MONITOR_ASSIGN_SWAPCHAIN IpdMonitorAssignSwapChain;
EVT_IDD_CX_MONITOR_UNASSIGN_SWAPCHAIN IpdMonitorUnassignSwapChain;

}  // namespace ipd::driver
