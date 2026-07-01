// Protocol serialization, validation, and hostile input tests.
//
// The security requirements say that a malformed packet must never crash the
// application and that client supplied sizes are never to be trusted. Those two
// rules are what most of this file exists to check.

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "ipd/protocol/buffer.h"
#include "ipd/protocol/crypto.h"
#include "ipd/protocol/media_packet.h"
#include "ipd/protocol/messages.h"
#include "test_framework.h"

using namespace ipd::protocol;

// ---------------------------------------------------------------------------
// ByteReader and ByteWriter
// ---------------------------------------------------------------------------

IPD_TEST(ByteWriterAndReaderRoundTrip) {
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U8(0x12);
  w.U16(0x3456);
  w.U32(0x789abcdeu);
  w.U64(0x0123456789abcdefull);
  w.F32(1.5f);
  w.String("hello");
  w.Blob({1, 2, 3, 4});

  ByteReader r(buffer);
  IPD_EXPECT_EQ(r.U8(), 0x12u);
  IPD_EXPECT_EQ(r.U16(), 0x3456u);
  IPD_EXPECT_EQ(r.U32(), 0x789abcdeu);
  IPD_EXPECT_EQ(r.U64(), 0x0123456789abcdefull);
  IPD_EXPECT_NEAR(r.F32(), 1.5, 0.0001);
  IPD_EXPECT_STREQ(r.String(64), "hello");
  const auto blob = r.Blob(64);
  IPD_EXPECT_EQ(blob.size(), std::size_t{4});
  IPD_EXPECT_EQ(blob[3], std::uint8_t{4});
  IPD_EXPECT_TRUE(r.ok());
  IPD_EXPECT_EQ(r.remaining(), std::size_t{0});
}

IPD_TEST(ByteReaderFailsOnTruncatedInput) {
  const std::vector<std::uint8_t> buffer = {0x01, 0x02};
  ByteReader r(buffer.data(), buffer.size());
  r.U32();  // wants four bytes, only two exist
  IPD_EXPECT_FALSE(r.ok());
  // Once failed it stays failed and keeps returning zeroes rather than garbage.
  IPD_EXPECT_EQ(r.U8(), std::uint8_t{0});
  IPD_EXPECT_FALSE(r.ok());
}

IPD_TEST(ByteReaderRejectsOversizedString) {
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U16(1000);  // claims a thousand bytes
  w.Bytes("short", 5);

  ByteReader r(buffer);
  const std::string s = r.String(kMaxStringBytes);
  IPD_EXPECT_FALSE(r.ok());
  IPD_EXPECT_TRUE(s.empty());
}

IPD_TEST(ByteReaderRejectsBlobLongerThanBuffer) {
  // The classic attack: a length field far larger than the data that follows.
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U32(0xFFFFFFFFu);
  w.U8(0xAA);

  ByteReader r(buffer);
  const auto blob = r.Blob(kMaxControlPayloadBytes);
  IPD_EXPECT_FALSE(r.ok());
  IPD_EXPECT_TRUE(blob.empty());
}

IPD_TEST(ByteReaderCountRejectsAbsurdElementCounts) {
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U32(100000);

  ByteReader r(buffer);
  const std::uint32_t n = r.Count(kMaxArrayElements);
  IPD_EXPECT_FALSE(r.ok());
  IPD_EXPECT_EQ(n, 0u);
}

// ---------------------------------------------------------------------------
// Control header
// ---------------------------------------------------------------------------

IPD_TEST(ControlHeaderRoundTrip) {
  ControlHeader h;
  h.type = ControlType::kDisplayConfig;
  h.payload_length = 42;
  h.sequence = 7;

  std::vector<std::uint8_t> buffer;
  h.Encode(buffer);
  IPD_EXPECT_EQ(buffer.size(), kControlHeaderBytes);

  const auto decoded = ControlHeader::Decode(buffer.data(), buffer.size());
  IPD_EXPECT_TRUE(decoded.has_value());
  if (!decoded) return;
  IPD_EXPECT_EQ(static_cast<int>(decoded->type), static_cast<int>(ControlType::kDisplayConfig));
  IPD_EXPECT_EQ(decoded->payload_length, 42u);
  IPD_EXPECT_EQ(decoded->sequence, 7u);
  IPD_EXPECT_EQ(decoded->version, kProtocolVersion);
}

IPD_TEST(ControlHeaderRejectsBadMagic) {
  ControlHeader h;
  h.magic = 0xDEADBEEF;
  h.type = ControlType::kPing;
  std::vector<std::uint8_t> buffer;
  h.Encode(buffer);
  IPD_EXPECT_FALSE(ControlHeader::Decode(buffer.data(), buffer.size()).has_value());
}

