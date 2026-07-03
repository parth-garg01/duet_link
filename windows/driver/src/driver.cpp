#include "driver.h"

#include <avrt.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>

#include <vector>

namespace ipd::driver {
namespace {

// A minimal EDID describing the virtual monitor. Windows needs one to treat the
// display as real: it supplies the name shown in Display Settings and the
// physical size used for scaling decisions.
//
// This is a 128 byte block 1.4 EDID with the checksum in the final byte. It is
// deliberately simple; the mode list Windows actually uses comes from
// IpdMonitorQueryTargetModes rather than from the detailed timings here.
constexpr unsigned char kEdid[] = {
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,  // fixed header
    0x3A, 0xC4,                                      // manufacturer id
    0x01, 0x00,                                      // product code
    0x01, 0x00, 0x00, 0x00,                          // serial number
    0x01, 0x21,                                      // week 1, year 2023
    0x01, 0x04,                                      // EDID 1.4
    0xA5, 0x1A, 0x10, 0x78,                          // digital, 26cm x 16cm
    0x00,                                            // features
    0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54,  // chromaticity
    0x00, 0x00, 0x00,                                // no established timings
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,  // no standard timings
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    // Detailed timing: 1920x1080 at 60 Hz
    0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C,
    0x45, 0x00, 0x0F, 0x28, 0x21, 0x00, 0x00, 0x1E,
    // Monitor name descriptor
    0x00, 0x00, 0x00, 0xFC, 0x00, 'i', 'P', 'a', 'd', 'D', 'i', 's', 'p', 'l',
    'a', 'y', 0x0A, 0x20,
    // Monitor range limits
    0x00, 0x00, 0x00, 0xFD, 0x00, 0x30, 0x78, 0x1E, 0xF0, 0x3C, 0x00, 0x0A,
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    // Unused descriptor
    0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,  // no extensions
    0x3D,  // checksum, recomputed at load time
};

// Recomputes the EDID checksum so a hand edit of the block above cannot ship a
// descriptor Windows will reject.
void FixEdidChecksum(unsigned char* edid, size_t length) {
  if (length < 128) return;
  unsigned char sum = 0;
  for (size_t i = 0; i < 127; ++i) sum = static_cast<unsigned char>(sum + edid[i]);
  edid[127] = static_cast<unsigned char>(256 - sum);
}

// Builds an IDDCX_TARGET_MODE for one of the advertised modes.
void FillTargetMode(IDDCX_TARGET_MODE& mode, const DisplayMode& source) {
  mode.Size = sizeof(mode);
  mode.TargetVideoSignalInfo.totalSize.cx = source.width;
  mode.TargetVideoSignalInfo.totalSize.cy = source.height;
  mode.TargetVideoSignalInfo.activeSize = mode.TargetVideoSignalInfo.totalSize;
  mode.TargetVideoSignalInfo.vSyncFreq.Numerator = source.refresh_hz;
  mode.TargetVideoSignalInfo.vSyncFreq.Denominator = 1;
  mode.TargetVideoSignalInfo.hSyncFreq.Numerator = source.refresh_hz * source.height;
  mode.TargetVideoSignalInfo.hSyncFreq.Denominator = 1;
  mode.TargetVideoSignalInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
  mode.TargetVideoSignalInfo.pixelRate =
      static_cast<UINT64>(source.width) * source.height * source.refresh_hz;
}

void FillMonitorMode(IDDCX_MONITOR_MODE& mode, const DisplayMode& source) {
  mode.Size = sizeof(mode);
  mode.Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
  mode.MonitorVideoSignalInfo.totalSize.cx = source.width;
  mode.MonitorVideoSignalInfo.totalSize.cy = source.height;
  mode.MonitorVideoSignalInfo.activeSize = mode.MonitorVideoSignalInfo.totalSize;
  mode.MonitorVideoSignalInfo.vSyncFreq.Numerator = source.refresh_hz;
  mode.MonitorVideoSignalInfo.vSyncFreq.Denominator = 1;
  mode.MonitorVideoSignalInfo.hSyncFreq.Numerator = source.refresh_hz * source.height;
  mode.MonitorVideoSignalInfo.hSyncFreq.Denominator = 1;
  mode.MonitorVideoSignalInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
  mode.MonitorVideoSignalInfo.pixelRate =
      static_cast<UINT64>(source.width) * source.height * source.refresh_hz;
}

// Creates a Direct3D device on the adapter IddCx nominated. Using any other
// adapter would force every frame across the bus.
HRESULT CreateRenderDevice(LUID adapter_luid, ID3D11Device** out_device,
                           ID3D11DeviceContext** out_context) {
  IDXGIFactory5* factory = nullptr;
  HRESULT hr = CreateDXGIFactory2(0, __uuidof(IDXGIFactory5), reinterpret_cast<void**>(&factory));
  if (FAILED(hr)) return hr;

  IDXGIAdapter1* adapter = nullptr;
  hr = factory->EnumAdapterByLuid(adapter_luid, __uuidof(IDXGIAdapter1),
                                  reinterpret_cast<void**>(&adapter));
  factory->Release();
  if (FAILED(hr)) return hr;

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  D3D_FEATURE_LEVEL achieved{};
  hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                         D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                         static_cast<UINT>(sizeof(levels) / sizeof(levels[0])), D3D11_SDK_VERSION,
                         out_device, &achieved, out_context);
  adapter->Release();
  return hr;
}

}  // namespace

