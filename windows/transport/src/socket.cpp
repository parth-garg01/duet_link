#include "ipd/transport/socket.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include "ipd/common/log.h"

#if defined(_WIN32)
#include <iphlpapi.h>
#include <windows.h>
#endif

namespace ipd::transport {
namespace {

constexpr const char* kSubsystem = "socket";

std::atomic<bool> g_initialized{false};
std::mutex g_init_mutex;

#if defined(_WIN32)
// iphlpapi is only needed for interface enumeration, so it is loaded on demand
// rather than linked, keeping the import table small.
using GetAdaptersAddressesFn = ULONG(WINAPI*)(ULONG, ULONG, PVOID, PIP_ADAPTER_ADDRESSES, PULONG);

GetAdaptersAddressesFn AdaptersFn() {
  static GetAdaptersAddressesFn fn = [] {
    HMODULE m = LoadLibraryW(L"iphlpapi.dll");
    return m ? reinterpret_cast<GetAdaptersAddressesFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "GetAdaptersAddresses")))
             : nullptr;
  }();
  return fn;
}
#endif

bool IsPrivateIpv4(const std::string& address) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (std::sscanf(address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
  if (a == 10) return true;
  if (a == 172 && b >= 16 && b <= 31) return true;
  if (a == 192 && b == 168) return true;
  return false;
}

}  // namespace

bool SocketSubsystem::Initialize() {
#if defined(_WIN32)
  std::lock_guard<std::mutex> lock(g_init_mutex);
  if (g_initialized.load()) return true;
  WSADATA data;
  const int result = WSAStartup(MAKEWORD(2, 2), &data);
  if (result != 0) {
    IPD_ERROR(kSubsystem, "WSAStartup failed error=%d", result);
    return false;
  }
  g_initialized.store(true);
  return true;
#else
  g_initialized.store(true);
  return true;
#endif
}

void SocketSubsystem::Shutdown() {
#if defined(_WIN32)
  std::lock_guard<std::mutex> lock(g_init_mutex);
  if (!g_initialized.load()) return;
  WSACleanup();
  g_initialized.store(false);
#endif
}

int SocketSubsystem::LastError() {
#if defined(_WIN32)
  return WSAGetLastError();
#else
  return errno;
#endif
}

std::string SocketSubsystem::ErrorText(int code) {
  return ipd::common::FormatSystemError(static_cast<long>(code));
}

std::string SocketSubsystem::LastErrorText() { return ErrorText(LastError()); }

// ---------------------------------------------------------------------------
// TcpSocket
// ---------------------------------------------------------------------------

TcpSocket::~TcpSocket() { Close(); }

TcpSocket::TcpSocket(TcpSocket&& other) noexcept
    : handle_(other.handle_), peer_(std::move(other.peer_)) {
  other.handle_ = kInvalidSocket;
}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
  if (this != &other) {
    Close();
    handle_ = other.handle_;
    peer_ = std::move(other.peer_);
    other.handle_ = kInvalidSocket;
  }
  return *this;
}

void TcpSocket::Close() {
  if (handle_ == kInvalidSocket) return;
#if defined(_WIN32)
  // Shutdown first so the peer sees an orderly close rather than a reset.
  shutdown(handle_, SD_BOTH);
  closesocket(handle_);
#else
  shutdown(handle_, 2);
  close(handle_);
#endif
  handle_ = kInvalidSocket;
}

bool TcpSocket::SetNoDelay(bool enable) {
  if (!valid()) return false;
  const int value = enable ? 1 : 0;
  return setsockopt(handle_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&value),
                    sizeof(value)) == 0;
}

bool TcpSocket::SetReceiveTimeout(std::uint32_t ms) {
  if (!valid()) return false;
#if defined(_WIN32)
  const DWORD value = ms;
  return setsockopt(handle_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value),
                    sizeof(value)) == 0;
#else
  timeval tv{static_cast<long>(ms / 1000), static_cast<long>((ms % 1000) * 1000)};
  return setsockopt(handle_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
#endif
}

bool TcpSocket::SetSendTimeout(std::uint32_t ms) {
  if (!valid()) return false;
#if defined(_WIN32)
  const DWORD value = ms;
  return setsockopt(handle_, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value),
                    sizeof(value)) == 0;
#else
  timeval tv{static_cast<long>(ms / 1000), static_cast<long>((ms % 1000) * 1000)};
  return setsockopt(handle_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
#endif
}

bool TcpSocket::SetKeepAlive(bool enable) {
  if (!valid()) return false;
  const int value = enable ? 1 : 0;
  return setsockopt(handle_, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&value),
                    sizeof(value)) == 0;
}