IPD_TEST(ControlHeaderRejectsUnsupportedVersion) {
  ControlHeader h;
  h.version = 9999;
  h.type = ControlType::kPing;
  std::vector<std::uint8_t> buffer;
  h.Encode(buffer);
  IPD_EXPECT_FALSE(ControlHeader::Decode(buffer.data(), buffer.size()).has_value());
}

IPD_TEST(ControlHeaderRejectsUnknownType) {
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U32(kControlMagic);
  w.U16(kProtocolVersion);
  w.U16(60000);  // no such message
  w.U32(0);
  w.U32(0);
  IPD_EXPECT_FALSE(ControlHeader::Decode(buffer.data(), buffer.size()).has_value());
}

IPD_TEST(ControlHeaderRejectsOversizedPayloadDeclaration) {
  // The header is where an attacker would try to make the server reserve
  // hundreds of megabytes before a single payload byte has been received.
  std::vector<std::uint8_t> buffer;
  ByteWriter w(buffer);
  w.U32(kControlMagic);
  w.U16(kProtocolVersion);
  w.U16(static_cast<std::uint16_t>(ControlType::kHello));
  w.U32(0x7FFFFFFFu);
  w.U32(0);
  IPD_EXPECT_FALSE(ControlHeader::Decode(buffer.data(), buffer.size()).has_value());
}

IPD_TEST(ControlHeaderRejectsShortBuffer) {
  const std::vector<std::uint8_t> buffer(kControlHeaderBytes - 1, 0);
  IPD_EXPECT_FALSE(ControlHeader::Decode(buffer.data(), buffer.size()).has_value());
  IPD_EXPECT_FALSE(ControlHeader::Decode(nullptr, 0).has_value());
}

// ---------------------------------------------------------------------------
// Message payloads
// ---------------------------------------------------------------------------

IPD_TEST(HelloRoundTrip) {
  HelloMessage in;
  in.device_id = "9E1C7C36-2C41-4A1E-9F5F-2B6D4C7E0A11";
  in.device_name = "Parth iPad Pro";
  in.os_version = "iPadOS 18.2";
  in.app_version = "0.1.0";

  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  HelloMessage out;
  IPD_EXPECT_TRUE(HelloMessage::Decode(r, out));
  IPD_EXPECT_STREQ(out.device_id, in.device_id);
  IPD_EXPECT_STREQ(out.device_name, in.device_name);
  IPD_EXPECT_EQ(out.protocol_version, kProtocolVersion);
}

IPD_TEST(HelloRejectsEmptyDeviceId) {
  HelloMessage in;
  in.device_id = "";
  in.device_name = "anonymous";
  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  HelloMessage out;
  IPD_EXPECT_FALSE(HelloMessage::Decode(r, out));
}

IPD_TEST(CapabilitiesRoundTrip) {
  CapabilitiesMessage in;
  in.supported_modes = {{1920, 1080, 60}, {2560, 1440, 60}};
  in.supported_codecs = {CodecId::kH264, CodecId::kHevc};
  in.scale_factor = 2.0f;
  in.max_bitrate_kbps = 60000;
  in.supports_hardware_decode = true;
  in.supports_touch = true;

  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  CapabilitiesMessage out;
  IPD_EXPECT_TRUE(CapabilitiesMessage::Decode(r, out));
  IPD_EXPECT_EQ(out.supported_modes.size(), std::size_t{2});
  IPD_EXPECT_EQ(out.supported_modes[1].width, 2560u);
  IPD_EXPECT_EQ(out.supported_codecs.size(), std::size_t{2});
  IPD_EXPECT_TRUE(out.supports_hardware_decode);
  IPD_EXPECT_FALSE(out.supports_pencil);
}

IPD_TEST(CapabilitiesRejectsTooManyModes) {
  std::vector<std::uint8_t> payload;
  ByteWriter w(payload);
  w.U32(kMaxArrayElements + 1);

  ByteReader r(payload);
  CapabilitiesMessage out;
  IPD_EXPECT_FALSE(CapabilitiesMessage::Decode(r, out));
}

IPD_TEST(DisplayConfigRejectsOutOfRangeGeometry) {
  // The client asks for a display far larger than anything supported. This has
  // to be caught in the decoder, before the number reaches the driver.
  std::vector<std::uint8_t> payload;
  ByteWriter w(payload);
  w.U32(100000);  // width
  w.U32(100000);  // height
  w.U32(60);
  w.U8(0);
  w.F32(2.0f);
  w.U16(static_cast<std::uint16_t>(CodecId::kH264));
  w.U32(30000);

  ByteReader r(payload);
  DisplayConfigMessage out;
  IPD_EXPECT_FALSE(DisplayConfigMessage::Decode(r, out));
}

