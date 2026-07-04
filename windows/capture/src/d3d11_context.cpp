#include "ipd/capture/d3d11_context.h"

#if defined(IPD_HAVE_D3D11)

#include <dxgi1_2.h>

#include "ipd/common/log.h"

namespace ipd::capture {
namespace {

constexpr const char* kSubsystem = "d3d11";

std::string Narrow(const std::wstring& text) {
  std::string out;
  out.reserve(text.size());
  for (wchar_t c : text) out.push_back(static_cast<char>(c < 128 ? c : '?'));
  return out;
}

}  // namespace

D3D11Context::~D3D11Context() { Destroy(); }

bool D3D11Context::Create(std::uint32_t adapter_index) {
  Destroy();

  ComRef<IDXGIFactory1> factory;
  HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                  reinterpret_cast<void**>(factory.GetAddressOf()));
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "CreateDXGIFactory1 failed: %s",
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  hr = factory->EnumAdapters1(adapter_index, adapter_.GetAddressOf());
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "no graphics adapter at index %u: %s", adapter_index,
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  DXGI_ADAPTER_DESC1 desc{};
  if (SUCCEEDED(adapter_->GetDesc1(&desc))) {
    adapter_name_ = desc.Description;
  }

  // BGRA support is required because the display pipeline produces BGRA and
  // Direct2D interop needs it. Video support lets the same device back the
  // Media Foundation encoder, which is the whole point of sharing it.
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
#if defined(_DEBUG)
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                      D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_11_0;

  hr = D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                         static_cast<UINT>(sizeof(levels) / sizeof(levels[0])), D3D11_SDK_VERSION,
                         device_.GetAddressOf(), &achieved, context_.GetAddressOf());

  if (FAILED(hr)) {
    // The debug layer is not installed on most end user machines, so retry
    // without it rather than failing outright.
#if defined(_DEBUG)
    flags &= ~static_cast<UINT>(D3D11_CREATE_DEVICE_DEBUG);
    hr = D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                           static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                           D3D11_SDK_VERSION, device_.GetAddressOf(), &achieved,
                           context_.GetAddressOf());
#endif
  }

  if (FAILED(hr)) {
    // Video support is not universal on older integrated parts. Losing it means
    // no hardware encode, which the encoder stage will report separately.
    flags &= ~static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT);
    hr = D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                           static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                           D3D11_SDK_VERSION, device_.GetAddressOf(), &achieved,
                           context_.GetAddressOf());
    if (SUCCEEDED(hr)) {
      IPD_WARN(kSubsystem,
               "this adapter does not report Direct3D video support, so hardware encoding may "
               "be unavailable");
    }
  }

  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "D3D11CreateDevice failed: %s",
              ipd::common::FormatSystemError(hr).c_str());
    Destroy();
    return false;
  }

  // Multiple threads touch this device. Without this the runtime is free to
  // assume single threaded access, and the resulting corruption is very hard
  // to attribute later.
  ComRef<ID3D10Multithread> multithread;
  if (SUCCEEDED(device_->QueryInterface(__uuidof(ID3D10Multithread),
                                        reinterpret_cast<void**>(multithread.GetAddressOf())))) {
    multithread->SetMultithreadProtected(TRUE);
  }

  IPD_INFO(kSubsystem, "device created adapter=%s feature_level=0x%04X",
           Narrow(adapter_name_).c_str(), static_cast<unsigned>(achieved));
  return true;
}

void D3D11Context::Destroy() {
  if (context_) context_->ClearState();
  context_.Reset();
  device_.Reset();
  adapter_.Reset();
  adapter_name_.clear();
}

bool D3D11Context::CreateSharedTexture(std::uint32_t width, std::uint32_t height,
                                       DXGI_FORMAT format, ComRef<ID3D11Texture2D>& out) {
  if (!device_) return false;

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.CPUAccessFlags = 0;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

  const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, out.GetAddressOf());
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "CreateTexture2D %ux%u %s failed: %s", width, height,
              DxgiFormatName(format), ipd::common::FormatSystemError(hr).c_str());
    return false;
  }
  return true;
}

bool D3D11Context::CreateStagingTexture(std::uint32_t width, std::uint32_t height,
                                        DXGI_FORMAT format, ComRef<ID3D11Texture2D>& out) {
  if (!device_) return false;

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;

  const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, out.GetAddressOf());
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "staging texture %ux%u failed: %s", width, height,
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }
  return true;
}

bool D3D11Context::ReadbackTexture(ID3D11Texture2D* texture, std::vector<std::uint8_t>& out,
                                   std::uint32_t& width, std::uint32_t& height,
                                   std::uint32_t& pitch) {
  if (!device_ || texture == nullptr) return false;

  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);

  ComRef<ID3D11Texture2D> staging;
  if (!CreateStagingTexture(desc.Width, desc.Height, desc.Format, staging)) return false;

  std::lock_guard<std::mutex> lock(context_mutex_);
  context_->CopyResource(staging.Get(), texture);

  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT hr = context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(hr)) {
    IPD_ERROR(kSubsystem, "Map for readback failed: %s",
              ipd::common::FormatSystemError(hr).c_str());
    return false;
  }

  width = desc.Width;
  height = desc.Height;
  pitch = mapped.RowPitch;
  out.resize(static_cast<std::size_t>(mapped.RowPitch) * desc.Height);
  std::memcpy(out.data(), mapped.pData, out.size());

  context_->Unmap(staging.Get(), 0);
  return true;
}

std::vector<AdapterOutput> D3D11Context::EnumerateOutputs() {
  std::vector<AdapterOutput> result;

  ComRef<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                reinterpret_cast<void**>(factory.GetAddressOf())))) {
    return result;
  }

  for (UINT adapter_index = 0;; ++adapter_index) {
    ComRef<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(adapter_index, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
      break;
    }

    DXGI_ADAPTER_DESC1 adapter_desc{};
    adapter->GetDesc1(&adapter_desc);

    for (UINT output_index = 0;; ++output_index) {
      ComRef<IDXGIOutput> output;
      if (adapter->EnumOutputs(output_index, output.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
        break;
      }

      DXGI_OUTPUT_DESC output_desc{};
      if (FAILED(output->GetDesc(&output_desc))) continue;

      AdapterOutput info;
      info.adapter_index = adapter_index;
      info.output_index = output_index;
      info.device_name = output_desc.DeviceName;
      info.adapter_name = adapter_desc.Description;
      info.width = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.right -
                                              output_desc.DesktopCoordinates.left);
      info.height = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.bottom -
                                               output_desc.DesktopCoordinates.top);
      info.attached_to_desktop = output_desc.AttachedToDesktop != FALSE;
      result.push_back(std::move(info));
    }
  }
  return result;
}

bool D3D11Context::FindOutputByDeviceName(const std::wstring& device_name, AdapterOutput& out) {
  for (const auto& info : EnumerateOutputs()) {
    if (info.device_name == device_name) {
      out = info;
      return true;
    }
  }
  return false;
}

const char* DxgiFormatName(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "BGRA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_NV12: return "NV12";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    default: return "other";
  }
}

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
