#include "ipd/common/time.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace ipd::common {
namespace {

#if defined(_WIN32)
std::int64_t QpcFrequency() {
  static const std::int64_t freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<std::int64_t>(f.QuadPart);
  }();
  return freq;
}
#endif

}  // namespace

std::uint64_t NowMicros() {
#if defined(_WIN32)
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  const std::int64_t freq = QpcFrequency();
  if (freq <= 0) return 0;
  // Split into whole seconds and remainder so the multiply cannot overflow
  // after the machine has been up for a long time.
  const std::int64_t ticks = static_cast<std::int64_t>(counter.QuadPart);
  const std::int64_t seconds = ticks / freq;
  const std::int64_t remainder = ticks % freq;
  return static_cast<std::uint64_t>(seconds) * 1000000ull +
         static_cast<std::uint64_t>((remainder * 1000000) / freq);
#else
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
#endif
}

std::uint64_t UnixSeconds() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

std::string FormatLocalTimestamp() {
  const auto now = std::chrono::system_clock::now();
  const auto t = std::chrono::system_clock::to_time_t(now);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) %
                  std::chrono::seconds(1);

  std::tm tm_buf{};
#if defined(_WIN32)
  localtime_s(&tm_buf, &t);
#else
  localtime_r(&t, &tm_buf);
#endif

  char out[32];
  std::snprintf(out, sizeof(out), "%04d-%02d-%02d %02d:%02d:%02d.%03d", tm_buf.tm_year + 1900,
                tm_buf.tm_mon + 1, tm_buf.tm_mday, tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                static_cast<int>(ms.count()));
  return std::string(out);
}

void SleepMicros(std::uint64_t us) {
  std::this_thread::sleep_for(std::chrono::microseconds(us));
}

ScopedTimerResolution::ScopedTimerResolution() {
#if defined(_WIN32)
  // timeBeginPeriod lives in winmm. Resolving it dynamically avoids adding a
  // link dependency for what is only a scheduling hint.
  using TimeBeginPeriodFn = unsigned int(WINAPI*)(unsigned int);
  static TimeBeginPeriodFn begin_period = [] {
    HMODULE m = LoadLibraryW(L"winmm.dll");
    return m ? reinterpret_cast<TimeBeginPeriodFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "timeBeginPeriod")))
             : nullptr;
  }();
  if (begin_period != nullptr && begin_period(1) == 0) active_ = true;
#endif
}

ScopedTimerResolution::~ScopedTimerResolution() {
#if defined(_WIN32)
  if (!active_) return;
  using TimeEndPeriodFn = unsigned int(WINAPI*)(unsigned int);
  static TimeEndPeriodFn end_period = [] {
    HMODULE m = LoadLibraryW(L"winmm.dll");
    return m ? reinterpret_cast<TimeEndPeriodFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "timeEndPeriod")))
             : nullptr;
  }();
  if (end_period != nullptr) end_period(1);
#endif
}

}  // namespace ipd::common
