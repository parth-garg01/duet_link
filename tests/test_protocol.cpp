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

IPD_TEST_MAIN("protocol")
