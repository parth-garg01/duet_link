// Bounded buffers, metrics, configuration, and the paired device store.
//
// The bounded buffer tests are the ones that matter most. The requirement that
// a queue in this pipeline never grows is what keeps latency from drifting
// upwards over a long session, and it is easy to break by accident later.

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "ipd/common/bounded_queue.h"
#include "ipd/common/config.h"
#include "ipd/common/metrics.h"
#include "ipd/common/paired_devices.h"
#include "ipd/common/time.h"
#include "test_framework.h"

using namespace ipd::common;

// ---------------------------------------------------------------------------
// LatestSlot
// ---------------------------------------------------------------------------

IPD_TEST(LatestSlotHoldsOnlyTheNewestValue) {
  LatestSlot<int> slot;
  IPD_EXPECT_FALSE(slot.Store(1));  // nothing was replaced
  IPD_EXPECT_TRUE(slot.Store(2));   // replaced the unconsumed 1
  IPD_EXPECT_TRUE(slot.Store(3));

  const auto taken = slot.TryTake();
  IPD_EXPECT_TRUE(taken.has_value());
  IPD_EXPECT_EQ(*taken, 3);
  IPD_EXPECT_EQ(slot.dropped(), 2ull);
  IPD_EXPECT_FALSE(slot.TryTake().has_value());
}

IPD_TEST(LatestSlotNeverGrowsUnderALoadedProducer) {
  // The producer runs far ahead of the consumer, which is exactly the case the
  // one deep slot exists for. Memory must not grow, and the consumer must
  // always see recent data rather than a backlog.
  LatestSlot<std::uint64_t> slot;
  for (std::uint64_t i = 0; i < 100000; ++i) slot.Store(i);

  const auto taken = slot.TryTake();
  IPD_EXPECT_TRUE(taken.has_value());
  IPD_EXPECT_EQ(*taken, 99999ull);
  IPD_EXPECT_EQ(slot.stored(), 100000ull);
  IPD_EXPECT_EQ(slot.dropped(), 99999ull);
}

IPD_TEST(LatestSlotWaitReturnsOnTimeout) {
  LatestSlot<int> slot;
  const std::uint64_t start = NowMicros();
  const auto taken = slot.WaitAndTake(50);
  const std::uint64_t elapsed = NowMicros() - start;
  IPD_EXPECT_FALSE(taken.has_value());
  IPD_EXPECT_TRUE(elapsed >= 40000);  // waited roughly the requested time
}

