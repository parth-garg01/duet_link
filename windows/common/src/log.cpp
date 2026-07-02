#include "ipd/common/log.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ipd/common/time.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace ipd::common {
namespace {

struct LoggerState {
  std::mutex mutex;
  LogOptions options;
  std::FILE* file = nullptr;
  std::uint64_t bytes_written = 0;
  std::string session_id;
  std::string device_id;
  bool initialized = false;
};

LoggerState& State() {
  static LoggerState state;
  return state;
}

std::atomic<int>& LevelAtomic() {
  static std::atomic<int> level{static_cast<int>(LogLevel::kInfo)};
  return level;
}

std::uint64_t CurrentThreadId() {
#if defined(_WIN32)
  return static_cast<std::uint64_t>(GetCurrentThreadId());
#else
  return static_cast<std::uint64_t>(
      std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

// Renames log.txt to log.1.txt and so on, then opens a fresh file. Called with
// the logger mutex already held.
void RotateLocked(LoggerState& s) {
  if (s.file != nullptr) {
    std::fclose(s.file);
    s.file = nullptr;
  }
  const std::string& base = s.options.file_path;
  for (int i = s.options.max_rotated_files; i >= 1; --i) {
    const std::string from = (i == 1) ? base : base + "." + std::to_string(i - 1);
    const std::string to = base + "." + std::to_string(i);
    std::remove(to.c_str());
    std::rename(from.c_str(), to.c_str());
  }
  s.file = std::fopen(base.c_str(), "wb");
  s.bytes_written = 0;
}

}  // namespace

const char* LogLevelName(LogLevel level) {
  switch (level) {
    case LogLevel::kTrace: return "TRACE";
    case LogLevel::kDebug: return "DEBUG";
    case LogLevel::kInfo: return "INFO ";
    case LogLevel::kWarn: return "WARN ";
    case LogLevel::kError: return "ERROR";
    case LogLevel::kFatal: return "FATAL";
    case LogLevel::kOff: return "OFF  ";
  }
  return "?????";
}

bool ParseLogLevel(const std::string& text, LogLevel& out) {
  std::string t;
  t.reserve(text.size());
  for (char c : text) t.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  if (t == "TRACE") { out = LogLevel::kTrace; return true; }
  if (t == "DEBUG") { out = LogLevel::kDebug; return true; }
  if (t == "INFO") { out = LogLevel::kInfo; return true; }
  if (t == "WARN" || t == "WARNING") { out = LogLevel::kWarn; return true; }
  if (t == "ERROR") { out = LogLevel::kError; return true; }
  if (t == "FATAL") { out = LogLevel::kFatal; return true; }
  if (t == "OFF" || t == "NONE") { out = LogLevel::kOff; return true; }
  return false;
}

bool InitLogging(const LogOptions& options) {
  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (s.file != nullptr) {
    std::fclose(s.file);
    s.file = nullptr;
  }
  s.options = options;
  s.bytes_written = 0;
  s.initialized = true;
  LevelAtomic().store(static_cast<int>(options.level));

  if (options.file_path.empty()) return true;

  s.file = std::fopen(options.file_path.c_str(), "ab");
  if (s.file == nullptr) {
    // Console logging still works, so this is a degraded start rather than a
    // hard failure. Say so plainly instead of failing silently.
    std::fprintf(stderr, "logging: unable to open log file %s\n", options.file_path.c_str());
    return false;
  }
  std::fseek(s.file, 0, SEEK_END);
  s.bytes_written = static_cast<std::uint64_t>(std::ftell(s.file));
  return true;
}

void ShutdownLogging() {
  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (s.file != nullptr) {
    std::fflush(s.file);
    std::fclose(s.file);
    s.file = nullptr;
  }
  s.initialized = false;
}

void SetLogLevel(LogLevel level) { LevelAtomic().store(static_cast<int>(level)); }

LogLevel GetLogLevel() { return static_cast<LogLevel>(LevelAtomic().load()); }

void SetLogSessionId(const std::string& session_id) {
  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.session_id = session_id;
}
