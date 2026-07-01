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

IPD_TEST_MAIN("protocol")
