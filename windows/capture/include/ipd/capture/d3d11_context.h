// Direct3D 11 device management shared by the capture and encoder stages.
//
// Capture and encode must run on the same device. If they do not, every frame
// has to be copied across devices, which on a laptop with switchable graphics
// means a trip through system memory: several milliseconds and a large amount
// of bandwidth spent achieving nothing.
#pragma once

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "ipd/capture/frame.h"

#if defined(IPD_HAVE_D3D11)
#include <d3d11.h>
#include <dxgi1_2.h>

namespace ipd::capture {

struct AdapterOutput {
  std::uint32_t adapter_index = 0;
  std::uint32_t output_index = 0;
  std::wstring device_name;   // for example \\.\DISPLAY3
  std::wstring adapter_name;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool attached_to_desktop = false;
};

class D3D11Context {
 public:
  D3D11Context() = default;
  ~D3D11Context();

  D3D11Context(const D3D11Context&) = delete;
  D3D11Context& operator=(const D3D11Context&) = delete;

  // Creates a device on the given adapter, or on the default adapter when
  // adapter_index is not specified.
  bool Create(std::uint32_t adapter_index = 0);
  void Destroy();

  bool valid() const { return static_cast<bool>(device_); }
  ID3D11Device* device() const { return device_.Get(); }
  ID3D11DeviceContext* context() const { return context_.Get(); }
  IDXGIAdapter1* adapter() const { return adapter_.Get(); }
  std::wstring adapter_name() const { return adapter_name_; }

  // Serializes access to the immediate context. Direct3D device contexts are
  // not thread safe, and capture and encode run on different threads.
  std::mutex& context_mutex() { return context_mutex_; }

  // Creates a texture the encoder can read and the capture stage can copy into.
  bool CreateSharedTexture(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format,
                           ComRef<ID3D11Texture2D>& out);

  // Creates a CPU readable staging texture, used only by diagnostics and tests.
  // The streaming path never does this.
  bool CreateStagingTexture(std::uint32_t width, std::uint32_t height, DXGI_FORMAT format,
                            ComRef<ID3D11Texture2D>& out);

  // Copies a GPU texture into a CPU buffer. Slow by design and only used by
  // the frame inspection tool.
  bool ReadbackTexture(ID3D11Texture2D* texture, std::vector<std::uint8_t>& out,
                       std::uint32_t& width, std::uint32_t& height, std::uint32_t& pitch);

  // Every display output the system currently has, virtual monitors included.
  static std::vector<AdapterOutput> EnumerateOutputs();

  // Finds the output whose device name matches, which is how the controller
  // locates the virtual display it just created.
  static bool FindOutputByDeviceName(const std::wstring& device_name, AdapterOutput& out);

 private:
  ComRef<ID3D11Device> device_;
  ComRef<ID3D11DeviceContext> context_;
  ComRef<IDXGIAdapter1> adapter_;
  std::wstring adapter_name_;
  std::mutex context_mutex_;
};

const char* DxgiFormatName(DXGI_FORMAT format);

}  // namespace ipd::capture

#endif  // IPD_HAVE_D3D11
