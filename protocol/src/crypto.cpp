#include "ipd/protocol/crypto.h"

#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
// bcrypt.h is not present in every toolchain used to build this project, so the
// one function needed is declared directly and resolved at run time.
extern "C" {
typedef LONG NTSTATUS_LOCAL;
}
#else
#include <fstream>
#endif

namespace ipd::protocol {
namespace {

// ---------------------------------------------------------------------------
// SHA-256, FIPS 180-4
// ---------------------------------------------------------------------------

constexpr std::uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

inline std::uint32_t Rotr(std::uint32_t x, std::uint32_t n) { return (x >> n) | (x << (32 - n)); }

struct Sha256Context {
  std::uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::uint64_t bit_length = 0;
  std::uint8_t block[64] = {};
  std::size_t block_len = 0;
};

void Sha256Transform(Sha256Context& ctx, const std::uint8_t* block) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
           static_cast<std::uint32_t>(block[i * 4 + 3]);
  }
  for (int i = 16; i < 64; ++i) {
    const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = ctx.state[0], b = ctx.state[1], c = ctx.state[2], d = ctx.state[3];
  std::uint32_t e = ctx.state[4], f = ctx.state[5], g = ctx.state[6], h = ctx.state[7];

  for (int i = 0; i < 64; ++i) {
    const std::uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
    const std::uint32_t ch = (e & f) ^ ((~e) & g);
    const std::uint32_t t1 = h + s1 + ch + kK[i] + w[i];
    const std::uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t t2 = s0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }

  ctx.state[0] += a; ctx.state[1] += b; ctx.state[2] += c; ctx.state[3] += d;
  ctx.state[4] += e; ctx.state[5] += f; ctx.state[6] += g; ctx.state[7] += h;
}

void Sha256Update(Sha256Context& ctx, const std::uint8_t* data, std::size_t len) {
  ctx.bit_length += static_cast<std::uint64_t>(len) * 8;
  while (len > 0) {
    const std::size_t take = (64 - ctx.block_len < len) ? (64 - ctx.block_len) : len;
    std::memcpy(ctx.block + ctx.block_len, data, take);
    ctx.block_len += take;
    data += take;
    len -= take;
    if (ctx.block_len == 64) {
      Sha256Transform(ctx, ctx.block);
      ctx.block_len = 0;
    }
  }
}

Sha256Digest Sha256Final(Sha256Context& ctx) {
  const std::uint64_t bits = ctx.bit_length;
  std::uint8_t pad = 0x80;
  Sha256Update(ctx, &pad, 1);
  pad = 0x00;
  while (ctx.block_len != 56) Sha256Update(ctx, &pad, 1);

  std::uint8_t length_be[8];
  for (int i = 0; i < 8; ++i) length_be[i] = static_cast<std::uint8_t>((bits >> (56 - i * 8)) & 0xFF);
  // Appending the length must not itself update bit_length, so write it into
  // the block directly rather than going back through Sha256Update.
  std::memcpy(ctx.block + 56, length_be, 8);
  Sha256Transform(ctx, ctx.block);
  ctx.block_len = 0;

  Sha256Digest out{};
  for (int i = 0; i < 8; ++i) {
    out[i * 4 + 0] = static_cast<std::uint8_t>((ctx.state[i] >> 24) & 0xFF);
    out[i * 4 + 1] = static_cast<std::uint8_t>((ctx.state[i] >> 16) & 0xFF);
    out[i * 4 + 2] = static_cast<std::uint8_t>((ctx.state[i] >> 8) & 0xFF);
    out[i * 4 + 3] = static_cast<std::uint8_t>(ctx.state[i] & 0xFF);
  }
  return out;
}

}  // namespace

Sha256Digest Sha256(const std::uint8_t* data, std::size_t len) {
  Sha256Context ctx;
  if (data != nullptr && len > 0) Sha256Update(ctx, data, len);
  return Sha256Final(ctx);
}

Sha256Digest Sha256(const std::vector<std::uint8_t>& data) {
  return Sha256(data.data(), data.size());
}

