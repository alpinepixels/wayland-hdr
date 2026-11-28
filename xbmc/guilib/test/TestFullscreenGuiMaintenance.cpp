/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "application/ApplicationRenderWaitPolicy.h"
#include "application/ApplicationWakeSignal.h"

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using KODI::APPLICATION::CanDeferFullscreenGuiTraversal;
using KODI::APPLICATION::FullscreenGuiMaintenanceDeadline;
using KODI::GUILIB::GUIProcessingObservation;

TEST(TestFullscreenGuiMaintenance, DeadlineIsBoundedAndDoesNotSlideOnSkippedPasses)
{
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  ASSERT_TRUE(deadline);
  EXPECT_EQ(*deadline, now + 32ms);
  EXPECT_TRUE(CanDeferFullscreenGuiTraversal(deadline, now + 1ms, true, 4, 4));
  EXPECT_TRUE(CanDeferFullscreenGuiTraversal(deadline, now + 31ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 32ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 33ms, true, 4, 4));
}

TEST(TestFullscreenGuiMaintenance, CurrentWorkAndUnknownObservationsRequireTraversal)
{
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now, false, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now, true, 4, 5));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(std::nullopt, now, true, 4, 4));
  GUIProcessingObservation observation;
  observation.requiresCadence = true;
  EXPECT_FALSE(FullscreenGuiMaintenanceDeadline(observation, now));
  observation.requiresCadence = false;
  observation.skippedOrNestedTraversal = true;
  EXPECT_FALSE(FullscreenGuiMaintenanceDeadline(observation, now));
}

TEST(TestFullscreenGuiMaintenance, KnownDeadlineCanOnlyShortenMaintenance)
{
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  observation.earliestDeadline = now + 5ms;
  const auto early = FullscreenGuiMaintenanceDeadline(observation, now);
  ASSERT_TRUE(early);
  EXPECT_EQ(*early, now + 5ms);
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(early, now + 5ms, true, 4, 4));
  observation.earliestDeadline = now + 50ms;
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(observation, now), now + 32ms);
  observation.earliestDeadline = now - 1ms;
  const auto expired = FullscreenGuiMaintenanceDeadline(observation, now);
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(expired, now, true, 4, 4));
}

TEST(TestFullscreenGuiMaintenance, DeferredTraversalSharesPresentationWaitWithoutNewObservation)
{
  using KODI::APPLICATION::EarlyVideoSelectionWaitBoundMs;
  using KODI::APPLICATION::PostPresentationCallbackWaitBoundMs;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  ASSERT_TRUE(deadline);

  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true, std::nullopt, now),
                  1.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now), 0.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true, std::nullopt, now,
                                                deadline),
                  32.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now, deadline),
                  1000.0f / 144.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 4'000'000, true, std::nullopt, now,
                                                deadline),
                  4.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now + 30ms,
                                                       deadline),
                  2.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true, std::nullopt, now + 30ms,
                                                deadline),
                  2.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now + 32ms,
                                                       deadline),
                  0.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true, std::nullopt, now + 33ms,
                                                deadline),
                  0.0f);
}

TEST(TestFullscreenGuiMaintenance, DeferredWaitCannotOverrideCurrentWorkOrIncompleteObservation)
{
  using KODI::APPLICATION::EarlyVideoSelectionWaitBoundMs;
  using KODI::APPLICATION::PostPresentationCallbackWaitBoundMs;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  ASSERT_TRUE(deadline);
  for (const bool eligible : {false, true})
  {
    EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now, eligible, 4, 5));
    EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 32ms, eligible, 4, 4));
  }
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, false, std::nullopt, now,
                                                deadline),
                  1.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, false, std::nullopt, now, deadline),
                  0.0f);
  for (const bool cadence : {false, true})
  {
    GUIProcessingObservation observation;
    observation.requiresCadence = cadence;
    observation.skippedOrNestedTraversal = !cadence;
    EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true, observation, now,
                                                  deadline),
                    1.0f);
    EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, observation, now, deadline),
                    0.0f);
  }
}

TEST(TestFullscreenGuiMaintenance, EarlierGuiDeadlineStillBoundsPresentationWaits)
{
  using KODI::APPLICATION::EarlyVideoSelectionWaitBoundMs;
  using KODI::APPLICATION::PostPresentationCallbackWaitBoundMs;

  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  observation.earliestDeadline = now + 5ms;

  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  ASSERT_TRUE(deadline);
  EXPECT_EQ(*deadline, now + 5ms);

  EXPECT_FLOAT_EQ(
      EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true,
                                     observation, now),
      5.0f);

  EXPECT_FLOAT_EQ(
      EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true,
                                     std::nullopt, now + 3ms, deadline),
      2.0f);

  EXPECT_FLOAT_EQ(
      PostPresentationCallbackWaitBoundMs(144.0f, true,
                                          std::nullopt, now + 3ms, deadline),
      2.0f);

  EXPECT_FALSE(
      CanDeferFullscreenGuiTraversal(deadline, now + 5ms, true, 4, 4));

  EXPECT_FALSE(
      CanDeferFullscreenGuiTraversal(deadline, now + 1ms, true, 4, 5));

  EXPECT_FLOAT_EQ(
      EarlyVideoSelectionWaitBoundMs(1.0f, 40'000'000, true,
                                     std::nullopt, now + 6ms, deadline),
      0.0f);
}

