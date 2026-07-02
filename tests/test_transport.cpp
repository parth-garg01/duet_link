// Transport tests: DNS name coding, control channel framing over a real
// loopback socket, and the media sender.
//
// These use actual sockets on the loopback interface rather than mocks. The
// bugs that matter in this layer are partial reads, message boundaries and
// timeouts, and none of those reproduce against a mock.

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "ipd/common/time.h"
#include "ipd/transport/control_channel.h"
#include "ipd/transport/mdns_responder.h"
#include "ipd/transport/media_sender.h"
#include "ipd/transport/socket.h"
#include "test_framework.h"

using namespace ipd::transport;
using namespace ipd::protocol;

namespace {

// Connects a client socket to a listener already bound on loopback.
bool ConnectLoopback(std::uint16_t port, TcpSocket& out) {
  SocketHandle handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (handle == kInvalidSocket) return false;

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

  if (connect(handle, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    closesocket(handle);
    return false;
  }
  out = TcpSocket(handle);
  out.SetNoDelay(true);
  return true;
}

// Brings up a listener on an operating system chosen port and returns both ends
// of an established connection.
bool MakeConnectedPair(TcpListener& listener, TcpSocket& client, TcpSocket& server) {
  if (!listener.Listen(0)) return false;

  std::atomic<bool> connected{false};
  std::thread connector([&] { connected.store(ConnectLoopback(listener.port(), client)); });

  bool timed_out = false;
  server = listener.Accept(3000, timed_out);
  connector.join();

  return connected.load() && server.valid();
}

}  // namespace

// ---------------------------------------------------------------------------
// DNS name encoding
// ---------------------------------------------------------------------------

IPD_TEST(DnsNameEncodesAsLengthPrefixedLabels) {
  std::vector<std::uint8_t> encoded;
  EncodeDnsName("_ipaddisplay._tcp.local", encoded);

  // 12 _ipaddisplay 4 _tcp 5 local 0
  IPD_EXPECT_EQ(encoded[0], std::uint8_t{12});
  IPD_EXPECT_EQ(encoded[13], std::uint8_t{4});
  IPD_EXPECT_EQ(encoded[18], std::uint8_t{5});
  IPD_EXPECT_EQ(encoded.back(), std::uint8_t{0});
}

IPD_TEST(DnsNameRoundTrips) {
  std::vector<std::uint8_t> encoded;
  EncodeDnsName("host.local", encoded);

  std::string decoded;
  std::size_t consumed = 0;
  IPD_EXPECT_TRUE(DecodeDnsName(encoded, 0, decoded, consumed));
  IPD_EXPECT_STREQ(decoded, "host.local");
  IPD_EXPECT_EQ(consumed, encoded.size());
}

IPD_TEST(DnsNameDecodeFollowsACompressionPointer) {
  std::vector<std::uint8_t> packet;
  packet.resize(12, 0);  // stand in for a DNS header
  const std::size_t target = packet.size();
  EncodeDnsName("local", packet);

  const std::size_t pointer_at = packet.size();
  packet.push_back(0xC0 | static_cast<std::uint8_t>((target >> 8) & 0x3F));
  packet.push_back(static_cast<std::uint8_t>(target & 0xFF));

  std::string decoded;
  std::size_t consumed = 0;
  IPD_EXPECT_TRUE(DecodeDnsName(packet, pointer_at, decoded, consumed));
  IPD_EXPECT_STREQ(decoded, "local");
  IPD_EXPECT_EQ(consumed, std::size_t{2});
}

IPD_TEST(DnsNameDecodeRejectsAPointerLoop) {
  // A packet whose pointer points at itself would spin forever without the
  // jump limit. This is a denial of service in one crafted datagram.
  std::vector<std::uint8_t> packet;
  packet.resize(12, 0);
  packet.push_back(0xC0);
  packet.push_back(12);  // points back at itself

  std::string decoded;
  std::size_t consumed = 0;
  IPD_EXPECT_FALSE(DecodeDnsName(packet, 12, decoded, consumed));
}

IPD_TEST(DnsNameDecodeRejectsAnOutOfRangePointer) {
  std::vector<std::uint8_t> packet = {0xC0, 0xFF};
  std::string decoded;
  std::size_t consumed = 0;
  IPD_EXPECT_FALSE(DecodeDnsName(packet, 0, decoded, consumed));
}

IPD_TEST(DnsNameDecodeRejectsALabelRunningPastTheBuffer) {
  const std::vector<std::uint8_t> packet = {10, 'a', 'b', 'c'};  // claims 10, has 3
  std::string decoded;
  std::size_t consumed = 0;
  IPD_EXPECT_FALSE(DecodeDnsName(packet, 0, decoded, consumed));
}

IPD_TEST(DnsNameDecodeHandlesRandomGarbageWithoutCrashing) {
  std::uint32_t state = 987654321;
  for (int iteration = 0; iteration < 3000; ++iteration) {
    std::vector<std::uint8_t> packet(64);
    for (auto& b : packet) {
      state = state * 1103515245u + 12345u;
      b = static_cast<std::uint8_t>((state >> 16) & 0xFF);
    }
    std::string decoded;
    std::size_t consumed = 0;
    DecodeDnsName(packet, 0, decoded, consumed);  // must not crash
  }
  IPD_EXPECT_TRUE(true);
}

// ---------------------------------------------------------------------------
// Control channel over a real socket
// ---------------------------------------------------------------------------

IPD_TEST(ControlChannelDeliversAWholeMessage) {
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel client(std::move(client_socket));
  ControlChannel server(std::move(server_socket));

  HelloMessage hello;
  hello.device_id = "device-1";
  hello.device_name = "Test iPad";
  hello.os_version = "iPadOS 18";
  hello.app_version = "0.1.0";
  IPD_EXPECT_TRUE(client.SendMessage(ControlType::kHello, hello));

  ControlMessage received;
  ChannelError error = ChannelError::kNone;
  IPD_EXPECT_TRUE(server.Receive(received, 3000, error));
  IPD_EXPECT_TRUE(received.header.type == ControlType::kHello);

  HelloMessage decoded;
  auto reader = received.reader();
  IPD_EXPECT_TRUE(HelloMessage::Decode(reader, decoded));
  IPD_EXPECT_STREQ(decoded.device_name, "Test iPad");
}

IPD_TEST(ControlChannelSeparatesBackToBackMessages) {
  // TCP may coalesce these into one read. The framing layer is what has to put
  // the boundary back, and getting this wrong is the classic bug in this layer.
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel client(std::move(client_socket));
  ControlChannel server(std::move(server_socket));

  for (int i = 0; i < 20; ++i) {
    PingMessage ping;
    ping.sequence = static_cast<std::uint32_t>(i);
    ping.sent_us = static_cast<std::uint64_t>(i) * 1000;
    client.SendMessage(ControlType::kPing, ping);
  }

  for (int i = 0; i < 20; ++i) {
    ControlMessage received;
    ChannelError error = ChannelError::kNone;
    IPD_EXPECT_TRUE(server.Receive(received, 3000, error));
    PingMessage ping;
    auto reader = received.reader();
    IPD_EXPECT_TRUE(PingMessage::Decode(reader, ping));
    IPD_EXPECT_EQ(ping.sequence, static_cast<std::uint32_t>(i));
  }
  IPD_EXPECT_EQ(server.messages_received(), 20ull);
}

IPD_TEST(ControlChannelReassemblesAMessageSplitAcrossReads) {
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  // A large capabilities message, sent one byte at a time with pauses. Nothing
  // may be delivered until the last byte arrives.
  CapabilitiesMessage caps;
  for (int i = 0; i < 30; ++i) {
    caps.supported_modes.push_back({1920, 1080, 60});
  }
  caps.supported_codecs = {CodecId::kH264};
  std::vector<std::uint8_t> payload;
  caps.Encode(payload);
  const auto frame = BuildControlFrame(ControlType::kCapabilities, 1, payload);

  ControlChannel server(std::move(server_socket));

  std::thread trickle([&client_socket, &frame] {
    for (std::size_t i = 0; i < frame.size(); ++i) {
      client_socket.Send(frame.data() + i, 1);
      if (i % 20 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  ControlMessage received;
  ChannelError error = ChannelError::kNone;
  const bool got = server.Receive(received, 5000, error);
  trickle.join();

  IPD_EXPECT_TRUE(got);
  if (!got) return;
  IPD_EXPECT_EQ(received.payload.size(), payload.size());

  CapabilitiesMessage decoded;
  auto reader = received.reader();
  IPD_EXPECT_TRUE(CapabilitiesMessage::Decode(reader, decoded));
  IPD_EXPECT_EQ(decoded.supported_modes.size(), std::size_t{30});
}

IPD_TEST(ControlChannelRejectsAMalformedHeaderAndClosesTheConnection) {
  // There is no way to resynchronize a byte stream after a bad header, so the
  // connection has to end rather than continue reading noise as messages.
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel server(std::move(server_socket));

  const std::uint8_t garbage[32] = {0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA};
  client_socket.SendAll(garbage, sizeof(garbage));

  ControlMessage received;
  ChannelError error = ChannelError::kNone;
  IPD_EXPECT_FALSE(server.Receive(received, 2000, error));
  IPD_EXPECT_TRUE(error == ChannelError::kMalformedMessage);
  IPD_EXPECT_FALSE(server.connected());
}

IPD_TEST(ControlChannelReportsPeerClose) {
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel server(std::move(server_socket));
  client_socket.Close();

  ControlMessage received;
  ChannelError error = ChannelError::kNone;
  IPD_EXPECT_FALSE(server.Receive(received, 2000, error));
  IPD_EXPECT_TRUE(error == ChannelError::kPeerClosed);
}

IPD_TEST(ControlChannelTimesOutWithoutFailing) {
  // An idle connection is normal. A timeout must not be treated as an error or
  // every quiet second would drop the session.
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel server(std::move(server_socket));

  ControlMessage received;
  ChannelError error = ChannelError::kNone;
  IPD_EXPECT_FALSE(server.Receive(received, 150, error));
  IPD_EXPECT_TRUE(error == ChannelError::kTimeout);
  IPD_EXPECT_TRUE(server.connected());
}

IPD_TEST(ControlChannelRefusesToSendAnOversizedPayload) {
  SocketSubsystem::Initialize();

  TcpListener listener;
  TcpSocket client_socket;
  TcpSocket server_socket;
  IPD_EXPECT_TRUE(MakeConnectedPair(listener, client_socket, server_socket));
  if (!server_socket.valid()) return;

  ControlChannel client(std::move(client_socket));
  const std::vector<std::uint8_t> oversized(kMaxControlPayloadBytes + 1, 0);
  IPD_EXPECT_FALSE(client.Send(ControlType::kHello, oversized));
}

// ---------------------------------------------------------------------------
// Media sender
// ---------------------------------------------------------------------------

IPD_TEST(MediaSenderFragmentsAFrameAcrossTheWire) {
  SocketSubsystem::Initialize();

  UdpSocket receiver;
  IPD_EXPECT_TRUE(receiver.Bind(0));
  receiver.SetReceiveTimeout(1500);
  receiver.SetReceiveBufferSize(4 * 1024 * 1024);

  MediaSender sender;
  IPD_EXPECT_TRUE(sender.Open(0));
  sender.SetDestination(Endpoint{"127.0.0.1", receiver.local_port()}, 0xABCDEF01);

  std::vector<std::uint8_t> frame(50000);
  for (std::size_t i = 0; i < frame.size(); ++i) {
    frame[i] = static_cast<std::uint8_t>(i & 0xFF);
  }

  std::atomic<bool> done{false};
  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame completed;
  std::atomic<bool> reassembled{false};

  std::thread receive_thread([&] {
    std::vector<std::uint8_t> buffer(2048);
    while (!done.load()) {
      Endpoint source;
      const int received = receiver.ReceiveFrom(buffer.data(), buffer.size(), source);
      if (received <= 0) continue;
      if (reassembler.Push(buffer.data(), static_cast<std::size_t>(received), 0xABCDEF01,
                           completed)) {
        reassembled.store(true);
        break;
      }
    }
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  IPD_EXPECT_TRUE(sender.SendFrame(1, 123456, true, true, frame.data(), frame.size()));

  for (int i = 0; i < 200 && !reassembled.load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  done.store(true);
  receive_thread.join();

  IPD_EXPECT_TRUE(reassembled.load());
  if (reassembled.load()) {
    IPD_EXPECT_EQ(completed.frame_id, 1u);
    IPD_EXPECT_EQ(completed.capture_us, 123456ull);
    IPD_EXPECT_TRUE(completed.keyframe);
    IPD_EXPECT_TRUE(completed.data == frame);
  }

  const auto stats = sender.stats();
  IPD_EXPECT_EQ(stats.frames_sent, 1ull);
  IPD_EXPECT_TRUE(stats.datagrams_sent > 1);
}

IPD_TEST(MediaSenderRefusesToSendWithoutADestination) {
  MediaSender sender;
  IPD_EXPECT_TRUE(sender.Open(0));
  const std::vector<std::uint8_t> frame(1000, 0);
  IPD_EXPECT_FALSE(sender.SendFrame(1, 0, true, false, frame.data(), frame.size()));
}

IPD_TEST(MediaFeedbackRoundTrips) {
  MediaFeedback in;
  in.last_frame_id = 4242;
  in.frames_received = 3600;
  in.frames_incomplete = 3;
  in.packets_lost = 17;
  in.jitter_us = 850;
  in.client_time_us = 999999999;

  std::vector<std::uint8_t> payload;
  EncodeMediaFeedback(in, payload);

  MediaFeedback out;
  IPD_EXPECT_TRUE(DecodeMediaFeedback(payload.data(), payload.size(), out));
  IPD_EXPECT_EQ(out.last_frame_id, 4242u);
  IPD_EXPECT_EQ(out.packets_lost, 17u);
  IPD_EXPECT_EQ(out.client_time_us, 999999999ull);
}

IPD_TEST(MediaFeedbackRejectsATruncatedPayload) {
  const std::vector<std::uint8_t> truncated(4, 0);
  MediaFeedback out;
  IPD_EXPECT_FALSE(DecodeMediaFeedback(truncated.data(), truncated.size(), out));
}

IPD_TEST(LocalInterfaceEnumerationReturnsSomething) {
  SocketSubsystem::Initialize();
  const auto interfaces = EnumerateLocalInterfaces();
  // A machine with no network at all is possible, so this only checks that the
  // preferred address is always usable rather than empty.
  const std::string preferred = PreferredLocalAddress();
  IPD_EXPECT_FALSE(preferred.empty());
  IPD_EXPECT_FALSE(HostName().empty());
  (void)interfaces;
}

IPD_TEST_MAIN("transport")