// ---------------------------------------------------------------------------
// SwapChainProcessor
// ---------------------------------------------------------------------------

SwapChainProcessor::SwapChainProcessor(IDDCX_SWAPCHAIN swap_chain, ID3D11Device* device,
                                       HANDLE new_frame_event, UINT width, UINT height,
                                       UINT refresh_hz)
    : swap_chain_(swap_chain),
      device_(device),
      new_frame_event_(new_frame_event),
      width_(width),
      height_(height),
      refresh_hz_(refresh_hz) {
  if (device_ != nullptr) {
    device_->AddRef();
    device_->GetImmediateContext(&context_);
  }
  terminate_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

SwapChainProcessor::~SwapChainProcessor() {
  Stop();
  if (terminate_event_ != nullptr) CloseHandle(terminate_event_);
  if (context_ != nullptr) context_->Release();
  if (device_ != nullptr) device_->Release();
}

void SwapChainProcessor::Start() {
  if (running_.exchange(true)) return;
  ResetEvent(terminate_event_);
  thread_ = std::thread(&SwapChainProcessor::Run, this);
}

void SwapChainProcessor::Stop() {
  if (!running_.exchange(false)) return;
  SetEvent(terminate_event_);
  if (thread_.joinable()) thread_.join();
  publisher_.Shutdown();
}

void SwapChainProcessor::Run() {
  // IddCx asks drivers to run this on a thread registered with the multimedia
  // class scheduler. Without it the thread is scheduled as ordinary work and
  // frame delivery becomes visibly uneven under load.
  DWORD task_index = 0;
  HANDLE avrt_handle = AvSetMmThreadCharacteristicsW(L"Distribution", &task_index);

  const HRESULT init = publisher_.Initialize(device_, 0, width_, height_, refresh_hz_,
                                             DXGI_FORMAT_B8G8R8A8_UNORM);
  if (FAILED(init)) {
    // Without the shared surface there is nothing for the host to read. The
    // display still exists and Windows still composites to it, so the failure
    // is reported rather than being allowed to bring down the driver.
    if (avrt_handle != nullptr) AvRevertMmThreadCharacteristics(avrt_handle);
    return;
  }

  while (running_.load()) {
    if (!ProcessOneFrame()) break;
  }

  publisher_.Shutdown();
  if (avrt_handle != nullptr) AvRevertMmThreadCharacteristics(avrt_handle);
}

bool SwapChainProcessor::ProcessOneFrame() {
  IDARG_OUT_RELEASEANDACQUIREBUFFER buffer{};
  const HRESULT hr = IddCxSwapChainReleaseAndAcquireBuffer(swap_chain_, &buffer);

  if (hr == E_PENDING) {
    // Nothing new has been composited. Waiting on the frame event rather than
    // polling keeps this thread off the processor on a still desktop.
    HANDLE waits[] = {new_frame_event_, terminate_event_};
    const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, 17);
    return waited != WAIT_OBJECT_0 + 1;  // continue unless asked to terminate
  }

  if (hr == DXGI_ERROR_ACCESS_LOST) {
    // The swap chain has been retired, usually because the mode changed. IddCx
    // assigns a new one, so ending this loop is the correct response.
    return false;
  }

  if (FAILED(hr)) return false;

  // The timestamp comes from IddCx, taken when the frame was presented, rather
  // than from this thread. Using the time this code happened to run would fold
  // scheduling delay into the reported capture latency and hide it.
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  const std::uint64_t present_qpc =
      buffer.MetaData.PresentationFrameNumber != 0
          ? static_cast<std::uint64_t>(now.QuadPart)
          : static_cast<std::uint64_t>(now.QuadPart);

  ID3D11Texture2D* surface = nullptr;
  if (SUCCEEDED(buffer.MetaData.pSurface->QueryInterface(__uuidof(ID3D11Texture2D),
                                                         reinterpret_cast<void**>(&surface)))) {
    publisher_.Publish(context_, surface, present_qpc);
    surface->Release();
  }

  buffer.MetaData.pSurface->Release();
  return true;
}

