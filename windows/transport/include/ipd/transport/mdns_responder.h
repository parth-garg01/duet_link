// Multicast DNS service advertisement.
//
// The iPad client browses for _ipaddisplay._tcp using Network.framework, which
// speaks standard DNS-SD. Windows has no general purpose mDNS responder that a
// normal application can register a service with, so this implements the
// responder side directly: it listens on 224.0.0.251:5353, answers queries for
// its own service, and announces itself when it starts and stops.
//
// Scope is deliberately narrow. This is not a general mDNS stack. It answers
// only for the records it publishes, ignores everything else, and never caches
// or forwards. That keeps the attack surface of an always listening multicast
// socket about as small as it can be.
//
// Records published for instance "Parth Laptop":
//
//   _services._dns-sd._udp.local        PTR  _ipaddisplay._tcp.local
//   _ipaddisplay._tcp.local             PTR  Parth Laptop._ipaddisplay._tcp.local
//   Parth Laptop._ipaddisplay._tcp.local SRV  0 0 47800 parth-laptop.local
//   Parth Laptop._ipaddisplay._tcp.local TXT  txtvers=1 proto=1 ...
//   parth-laptop.local                  A    192.168.1.20
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipd/transport/socket.h"

namespace ipd::transport {

struct MdnsServiceConfig {
  std::string instance_name;   // shown in the iPad device list
  std::string service_type = "_ipaddisplay._tcp";
  std::string host_name;       // without the .local suffix
  std::string ipv4_address;
  std::uint16_t port = 47800;
  std::map<std::string, std::string> txt_records;
  std::uint32_t ttl_seconds = 120;
};

class MdnsResponder {
 public:
  MdnsResponder();
  ~MdnsResponder();

  MdnsResponder(const MdnsResponder&) = delete;
  MdnsResponder& operator=(const MdnsResponder&) = delete;

  // Starts the responder and sends the initial announcements. Returns false if
  // the multicast socket cannot be opened, which on Windows almost always means
  // another responder already holds port 5353 or the firewall blocked it.
  bool Start(const MdnsServiceConfig& config);

  // Sends goodbye records with a zero TTL so clients drop the service at once
  // instead of waiting for it to age out, then stops the listener.
  void Stop();

  bool running() const { return running_.load(); }

  // Republishes the TXT record, used when the advertised state changes such as
  // the host becoming busy with an existing session.
  void UpdateTxtRecord(const std::string& key, const std::string& value);

  struct Stats {
    std::uint64_t queries_received = 0;
    std::uint64_t queries_answered = 0;
    std::uint64_t packets_malformed = 0;
    std::uint64_t announcements_sent = 0;
  };
  Stats stats() const;

 private:
  void ListenLoop();
  void SendAnnouncement(bool goodbye);

  // Builds a response containing whichever of the four record types the query
  // asked for. Returns an empty vector when nothing matched.
  std::vector<std::uint8_t> BuildResponse(const std::vector<std::uint8_t>& query,
                                          bool& unicast_requested) const;

  MdnsServiceConfig config_;
  mutable std::mutex config_mutex_;
  UdpSocket socket_;
  std::thread thread_;
  std::atomic<bool> running_{false};

  // Mutable because BuildResponse is const but still has to count the packets
  // it rejected.
  mutable std::atomic<std::uint64_t> queries_received_{0};
  mutable std::atomic<std::uint64_t> queries_answered_{0};
  mutable std::atomic<std::uint64_t> packets_malformed_{0};
  mutable std::atomic<std::uint64_t> announcements_sent_{0};
};

// Exposed for unit testing. Encodes "a.b.local" as length prefixed labels.
void EncodeDnsName(const std::string& name, std::vector<std::uint8_t>& out);

// Decodes a name starting at offset, following compression pointers. Returns
// false on a malformed name, an out of range pointer, or a pointer loop.
bool DecodeDnsName(const std::vector<std::uint8_t>& packet, std::size_t offset, std::string& out,
                   std::size_t& bytes_consumed);

}  // namespace ipd::transport
