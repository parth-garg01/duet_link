#include "shared_surface.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <sddl.h>

#include <string>

namespace ipd::driver {
namespace {

std::wstring& NameBuffer() {
  static thread_local std::wstring buffer;
  return buffer;
}

// Only the interactive user and the local system may open these objects.
// Without this the default descriptor lets any process on the machine open the
// surface by name and read whatever is on the virtual display.
//
//   D:            discretionary ACL
//   (A;;GA;;;SY)  allow the local system full access
//   (A;;GA;;;IU)  allow the interactive user full access
constexpr const wchar_t* kSecurityDescriptor = L"D:(A;;GA;;;SY)(A;;GA;;;IU)";

}  // namespace

const wchar_t* SurfaceName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplaySurface" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

const wchar_t* ControlName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplayControl" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

const wchar_t* FrameEventName(std::uint32_t instance) {
  NameBuffer() = L"Global\\iPadDisplayFrame" + std::to_wstring(instance);
  return NameBuffer().c_str();
}

SharedSurfacePublisher::~SharedSurfacePublisher() { Shutdown(); }

bool SharedSurfacePublisher::BuildSecurityAttributes(SECURITY_ATTRIBUTES& attributes,
                                                     PSECURITY_DESCRIPTOR& descriptor) {
  descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(kSecurityDescriptor,
                                                            SDDL_REVISION_1, &descriptor,
                                                            nullptr)) {
    return false;
  }
  attributes.nLength = sizeof(SECURITY_ATTRIBUTES);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  return true;
}

HRESULT SharedSurfacePublisher::Initialize(ID3D11Device* device, std::uint32_t instance,
                                           std::uint32_t width, std::uint32_t height,
                                           std::uint32_t refresh_hz, DXGI_FORMAT format) {
  // A mode change lands here. Everything is rebuilt and the generation counter
  // moves, which is how the consumer knows to reopen the texture rather than
  // keep reading one that no longer exists.
  const std::uint32_t previous_generation =
      control_ != nullptr ? control_->surface_generation : 0;
  const std::uint32_t dropped_so_far =
      control_ != nullptr ? control_->driver_dropped_frames : 0;

  Shutdown();
  instance_ = instance;

  if (device == nullptr || width == 0 || height == 0) return E_INVALIDARG;

  SECURITY_ATTRIBUTES attributes{};
  if (!BuildSecurityAttributes(attributes, security_descriptor_)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  // The texture is shared by NT handle and guarded by a keyed mutex. The NT
  // handle form is required to name it, and naming it is what lets the host
  // application open it without the driver passing a handle through an IPC
  // channel it does not have.
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;

  HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture_);
  if (FAILED(hr)) {
    Shutdown();
    return hr;
  }

  hr = texture_->QueryInterface(__uuidof(IDXGIKeyedMutex),
                                reinterpret_cast<void**>(&keyed_mutex_));
  if (FAILED(hr)) {
    Shutdown();
    return hr;
  }

  IDXGIResource1* resource = nullptr;
  hr = texture_->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource));
  if (FAILED(hr)) {
    Shutdown();
    return hr;
  }

  hr = resource->CreateSharedHandle(&attributes, DXGI_SHARED_RESOURCE_READ,
                                    SurfaceName(instance_), &shared_handle_);
  resource->Release();
  if (FAILED(hr)) {
    Shutdown();
    return hr;
  }

  control_mapping_ =
      CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0,
                         sizeof(SharedControlBlock), ControlName(instance_));
  if (control_mapping_ == nullptr) {
    Shutdown();
    return HRESULT_FROM_WIN32(GetLastError());
  }

  control_ = static_cast<SharedControlBlock*>(
      MapViewOfFile(control_mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedControlBlock)));
  if (control_ == nullptr) {
    Shutdown();
    return HRESULT_FROM_WIN32(GetLastError());
  }

  // Auto reset, so a consumer that falls behind wakes once per new frame rather
  // than spinning on a signalled event.
  frame_event_ = CreateEventW(&attributes, FALSE, FALSE, FrameEventName(instance_));
  if (frame_event_ == nullptr) {
    Shutdown();
    return HRESULT_FROM_WIN32(GetLastError());
  }

  ZeroMemory(control_, sizeof(SharedControlBlock));
  control_->magic = kSharedControlMagic;
  control_->version = kSharedControlVersion;
  control_->surface_generation = previous_generation + 1;
  control_->width = width;
  control_->height = height;
  control_->refresh_hz = refresh_hz;
  control_->dxgi_format = static_cast<std::uint32_t>(format);
  control_->frame_index = 0;
  control_->driver_dropped_frames = dropped_so_far;
  frame_index_ = 0;

  // The driver starts holding the write lock, which is the state Publish
  // expects to find on its first call.
  keyed_mutex_->AcquireSync(kKeyDriverOwns, INFINITE);
  return S_OK;
}

