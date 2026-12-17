/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/vulkan/VulkanOperationOrderGate.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanOperationOrderGateTest, TryAcquireIsExclusiveAndNeverWaits)
{
  VulkanOperationOrderGate gate;
  ASSERT_TRUE(gate.TryAcquire());
  EXPECT_TRUE(gate.IsHeld());
  EXPECT_TRUE(gate.HeldByCurrentThread());
  // The owner's own transactions stay nonblocking: a second claim reports busy.
  EXPECT_FALSE(gate.TryAcquire());

  bool otherThreadSawHeld{};
  bool otherThreadAcquired{};
  std::thread other([&] {
    otherThreadSawHeld = gate.IsHeld() && !gate.HeldByCurrentThread();
    otherThreadAcquired = gate.TryAcquire();
  });
  other.join();
  EXPECT_TRUE(otherThreadSawHeld);
  EXPECT_FALSE(otherThreadAcquired);

  gate.Release();
  EXPECT_FALSE(gate.IsHeld());
  EXPECT_FALSE(gate.HeldByCurrentThread());
}

TEST(VulkanOperationOrderGateTest, LeaseOperationOnTheHoldingThreadReentersWithoutAcquiring)
{
  VulkanOperationOrderGate gate;
  ASSERT_TRUE(gate.TryAcquire());
  // A lease released inside the owner's own transaction must not wait on itself.
  EXPECT_FALSE(gate.EnterLeaseOperation());
  EXPECT_TRUE(gate.HeldByCurrentThread());
  gate.Release();

  ASSERT_TRUE(gate.EnterLeaseOperation());
  EXPECT_TRUE(gate.HeldByCurrentThread());
  EXPECT_FALSE(gate.EnterLeaseOperation());
  gate.Release();
  EXPECT_FALSE(gate.IsHeld());
}

TEST(VulkanOperationOrderGateTest, LeaseOperationWaitsForTheExactHolderToRelease)
{
  VulkanOperationOrderGate gate;
  ASSERT_TRUE(gate.TryAcquire());

  std::atomic_bool started{false};
  std::atomic_bool entered{false};
  std::thread consumer([&] {
    started.store(true, std::memory_order_release);
    const bool acquired = gate.EnterLeaseOperation();
    entered.store(true, std::memory_order_release);
    EXPECT_TRUE(acquired);
    EXPECT_TRUE(gate.HeldByCurrentThread());
    gate.Release();
  });
  while (!started.load(std::memory_order_acquire))
    std::this_thread::yield();
  // Still held here, so the consumer cannot have entered.
  EXPECT_FALSE(entered.load(std::memory_order_acquire));
  gate.Release();
  consumer.join();
  EXPECT_TRUE(entered.load(std::memory_order_acquire));
  EXPECT_FALSE(gate.IsHeld());
}

TEST(VulkanOperationOrderGateTest, ContestedOwnerWakeIsConsumedByExactlyOneRelease)
{
  VulkanOperationOrderGate gate;
  EXPECT_FALSE(gate.RequestReleaseWake());
  ASSERT_TRUE(gate.TryAcquire());
  EXPECT_TRUE(gate.RequestReleaseWake());
  EXPECT_TRUE(gate.RequestReleaseWake());
  EXPECT_TRUE(gate.Release());
  EXPECT_FALSE(gate.RequestReleaseWake());
  ASSERT_TRUE(gate.TryAcquire());
  EXPECT_FALSE(gate.Release());
}

TEST(VulkanOperationOrderGateTest, ReleaseRacingWakeRegistrationCannotLoseTheWake)
{
  VulkanOperationOrderGate gate;
  for (int i = 0; i < 256; ++i)
  {
    ASSERT_TRUE(gate.TryAcquire());
    bool registered{};
    std::thread requester([&] { registered = gate.RequestReleaseWake(); });
    const bool releaseWake = gate.Release();
    requester.join();
    // Exactly one side must arrange a wake: a registered release, or the
    // requester after the release has already won.
    EXPECT_EQ(registered, releaseWake);
    EXPECT_FALSE(gate.IsHeld());
  }
}

// Models the production shape: the producer thread reserves targets under nonblocking claims
// (growing a vector, which reallocates), while the composition thread walks the same records
// through lease operations. Under the gate the walker never observes a container mid-change;
// built with ThreadSanitizer this test reports any unordered access.
TEST(VulkanOperationOrderGateTest, ProducerClaimsAndLeaseOperationsNeverOverlap)
{
  VulkanOperationOrderGate gate;
  std::vector<uint64_t> records;
  std::atomic_bool overlap{false};
  std::atomic_int inside{0};
  constexpr int ITERATIONS = 20000;

  std::thread producer([&] {
    int done = 0;
    while (done < ITERATIONS)
    {
      if (!gate.TryAcquire())
      {
        std::this_thread::yield(); // BUSY: the owner retries on its next opportunity.
        continue;
      }
      if (inside.fetch_add(1, std::memory_order_relaxed) != 0)
        overlap.store(true, std::memory_order_relaxed);
      records.push_back(static_cast<uint64_t>(done));
      if (records.size() > 64)
        records.clear();
      inside.fetch_sub(1, std::memory_order_relaxed);
      gate.Release();
      ++done;
    }
  });

  uint64_t observed{};
  for (int i = 0; i < ITERATIONS; ++i)
  {
    // Never returns false here: this thread holds nothing between iterations.
    if (!gate.EnterLeaseOperation())
    {
      ADD_FAILURE() << "lease operation re-entered an order it did not hold";
      break;
    }
    if (inside.fetch_add(1, std::memory_order_relaxed) != 0)
      overlap.store(true, std::memory_order_relaxed);
    for (const auto value : records)
      observed += value;
    inside.fetch_sub(1, std::memory_order_relaxed);
    gate.Release();
  }
  producer.join();
  EXPECT_FALSE(overlap.load());
  EXPECT_FALSE(gate.IsHeld());
  static_cast<void>(observed);
}