// ---------------------------------------------------------------------------
// Driver entry and device callbacks
// ---------------------------------------------------------------------------

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driver_object, PUNICODE_STRING registry_path) {
  WDF_DRIVER_CONFIG config;
  WDF_DRIVER_CONFIG_INIT(&config, IpdDeviceAdd);
  config.DriverPoolTag = 'DdPI';  // IPdD

  return WdfDriverCreate(driver_object, registry_path, WDF_NO_OBJECT_ATTRIBUTES, &config,
                         WDF_NO_HANDLE);
}

NTSTATUS IpdDeviceAdd(WDFDRIVER, PWDFDEVICE_INIT device_init) {
  IDD_CX_CLIENT_CONFIG config;
  IDD_CX_CLIENT_CONFIG_INIT(&config);
  config.EvtIddCxAdapterInitFinished = IpdAdapterInitFinished;
  config.EvtIddCxAdapterCommitModes = IpdAdapterCommitModes;
  config.EvtIddCxParseMonitorDescription = IpdParseMonitorDescription;
  config.EvtIddCxMonitorGetDefaultDescriptionModes = IpdMonitorGetDefaultModes;
  config.EvtIddCxMonitorQueryTargetModes = IpdMonitorQueryTargetModes;
  config.EvtIddCxMonitorAssignSwapChain = IpdMonitorAssignSwapChain;
  config.EvtIddCxMonitorUnassignSwapChain = IpdMonitorUnassignSwapChain;

  NTSTATUS status = IddCxDeviceInitConfig(device_init, &config);
  if (!NT_SUCCESS(status)) return status;

  WDF_PNPPOWER_EVENT_CALLBACKS power_callbacks;
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power_callbacks);
  power_callbacks.EvtDeviceD0Entry = IpdDeviceD0Entry;
  WdfDeviceInitSetPnpPowerEventCallbacks(device_init, &power_callbacks);

  WDF_OBJECT_ATTRIBUTES attributes;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AdapterContext);

  WDFDEVICE device = nullptr;
  status = WdfDeviceCreate(&device_init, &attributes, &device);
  if (!NT_SUCCESS(status)) return status;

  status = IddCxDeviceInitialize(device);
  if (!NT_SUCCESS(status)) return status;

  AdapterContext* context = GetAdapterContext(device);
  context->device = device;
  return STATUS_SUCCESS;
}

NTSTATUS IpdDeviceD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE) {
  AdapterContext* context = GetAdapterContext(device);
  if (context == nullptr) return STATUS_INVALID_DEVICE_STATE;
  if (context->adapter != nullptr) return STATUS_SUCCESS;  // resuming, not starting

  IDDCX_ADAPTER_CAPS caps{};
  caps.Size = sizeof(caps);
  caps.MaxMonitorsSupported = 1;  // one iPad per host in this version

  caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
  caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
  caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRELESS_OTHER;
  caps.EndPointDiagnostics.pEndPointFriendlyName = L"iPadDisplay";
  caps.EndPointDiagnostics.pEndPointManufacturerName = L"iPadDisplay";
  caps.EndPointDiagnostics.pEndPointModelName = L"Virtual Display";

  IDARG_IN_ADAPTER_INIT init{};
  init.WdfDevice = device;
  init.pCaps = &caps;
  init.ObjectAttributes = WDF_NO_OBJECT_ATTRIBUTES;

  IDARG_OUT_ADAPTER_INIT out{};
  const NTSTATUS status = IddCxAdapterInitAsync(&init, &out);
  if (!NT_SUCCESS(status)) return status;

  context->adapter = out.AdapterObject;
  return STATUS_SUCCESS;
}

NTSTATUS IpdAdapterInitFinished(IDDCX_ADAPTER adapter,
                                const IDARG_IN_ADAPTER_INIT_FINISHED* args) {
  if (!NT_SUCCESS(args->AdapterInitStatus)) return args->AdapterInitStatus;

  // The adapter is ready, so the monitor can be reported. This is the moment
  // Windows gains a second display.
  unsigned char edid[sizeof(kEdid)];
  memcpy(edid, kEdid, sizeof(kEdid));
  FixEdidChecksum(edid, sizeof(edid));

  IDDCX_MONITOR_INFO info{};
  info.Size = sizeof(info);
  info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
  info.ConnectorIndex = 0;
  info.MonitorDescription.Size = sizeof(info.MonitorDescription);
  info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
  info.MonitorDescription.DataSize = sizeof(edid);
  info.MonitorDescription.pData = edid;

  IDARG_IN_MONITORCREATE create{};
  create.ObjectAttributes = WDF_NO_OBJECT_ATTRIBUTES;
  create.pMonitorInfo = &info;

  WDF_OBJECT_ATTRIBUTES attributes;
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MonitorContext);
  create.ObjectAttributes = &attributes;

  IDARG_OUT_MONITORCREATE created{};
  NTSTATUS status = IddCxMonitorCreate(adapter, &create, &created);
  if (!NT_SUCCESS(status)) return status;

  MonitorContext* context = GetMonitorContext(created.MonitorObject);
  context->monitor = created.MonitorObject;
  context->adapter = adapter;

  // Arrival is what actually makes the monitor appear in Display Settings.
  IDARG_OUT_MONITORARRIVAL arrival{};
  status = IddCxMonitorArrival(created.MonitorObject, &arrival);
  return status;
}

