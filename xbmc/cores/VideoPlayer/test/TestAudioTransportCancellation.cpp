/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "cores/VideoPlayer/AudioTransportCancellation.h"
#include "cores/VideoPlayer/PlaybackOutputAdmission.h"
#include <gtest/gtest.h>
#include <atomic>
#include <chrono>
#include <future>
#include <optional>
#include <thread>
using namespace std::chrono_literals;

TEST(TestAudioTransportCancellation, CancellationInvalidatesCapturedGeneration)
{
  CAudioTransportCancellation cancellation;
  const auto original = cancellation.Capture();
  EXPECT_FALSE(cancellation.IsCancelled(original));
  cancellation.Cancel();
  EXPECT_TRUE(cancellation.IsCancelled(original));
  const auto successor = cancellation.Capture();
  EXPECT_FALSE(cancellation.IsCancelled(successor));
  EXPECT_NE(successor, original);
}

TEST(TestAudioTransportCancellation, FutureWriterCannotClearEarlierCancellation)
{
  CAudioTransportCancellation cancellation;
  const auto firstWriter = cancellation.Capture();
  cancellation.Cancel();
  ASSERT_TRUE(cancellation.IsCancelled(firstWriter));
  const auto successorWriter = cancellation.Capture();
  EXPECT_FALSE(cancellation.IsCancelled(successorWriter));
  cancellation.Cancel();
  EXPECT_TRUE(cancellation.IsCancelled(firstWriter));
  EXPECT_TRUE(cancellation.IsCancelled(successorWriter));
}

TEST(TestAudioTransportCancellation, RepeatedCancellationNeverRevalidatesOldWriter)
{
  CAudioTransportCancellation cancellation;
  const auto writer = cancellation.Capture();
  for (unsigned int i = 0; i < 32; ++i)
  {
    cancellation.Cancel();
    EXPECT_TRUE(cancellation.IsCancelled(writer));
  }
}

TEST(TestPlaybackOutputAdmissionAudioTransport,
     CloseRevokesHeldAdmissionAndCancelsTransportBeforeDrain)
{
  CPlaybackOutputAdmission admission;
  CAudioTransportCancellation cancellation;
  admission.Open();

  std::optional<CPlaybackOutputAdmission::Admission> held;
  held.emplace(admission.TryAdmit());
  ASSERT_TRUE(static_cast<bool>(*held));

  const auto writerGeneration = cancellation.Capture();
  std::promise<void> callbackReachedPromise;
  auto callbackReached = callbackReachedPromise.get_future();
  std::promise<void> closeReturnedPromise;
  auto closeReturned = closeReturnedPromise.get_future();
  std::atomic_bool callbackSawRevoked{false};
  std::atomic_bool callbackCancelledWriter{false};

  std::thread closer([&]() {
    admission.Close([&]() {
      callbackSawRevoked.store(!static_cast<bool>(*held), std::memory_order_release);
      cancellation.Cancel();
      callbackCancelledWriter.store(cancellation.IsCancelled(writerGeneration),
                                    std::memory_order_release);
      callbackReachedPromise.set_value();
    });
    closeReturnedPromise.set_value();
  });

  const auto callbackStatus = callbackReached.wait_for(1s);
  EXPECT_EQ(callbackStatus, std::future_status::ready);
  if (callbackStatus == std::future_status::ready)
  {
    EXPECT_TRUE(callbackSawRevoked.load(std::memory_order_acquire));
    EXPECT_TRUE(callbackCancelledWriter.load(std::memory_order_acquire));
    EXPECT_EQ(closeReturned.wait_for(20ms), std::future_status::timeout);
  }

  held.reset();
  EXPECT_EQ(closeReturned.wait_for(1s), std::future_status::ready);
  closer.join();
  EXPECT_FALSE(admission.TryAdmit());
}


TEST(TestAudioTransportCancellation, CancellationSignalsWaitEvent)
{
  CAudioTransportCancellation cancellation;

  const auto generation =
      cancellation.Capture();

  cancellation.Cancel();

  EXPECT_TRUE(
      cancellation.Event().Wait(
          std::chrono::milliseconds::zero()));

  EXPECT_TRUE(
      cancellation.IsCancelled(generation));
}

TEST(TestAudioTransportCancellation, WakeEdgeAloneDoesNotRevokeGeneration)
{
  CAudioTransportCancellation cancellation;

  const auto generation =
      cancellation.Capture();

  cancellation.Event().Set();

  EXPECT_TRUE(
      cancellation.Event().Wait(
          std::chrono::milliseconds::zero()));

  EXPECT_FALSE(
      cancellation.IsCancelled(generation));
}
