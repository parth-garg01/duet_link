// Thin RAII wrappers over Winsock.
//
// Nothing here hides errors. Every call that can fail reports the Winsock error
// code, because the difference between "port already in use" and "firewall
// blocked the bind" is exactly what the user needs to be told.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
inline constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
inline constexpr SocketHandle kInvalidSocket = -1;
#endif

namespace ipd::transport {

// Initializes Winsock once per process and shuts it down at exit.
class SocketSubsystem {
 public:
  static bool Initialize();
  static void Shutdown();
  static int LastError();
  static std::string LastErrorText();
  static std::string ErrorText(int code);
};

struct Endpoint {
  std::string address;  // dotted quad
  std::uint16_t port = 0;

  std::string ToString() const { return address + ":" + std::to_string(port); }
  bool operator==(const Endpoint& o) const { return address == o.address && port == o.port; }
};

class TcpSocket {
 public:
  TcpSocket() = default;
  explicit TcpSocket(SocketHandle handle) : handle_(handle) {}
  ~TcpSocket();

  TcpSocket(const TcpSocket&) = delete;
  TcpSocket& operator=(const TcpSocket&) = delete;
  TcpSocket(TcpSocket&& other) noexcept;
  TcpSocket& operator=(TcpSocket&& other) noexcept;

  bool valid() const { return handle_ != kInvalidSocket; }
  SocketHandle handle() const { return handle_; }
  void Close();

  // Disables Nagle. Control messages are small and latency sensitive, and
  // waiting to coalesce them would delay the handshake and every ping.
  bool SetNoDelay(bool enable);
  bool SetReceiveTimeout(std::uint32_t ms);
  bool SetSendTimeout(std::uint32_t ms);
  bool SetKeepAlive(bool enable);

  // Returns bytes transferred, 0 on a clean close, or -1 on error.
  int Send(const void* data, std::size_t len);
  int Receive(void* data, std::size_t len);

  // Sends the whole buffer or fails. Partial sends are retried internally.
  bool SendAll(const void* data, std::size_t len);

  Endpoint peer() const { return peer_; }
  void set_peer(const Endpoint& peer) { peer_ = peer; }

 private:
  SocketHandle handle_ = kInvalidSocket;
  Endpoint peer_;
};

class TcpListener {
 public:
  ~TcpListener();

  // Binds to the given port on all interfaces. Reports the specific failure so
  // the caller can distinguish a port conflict from a permission problem.
  bool Listen(std::uint16_t port, int backlog = 4);

  // Waits up to timeout_ms for an inbound connection. Returns an invalid socket
  // on timeout, which is not an error.
  TcpSocket Accept(std::uint32_t timeout_ms, bool& timed_out);

  void Close();
  bool valid() const { return handle_ != kInvalidSocket; }
  std::uint16_t port() const { return port_; }

 private:
  SocketHandle handle_ = kInvalidSocket;
  std::uint16_t port_ = 0;
};

class UdpSocket {
 public:
  ~UdpSocket();

  // port 0 asks the operating system to choose one, which is then readable
  // through local_port(). reuse_address must be set for mDNS, where port 5353
  // is shared with any other responder on the machine, and must be left off
  // everywhere else so a port conflict is reported instead of hidden.
  bool Bind(std::uint16_t port, bool reuse_address = false);
  bool SetSendBufferSize(int bytes);
  bool SetReceiveBufferSize(int bytes);
  bool SetReceiveTimeout(std::uint32_t ms);
  bool SetBroadcast(bool enable);
  bool JoinMulticastGroup(const std::string& group_address, const std::string& interface_address);
  bool SetMulticastTtl(int ttl);
  bool SetMulticastLoopback(bool enable);
  bool SetMulticastInterface(const std::string& interface_address);
  bool SetReuseAddress(bool enable);

  int SendTo(const void* data, std::size_t len, const Endpoint& destination);
  int ReceiveFrom(void* data, std::size_t len, Endpoint& source);

  void Close();
  bool valid() const { return handle_ != kInvalidSocket; }
  std::uint16_t local_port() const { return local_port_; }
  SocketHandle handle() const { return handle_; }

 private:
  SocketHandle handle_ = kInvalidSocket;
  std::uint16_t local_port_ = 0;
};

// Local IPv4 addresses, loopback excluded. Used to advertise the host over mDNS
// and to tell the user which network the service is reachable on.
struct NetworkInterfaceInfo {
  std::string name;
  std::string address;
  std::string netmask;
  bool is_wireless = false;
};

std::vector<NetworkInterfaceInfo> EnumerateLocalInterfaces();

// The address most likely to be the one an iPad on the same Wi-Fi will use.
// Prefers a wireless interface, then any private range address.
std::string PreferredLocalAddress();

std::string HostName();

}  // namespace ipd::transport
