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

void SetLogDeviceId(const std::string& device_id) {
  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.device_id = device_id;
}

void ClearLogContext() {
  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.session_id.clear();
  s.device_id.clear();
}

void LogWrite(LogLevel level, const char* subsystem, const char* fmt, ...) {
  char message[2048];
  va_list args;
  va_start(args, fmt);
  const int written = std::vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
  if (written < 0) {
    std::snprintf(message, sizeof(message), "<log formatting failed>");
  }

  const std::string timestamp = FormatLocalTimestamp();

  LoggerState& s = State();
  std::lock_guard<std::mutex> lock(s.mutex);

  char context[160];
  context[0] = '\0';
  if (!s.session_id.empty() || !s.device_id.empty()) {
    std::snprintf(context, sizeof(context), " session=%s device=%s",
                  s.session_id.empty() ? "-" : s.session_id.c_str(),
                  s.device_id.empty() ? "-" : s.device_id.c_str());
  }

  char line[2400];
  const int line_len =
      std::snprintf(line, sizeof(line), "%s %s [%-10s] tid=%llu %s%s\n", timestamp.c_str(),
                    LogLevelName(level), subsystem ? subsystem : "-",
                    static_cast<unsigned long long>(CurrentThreadId()), message, context);

  if (s.options.to_console) {
    std::FILE* sink = (level >= LogLevel::kError) ? stderr : stdout;
    std::fwrite(line, 1, static_cast<std::size_t>(line_len < 0 ? 0 : line_len), sink);
    if (level >= LogLevel::kWarn) std::fflush(sink);
  }

  if (s.file != nullptr && line_len > 0) {
    std::fwrite(line, 1, static_cast<std::size_t>(line_len), s.file);
    s.bytes_written += static_cast<std::uint64_t>(line_len);
    // Errors are flushed immediately because the interesting case is a log that
    // ends at a crash, where buffered tail lines would be exactly the ones lost.
    if (level >= LogLevel::kWarn) std::fflush(s.file);
    if (s.options.max_file_bytes > 0 && s.bytes_written >= s.options.max_file_bytes) {
      RotateLocked(s);
    }
  }
}

std::string FormatSystemError(long code) {
#if defined(_WIN32)
  char* buffer = nullptr;
  const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                      FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD len = FormatMessageA(flags, nullptr, static_cast<DWORD>(code),
                                   MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                   reinterpret_cast<char*>(&buffer), 0, nullptr);
  std::string text;
  if (len > 0 && buffer != nullptr) {
    text.assign(buffer, len);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
      text.pop_back();
    }
  }
  if (buffer != nullptr) LocalFree(buffer);

  char out[512];
  std::snprintf(out, sizeof(out), "0x%08lX%s%s", static_cast<unsigned long>(code),
                text.empty() ? "" : " ", text.c_str());
  return std::string(out);
#else
  char out[64];
  std::snprintf(out, sizeof(out), "0x%08lX", static_cast<unsigned long>(code));
  return std::string(out);
#endif
}

}  // namespace ipd::common