IPD_TEST(DisplayConfigRejectsZeroRefreshRate) {
  std::vector<std::uint8_t> payload;
  ByteWriter w(payload);
  w.U32(1920);
  w.U32(1080);
  w.U32(0);
  w.U8(0);
  w.F32(2.0f);
  w.U16(1);
  w.U32(30000);

  ByteReader r(payload);
  DisplayConfigMessage out;
  IPD_EXPECT_FALSE(DisplayConfigMessage::Decode(r, out));
}

IPD_TEST(DisplayConfigRejectsUnknownCodec) {
  std::vector<std::uint8_t> payload;
  ByteWriter w(payload);
  w.U32(1920);
  w.U32(1080);
  w.U32(60);
  w.U8(0);
  w.F32(2.0f);
  w.U16(999);
  w.U32(30000);

  ByteReader r(payload);
  DisplayConfigMessage out;
  IPD_EXPECT_FALSE(DisplayConfigMessage::Decode(r, out));
}

IPD_TEST(DisplayConfigAcceptsValidRequest) {
  DisplayConfigMessage in;
  in.mode = {2560, 1440, 60};
  in.orientation = Orientation::kLandscape;
  in.scale_factor = 2.0f;
  in.codec = CodecId::kH264;
  in.target_bitrate_kbps = 45000;

  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  DisplayConfigMessage out;
  IPD_EXPECT_TRUE(DisplayConfigMessage::Decode(r, out));
  IPD_EXPECT_TRUE(out.mode == in.mode);
  IPD_EXPECT_EQ(out.target_bitrate_kbps, 45000u);
}

IPD_TEST(AuthResponseRequiresFullLengthMac) {
  AuthResponseMessage in;
  in.device_id = "device";
  in.mac = std::vector<std::uint8_t>(16, 0xAB);  // truncated MAC

  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  AuthResponseMessage out;
  IPD_EXPECT_FALSE(AuthResponseMessage::Decode(r, out));
}

IPD_TEST(DisconnectRejectsUnknownReasonCode) {
  std::vector<std::uint8_t> payload;
  ByteWriter w(payload);
  w.U16(4242);
  w.String("");

  ByteReader r(payload);
  DisconnectMessage out;
  IPD_EXPECT_FALSE(DisconnectMessage::Decode(r, out));
}

IPD_TEST(TelemetryRoundTrip) {
  TelemetryReportMessage in;
  in.decoded_fps = 59.8f;
  in.rendered_fps = 59.9f;
  in.decode_ms = 3.2f;
  in.render_ms = 1.8f;
  in.rtt_ms = 4.1f;
  in.frames_received = 3600;
  in.frames_dropped = 2;
  in.queue_depth = 1;

  std::vector<std::uint8_t> payload;
  in.Encode(payload);

  ByteReader r(payload);
  TelemetryReportMessage out;
  IPD_EXPECT_TRUE(TelemetryReportMessage::Decode(r, out));
  IPD_EXPECT_NEAR(out.decoded_fps, 59.8, 0.01);
  IPD_EXPECT_EQ(out.frames_received, 3600u);
  IPD_EXPECT_EQ(out.frames_dropped, 2u);
}

IPD_TEST(BuildControlFrameProducesParsableFrame) {
  PingMessage ping;
  ping.sent_us = 123456789;
  ping.sequence = 11;
  std::vector<std::uint8_t> payload;
  ping.Encode(payload);

  const auto frame = BuildControlFrame(ControlType::kPing, 11, payload);
  IPD_EXPECT_EQ(frame.size(), kControlHeaderBytes + payload.size());

  const auto header = ControlHeader::Decode(frame.data(), frame.size());
  IPD_EXPECT_TRUE(header.has_value());
  if (!header) return;
  IPD_EXPECT_EQ(header->payload_length, static_cast<std::uint32_t>(payload.size()));

  ByteReader r(frame.data() + kControlHeaderBytes, header->payload_length);
  PingMessage out;
  IPD_EXPECT_TRUE(PingMessage::Decode(r, out));
  IPD_EXPECT_EQ(out.sent_us, 123456789ull);
}

