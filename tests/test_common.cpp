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

IPD_TEST_MAIN("common")
