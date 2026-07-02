// Structured logging.
//
// Lines are written as:
//
//   2026-07-04 11:02:31.418 INFO  [session] tid=8124 message key=value ...
//
// The subsystem tag is required so a log from a long session can be filtered
// down to one component. Session and device identifiers are attached once and
// then appear on every line, which is what makes a post mortem readable.
//
// Never log secrets. The pairing code, the device secret, the session nonce
// and the derived MAC must not be passed to these functions.
#pragma once

#include <cstdarg>
#include <cstdint>
#include <string>

namespace ipd::common {

enum class LogLevel : int {
  kTrace = 0,
  kDebug = 1,
  kInfo = 2,
  kWarn = 3,
  kError = 4,
  kFatal = 5,
  kOff = 6,
};

const char* LogLevelName(LogLevel level);
bool ParseLogLevel(const std::string& text, LogLevel& out);

struct LogOptions {
  LogLevel level = LogLevel::kInfo;
  bool to_console = true;
  std::string file_path;                    // empty disables file output
  std::uint64_t max_file_bytes = 16u << 20;  // rotates once past this size
  int max_rotated_files = 3;
};

// Safe to call more than once. A second call replaces the configuration.
bool InitLogging(const LogOptions& options);
void ShutdownLogging();

void SetLogLevel(LogLevel level);
LogLevel GetLogLevel();

// Context attached to every subsequent line. Cleared when the session ends.
void SetLogSessionId(const std::string& session_id);
void SetLogDeviceId(const std::string& device_id);
void ClearLogContext();

void LogWrite(LogLevel level, const char* subsystem, const char* fmt, ...);

// Formats a Windows HRESULT or Win32 error into a readable string, including
// the system message text when one is available.
std::string FormatSystemError(long code);

}  // namespace ipd::common

// The level test happens before the arguments are evaluated, so a disabled
// TRACE line costs one comparison.
#define IPD_LOG(level, subsystem, ...)                                       \
  do {                                                                       \
    if (static_cast<int>(level) >= static_cast<int>(::ipd::common::GetLogLevel())) { \
      ::ipd::common::LogWrite((level), (subsystem), __VA_ARGS__);            \
    }                                                                        \
  } while (0)

#define IPD_TRACE(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kTrace, subsystem, __VA_ARGS__)
#define IPD_DEBUG(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kDebug, subsystem, __VA_ARGS__)
#define IPD_INFO(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kInfo, subsystem, __VA_ARGS__)
#define IPD_WARN(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kWarn, subsystem, __VA_ARGS__)
#define IPD_ERROR(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kError, subsystem, __VA_ARGS__)
#define IPD_FATAL(subsystem, ...) IPD_LOG(::ipd::common::LogLevel::kFatal, subsystem, __VA_ARGS__)
