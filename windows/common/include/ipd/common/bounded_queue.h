// Bounded buffers used everywhere frames or packets cross a thread boundary.
//
// The product requirement is explicit: a queue in this pipeline must never grow
// without limit. A backlog of frames is not throughput, it is latency that has
// already been spent and cannot be recovered. Both containers here choose to
// discard rather than to accumulate, and both count what they discarded so the
// diagnostics can show it instead of hiding it.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace ipd::common {

// Holds exactly one item: the most recent one.
//
// A producer that outruns its consumer overwrites the pending item instead of
// queueing behind it. This is the correct behaviour for display frames, where
// the only frame worth showing is the newest.
template <typename T>
class LatestSlot {
 public:
  // Returns true when this store replaced an item the consumer never saw.
  bool Store(T value) {
    bool replaced = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      replaced = has_value_;
      if (replaced) ++dropped_;
      value_ = std::move(value);
      has_value_ = true;
      ++stored_;
    }
    cv_.notify_one();
    return replaced;
  }

  // Blocks until an item is available, the timeout expires, or the slot closes.
  std::optional<T> WaitAndTake(std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this] { return has_value_ || closed_; })) {
      return std::nullopt;
    }
    if (!has_value_) return std::nullopt;
    has_value_ = false;
    ++taken_;
    return std::move(value_);
  }

  std::optional<T> TryTake() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_value_) return std::nullopt;
    has_value_ = false;
    ++taken_;
    return std::move(value_);
  }

  // Wakes every waiter so worker threads can exit their loops.
  void Close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
      has_value_ = false;
    }
    cv_.notify_all();
  }

  void Reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = false;
    has_value_ = false;
  }

  bool closed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return closed_;
  }

  std::uint64_t stored() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stored_;
  }

  std::uint64_t taken() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return taken_;
  }

  // Frames the consumer never saw because a newer one arrived first.
  std::uint64_t dropped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  T value_{};
  bool has_value_ = false;
  bool closed_ = false;
  std::uint64_t stored_ = 0;
  std::uint64_t taken_ = 0;
  std::uint64_t dropped_ = 0;
};

// A queue with a hard capacity that drops the oldest entry when full.
//
// Used where a short burst genuinely needs buffering, such as the encoder
// output on its way to the socket, but where blocking the producer would stall
// the capture path.
template <typename T>
class BoundedQueue {
 public:
  explicit BoundedQueue(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

  // Returns true when an older entry had to be discarded to make room.
  bool Push(T value) {
    bool dropped = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      while (items_.size() >= capacity_) {
        items_.pop_front();
        ++dropped_;
        dropped = true;
      }
      items_.push_back(std::move(value));
      if (items_.size() > peak_depth_) peak_depth_ = items_.size();
    }
    cv_.notify_one();
    return dropped;
  }

  std::optional<T> WaitAndPop(std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this] { return !items_.empty() || closed_; })) {
      return std::nullopt;
    }
    if (items_.empty()) return std::nullopt;
    T value = std::move(items_.front());
    items_.pop_front();
    return value;
  }

  std::optional<T> TryPop() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (items_.empty()) return std::nullopt;
    T value = std::move(items_.front());
    items_.pop_front();
    return value;
  }

  void Close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
      items_.clear();
    }
    cv_.notify_all();
  }

  void Reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    closed_ = false;
    items_.clear();
  }

  std::size_t depth() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
  }

  std::size_t peak_depth() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peak_depth_;
  }

  std::uint64_t dropped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dropped_;
  }

  std::size_t capacity() const { return capacity_; }

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<T> items_;
  std::size_t capacity_;
  std::size_t peak_depth_ = 0;
  std::uint64_t dropped_ = 0;
  bool closed_ = false;
};

}  // namespace ipd::common
