// The driver side of the handover to the host application.
//
// This file must stay byte for byte compatible with
// windows/capture/include/ipd/capture/iddcx_frame_source.h. The two processes
// map the same memory, so a change to one without the other is silent
// corruption rather than a build error. Both carry the same version constant,
// and either side refuses to proceed when they disagree.
#pragma once

#include <windows.h>

#include <cstdint>

namespace ipd::driver {

inline constexpr std::uint32_t kSharedControlVersion = 1;
inline constexpr std::uint32_t kSharedControlMagic = 0x49444458u;  // IDDX

#pragma pack(push, 4)
struct SharedControlBlock {
  std::uint32_t magic;
  std::uint32_t version;
  std::uint32_t surface_generation;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t refresh_hz;
  std::uint32_t dxgi_format;
  std::uint64_t frame_index;
  std::uint64_t present_qpc;
  std::uint32_t driver_dropped_frames;
  std::uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(SharedControlBlock) == 52,
              "the host application depends on this exact layout");

// Keyed mutex keys. The driver holds 0 while writing and releases with 1 to
// hand the frame over. The consumer does the reverse. This is what makes a
// torn frame impossible without either side blocking for more than one frame.
inline constexpr std::uint64_t kKeyDriverOwns = 0;
inline constexpr std::uint64_t kKeyConsumerOwns = 1;

// Named objects, suffixed with the display instance so several virtual
// displays could coexist in a later version.
const wchar_t* SurfaceName(std::uint32_t instance);
const wchar_t* ControlName(std::uint32_t instance);
const wchar_t* FrameEventName(std::uint32_t instance);

// Owns the three named kernel objects and the shared texture, and publishes one
// frame at a time to whichever process has opened them.
//
// Publish never blocks for longer than a frame. If the consumer has not
// collected the previous frame the new one replaces it and the drop is counted,
// because stalling here would stall the Windows compositor itself.
class SharedSurfacePublisher {
 public:
  SharedSurfacePublisher() = default;
  ~SharedSurfacePublisher();

  SharedSurfacePublisher(const SharedSurfacePublisher&) = delete;
  SharedSurfacePublisher& operator=(const SharedSurfacePublisher&) = delete;

  // Creates the shared texture and the named objects. Called when the swap
  // chain is assigned and again whenever the mode changes.
  HRESULT Initialize(ID3D11Device* device, std::uint32_t instance, std::uint32_t width,
                     std::uint32_t height, std::uint32_t refresh_hz, DXGI_FORMAT format);

  void Shutdown();

  // Copies one composited frame into the shared texture and signals the host.
  // present_qpc is the QueryPerformanceCounter value from the moment IddCx
  // released the buffer, which is the earliest honest timestamp for the frame.
  HRESULT Publish(ID3D11DeviceContext* context, ID3D11Texture2D* source,
                  std::uint64_t present_qpc);

  bool ready() const { return control_ != nullptr && texture_ != nullptr; }
  std::uint32_t dropped_frames() const;

 private:
  // A security descriptor allowing only the interactive user and the system.
  // The default would allow any process on the machine to open the surface by
  // name and read the contents of the virtual display.
  static bool BuildSecurityAttributes(SECURITY_ATTRIBUTES& attributes,
                                      PSECURITY_DESCRIPTOR& descriptor);

  ID3D11Texture2D* texture_ = nullptr;
  IDXGIKeyedMutex* keyed_mutex_ = nullptr;
  HANDLE shared_handle_ = nullptr;
  HANDLE control_mapping_ = nullptr;
  SharedControlBlock* control_ = nullptr;
  HANDLE frame_event_ = nullptr;
  PSECURITY_DESCRIPTOR security_descriptor_ = nullptr;
  std::uint32_t instance_ = 0;
  std::uint64_t frame_index_ = 0;
};

}  // namespace ipd::driver