HRESULT SharedSurfacePublisher::Publish(ID3D11DeviceContext* context, ID3D11Texture2D* source,
                                        std::uint64_t present_qpc) {
  if (!ready() || context == nullptr || source == nullptr) return E_NOT_VALID_STATE;

  // The lock is already held from Initialize or from the previous Publish, so
  // the copy can start immediately.
  context->CopyResource(texture_, source);
  // Flush so the copy is in flight before the consumer is told the frame is
  // ready. Without it the consumer can win the race and read the previous frame.
  context->Flush();

  ++frame_index_;
  control_->present_qpc = present_qpc;
  // frame_index is written last. The consumer reads it to decide whether there
  // is anything new, so publishing it before the rest would expose a frame
  // whose metadata has not been updated yet.
  control_->frame_index = frame_index_;

  keyed_mutex_->ReleaseSync(kKeyConsumerOwns);
  SetEvent(frame_event_);

  // Take the lock back for the next frame. A short timeout rather than an
  // indefinite wait: this runs on the compositor's path, and blocking here for
  // a consumer that has stopped collecting would stall the whole desktop.
  const HRESULT acquired = keyed_mutex_->AcquireSync(kKeyDriverOwns, 8);
  if (acquired != S_OK) {
    // The consumer still holds the frame. Take it back anyway so the display
    // keeps updating; the frame it was reading is counted as dropped.
    ++control_->driver_dropped_frames;
    const HRESULT forced = keyed_mutex_->AcquireSync(kKeyConsumerOwns, 0);
    if (forced != S_OK) return S_FALSE;  // skip this frame rather than stall
  }
  return S_OK;
}

std::uint32_t SharedSurfacePublisher::dropped_frames() const {
  return control_ != nullptr ? control_->driver_dropped_frames : 0;
}

void SharedSurfacePublisher::Shutdown() {
  if (keyed_mutex_ != nullptr) {
    // Released so a consumer blocked on the mutex is not left waiting forever.
    keyed_mutex_->ReleaseSync(kKeyConsumerOwns);
    keyed_mutex_->Release();
    keyed_mutex_ = nullptr;
  }
  if (frame_event_ != nullptr) {
    // Signalled once on the way out, so a consumer waiting on it wakes, sees
    // the surface is gone, and exits rather than waiting for its full timeout.
    SetEvent(frame_event_);
    CloseHandle(frame_event_);
    frame_event_ = nullptr;
  }
  if (control_ != nullptr) {
    UnmapViewOfFile(control_);
    control_ = nullptr;
  }
  if (control_mapping_ != nullptr) {
    CloseHandle(control_mapping_);
    control_mapping_ = nullptr;
  }
  if (shared_handle_ != nullptr) {
    CloseHandle(shared_handle_);
    shared_handle_ = nullptr;
  }
  if (texture_ != nullptr) {
    texture_->Release();
    texture_ = nullptr;
  }
  if (security_descriptor_ != nullptr) {
    LocalFree(security_descriptor_);
    security_descriptor_ = nullptr;
  }
}

}  // namespace ipd::driver