Sha256Digest HmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* data,
                        std::size_t data_len) {
  constexpr std::size_t kBlock = 64;
  std::uint8_t k[kBlock] = {};

  if (key_len > kBlock) {
    const Sha256Digest hashed = Sha256(key, key_len);
    std::memcpy(k, hashed.data(), hashed.size());
  } else if (key_len > 0) {
    std::memcpy(k, key, key_len);
  }

  std::uint8_t ipad[kBlock];
  std::uint8_t opad[kBlock];
  for (std::size_t i = 0; i < kBlock; ++i) {
    ipad[i] = static_cast<std::uint8_t>(k[i] ^ 0x36);
    opad[i] = static_cast<std::uint8_t>(k[i] ^ 0x5c);
  }

  Sha256Context inner;
  Sha256Update(inner, ipad, kBlock);
  if (data != nullptr && data_len > 0) Sha256Update(inner, data, data_len);
  const Sha256Digest inner_digest = Sha256Final(inner);

  Sha256Context outer;
  Sha256Update(outer, opad, kBlock);
  Sha256Update(outer, inner_digest.data(), inner_digest.size());
  const Sha256Digest result = Sha256Final(outer);

  // The expanded key is secret material, so it does not outlive this call.
  std::memset(k, 0, sizeof(k));
  std::memset(ipad, 0, sizeof(ipad));
  std::memset(opad, 0, sizeof(opad));
  return result;
}

Sha256Digest HmacSha256(const std::vector<std::uint8_t>& key,
                        const std::vector<std::uint8_t>& data) {
  return HmacSha256(key.data(), key.size(), data.data(), data.size());
}

bool ConstantTimeEquals(const std::uint8_t* a, std::size_t a_len, const std::uint8_t* b,
                        std::size_t b_len) {
  if (a_len != b_len) return false;
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a_len; ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
  return diff == 0;
}

bool ConstantTimeEquals(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
  return ConstantTimeEquals(a.data(), a.size(), b.data(), b.size());
}

bool RandomBytes(std::uint8_t* out, std::size_t len) {
  if (out == nullptr) return false;
  if (len == 0) return true;

#if defined(_WIN32)
  // BCryptGenRandom with the system preferred RNG. Resolved dynamically so the
  // binary links without the bcrypt import library.
  using BCryptGenRandomFn = LONG(WINAPI*)(void*, unsigned char*, unsigned long, unsigned long);
  static BCryptGenRandomFn gen_random = [] {
    HMODULE m = LoadLibraryW(L"bcrypt.dll");
    return m ? reinterpret_cast<BCryptGenRandomFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "BCryptGenRandom")))
             : nullptr;
  }();
  if (gen_random == nullptr) return false;
  constexpr unsigned long kUseSystemPreferredRng = 0x00000002;
  return gen_random(nullptr, out, static_cast<unsigned long>(len), kUseSystemPreferredRng) == 0;
#else
  std::ifstream urandom("/dev/urandom", std::ios::binary);
  if (!urandom) return false;
  urandom.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(len));
  return urandom.gcount() == static_cast<std::streamsize>(len);
#endif
}

std::vector<std::uint8_t> RandomBytes(std::size_t len) {
  std::vector<std::uint8_t> out(len);
  if (!RandomBytes(out.data(), len)) out.clear();
  return out;
}

std::string GeneratePairingCode() {
  // Rejection sampling keeps every code equally likely. A plain modulo would
  // make low codes slightly more common, which is a small but pointless leak.
  std::string code;
  code.reserve(6);
  while (code.size() < 6) {
    std::uint8_t buf[16];
    if (!RandomBytes(buf, sizeof(buf))) return std::string();
    for (std::size_t i = 0; i < sizeof(buf) && code.size() < 6; ++i) {
      if (buf[i] >= 250) continue;  // 250 = 25 * 10, the largest unbiased range
      code.push_back(static_cast<char>('0' + (buf[i] % 10)));
    }
  }
  return code;
}

std::string GenerateUuid() {
  std::uint8_t b[16];
  if (!RandomBytes(b, sizeof(b))) return std::string();
  b[6] = static_cast<std::uint8_t>((b[6] & 0x0F) | 0x40);  // version 4
  b[8] = static_cast<std::uint8_t>((b[8] & 0x3F) | 0x80);  // variant 1
  char out[37];
  std::snprintf(out, sizeof(out),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1],
                b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14],
                b[15]);
  return std::string(out);
}

std::vector<std::uint8_t> BuildAuthMessage(const std::vector<std::uint8_t>& nonce,
                                           const std::string& device_id) {
  std::vector<std::uint8_t> msg;
  msg.reserve(nonce.size() + device_id.size());
  msg.insert(msg.end(), nonce.begin(), nonce.end());
  msg.insert(msg.end(), device_id.begin(), device_id.end());
  return msg;
}

}  // namespace ipd::protocol