// Feeds a valid frame truncated at every possible length. None of these may
// crash, and none may be accepted as complete.
IPD_TEST(TruncatedFramesAreAlwaysRejectedAndNeverCrash) {
  CapabilitiesMessage caps;
  caps.supported_modes = {{1920, 1080, 60}};
  caps.supported_codecs = {CodecId::kH264};
  std::vector<std::uint8_t> payload;
  caps.Encode(payload);
  const auto frame = BuildControlFrame(ControlType::kCapabilities, 1, payload);

  for (std::size_t len = 0; len < frame.size(); ++len) {
    const auto header = ControlHeader::Decode(frame.data(), len);
    if (!header) continue;  // short header, correctly refused
    if (len < kControlHeaderBytes + header->payload_length) {
      // The framing layer would wait for more bytes. Parsing what did arrive
      // must still fail cleanly rather than read past the end.
      ByteReader r(frame.data() + kControlHeaderBytes, len - kControlHeaderBytes);
      CapabilitiesMessage out;
      IPD_EXPECT_FALSE(CapabilitiesMessage::Decode(r, out));
    }
  }
}

// Every single byte flip on a valid frame must either parse into something
// sane or be rejected. It must never trip an out of bounds read.
IPD_TEST(BitFlipsNeverCauseOutOfBoundsReads) {
  HelloMessage hello;
  hello.device_id = "abcdef";
  hello.device_name = "iPad";
  hello.os_version = "18.0";
  hello.app_version = "0.1.0";
  std::vector<std::uint8_t> payload;
  hello.Encode(payload);
  const auto original = BuildControlFrame(ControlType::kHello, 1, payload);

  for (std::size_t i = 0; i < original.size(); ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<std::uint8_t> frame = original;
      frame[i] = static_cast<std::uint8_t>(frame[i] ^ (1 << bit));

      const auto header = ControlHeader::Decode(frame.data(), frame.size());
      if (!header) continue;
      const std::size_t available = frame.size() - kControlHeaderBytes;
      const std::size_t declared = header->payload_length;
      const std::size_t usable = declared < available ? declared : available;
      ByteReader r(frame.data() + kControlHeaderBytes, usable);
      HelloMessage out;
      (void)HelloMessage::Decode(r, out);  // may pass or fail, must not crash
    }
  }
  IPD_EXPECT_TRUE(true);
}

// ---------------------------------------------------------------------------
// Media packets
// ---------------------------------------------------------------------------

IPD_TEST(MediaHeaderRoundTrip) {
  MediaHeader h;
  h.type = MediaType::kVideoFragment;
  h.media_token = 0xCAFEBABE;
  h.frame_id = 1234;
  h.capture_us = 987654321;
  h.fragment_index = 2;
  h.fragment_count = 5;
  h.payload_length = 100;
  h.flags = kFlagKeyframe | kFlagFrameStart;

  std::vector<std::uint8_t> datagram(kMediaHeaderBytes + 100, 0x7F);
  h.Encode(datagram.data());

  MediaHeader out;
  IPD_EXPECT_TRUE(MediaHeader::Decode(datagram.data(), datagram.size(), out));
  IPD_EXPECT_EQ(out.frame_id, 1234u);
  IPD_EXPECT_EQ(out.fragment_index, std::uint16_t{2});
  IPD_EXPECT_EQ(out.fragment_count, std::uint16_t{5});
  IPD_EXPECT_TRUE((out.flags & kFlagKeyframe) != 0);
}

IPD_TEST(MediaHeaderRejectsLengthMismatch) {
  MediaHeader h;
  h.type = MediaType::kVideoFragment;
  h.fragment_count = 1;
  h.payload_length = 500;  // claims 500 bytes

  std::vector<std::uint8_t> datagram(kMediaHeaderBytes + 10);  // only 10 arrived
  h.Encode(datagram.data());

  MediaHeader out;
  IPD_EXPECT_FALSE(MediaHeader::Decode(datagram.data(), datagram.size(), out));
}

IPD_TEST(MediaHeaderRejectsFragmentIndexBeyondCount) {
  MediaHeader h;
  h.type = MediaType::kVideoFragment;
  h.fragment_index = 5;
  h.fragment_count = 3;
  h.payload_length = 0;

  std::vector<std::uint8_t> datagram(kMediaHeaderBytes);
  h.Encode(datagram.data());

  MediaHeader out;
  IPD_EXPECT_FALSE(MediaHeader::Decode(datagram.data(), datagram.size(), out));
}

IPD_TEST(MediaHeaderRejectsZeroFragmentCount) {
  MediaHeader h;
  h.type = MediaType::kVideoFragment;
  h.fragment_count = 0;
  std::vector<std::uint8_t> datagram(kMediaHeaderBytes);
  h.Encode(datagram.data());

  MediaHeader out;
  IPD_EXPECT_FALSE(MediaHeader::Decode(datagram.data(), datagram.size(), out));
}