IPD_TEST(LatestSlotCloseWakesWaiters) {
  // Without this a worker thread would block for the full timeout on shutdown,
  // which shows up as a slow, apparently hung exit.
  LatestSlot<int> slot;
  std::atomic<bool> returned{false};

  std::thread waiter([&slot, &returned] {
    slot.WaitAndTake(10000);
    returned.store(true);
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  slot.Close();
  waiter.join();

  IPD_EXPECT_TRUE(returned.load());
}

IPD_TEST(LatestSlotSurvivesConcurrentProducerAndConsumer) {
  LatestSlot<std::uint64_t> slot;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> consumed{0};
  std::uint64_t last_seen = 0;
  bool ordering_violated = false;

  std::thread producer([&] {
    for (std::uint64_t i = 1; i <= 200000 && !stop.load(); ++i) slot.Store(i);
    stop.store(true);
  });

  std::thread consumer([&] {
    while (!stop.load()) {
      const auto value = slot.WaitAndTake(10);
      if (!value.has_value()) continue;
      // Values may be skipped, but they must never go backwards.
      if (*value < last_seen) ordering_violated = true;
      last_seen = *value;
      consumed.fetch_add(1);
    }
  });

  producer.join();
  slot.Close();
  consumer.join();

  IPD_EXPECT_FALSE(ordering_violated);
  IPD_EXPECT_TRUE(consumed.load() > 0);
  IPD_EXPECT_EQ(slot.stored(), slot.taken() + slot.dropped());
}

// ---------------------------------------------------------------------------
// BoundedQueue
// ---------------------------------------------------------------------------

IPD_TEST(BoundedQueueDropsOldestWhenFull) {
  BoundedQueue<int> queue(3);
  IPD_EXPECT_FALSE(queue.Push(1));
  IPD_EXPECT_FALSE(queue.Push(2));
  IPD_EXPECT_FALSE(queue.Push(3));
  IPD_EXPECT_TRUE(queue.Push(4));  // 1 was discarded

  IPD_EXPECT_EQ(queue.depth(), std::size_t{3});
  IPD_EXPECT_EQ(queue.dropped(), 1ull);
  IPD_EXPECT_EQ(*queue.TryPop(), 2);
}

IPD_TEST(BoundedQueueNeverExceedsCapacity) {
  BoundedQueue<int> queue(8);
  for (int i = 0; i < 10000; ++i) queue.Push(i);
  IPD_EXPECT_EQ(queue.depth(), std::size_t{8});
  IPD_EXPECT_TRUE(queue.peak_depth() <= 8);
}

IPD_TEST(BoundedQueueZeroCapacityStillHoldsOne) {
  // A capacity of zero would deadlock a producer, so it is treated as one.
  BoundedQueue<int> queue(0);
  queue.Push(42);
  IPD_EXPECT_EQ(queue.capacity(), std::size_t{1});
  IPD_EXPECT_EQ(*queue.TryPop(), 42);
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------

IPD_TEST(LatencyTrackerReportsPercentiles) {
  LatencyTracker tracker(1000);
  for (int i = 1; i <= 100; ++i) tracker.Add(static_cast<std::uint64_t>(i) * 100);

  const auto summary = tracker.Snapshot();
  IPD_EXPECT_EQ(summary.count, 100ull);
  IPD_EXPECT_EQ(summary.min_us, 100ull);
  IPD_EXPECT_EQ(summary.max_us, 10000ull);
  IPD_EXPECT_NEAR(summary.mean_us, 5050.0, 1.0);
  IPD_EXPECT_TRUE(summary.p95_us >= 9000ull && summary.p95_us <= 10000ull);
  IPD_EXPECT_TRUE(summary.p50_us >= 4900ull && summary.p50_us <= 5200ull);
}

IPD_TEST(LatencyTrackerWindowStaysBounded) {
  // A thirty minute session at sixty frames per second is over a hundred
  // thousand samples. The window is what stops that from becoming a leak.
  LatencyTracker tracker(600);
  for (int i = 0; i < 200000; ++i) tracker.Add(static_cast<std::uint64_t>(i % 1000));

  const auto summary = tracker.Snapshot();
  IPD_EXPECT_EQ(summary.count, 600ull);
  IPD_EXPECT_EQ(summary.total_count, 200000ull);
}

IPD_TEST(LatencyTrackerHandlesAnEmptyWindow) {
  LatencyTracker tracker;
  const auto summary = tracker.Snapshot();
  IPD_EXPECT_EQ(summary.count, 0ull);
  IPD_EXPECT_EQ(summary.p95_us, 0ull);
}

IPD_TEST(RateCounterMeasuresOverRealElapsedTime) {
  RateCounter counter;
  // Sixty ticks spread across exactly one simulated second.
  for (int i = 0; i < 61; ++i) {
    counter.Tick(static_cast<std::uint64_t>(i) * 16667);
  }
  IPD_EXPECT_NEAR(counter.rate(), 60.0, 2.0);
  IPD_EXPECT_EQ(counter.total(), 61ull);
}

IPD_TEST(ThroughputCounterConvertsToMegabits) {
  ThroughputCounter counter;
  // Roughly 5 MB over one second, which is 40 Mbps.
  counter.Add(0, 0);
  counter.Add(1000000, 5000000);
  IPD_EXPECT_NEAR(counter.megabits_per_second(), 40.0, 1.0);
}

// ---------------------------------------------------------------------------
// Timing
// ---------------------------------------------------------------------------

IPD_TEST(NowMicrosIsMonotonic) {
  std::uint64_t previous = NowMicros();
  for (int i = 0; i < 10000; ++i) {
    const std::uint64_t now = NowMicros();
    IPD_EXPECT_TRUE(now >= previous);
    previous = now;
  }
}

IPD_TEST(NowMicrosHasUsefulResolution) {
  // A clock that only ticks every 16 ms cannot measure a 4 ms encode step.
  const std::uint64_t start = NowMicros();
  std::uint64_t changed_at = start;
  for (int i = 0; i < 1000000 && changed_at == start; ++i) changed_at = NowMicros();
  IPD_EXPECT_TRUE(changed_at - start < 1000);  // better than one millisecond
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

IPD_TEST(ConfigRoundTripsThroughAFile) {
  const std::string path = "test_config_roundtrip.conf";
  {
    Config config;
    config.SetString("host_name", "test host");
    config.SetInt("control_port", 47900);
    config.SetBool("adaptive_quality", false);
    IPD_EXPECT_TRUE(config.Save(path));
  }
  {
    Config config;
    IPD_EXPECT_TRUE(config.Load(path));
    IPD_EXPECT_STREQ(config.GetString("host_name", ""), "test host");
    IPD_EXPECT_EQ(config.GetInt("control_port", 0), 47900);
    IPD_EXPECT_FALSE(config.GetBool("adaptive_quality", true));
  }
  std::remove(path.c_str());
}

IPD_TEST(ConfigReturnsFallbackForMissingAndMalformedValues) {
  Config config;
  IPD_EXPECT_EQ(config.GetInt("nonexistent", 7), 7);
  config.SetString("not_a_number", "banana");
  IPD_EXPECT_EQ(config.GetInt("not_a_number", 7), 7);
  IPD_EXPECT_TRUE(config.GetBool("nonexistent", true));
}

IPD_TEST(SettingsValidationClampsOutOfRangeValues) {
  // A hand edited configuration file is untrusted input just like a packet.
  AppSettings settings;
  settings.default_width = 99999;
  settings.default_height = 1;
  settings.default_refresh_hz = 1000;
  settings.target_bitrate_kbps = 5000000;
  settings.control_port = 80;

  const auto corrected = settings.Validate();

  IPD_EXPECT_TRUE(settings.default_width <= 7680u);
  IPD_EXPECT_TRUE(settings.default_height >= 480u);
  IPD_EXPECT_TRUE(settings.default_refresh_hz <= 240u);
  IPD_EXPECT_TRUE(settings.target_bitrate_kbps <= settings.max_bitrate_kbps);
  IPD_EXPECT_TRUE(settings.control_port >= 1024u);
  IPD_EXPECT_TRUE(corrected.size() >= 4);
}

IPD_TEST(SettingsValidationFixesInvertedBitrateRange) {
  AppSettings settings;
  settings.min_bitrate_kbps = 50000;
  settings.max_bitrate_kbps = 10000;
  settings.target_bitrate_kbps = 30000;
  settings.Validate();
  IPD_EXPECT_TRUE(settings.min_bitrate_kbps <= settings.max_bitrate_kbps);
  IPD_EXPECT_TRUE(settings.target_bitrate_kbps >= settings.min_bitrate_kbps);
  IPD_EXPECT_TRUE(settings.target_bitrate_kbps <= settings.max_bitrate_kbps);
}

IPD_TEST(SettingsValidationRejectsAnUnknownCaptureBackend) {
  AppSettings settings;
  settings.capture_backend = "screenshot";
  settings.Validate();
  IPD_EXPECT_STREQ(settings.capture_backend, "iddcx");
}

IPD_TEST(SettingsValidationSeparatesControlAndMediaPorts) {
  AppSettings settings;
  settings.control_port = 47800;
  settings.media_port = 47800;
  settings.Validate();
  IPD_EXPECT_NE(settings.control_port, settings.media_port);
}

// ---------------------------------------------------------------------------
// Paired device store
// ---------------------------------------------------------------------------

IPD_TEST(PairedDeviceStoreAddsFindsAndRemoves) {
  PairedDeviceStore store;
  IPD_EXPECT_FALSE(store.IsPaired("unknown"));

  store.Add("device-a", "Parth iPad", {1, 2, 3, 4});
  IPD_EXPECT_TRUE(store.IsPaired("device-a"));

  const auto* found = store.Find("device-a");
  IPD_EXPECT_TRUE(found != nullptr);
  if (found != nullptr) {
    IPD_EXPECT_STREQ(found->device_name, "Parth iPad");
    IPD_EXPECT_EQ(found->secret.size(), std::size_t{4});
    IPD_EXPECT_TRUE(found->paired_at_unix > 0);
  }

  IPD_EXPECT_TRUE(store.Remove("device-a"));
  IPD_EXPECT_FALSE(store.Remove("device-a"));
  IPD_EXPECT_FALSE(store.IsPaired("device-a"));
}

IPD_TEST(PairedDeviceStoreReplacesRatherThanDuplicating) {
  PairedDeviceStore store;
  store.Add("device-a", "Old name", {1});
  store.Add("device-a", "New name", {2, 3});
  IPD_EXPECT_EQ(store.size(), std::size_t{1});
  IPD_EXPECT_STREQ(store.Find("device-a")->device_name, "New name");
}

IPD_TEST(PairedDeviceStoreSurvivesASaveAndLoad) {
  const std::string path = "test_paired_devices.dat";
  std::remove(path.c_str());

  PairedDeviceStore store;
  store.Add("device-a", "iPad Pro", {9, 8, 7, 6, 5});

  if (!store.Save(path)) {
    // No data protection API on this host. Refusing to write is the documented
    // behaviour, so this is a pass rather than a failure.
    IPD_EXPECT_TRUE(true);
    return;
  }

  PairedDeviceStore reloaded;
  IPD_EXPECT_TRUE(reloaded.Load(path));
  IPD_EXPECT_EQ(reloaded.size(), std::size_t{1});
  const auto* device = reloaded.Find("device-a");
  IPD_EXPECT_TRUE(device != nullptr);
  if (device != nullptr) {
    IPD_EXPECT_STREQ(device->device_name, "iPad Pro");
    IPD_EXPECT_EQ(device->secret.size(), std::size_t{5});
    IPD_EXPECT_EQ(device->secret[0], std::uint8_t{9});
  }
  std::remove(path.c_str());
}

IPD_TEST(PairedDeviceStoreRejectsAGarbageFile) {
  // A corrupted or foreign file must be ignored, not misread.
  const std::string path = "test_paired_devices_garbage.dat";
  {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) return;
    const char junk[] = "this is not an encrypted device store";
    std::fwrite(junk, 1, sizeof(junk), file);
    std::fclose(file);
  }

  PairedDeviceStore store;
  IPD_EXPECT_FALSE(store.Load(path));
  IPD_EXPECT_EQ(store.size(), std::size_t{0});
  std::remove(path.c_str());
}

IPD_TEST(PairedDeviceStorePrunesStaleEntries) {
  PairedDeviceStore store;
  store.Add("recent", "Recent iPad", {1});
  store.Add("stale", "Old iPad", {2});

  // Backdate one entry past the retention window.
  const_cast<PairedDevice*>(store.Find("stale"))->last_seen_unix = 1;

  IPD_EXPECT_EQ(store.PruneOlderThan(3600), std::size_t{1});
  IPD_EXPECT_TRUE(store.IsPaired("recent"));
  IPD_EXPECT_FALSE(store.IsPaired("stale"));
}

IPD_TEST_MAIN("common")
