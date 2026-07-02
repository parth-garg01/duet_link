// Instrumentation for the display pipeline.
//
// Rule seven of the engineering plan is that no latency or throughput claim is
// made without measurement. Every stage of the pipeline owns a LatencyTracker,
// and the diagnostics view reports them side by side so a regression can be
// attributed to a stage rather than guessed at.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace ipd::common {

// Records microsecond samples and reports mean, percentiles, and extremes over
// a sliding window. The window keeps the report responsive to a change instead
// of averaging it away over an hour long session.
class LatencyTracker {
 public:
  explicit LatencyTracker(std::size_t window = 600) : window_(window == 0 ? 1 : window) {
    samples_.reserve(window_);
  }

  void Add(std::uint64_t micros) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (samples_.size() < window_) {
      samples_.push_back(micros);
    } else {
      samples_[next_index_] = micros;
    }
    next_index_ = (next_index_ + 1) % window_;
    ++total_count_;
    total_sum_ += micros;
    if (micros > lifetime_max_) lifetime_max_ = micros;
  }

  struct Summary {
    std::uint64_t count = 0;      // samples in the current window
    std::uint64_t total_count = 0;  // samples since the tracker was created
    double mean_us = 0.0;
    std::uint64_t min_us = 0;
    std::uint64_t p50_us = 0;
    std::uint64_t p95_us = 0;
    std::uint64_t p99_us = 0;
    std::uint64_t max_us = 0;
    std::uint64_t lifetime_max_us = 0;

    double mean_ms() const { return mean_us / 1000.0; }
    double p95_ms() const { return static_cast<double>(p95_us) / 1000.0; }
    double p99_ms() const { return static_cast<double>(p99_us) / 1000.0; }
  };

  Summary Snapshot() const {
    std::vector<std::uint64_t> copy;
    Summary s;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      copy = samples_;
      s.total_count = total_count_;
      s.lifetime_max_us = lifetime_max_;
      if (total_count_ > 0) s.mean_us = static_cast<double>(total_sum_) / static_cast<double>(total_count_);
    }
    if (copy.empty()) return s;

    std::sort(copy.begin(), copy.end());
    s.count = copy.size();
    s.min_us = copy.front();
    s.max_us = copy.back();
    s.p50_us = Percentile(copy, 0.50);
    s.p95_us = Percentile(copy, 0.95);
    s.p99_us = Percentile(copy, 0.99);
    return s;
  }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    samples_.clear();
    next_index_ = 0;
    total_count_ = 0;
    total_sum_ = 0;
    lifetime_max_ = 0;
  }

 private:
  static std::uint64_t Percentile(const std::vector<std::uint64_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    const std::size_t index =
        static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
    return sorted[std::min(index, sorted.size() - 1)];
  }

  mutable std::mutex mutex_;
  std::vector<std::uint64_t> samples_;
  std::size_t window_;
  std::size_t next_index_ = 0;
  std::uint64_t total_count_ = 0;
  std::uint64_t total_sum_ = 0;
  std::uint64_t lifetime_max_ = 0;
};

// Frames or events per second, measured over a real elapsed interval rather
// than assumed from a nominal refresh rate.
class RateCounter {
 public:
  void Tick(std::uint64_t now_us, std::uint64_t count = 1) {
    std::lock_guard<std::mutex> lock(mutex_);
    // A separate flag rather than treating a zero timestamp as "not started".
    // Zero is a legitimate timestamp, and using it as a sentinel makes the
    // window silently restart on every call until the clock happens to move.
    if (!started_) {
      started_ = true;
      window_start_us_ = now_us;
    }
    count_in_window_ += count;
    total_ += count;

    const std::uint64_t elapsed = now_us - window_start_us_;
    if (elapsed >= 1000000ull) {
      rate_ = static_cast<double>(count_in_window_) * 1000000.0 / static_cast<double>(elapsed);
      window_start_us_ = now_us;
      count_in_window_ = 0;
    }
  }

  double rate() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rate_;
  }

  std::uint64_t total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_;
  }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    window_start_us_ = 0;
    count_in_window_ = 0;
    total_ = 0;
    rate_ = 0.0;
  }

 private:
  mutable std::mutex mutex_;
  bool started_ = false;
  std::uint64_t window_start_us_ = 0;
  std::uint64_t count_in_window_ = 0;
  std::uint64_t total_ = 0;
  double rate_ = 0.0;
};

// Bytes per second, used for the bandwidth line in the diagnostics view.
class ThroughputCounter {
 public:
  void Add(std::uint64_t now_us, std::uint64_t bytes) { counter_.Tick(now_us, bytes); }
  double bytes_per_second() const { return counter_.rate(); }
  double megabits_per_second() const { return counter_.rate() * 8.0 / 1000000.0; }
  std::uint64_t total_bytes() const { return counter_.total(); }
  void Reset() { counter_.Reset(); }

 private:
  RateCounter counter_;
};

}  // namespace ipd::common
