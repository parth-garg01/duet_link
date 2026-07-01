// Bounds checked little endian serialization primitives.
//
// Every read is checked against the remaining length before it touches memory.
// A reader that runs out of bytes latches a failure flag and returns zeroes for
// the rest of its life, so callers may parse a whole message and check ok()
// once at the end instead of testing after every field.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ipd::protocol {

class ByteWriter {
 public:
  explicit ByteWriter(std::vector<std::uint8_t>& out) : out_(out) {}

  void U8(std::uint8_t v) { out_.push_back(v); }

  void U16(std::uint16_t v) {
    out_.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out_.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  }

  void U32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      out_.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    }
  }

  void U64(std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      out_.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    }
  }

  void I32(std::int32_t v) { U32(static_cast<std::uint32_t>(v)); }

  void F32(float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    U32(bits);
  }

  void Bytes(const void* data, std::size_t len) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    out_.insert(out_.end(), p, p + len);
  }

  // Strings are length prefixed with a 16 bit count and are never terminated.
  void String(const std::string& s) {
    const std::size_t len = s.size() > 0xFFFF ? 0xFFFF : s.size();
    U16(static_cast<std::uint16_t>(len));
    Bytes(s.data(), len);
  }

  void Blob(const std::vector<std::uint8_t>& b) {
    U32(static_cast<std::uint32_t>(b.size()));
    Bytes(b.data(), b.size());
  }

  std::size_t size() const { return out_.size(); }

 private:
  std::vector<std::uint8_t>& out_;
};

class ByteReader {
 public:
  ByteReader(const std::uint8_t* data, std::size_t len) : data_(data), len_(len) {}

  explicit ByteReader(const std::vector<std::uint8_t>& v)
      : data_(v.data()), len_(v.size()) {}

  bool ok() const { return ok_; }
  std::size_t remaining() const { return ok_ ? len_ - pos_ : 0; }
  std::size_t position() const { return pos_; }

  // Marks the reader permanently failed. Used by higher layers that detect a
  // semantic problem, so the single ok() check at the end still catches it.
  void Fail() { ok_ = false; }

  std::uint8_t U8() {
    if (!Require(1)) return 0;
    return data_[pos_++];
  }

  std::uint16_t U16() {
    if (!Require(2)) return 0;
    const std::uint16_t v = static_cast<std::uint16_t>(data_[pos_]) |
                            (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8);
    pos_ += 2;
    return v;
  }

  std::uint32_t U32() {
    if (!Require(4)) return 0;
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      v |= static_cast<std::uint32_t>(data_[pos_ + i]) << (i * 8);
    }
    pos_ += 4;
    return v;
  }

  std::uint64_t U64() {
    if (!Require(8)) return 0;
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
      v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (i * 8);
    }
    pos_ += 8;
    return v;
  }

  std::int32_t I32() { return static_cast<std::int32_t>(U32()); }

  float F32() {
    const std::uint32_t bits = U32();
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }

  bool Bytes(void* dst, std::size_t len) {
    if (!Require(len)) return false;
    std::memcpy(dst, data_ + pos_, len);
    pos_ += len;
    return true;
  }

  // max_len guards against a peer describing a string longer than any field is
  // ever allowed to be.
  std::string String(std::size_t max_len) {
    const std::uint16_t len = U16();
    if (!ok_) return {};
    if (len > max_len || !Require(len)) {
      ok_ = false;
      return {};
    }
    std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
    pos_ += len;
    return s;
  }

  std::vector<std::uint8_t> Blob(std::size_t max_len) {
    const std::uint32_t len = U32();
    if (!ok_) return {};
    if (len > max_len || !Require(len)) {
      ok_ = false;
      return {};
    }
    std::vector<std::uint8_t> b(data_ + pos_, data_ + pos_ + len);
    pos_ += len;
    return b;
  }

  // Reads an element count and refuses anything above the schema limit before
  // the caller reserves storage for it.
  std::uint32_t Count(std::uint32_t max_elements) {
    const std::uint32_t n = U32();
    if (!ok_) return 0;
    if (n > max_elements) {
      ok_ = false;
      return 0;
    }
    return n;
  }

 private:
  bool Require(std::size_t n) {
    if (!ok_) return false;
    if (n > len_ - pos_) {
      ok_ = false;
      return false;
    }
    return true;
  }

  const std::uint8_t* data_ = nullptr;
  std::size_t len_ = 0;
  std::size_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace ipd::protocol
