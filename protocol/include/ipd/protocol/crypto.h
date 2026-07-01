// Minimal cryptographic primitives for local pairing and session auth.
//
// Scope note: these are used to prove that a client on the LAN holds the secret
// issued during pairing. They are not used to encrypt video. Encrypted media
// transport is listed as future work in the product requirements, and nothing
// here should be read as providing it.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ipd::protocol {

inline constexpr std::size_t kSha256DigestBytes = 32;
using Sha256Digest = std::array<std::uint8_t, kSha256DigestBytes>;

Sha256Digest Sha256(const std::uint8_t* data, std::size_t len);
Sha256Digest Sha256(const std::vector<std::uint8_t>& data);

Sha256Digest HmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* data,
                        std::size_t data_len);
Sha256Digest HmacSha256(const std::vector<std::uint8_t>& key,
                        const std::vector<std::uint8_t>& data);

// Length independent comparison. Returns true only for equal length, equal
// content, and takes the same time for every mismatch position.
bool ConstantTimeEquals(const std::uint8_t* a, std::size_t a_len, const std::uint8_t* b,
                        std::size_t b_len);
bool ConstantTimeEquals(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b);

// Cryptographically strong random bytes from the operating system.
// Returns false when the platform source is unavailable, in which case the
// caller must fail the operation rather than fall back to a weak source.
bool RandomBytes(std::uint8_t* out, std::size_t len);
std::vector<std::uint8_t> RandomBytes(std::size_t len);

// Six digit pairing code, uniformly distributed, no modulo bias.
std::string GeneratePairingCode();

// RFC 4122 style random UUID string used for session and display identifiers.
std::string GenerateUuid();

// The exact bytes both sides feed to HMAC for the challenge response. Keeping
// this in one place is what stops the two implementations from drifting.
std::vector<std::uint8_t> BuildAuthMessage(const std::vector<std::uint8_t>& nonce,
                                           const std::string& device_id);

}  // namespace ipd::protocol
