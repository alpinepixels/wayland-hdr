/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "application/ApplicationRenderWaitPolicy.h"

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
  EXPECT_EQ(*deadline, now + 16ms);
  EXPECT_TRUE(CanDeferFullscreenGuiTraversal(deadline, now + 1ms, true, 4, 4));
  EXPECT_TRUE(CanDeferFullscreenGuiTraversal(deadline, now + 15ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 16ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 17ms, true, 4, 4));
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
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(observation, now), now + 16ms);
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

  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, true, std::nullopt, now),
                  1.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now), 0.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, true, std::nullopt, now,
                                                deadline),
                  16.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now, deadline),
                  1000.0f / 144.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 4'000'000, true, std::nullopt, now,
                                                deadline),
                  4.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now + 14ms,
                                                       deadline),
                  2.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, true, std::nullopt, now + 14ms,
                                                deadline),
                  2.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, std::nullopt, now + 16ms,
                                                       deadline),
                  0.0f);
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, true, std::nullopt, now + 17ms,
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
    EXPECT_FALSE(CanDeferFullscreenGuiTraversal(deadline, now + 16ms, eligible, 4, 4));
  }
  EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, false, std::nullopt, now,
                                                deadline),
                  1.0f);
  EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, false, std::nullopt, now, deadline),
                  0.0f);
  for (const bool cadence : {false, true})
  {
    GUIProcessingObservation observation;
    observation.requiresCadence = cadence;
    observation.skippedOrNestedTraversal = !cadence;
    EXPECT_FLOAT_EQ(EarlyVideoSelectionWaitBoundMs(1.0f, 25'000'000, true, observation, now,
                                                  deadline),
                    1.0f);
    EXPECT_FLOAT_EQ(PostPresentationCallbackWaitBoundMs(144.0f, true, observation, now, deadline),
                    0.0f);
  }
}
