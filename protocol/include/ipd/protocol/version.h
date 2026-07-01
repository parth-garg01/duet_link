// iPadDisplay wire protocol version constants.
//
// The protocol is versioned from the very first release. Both endpoints
// exchange their version in the HELLO handshake and refuse to proceed when
// the major version does not match.
#pragma once

#include <cstdint>

namespace ipd::protocol {

// Incremented for any breaking change to message layout or semantics.
inline constexpr std::uint16_t kProtocolVersion = 1;

// Oldest version this build can still talk to.
inline constexpr std::uint16_t kMinimumSupportedVersion = 1;

// Control channel: length prefixed messages over TCP.
inline constexpr std::uint32_t kControlMagic = 0x49504443u;  // 'IPDC'

// Media channel: independent datagrams over UDP.
inline constexpr std::uint32_t kMediaMagic = 0x49504456u;  // 'IPDV'

// Discovery service type advertised over mDNS.
inline constexpr const char* kServiceType = "_ipaddisplay._tcp";
inline constexpr const char* kServiceDomain = "local";

// Default ports. Both are configurable; these are only the defaults used when
// the user has not overridden them and are registered nowhere, so they may
// collide in theory. The discovery record always carries the real port.
inline constexpr std::uint16_t kDefaultControlPort = 47800;
inline constexpr std::uint16_t kDefaultMediaPort = 47801;

// Hard limits. Every decoder validates against these before allocating.
// A remote peer must never be able to make this process reserve memory by
// simply claiming a large size.
inline constexpr std::uint32_t kMaxControlPayloadBytes = 64u * 1024u;
inline constexpr std::uint32_t kMaxMediaPayloadBytes = 1200u;
inline constexpr std::uint32_t kMaxFragmentsPerFrame = 4096u;
inline constexpr std::uint32_t kMaxEncodedFrameBytes = 4u * 1024u * 1024u;
inline constexpr std::uint32_t kMaxStringBytes = 256u;
inline constexpr std::uint32_t kMaxArrayElements = 64u;

// Display bounds. Client supplied geometry is clamped to this range.
inline constexpr std::uint32_t kMinDisplayWidth = 640;
inline constexpr std::uint32_t kMinDisplayHeight = 480;
inline constexpr std::uint32_t kMaxDisplayWidth = 7680;
inline constexpr std::uint32_t kMaxDisplayHeight = 4320;
inline constexpr std::uint32_t kMinRefreshHz = 24;
inline constexpr std::uint32_t kMaxRefreshHz = 240;

}  // namespace ipd::protocol