IPD_TEST(MediaHeaderRejectsShortDatagram) {
  const std::vector<std::uint8_t> datagram(kMediaHeaderBytes - 1, 0);
  MediaHeader out;
  IPD_EXPECT_FALSE(MediaHeader::Decode(datagram.data(), datagram.size(), out));
  IPD_EXPECT_FALSE(MediaHeader::Decode(nullptr, 0, out));
}

// ---------------------------------------------------------------------------
// Fragmentation and reassembly
// ---------------------------------------------------------------------------

namespace {

std::vector<std::uint8_t> MakeFrame(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> data(size);
  for (std::size_t i = 0; i < size; ++i) {
    data[i] = static_cast<std::uint8_t>((i * 31 + seed) & 0xFF);
  }
  return data;
}

}  // namespace

IPD_TEST(FragmentAndReassembleSmallFrame) {
  const auto frame = MakeFrame(500, 1);
  const auto datagrams = FragmentFrame(0x1111, 1, 42, true, true, frame.data(), frame.size());
  IPD_EXPECT_EQ(datagrams.size(), std::size_t{1});

  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame out;
  IPD_EXPECT_TRUE(reassembler.Push(datagrams[0].data(), datagrams[0].size(), 0x1111, out));
  IPD_EXPECT_EQ(out.frame_id, 1u);
  IPD_EXPECT_EQ(out.capture_us, 42ull);
  IPD_EXPECT_TRUE(out.keyframe);
  IPD_EXPECT_TRUE(out.data == frame);
}

IPD_TEST(FragmentAndReassembleLargeFrame) {
  const auto frame = MakeFrame(100000, 7);
  const auto datagrams = FragmentFrame(0x2222, 9, 1000, false, false, frame.data(), frame.size());
  IPD_EXPECT_TRUE(datagrams.size() > 1);

  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame out;
  bool completed = false;
  for (const auto& d : datagrams) {
    if (reassembler.Push(d.data(), d.size(), 0x2222, out)) completed = true;
  }
  IPD_EXPECT_TRUE(completed);
  IPD_EXPECT_TRUE(out.data == frame);
  IPD_EXPECT_EQ(reassembler.stats().frames_completed, 1ull);
  IPD_EXPECT_EQ(reassembler.pending_frames(), std::size_t{0});
}

IPD_TEST(ReassemblyToleratesOutOfOrderFragments) {
  const auto frame = MakeFrame(10000, 3);
  auto datagrams = FragmentFrame(0x3333, 5, 0, true, false, frame.data(), frame.size());
  // Reverse arrival order, which UDP is entirely allowed to do.
  std::reverse(datagrams.begin(), datagrams.end());

  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame out;
  bool completed = false;
  for (const auto& d : datagrams) {
    if (reassembler.Push(d.data(), d.size(), 0x3333, out)) completed = true;
  }
  IPD_EXPECT_TRUE(completed);
  IPD_EXPECT_TRUE(out.data == frame);
}

IPD_TEST(ReassemblyIgnoresDuplicateFragments) {
  const auto frame = MakeFrame(5000, 2);
  const auto datagrams = FragmentFrame(0x4444, 1, 0, true, false, frame.data(), frame.size());

  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame out;
  bool completed = false;
  for (const auto& d : datagrams) {
    reassembler.Push(d.data(), d.size(), 0x4444, out);        // first copy
    if (reassembler.Push(d.data(), d.size(), 0x4444, out)) {  // duplicate
      completed = true;
    }
  }
  IPD_EXPECT_TRUE(completed || reassembler.stats().frames_completed == 1);
  IPD_EXPECT_TRUE(reassembler.stats().fragments_duplicate > 0);
}

IPD_TEST(ReassemblyRejectsWrongSessionToken) {
  const auto frame = MakeFrame(300, 1);
  const auto datagrams = FragmentFrame(0xAAAA, 1, 0, true, false, frame.data(), frame.size());

  FrameReassembler reassembler;
  FrameReassembler::CompletedFrame out;
  // Traffic from a different session, or from another host entirely.
  IPD_EXPECT_FALSE(reassembler.Push(datagrams[0].data(), datagrams[0].size(), 0xBBBB, out));
  IPD_EXPECT_EQ(reassembler.stats().fragments_rejected, 1ull);
  IPD_EXPECT_EQ(reassembler.stats().frames_completed, 0ull);
}

IPD_TEST_MAIN("protocol")