TEST(TestFullscreenGuiMaintenance, DeferredWaitDistinguishesExtensionDenialFromNewWork)
{
  using KODI::APPLICATION::ClassifyDeferredGuiWait;
  using KODI::APPLICATION::DeferredGuiWaitAction;
  using KODI::APPLICATION::EarlyVideoSelectionWaitBoundMs;
  using KODI::APPLICATION::PostPresentationCallbackWaitBoundMs;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  ASSERT_TRUE(deadline);

  EXPECT_EQ(ClassifyDeferredGuiWait(deadline, now, true, true, 4, 4),
            DeferredGuiWaitAction::EXTENDED);
  EXPECT_EQ(ClassifyDeferredGuiWait(deadline, now, true, false, 4, 4),
            DeferredGuiWaitAction::CONSERVATIVE);
  // A denied extension may use a short selection wait, but must not grant
  // post-presentation callback waiting or overrun either deadline.
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 20'000'000, false, std::nullopt,
                                                now, deadline),
                  1.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 500'000, false, std::nullopt,
                                                now, deadline),
                  0.5f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 20'000'000, false, std::nullopt,
                                                now + 31ms + 500us, deadline),
                  0.5f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, false, std::nullopt,
                                                       now, deadline),
                  0.0f);

  for (const bool extended : {false, true})
  {
    EXPECT_EQ(ClassifyDeferredGuiWait(deadline, now, false, extended, 4, 4),
              DeferredGuiWaitAction::REPROCESS);
    EXPECT_EQ(ClassifyDeferredGuiWait(deadline, now, true, extended, 4, 5),
              DeferredGuiWaitAction::REPROCESS);
    EXPECT_EQ(ClassifyDeferredGuiWait(deadline, now + 32ms, true, extended, 4, 4),
              DeferredGuiWaitAction::REPROCESS);
    EXPECT_EQ(ClassifyDeferredGuiWait(std::nullopt, now, true, extended, 4, 4),
              DeferredGuiWaitAction::REPROCESS);
  }
}

TEST(TestFullscreenGuiMaintenance, OwnerContinuationNeverRenewsWaitOrIgnoresWork)
{
  using KODI::APPLICATION::RemainingOwnerContinuationNs;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = now + 2ms;
  EXPECT_EQ(RemainingOwnerContinuationNs(now + 1ms, deadline, now + 32ms, true, 7, 7),
            1'000'000u);
  EXPECT_EQ(RemainingOwnerContinuationNs(now + 1ms, deadline, now + 1500us, true, 7, 7),
            500'000u);
  EXPECT_EQ(RemainingOwnerContinuationNs(deadline, deadline, now + 32ms, true, 7, 7), 0u);
  EXPECT_EQ(RemainingOwnerContinuationNs(now, deadline, now, true, 7, 7), 0u);
  EXPECT_EQ(RemainingOwnerContinuationNs(now, deadline, std::nullopt, true, 7, 7), 0u);
  EXPECT_EQ(RemainingOwnerContinuationNs(now, deadline, now + 32ms, false, 7, 7), 0u);
  EXPECT_EQ(RemainingOwnerContinuationNs(now, deadline, now + 32ms, true, 7, 8), 0u);
}

TEST(TestFullscreenGuiMaintenance, IndependentExecutionNotificationPreservesOtherWork)
{
  using KODI::APPLICATION::CanProgressOwnerExecutionNotification;
  EXPECT_TRUE(CanProgressOwnerExecutionNotification(10, 10, 11, 11, 10, true, false));
  EXPECT_TRUE(CanProgressOwnerExecutionNotification(10, 11, 12, 12, 10, true, false));
  // Work preceding or concurrent with either wait is not acknowledged by GPU progress.
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 11, 12, 12, 11, true, false));
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 10, 12, 11, 12, true, false));
  // A newer notification must not be mistaken for the returned wake.
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 10, 11, 12, 10, true, false));
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 11, 11, 11, 10, true, false));
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 10, 11, 11, 10, false, false));
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(10, 10, 11, 11, 11, true, true));
}

TEST(TestFullscreenGuiMaintenance, ExecutionContinuationDoesNotAcknowledgeLaterNotifications)
{
  using KODI::APPLICATION::CanProgressOwnerExecutionNotification;
  using Reason = ApplicationWakeReason;
  constexpr auto execution = CApplicationWakeSignal::ReasonBit(Reason::GPU_COMPLETION);
  constexpr auto others = ~execution;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  CApplicationWakeSignal wake;
  const auto initial = wake.Snapshot();
  wake.Notify(Reason::GPU_COMPLETION, 1);
  const auto first = wake.WaitForReasonsUntil(initial, execution, now);
  ASSERT_TRUE(CanProgressOwnerExecutionNotification(
      initial, initial, first.generationAtReturn, wake.SnapshotFor(execution),
      wake.SnapshotFor(others), first.notified, first.closedAtReturn));

  // Both notifications arrive while the owner reconciles the first marker. The
  // earlier returned generation must remain the next wait's observation.
  wake.Notify(Reason::GPU_COMPLETION, 2);
  wake.Notify(Reason::MESSAGE);
  const auto second = wake.WaitForReasonsUntil(first.generationAtReturn, ~uint32_t{0}, now);
  EXPECT_TRUE(second.notified);
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(
      initial, first.generationAtReturn, second.generationAtReturn, wake.SnapshotFor(execution),
      wake.SnapshotFor(others), second.notified, second.closedAtReturn));
  wake.Close();
  const auto closed = wake.WaitForReasonsUntil(wake.Snapshot(), execution, now);
  EXPECT_TRUE(closed.closedAtReturn);
  EXPECT_FALSE(CanProgressOwnerExecutionNotification(
      initial, second.generationAtReturn, closed.generationAtReturn, wake.SnapshotFor(execution),
      wake.SnapshotFor(others), closed.notified, closed.closedAtReturn));
}