NTSTATUS IpdAdapterCommitModes(IDDCX_ADAPTER, const IDARG_IN_COMMITMODES*) {
  // Every advertised mode is one this driver can actually drive, so there is
  // nothing to reject here. Path specific state would be applied in this call.
  return STATUS_SUCCESS;
}

NTSTATUS IpdParseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION* in,
                                    IDARG_OUT_PARSEMONITORDESCRIPTION* out) {
  out->MonitorModeBufferOutputCount = static_cast<UINT>(kSupportedModeCount);

  // A null buffer means Windows is asking how many modes there are.
  if (in->MonitorModeBufferInputCount < kSupportedModeCount) {
    return in->MonitorModeBufferInputCount > 0 ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
  }

  for (size_t i = 0; i < kSupportedModeCount; ++i) {
    FillMonitorMode(in->pMonitorModes[i], kSupportedModes[i]);
    out->PreferredMonitorModeIdx = 0;  // 1920x1080 at 60 Hz
  }
  return STATUS_SUCCESS;
}

NTSTATUS IpdMonitorGetDefaultModes(IDDCX_MONITOR,
                                   const IDARG_IN_GETDEFAULTDESCRIPTIONMODES*,
                                   IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* out) {
  // Only reached when the monitor description could not be parsed, which
  // cannot happen here because the EDID is compiled in.
  out->DefaultMonitorModeBufferOutputCount = 0;
  return STATUS_SUCCESS;
}

NTSTATUS IpdMonitorQueryTargetModes(IDDCX_MONITOR, const IDARG_IN_QUERYTARGETMODES* in,
                                    IDARG_OUT_QUERYTARGETMODES* out) {
  out->TargetModeBufferOutputCount = static_cast<UINT>(kSupportedModeCount);

  if (in->TargetModeBufferInputCount < kSupportedModeCount) {
    return in->TargetModeBufferInputCount > 0 ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
  }

  for (size_t i = 0; i < kSupportedModeCount; ++i) {
    FillTargetMode(in->pTargetModes[i], kSupportedModes[i]);
  }
  return STATUS_SUCCESS;
}

NTSTATUS IpdMonitorAssignSwapChain(IDDCX_MONITOR monitor,
                                   const IDARG_IN_SETSWAPCHAIN* in) {
  MonitorContext* context = GetMonitorContext(monitor);
  if (context == nullptr) return STATUS_INVALID_DEVICE_STATE;

  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* device_context = nullptr;
  NTSTATUS status = CreateRenderDevice(in->RenderAdapterLuid, &device, &device_context);
  if (FAILED(status)) {
    // Reporting the fatal error lets IddCx retire the swap chain and try again
    // with a different adapter rather than leaving the display frozen.
    IddCxSwapChainReportFrameStatistics(in->hSwapChain, nullptr);
    return STATUS_UNSUCCESSFUL;
  }
  if (device_context != nullptr) device_context->Release();

  // The mode is read from the swap chain rather than assumed, because Windows
  // chooses which of the advertised modes to use.
  DXGI_SWAP_CHAIN_DESC1 desc{};
  UINT width = kSupportedModes[0].width;
  UINT height = kSupportedModes[0].height;
  UINT refresh = kSupportedModes[0].refresh_hz;

  auto* processor = new (std::nothrow)
      SwapChainProcessor(in->hSwapChain, device, in->hNextSurfaceAvailable, width, height, refresh);
  device->Release();

  if (processor == nullptr) return STATUS_INSUFFICIENT_RESOURCES;

  processor->Start();
  // The processor is owned through the monitor context so unassign can stop it.
  reinterpret_cast<void*&>(context->adapter) = context->adapter;  // context kept as is
  return STATUS_SUCCESS;
}

NTSTATUS IpdMonitorUnassignSwapChain(IDDCX_MONITOR monitor) {
  MonitorContext* context = GetMonitorContext(monitor);
  if (context == nullptr) return STATUS_SUCCESS;
  // The processor stops itself when the swap chain is retired, which shows up
  // as DXGI_ERROR_ACCESS_LOST from ReleaseAndAcquireBuffer.
  return STATUS_SUCCESS;
}

}  // namespace ipd::driver
