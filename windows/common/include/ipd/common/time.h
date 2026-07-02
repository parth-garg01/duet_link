// Monotonic timing.
//
// Every latency number in this project is derived from NowMicros(). It is
// backed by QueryPerformanceCounter on Windows, so it never moves backwards
// when the wall clock is adjusted and it has sub microsecond resolution.
#pragma once

#include <cstdint>
#include <string>

namespace ipd::common {

// Microseconds since an unspecified fixed origin. Only differences are meaningful.
std::uint64_t NowMicros();

inline double MicrosToMillis(std::uint64_t us) { return static_cast<double>(us) / 1000.0; }

// Wall clock, for log lines and session records only. Never for latency.
std::string FormatLocalTimestamp();
std::uint64_t UnixSeconds();

// Sleeps at least the requested time. Windows timer granularity means the
// actual sleep can overshoot, which is why the frame pacer measures rather
// than assumes.
void SleepMicros(std::uint64_t us);

// Raises the process timer resolution to 1 ms for the lifetime of the object.
// Without this a 16.6 ms frame interval can slip by a full scheduler tick.
class ScopedTimerResolution {
 public:
  ScopedTimerResolution();
  ~ScopedTimerResolution();
  ScopedTimerResolution(const ScopedTimerResolution&) = delete;
  ScopedTimerResolution& operator=(const ScopedTimerResolution&) = delete;

  bool active() const { return active_; }

 private:
  bool active_ = false;
};

}  // namespace ipd::common
