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

int TcpSocket::Send(const void* data, std::size_t len) {
  if (!valid()) return -1;
  return static_cast<int>(send(handle_, static_cast<const char*>(data), static_cast<int>(len), 0));
}

int TcpSocket::Receive(void* data, std::size_t len) {
  if (!valid()) return -1;
  return static_cast<int>(recv(handle_, static_cast<char*>(data), static_cast<int>(len), 0));
}

bool TcpSocket::SendAll(const void* data, std::size_t len) {
  const auto* cursor = static_cast<const char*>(data);
  std::size_t remaining = len;
  while (remaining > 0) {
    const int sent = Send(cursor, remaining);
    if (sent <= 0) return false;
    cursor += sent;
    remaining -= static_cast<std::size_t>(sent);
  }
  return true;
}

// ---------------------------------------------------------------------------
// TcpListener
// ---------------------------------------------------------------------------

TcpListener::~TcpListener() { Close(); }

bool TcpListener::Listen(std::uint16_t port, int backlog) {
  Close();
  if (!SocketSubsystem::Initialize()) return false;

  handle_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (handle_ == kInvalidSocket) {
    IPD_ERROR(kSubsystem, "cannot create the control socket: %s",
              SocketSubsystem::LastErrorText().c_str());
    return false;
  }

  // Deliberately not setting SO_REUSEADDR. On Windows it allows a second
  // process to steal a port that is already in use, which would silently break
  // an already running instance instead of reporting the conflict here.
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(port);

  if (bind(handle_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    const int error = SocketSubsystem::LastError();
    IPD_ERROR(kSubsystem, "cannot bind the control port %u: %s", port,
              SocketSubsystem::ErrorText(error).c_str());
    Close();
    return false;
  }

  if (listen(handle_, backlog) != 0) {
    IPD_ERROR(kSubsystem, "cannot listen on port %u: %s", port,
              SocketSubsystem::LastErrorText().c_str());
    Close();
    return false;
  }

  // Port 0 means the operating system chose, so read back what it picked.
  sockaddr_in bound{};
  int bound_len = sizeof(bound);
  if (getsockname(handle_, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
    port_ = ntohs(bound.sin_port);
  } else {
    port_ = port;
  }

  IPD_INFO(kSubsystem, "control listener ready port=%u", port_);
  return true;
}

TcpSocket TcpListener::Accept(std::uint32_t timeout_ms, bool& timed_out) {
  timed_out = false;
  if (!valid()) return TcpSocket();

  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(handle_, &read_set);
  timeval tv{static_cast<long>(timeout_ms / 1000), static_cast<long>((timeout_ms % 1000) * 1000)};

  const int ready = select(static_cast<int>(handle_ + 1), &read_set, nullptr, nullptr, &tv);
  if (ready == 0) {
    timed_out = true;
    return TcpSocket();
  }
  if (ready < 0) return TcpSocket();

  sockaddr_in peer{};
  int peer_len = sizeof(peer);
  const SocketHandle client = accept(handle_, reinterpret_cast<sockaddr*>(&peer), &peer_len);
  if (client == kInvalidSocket) return TcpSocket();

  TcpSocket socket(client);
  char text[INET_ADDRSTRLEN] = {};
  inet_ntop(AF_INET, &peer.sin_addr, text, sizeof(text));
  socket.set_peer(Endpoint{text, ntohs(peer.sin_port)});
  socket.SetNoDelay(true);
  return socket;
}

void TcpListener::Close() {
  if (handle_ == kInvalidSocket) return;
#if defined(_WIN32)
  closesocket(handle_);
#else
  close(handle_);
#endif
  handle_ = kInvalidSocket;
}

// ---------------------------------------------------------------------------
// UdpSocket
// ---------------------------------------------------------------------------

UdpSocket::~UdpSocket() { Close(); }

bool UdpSocket::Bind(std::uint16_t port, bool reuse_address) {
  Close();
  if (!SocketSubsystem::Initialize()) return false;

  handle_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (handle_ == kInvalidSocket) {
    IPD_ERROR(kSubsystem, "cannot create a UDP socket: %s",
              SocketSubsystem::LastErrorText().c_str());
    return false;
  }

  // Address reuse has to be set before bind to have any effect.
  if (reuse_address) {
    const int enable = 1;
    setsockopt(handle_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&enable),
               sizeof(enable));
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(port);

  if (bind(handle_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    IPD_ERROR(kSubsystem, "cannot bind UDP port %u: %s", port,
              SocketSubsystem::LastErrorText().c_str());
    Close();
    return false;
  }

  sockaddr_in bound{};
  int bound_len = sizeof(bound);
  if (getsockname(handle_, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
    local_port_ = ntohs(bound.sin_port);
  } else {
    local_port_ = port;
  }

#if defined(_WIN32)
  // Without this, a single ICMP port unreachable from a client that has gone
  // away makes every later recvfrom on this socket fail with WSAECONNRESET.
  // For a connectionless media socket that is not a useful signal.
  DWORD behaviour = 0;
  DWORD returned = 0;
  constexpr DWORD kSioUdpConnReset = 0x9800000C;
  WSAIoctl(handle_, kSioUdpConnReset, &behaviour, sizeof(behaviour), nullptr, 0, &returned, nullptr,
           nullptr);
#endif
  return true;
}

bool UdpSocket::SetSendBufferSize(int bytes) {
  if (!valid()) return false;
  return setsockopt(handle_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bytes),
                    sizeof(bytes)) == 0;
}

bool UdpSocket::SetReceiveBufferSize(int bytes) {
  if (!valid()) return false;
  return setsockopt(handle_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes),
                    sizeof(bytes)) == 0;
}

bool UdpSocket::SetReceiveTimeout(std::uint32_t ms) {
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

bool UdpSocket::SetBroadcast(bool enable) {
  if (!valid()) return false;
  const int value = enable ? 1 : 0;
  return setsockopt(handle_, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&value),
                    sizeof(value)) == 0;
}
