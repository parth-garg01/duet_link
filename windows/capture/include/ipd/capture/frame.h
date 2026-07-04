// The unit of work that travels from acquisition to the encoder.
//
// A frame is either GPU resident (an ID3D11Texture2D the encoder can consume
// without a round trip through system memory) or CPU resident (a plain BGRA
// buffer, used by the synthetic source and by any fallback path). The GPU form
// is strongly preferred: copying a 2560x1440 surface to system memory and back
// costs several milliseconds and a large amount of bandwidth for nothing.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#if defined(IPD_HAVE_D3D11)
#include <d3d11.h>
#endif

namespace ipd::capture {

// A single Direct3D texture reference with a release that runs on destruction.
// Deliberately minimal rather than pulling in a COM smart pointer library.
#if defined(IPD_HAVE_D3D11)
template <typename T>
class ComRef {
 public:
  ComRef() = default;
  explicit ComRef(T* ptr) : ptr_(ptr) {}
  ~ComRef() { Reset(); }

  ComRef(const ComRef& other) : ptr_(other.ptr_) {
    if (ptr_ != nullptr) ptr_->AddRef();
  }

  ComRef& operator=(const ComRef& other) {
    if (this != &other) {
      Reset();
      ptr_ = other.ptr_;
      if (ptr_ != nullptr) ptr_->AddRef();
    }
    return *this;
  }

  ComRef(ComRef&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }

  ComRef& operator=(ComRef&& other) noexcept {
    if (this != &other) {
      Reset();
      ptr_ = other.ptr_;
      other.ptr_ = nullptr;
    }
    return *this;
  }

  void Reset() {
    if (ptr_ != nullptr) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

  // Takes ownership of an already referenced pointer.
  void Attach(T* ptr) {
    Reset();
    ptr_ = ptr;
  }

  T* Get() const { return ptr_; }
  T** GetAddressOf() {
    Reset();
    return &ptr_;
  }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

 private:
  T* ptr_ = nullptr;
};
#endif

enum class FrameFormat {
  kUnknown,
  kBgra8,  // what the display pipeline produces
  kNv12,   // what the hardware encoder wants
};

struct Frame {
  std::uint32_t frame_id = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  FrameFormat format = FrameFormat::kUnknown;

  // Host monotonic microseconds at the moment the frame became available. This
  // single value is what every latency measurement downstream is derived from,
  // so it is set once at acquisition and never recomputed.
  std::uint64_t capture_us = 0;

  // Frames the source skipped between this one and the previous delivery.
  // Non zero means the consumer is not keeping up, which the diagnostics show
  // rather than hide.
  std::uint32_t skipped_since_previous = 0;

  // True when the source knows nothing changed. The encoder may reuse the
  // previous frame's output rather than spending bitrate on an identical image.
  bool is_duplicate = false;

#if defined(IPD_HAVE_D3D11)
  ComRef<ID3D11Texture2D> texture;
#endif

  // Populated only for CPU resident frames. Rows are pitch bytes apart, which
  // is not always width * 4.
  std::vector<std::uint8_t> pixels;
  std::uint32_t pitch = 0;

  bool is_gpu_resident() const {
#if defined(IPD_HAVE_D3D11)
    return static_cast<bool>(texture);
#else
    return false;
#endif
  }

  bool valid() const { return width > 0 && height > 0 && (is_gpu_resident() || !pixels.empty()); }
};

}  // namespace ipd::capture
