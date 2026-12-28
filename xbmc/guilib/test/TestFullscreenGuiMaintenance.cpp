/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "application/ApplicationRenderWaitPolicy.h"
#include "application/ApplicationWakeSignal.h"
#include "cores/DataCacheCore.h"
#include "interfaces/info/InfoBool.h"

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using KODI::APPLICATION::CanReuseFullscreenGuiObservation;
using KODI::APPLICATION::FullscreenGuiMaintenanceDeadline;
using KODI::GUILIB::GUIProcessingObservation;

TEST(TestFullscreenGuiMaintenance, DeadlineIsBoundedAndDoesNotSlideOnSkippedPasses)
{
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  ASSERT_TRUE(deadline);
  EXPECT_EQ(*deadline, now + 32ms);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now + 1ms,
                                                true, 4, 4));
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now + 31ms,
                                                true, 4, 4));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now + 32ms,
                                                 true, 4, 4));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now + 33ms,
                                                 true, 4, 4));
}

TEST(TestFullscreenGuiMaintenance, CurrentWorkAndUnknownObservationsRequireTraversal)
{
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = FullscreenGuiMaintenanceDeadline({}, now);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now, false,
                                                 4, 4));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, deadline, now, true,
                                                 4, 5));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(GUIProcessingObservation{}, std::nullopt, now, true,
                                                 4, 4));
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
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, early, now + 5ms, true, 4, 4));
  observation.earliestDeadline = now + 50ms;
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(observation, now), now + 32ms);
  observation.earliestDeadline = now - 1ms;
  const auto expired = FullscreenGuiMaintenanceDeadline(observation, now);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, expired, now, true, 4, 4));
}

TEST(TestFullscreenGuiMaintenance, RetainedObservationSurvivesOnlyUnrelatedOwnerWakes)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  CApplicationWakeSignal work;
  GUIProcessingObservation observation;
  observation.earliestDeadline = now + 20ms;
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  const auto generation = work.SnapshotGuiWork();
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(observation, deadline, now, true, generation,
                                                generation));
  work.Notify(ApplicationWakeReason::GPU_COMPLETION);
  work.Notify(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(observation, deadline, now + 19ms, true,
                                                generation, work.SnapshotGuiWork()));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now + 20ms, true,
                                                 generation, work.SnapshotGuiWork()));
  work.Notify(ApplicationWakeReason::GUI_STATE);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now + 1ms, true,
                                                 generation, work.SnapshotGuiWork()));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now, false, generation,
                                                 generation));
  const auto newGeneration = work.SnapshotGuiWork();
  work.Close();
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now, !work.IsClosed(),
                                                 newGeneration, work.SnapshotGuiWork()));
}

TEST(TestFullscreenGuiMaintenance, DeferredAnimationNeverBecomesQuiet)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  observation.requiresCadence = true;
  observation.animationDeadline = now + 8ms;
  observation.earliestDeadline = observation.animationDeadline;
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(observation, deadline, now + 1ms, true, 7, 7));
  EXPECT_FALSE(HasCurrentQuietGuiWaitObservation(observation, deadline, now + 1ms, true));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now + 8ms, true, 7, 7));
  observation.requiresUnscheduledCadence = true;
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now, true, 7, 7));
  observation.requiresUnscheduledCadence = false;
  observation.skippedOrNestedTraversal = true;
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now, true, 7, 7));
}

TEST(TestFullscreenGuiMaintenance, MaintenanceBoundaryAloneCannotCertifyQuietGui)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  EXPECT_TRUE(HasCurrentQuietGuiWaitObservation(observation, deadline, now + 31ms, true));
  EXPECT_FALSE(HasCurrentQuietGuiWaitObservation(observation, deadline, now + 32ms, true));
  EXPECT_FALSE(HasCurrentQuietGuiWaitObservation(observation, deadline, now, false));
  EXPECT_FALSE(HasCurrentQuietGuiWaitObservation(std::nullopt, deadline, now, true));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(std::nullopt, deadline, now, true, 4, 4));
}

TEST(TestFullscreenGuiMaintenance, IncompleteInformationSharesOnlyLiveGuiMaintenanceBoundary)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  ASSERT_EQ(deadline, now + 32ms);
  EXPECT_TRUE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now, true));
  EXPECT_TRUE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now + 31ms, true));
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now + 32ms, true));
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, std::nullopt, now, true));
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now, false));
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(std::nullopt, deadline, now, true));
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 40ms, std::nullopt, std::nullopt,
                                    std::nullopt, deadline), *deadline);

  observation.earliestDeadline = now + 3ms;
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now + 3ms, true));
  observation.earliestDeadline.reset();
  observation.requiresCadence = true;
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now, true));
  observation.requiresCadence = false;
  observation.skippedOrNestedTraversal = true;
  EXPECT_FALSE(CanShareNativeMediaWaitWithGuiObservation(observation, deadline, now, true));
  observation.skippedOrNestedTraversal = false;
  observation.informationDependenciesComplete = true;
  EXPECT_TRUE(CanShareNativeMediaWaitWithGuiObservation(observation, std::nullopt, now, true));
}

TEST(TestFullscreenGuiMaintenance, QueueTailSharesOnlyQualifiedBoundedPresentationWait)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  OwnerRenderPassOpportunity pass;
  const auto eligible = [&](auto until, bool exact = false, bool quiet = true,
                            bool backend = true) {
    return CanDeferQueueTailAtPresentationWait(pass, deadlines, now, until, exact, quiet, backend);
  };
  EXPECT_FALSE(eligible(now + 15ms));
  pass.idleAwaitingFeedback = true;
  EXPECT_TRUE(eligible(now + 15ms));
  EXPECT_FALSE(eligible(now + 16ms));
  EXPECT_FALSE(eligible(now));
  EXPECT_FALSE(eligible(now + 15ms, true));
  EXPECT_FALSE(eligible(now + 15ms, false, false));
  EXPECT_FALSE(eligible(now + 15ms, false, true, false));
  deadlines.videoSelection = now + 4ms;
  EXPECT_FALSE(eligible(now + 15ms));
  EXPECT_TRUE(eligible(now + 4ms));
  // A callback or feedback wait now runs to its own event; a current selection deadline
  // bounds the deferral beyond the short window, never past that deadline.
  deadlines.videoSelection = now + 30ms;
  EXPECT_TRUE(eligible(now + 30ms));
  EXPECT_FALSE(eligible(now + 31ms));
  deadlines.videoSelection = now;
  EXPECT_FALSE(eligible(now + 4ms));
  deadlines.videoSelection.reset();
  deadlines.presentationRelease = now;
  EXPECT_FALSE(eligible(now + 4ms));
  deadlines.presentationRelease.reset();
  pass.idleAwaitingFeedback = false;
  pass.frameCallbackPending = true;
  EXPECT_FALSE(eligible(now + 15ms));
  pass.pendingFrameCallbackIdentity = 7;
  EXPECT_TRUE(eligible(now + 15ms));
  pass.idleAwaitingOutput = true;
  EXPECT_FALSE(eligible(now + 15ms));
  pass.idleAwaitingOutput = false;
  pass.ownerReobserve = true;
  EXPECT_FALSE(eligible(now + 15ms));
}

TEST(TestFullscreenGuiMaintenance, QueueTailSharesExactSelectionOrBoundedRetry)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 27ms;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(*pass, deadlines, now, now + 27ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*pass, deadlines, now, now + 28ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*pass, deadlines, now, now + 27ms, true, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*pass, deadlines, now, now + 27ms, false, false));
  deadlines.videoSelection = now + 26ms;
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*pass, deadlines, now, now + 26ms, false, true));
  deadlines.videoSelection.reset();
  OwnerRenderPassOpportunity retry;
  retry.idleAwaitingVideoSelection = true;
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(retry, deadlines, now, now + 1ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(retry, deadlines, now, now + 2ms, false, true));
  deadlines.presentationRelease = now + 1ms;
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(retry, deadlines, now, now + 1ms, false, true));
}

TEST(TestFullscreenGuiMaintenance, CompatibilitySelectionSharesCurrentExactDeadline)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 27ms;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.earlyVideoSelection = true;
  const auto pass = DescribeOwnerRenderPass(readiness, true);
  ASSERT_TRUE(pass.idleAwaitingVideoSelection);
  ASSERT_FALSE(pass.ownerDeadline);
  NativeOwnerWaitCause cause{};
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false, &cause), now + 27ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::EXACT_DEADLINE);
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 27ms, false, true));
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 5ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 28ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 5ms, true, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 5ms, false, false));
  const auto explicitPass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(explicitPass);
  deadlines.videoSelection = now + 26ms;
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*explicitPass, deadlines, now, now + 5ms, false, true));
  deadlines.presentationRelease = now + 4ms;
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 4ms, false, true));
  deadlines.presentationRelease.reset();
  deadlines.videoSelection = now;
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 1ms, false, true));
  deadlines.videoSelection.reset();
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(*explicitPass, deadlines, now, now + 1ms, false, true));
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 1ms, false, true));
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(pass, deadlines, now, now + 2ms, false, true));
  const auto refused = DescribeOwnerRenderPass(readiness, true, OwnerRenderBoundary::BEGIN_REFUSED);
  EXPECT_FALSE(CanDeferQueueTailAtSelectionWait(refused, deadlines, now, now + 1ms, false, true));
}

TEST(TestFullscreenGuiMaintenance, NativeWaitUsesCurrentAbsoluteDeadlineWithoutGuiWitness)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.presentationRelease = now + 20ms;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now, false), now + 20ms);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now + 2ms, false), now + 20ms);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now + 20ms, false), now + 20ms);
  deadlines.presentationRelease = now + 30ms;
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now, false), now);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, {}, now, false), now);
}

TEST(TestFullscreenGuiMaintenance, NativeCallbackWaitPreservesIndependentDeadlines)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  EXPECT_FALSE(DescribeOwnerCallbackWait(0, deadlines, now, true));
  EXPECT_FALSE(DescribeOwnerCallbackWait(41, deadlines, now, false));
  deadlines.videoSelection = now + 5ms;
  const auto pass = DescribeOwnerCallbackWait(41, deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(pass->frameCallbackPending);
  EXPECT_TRUE(pass->postPresentationCallback);
  EXPECT_EQ(pass->pendingFrameCallbackIdentity, 41U);
  EXPECT_FALSE(pass->idleAwaitingOutput);
  EXPECT_EQ(BoundOwnerWaitDeadline(*NativeOwnerWaitDeadline(*pass, deadlines, now, false),
                                    deadlines.videoSelection, deadlines.presentationRelease),
            now + 5ms);
  EXPECT_FALSE(DescribeOwnerCallbackWait(41, deadlines, now + 5ms, true));
  deadlines.videoSelection.reset();
  deadlines.presentationRelease = now;
  EXPECT_FALSE(DescribeOwnerCallbackWait(41, deadlines, now, true));
}

TEST(TestFullscreenGuiMaintenance, NativeProducerIdleWaitRequiresPositiveCurrentObservation)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerVideoWaitObservation observation;
  EXPECT_FALSE(DescribeOwnerVideoWait(observation, now, true));
  observation.producerIdle = true;
  EXPECT_FALSE(DescribeOwnerVideoWait(observation, now, false));
  const auto idle = DescribeOwnerVideoWait(observation, now, true);
  ASSERT_TRUE(idle);
  EXPECT_TRUE(idle->ownerProducerIdle);
  EXPECT_TRUE(idle->idleAwaitingVideoAdmission);
  EXPECT_FALSE(idle->idleAwaitingOutput);
  EXPECT_EQ(NativeOwnerWaitDeadline(*idle, {}, now, false), now + 15ms);
  observation.deadlines.videoSelection = now;
  EXPECT_FALSE(DescribeOwnerVideoWait(observation, now, true));
  EXPECT_EQ(NativeOwnerWaitDeadline(*idle, observation.deadlines, now, false), now);
  observation.deadlines.videoSelection = now + 4ms;
  const auto selection = DescribeOwnerVideoWait(observation, now, true);
  ASSERT_TRUE(selection);
  EXPECT_FALSE(selection->ownerProducerIdle);
  EXPECT_EQ(NativeOwnerWaitDeadline(*selection, observation.deadlines, now, false), now + 4ms);
}

TEST(TestFullscreenGuiMaintenance, NativeReobservationRequiresQualifiedScopeAndExactWork)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  EXPECT_FALSE(DescribeOwnerReobserve(false, std::nullopt, false, true, true));
  EXPECT_FALSE(DescribeOwnerReobserve(true, true, false, true, true));
  EXPECT_FALSE(DescribeOwnerReobserve(true, false, false, true, true));
  EXPECT_FALSE(DescribeOwnerReobserve(true, std::nullopt, true, true, false));
  EXPECT_FALSE(DescribeOwnerReobserve(true, std::nullopt, false, false, false));

  const auto generation = DescribeOwnerReobserve(true, std::nullopt, false, true, false);
  const auto submission = DescribeOwnerReobserve(true, std::nullopt, true, false, true);
  for (const auto& pass : {generation, submission})
  {
    ASSERT_TRUE(pass);
    EXPECT_TRUE(pass->ownerReobserve);
    EXPECT_TRUE(pass->idlePresentPass);
    EXPECT_FALSE(pass->idleAwaitingOutput);
    EXPECT_FALSE(pass->frameCallbackPending);
    EXPECT_FALSE(pass->ownerDeadline);
    EXPECT_EQ(NativeOwnerWaitDeadline(*pass, {}, now, false), now);
    OwnerPresentationDeadlines deadlines;
    deadlines.presentationRelease = now + 5ms;
    EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now, false), now);
  }
}

TEST(TestFullscreenGuiMaintenance, SelectedCompositionContinuationRespectsCurrentOwnerObligations)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  EXPECT_TRUE(CanContinueOwnerSelectedComposition(true, true, true, deadlines, now + 5ms, now));
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(false, true, true, deadlines, {}, now));
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(true, false, true, deadlines, {}, now));
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(true, true, false, deadlines, {}, now));
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(true, true, true, deadlines, now, now));
  deadlines.presentationRelease = now + 5ms;
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(true, true, true, deadlines, {}, now));
  deadlines.presentationRelease.reset();
  deadlines.videoSelection = now + 5ms;
  EXPECT_FALSE(CanContinueOwnerSelectedComposition(true, true, true, deadlines, {}, now));
}

TEST(TestFullscreenGuiMaintenance, CompatibilityRequiresAnExplicitCollectorObligation)
{
  using namespace KODI::APPLICATION;
  EXPECT_FALSE(ShouldDispatchOwnerCompatibility(OwnerCompatibilityWork::NONE, std::nullopt));
  for (const auto work : {OwnerCompatibilityWork::SCOPED_RENDERING,
                          OwnerCompatibilityWork::GUI_PUBLICATION,
                          OwnerCompatibilityWork::RUNTIME_LIFECYCLE,
                          OwnerCompatibilityWork::TARGET_OR_MODE,
                          OwnerCompatibilityWork::FRAME_GRAPH,
                          OwnerCompatibilityWork::OUTPUT_TRANSACTION,
                          OwnerCompatibilityWork::VIDEO_PRODUCER,
                          OwnerCompatibilityWork::FIRST_VIDEO_PUBLICATION,
                          OwnerCompatibilityWork::VIDEO_SCHEDULER})
  {
    EXPECT_TRUE(ShouldDispatchOwnerCompatibility(work, std::nullopt));
    EXPECT_FALSE(ShouldDispatchOwnerCompatibility(work, false));
    EXPECT_TRUE(ShouldDispatchOwnerCompatibility(work, true));
  }
  EXPECT_TRUE(ShouldDispatchOwnerCompatibility(OwnerCompatibilityWork::NONE, true));
}

TEST(TestFullscreenGuiMaintenance, NativeSchedulerRetryDoesNotAdmitCompatibilityRendering)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerVideoWaitObservation observation;
  EXPECT_FALSE(DescribeOwnerVideoRetry(observation, true));
  observation.retry = OwnerVideoRetry::SELECTION;
  EXPECT_FALSE(DescribeOwnerVideoRetry(observation, false));
  const auto selection = DescribeOwnerVideoRetry(observation, true);
  ASSERT_TRUE(selection);
  EXPECT_TRUE(selection->idleAwaitingVideoSelection);
  EXPECT_FALSE(selection->idleAwaitingRelease);
  EXPECT_FALSE(selection->ownerDeadline);
  EXPECT_EQ(NativeOwnerWaitDeadline(*selection, {}, now, false), now + 1ms);
  OwnerPresentationDeadlines future;
  future.videoSelection = now + 9ms;
  EXPECT_EQ(NativeOwnerWaitDeadline(*selection, future, now, false), now + 9ms);
  observation.compatibilityWork = OwnerCompatibilityWork::VIDEO_SCHEDULER;
  EXPECT_FALSE(DescribeOwnerVideoRetry(observation, true));
  observation.compatibilityWork = OwnerCompatibilityWork::NONE;
  observation.retry = OwnerVideoRetry::RELEASE;
  const auto release = DescribeOwnerVideoRetry(observation, true);
  ASSERT_TRUE(release);
  EXPECT_TRUE(release->idleAwaitingRelease);
  EXPECT_FALSE(release->idleAwaitingVideoSelection);
  EXPECT_EQ(NativeOwnerWaitDeadline(*release, {}, now, false), now + 1ms);
}

TEST(TestFullscreenGuiMaintenance, FeedbackBlockedSelectionUsesBoundedFeedbackWait)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerVideoWaitObservation observation;
  observation.retry = OwnerVideoRetry::FEEDBACK;
  EXPECT_FALSE(DescribeOwnerVideoRetry(observation, false));
  EXPECT_FALSE(DescribeOwnerVideoWait(observation, now, true));
  const auto pass = DescribeOwnerVideoRetry(observation, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(pass->idlePresentPass);
  EXPECT_TRUE(pass->idleAwaitingFeedback);
  EXPECT_FALSE(pass->idleAwaitingVideoSelection);
  EXPECT_FALSE(pass->idleAwaitingRelease);
  EXPECT_FALSE(pass->ownerDeadline);
  NativeOwnerWaitCause cause{};
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, {}, now, false, &cause), OWNER_EVENT_WAIT);
  EXPECT_EQ(cause, NativeOwnerWaitCause::FEEDBACK);
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 3ms;
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 15ms, deadlines, now), now + 3ms);
  deadlines.presentationRelease = now + 7ms;
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 15ms, deadlines, now), now + 7ms);
  const auto exact = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(exact);
  EXPECT_TRUE(exact->idleAwaitingRelease);
  observation.compatibilityWork = OwnerCompatibilityWork::VIDEO_SCHEDULER;
  EXPECT_FALSE(DescribeOwnerVideoRetry(observation, true));
}

TEST(TestFullscreenGuiMaintenance, ReconciledOutputFallbackUsesFreshFeedbackAuthority)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  const auto pass = DescribeOwnerRenderPass(readiness);
  NativeOwnerWaitCause cause{};
  ASSERT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 2ms);
  ASSERT_EQ(cause, NativeOwnerWaitCause::OUTPUT_FALLBACK);

  OwnerVideoWaitObservation observed;
  observed.retry = OwnerVideoRetry::FEEDBACK;
  const auto refreshed = DescribeReconciledOutputFeedbackWait(pass, observed, {}, true, false, true);
  ASSERT_TRUE(refreshed) << "RECONCILED_OUTPUT_MUST_USE_FRESH_FEEDBACK_AUTHORITY";
  EXPECT_FALSE(refreshed->idleAwaitingOutput);
  EXPECT_TRUE(refreshed->idleAwaitingFeedback);
  EXPECT_EQ(NativeOwnerWaitDeadline(*refreshed, {}, now, false, &cause), OWNER_EVENT_WAIT);
  EXPECT_EQ(cause, NativeOwnerWaitCause::FEEDBACK);
}

TEST(TestFullscreenGuiMaintenance, ReconciledOutputFeedbackRejectsIndependentObligations)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  auto pass = DescribeOwnerRenderPass(readiness);
  OwnerVideoWaitObservation observed;
  observed.retry = OwnerVideoRetry::FEEDBACK;
  OwnerPresentationDeadlines current;
  const auto project = [&](bool quiet = true, bool exact = false, bool unchanged = true) {
    return DescribeReconciledOutputFeedbackWait(pass, observed, current, quiet, exact, unchanged);
  };
  EXPECT_FALSE(project(false));
  EXPECT_FALSE(project(true, true));
  EXPECT_FALSE(project(true, false, false));
  current.videoSelection = now + 1ms;
  EXPECT_FALSE(project());
  current.videoSelection.reset();
  current.presentationRelease = now + 1ms;
  EXPECT_FALSE(project());
  current.presentationRelease.reset();
  observed.deadlines.videoSelection = now + 1ms;
  EXPECT_FALSE(project());
  observed.deadlines.videoSelection.reset();
  observed.deadlines.presentationRelease = now + 1ms;
  EXPECT_FALSE(project());
  observed.deadlines.presentationRelease.reset();
  observed.compatibilityWork = OwnerCompatibilityWork::FRAME_GRAPH;
  EXPECT_FALSE(project());
  observed.compatibilityWork = OwnerCompatibilityWork::NONE;
  observed.retry = OwnerVideoRetry::SELECTION;
  EXPECT_FALSE(project());
  observed.retry = OwnerVideoRetry::NONE;
  EXPECT_FALSE(project());
  observed.retry = OwnerVideoRetry::FEEDBACK;
  observed.producerIdle = true;
  EXPECT_FALSE(project());
  observed.producerIdle = false;
  for (auto flag : {&OwnerRenderPassOpportunity::idleAwaitingAdmission,
                    &OwnerRenderPassOpportunity::idleAwaitingVideoAdmission,
                    &OwnerRenderPassOpportunity::idleAwaitingRelease,
                    &OwnerRenderPassOpportunity::idleAwaitingVideoSelection,
                    &OwnerRenderPassOpportunity::idleAwaitingFeedback,
                    &OwnerRenderPassOpportunity::frameCallbackPending,
                    &OwnerRenderPassOpportunity::postPresentationCallback,
                    &OwnerRenderPassOpportunity::ownerExecutionBlocked,
                    &OwnerRenderPassOpportunity::ownerProducerIdle,
                    &OwnerRenderPassOpportunity::settledGui,
                    &OwnerRenderPassOpportunity::ownerReobserve})
  {
    pass.*flag = true;
    EXPECT_FALSE(project());
    pass.*flag = false;
  }
  pass.pendingFrameCallbackIdentity = 1;
  EXPECT_FALSE(project());
  pass.pendingFrameCallbackIdentity = 0;
  pass.ownerDeadline = now + 1ms;
  EXPECT_FALSE(project());
  pass.ownerDeadline.reset();
  pass.readiness.outputRetry = true;
  EXPECT_FALSE(project());
  pass.readiness.outputRetry = false;
  pass.readiness.ordinaryGuiFeedbackPending = true;
  EXPECT_FALSE(project());
  pass.readiness.ordinaryGuiFeedbackPending = false;
  pass.readiness.steadyStateIdle = false;
  EXPECT_FALSE(project());
}

TEST(TestFullscreenGuiMaintenance, HeldReleaseRetainsPriorityOverExpiredSelection)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now - 1ms;
  deadlines.presentationRelease = now + 7ms;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(pass->idleAwaitingRelease);
  EXPECT_FALSE(pass->idleAwaitingVideoSelection);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now, false), now + 7ms);
  EXPECT_FALSE(DescribeOwnerDeadlineWait(deadlines, now + 7ms, true));
}

TEST(TestFullscreenGuiMaintenance, NativeWaitBoundsOnlyActionablePresentationFrontier)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 3ms;
  deadlines.presentationRelease = now + 9ms;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_EQ(NativeOwnerWaitDeadline(*pass, deadlines, now, false), now + 9ms);
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 15ms, deadlines, now), now + 9ms);
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 4ms, deadlines, now), now + 4ms);
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 15ms, deadlines, now + 4ms), now + 9ms);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 4ms, true, true),
            OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 9ms, true, true),
            OwnerNativeWork::PRESENTATION_RELEASE);
  // An expired release retains the existing retry bound rather than spinning.
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 10ms, deadlines, now + 9ms), now + 10ms);
  deadlines.presentationRelease.reset();
  EXPECT_EQ(BoundNativeOwnerPresentationWait(now + 15ms, deadlines, now), now + 3ms);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 4ms, true, true),
            OwnerNativeWork::VIDEO_SELECTION);
}

TEST(TestFullscreenGuiMaintenance, BackgroundVideoSelectionDoesNotAuthorizeIndependentPresent)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 3ms;
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now, true, true, false),
            OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 3ms, false, true, false),
            OwnerNativeWork::VIDEO_SELECTION);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 3ms, true, true, false),
            OwnerNativeWork::VIDEO_SELECTION);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 3ms, true, false, false),
            OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, now + 2ms, now + 3ms, true, true, false),
            OwnerNativeWork::NONE);
  deadlines.presentationRelease = now + 4ms;
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 4ms, true, true, false),
            OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now + 4ms, true, true, true),
            OwnerNativeWork::PRESENTATION_RELEASE);
  deadlines = {};
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now, true, true, false),
            OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork(deadlines, {}, now, true, true, true),
            OwnerNativeWork::PRESENTATION_RELEASE);
}

TEST(TestFullscreenGuiMaintenance, ReadyPresentationPrecedesFreshComposition)
{
  using namespace KODI::APPLICATION;
  for (bool presented : {false, true})
  {
    for (bool canCompose : {false, true})
    {
      for (bool composed : {false, true})
      {
        int stage = 0;
        const auto result = DispatchReadyOwnerPresentationFirst(
            [&] { EXPECT_EQ(stage++, 0); return presented; },
            [&] { EXPECT_EQ(stage++, 1); return canCompose; },
            [&] { EXPECT_EQ(stage++, 2); return composed; });
        EXPECT_EQ(stage, presented ? 1 : canCompose ? 3 : 2);
        EXPECT_EQ(result, presented ? OwnerReadyReleaseProgress::PRESENTATION
                                     : canCompose && composed ? OwnerReadyReleaseProgress::COMPOSITION
                                                              : OwnerReadyReleaseProgress::NONE);
      }
    }
  }
}

TEST(TestFullscreenGuiMaintenance, RefusedReadyPresentationCannotDisplaceNewOwnerObligation)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  for (int event = 0; event < 5; ++event)
  {
    OwnerPresentationDeadlines deadlines;
    std::optional<std::chrono::steady_clock::time_point> maintenance;
    bool unchanged = true;
    bool composed = false;
    const auto result = DispatchReadyOwnerPresentationFirst(
        [&] {
          if (event == 0) deadlines.presentationRelease = now + 1ms;
          if (event == 1) deadlines.presentationRelease = now;
          if (event == 2) deadlines.videoSelection = now;
          if (event == 3) maintenance = now;
          if (event == 4) unchanged = false;
          return false;
        },
        [&] {
          return !deadlines.presentationRelease &&
                 SelectCurrentOwnerPresentationWork(deadlines, maintenance, now, true, unchanged) ==
                     OwnerNativeWork::PRESENTATION_RELEASE;
        },
        [&] { composed = true; return true; });
    EXPECT_FALSE(composed);
    EXPECT_EQ(result, OwnerReadyReleaseProgress::NONE);
  }
}

TEST(TestFullscreenGuiMaintenance, NativeProducerCertificateDoesNotPollUnresolvedAdmission)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.videoAdmissionIdle = true;
  const auto pass = DescribeOwnerRenderPass(readiness);
  ASSERT_TRUE(pass.idleAwaitingVideoAdmission);
  EXPECT_FALSE(pass.ownerProducerIdle);
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false), now + 15ms);

  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 8ms;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false), now + 8ms);
  deadlines.videoSelection = now + 40ms;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false), now + 15ms);
  deadlines.videoSelection = now;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false), now + 1ms);
  deadlines.videoSelection.reset();
  deadlines.presentationRelease = now;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false), now + 1ms);

  // A refusal or a raw admission classification without the positive certificate
  // must retain the unresolved fallback. Output retry takes priority, too.
  OwnerRenderPassOpportunity unresolved;
  unresolved.idleAwaitingVideoAdmission = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(unresolved, {}, now, false), now + 1ms);
  readiness.outputRetry = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(DescribeOwnerRenderPass(readiness), {}, now, false),
            now + 2ms);
}

TEST(TestFullscreenGuiMaintenance, NativeWaitDistinguishesAcceptedExecutionFromUnknownRetry)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.sdrExecutionOutstanding = true;
  const auto pass = DescribeOwnerRenderPass(readiness);
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, true), OWNER_EVENT_WAIT);
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false), now + 2ms);
  readiness.sdrExecutionOutstanding = false;
  readiness.feedbackRequested = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(DescribeOwnerRenderPass(readiness), {}, now, false),
            OWNER_EVENT_WAIT);
  EXPECT_FALSE(NativeOwnerWaitDeadline({}, {}, now, false));
}

TEST(TestFullscreenGuiMaintenance, OwnerOutputWaitCannotExtendCurrentDeadline)
{
  using KODI::APPLICATION::BoundOwnerWaitDeadline;
  using KODI::APPLICATION::RemainingOwnerDeadlineNs;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto deadline = BoundOwnerWaitDeadline(now + 2ms, std::nullopt, std::nullopt,
                                               now + 1500us, now + 32ms);
  EXPECT_EQ(deadline, now + 1500us);
  EXPECT_EQ(RemainingOwnerDeadlineNs(deadline, now + 1ms), 500'000u);
  EXPECT_EQ(RemainingOwnerDeadlineNs(deadline, now + 1500us), 0u);
  EXPECT_EQ(RemainingOwnerDeadlineNs(deadline, now + 2ms), 0u);
}

TEST(TestFullscreenGuiMaintenance, ProducerPublicationPrecedesWakeWithoutSuppressingFallback)
{
  using KODI::APPLICATION::DispatchOwnerProducerPublicationBeforeWake;
  for (const bool eligible : {false, true})
  {
    for (const bool accepted : {false, true})
    {
      int publicationAttempts = 0;
      int wakes = 0;
      const bool published = DispatchOwnerProducerPublicationBeforeWake(
          eligible,
          [&] {
            EXPECT_EQ(wakes, 0);
            ++publicationAttempts;
            return accepted;
          },
          [&] {
            EXPECT_EQ(publicationAttempts, eligible ? 1 : 0);
            ++wakes;
          });
      EXPECT_EQ(published, eligible && accepted);
      EXPECT_EQ(publicationAttempts, eligible ? 1 : 0);
      EXPECT_EQ(wakes, 1);
    }
  }
}

TEST(TestFullscreenGuiMaintenance, ExactPqHandoffCanRestoreMissingRuntimePublication)
{
  using KODI::APPLICATION::CanRestoreOwnerSelectedPublication;
  EXPECT_FALSE(CanRestoreOwnerSelectedPublication(false, false));
  EXPECT_TRUE(CanRestoreOwnerSelectedPublication(false, true));
  EXPECT_TRUE(CanRestoreOwnerSelectedPublication(true, false));
  EXPECT_TRUE(CanRestoreOwnerSelectedPublication(true, true));
}

TEST(TestFullscreenGuiMaintenance, ColdPreparationOnlyAdmitsDueQualifiedPqRelease)
{
  using KODI::APPLICATION::CanAdmitOwnerPendingReleaseTiming;
  for (const bool learned : {false, true})
    for (const bool supported : {false, true})
      for (const bool due : {false, true})
        EXPECT_EQ(CanAdmitOwnerPendingReleaseTiming(learned, supported, due),
                  learned || (supported && due));
}

TEST(TestFullscreenGuiMaintenance, OwnerExecutionDispatchPreservesOtherWork)
{
  using Reason = ApplicationWakeReason;
  constexpr auto all = ~CApplicationWakeSignal::ReasonMask{0};
  const auto now = GUIProcessingObservation::Clock::time_point{};
  CApplicationWakeSignal wake;
  uint64_t execution = 0;
  uint64_t messages = 0;
  const auto initial = wake.Snapshot();
  wake.Notify(Reason::MESSAGE);
  wake.Notify(Reason::GPU_COMPLETION);
  const auto returned = wake.WaitForReasonsUntil(initial, all, now);
  ASSERT_TRUE(returned.notified);
  EXPECT_TRUE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
  EXPECT_FALSE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
  EXPECT_TRUE(wake.DispatchExactReasonSince(Reason::MESSAGE, messages, [] {}));
  EXPECT_FALSE(wake.DispatchExactReasonSince(Reason::MESSAGE, messages, [] {}));
}

TEST(TestFullscreenGuiMaintenance, NativeOwnerMediaReasonsRemainIndependent)
{
  using Reason = ApplicationWakeReason;
  constexpr auto admission = KODI::APPLICATION::NativeOwnerVideoAdmissionReasons();
  EXPECT_NE(admission & CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION), 0U);
  EXPECT_EQ(admission & CApplicationWakeSignal::ReasonBit(Reason::VIDEO_QUEUE_REPLENISHMENT), 0U);
  constexpr auto replenishment = KODI::APPLICATION::NativeOwnerVideoReplenishmentReasons();
  EXPECT_NE(replenishment & CApplicationWakeSignal::ReasonBit(Reason::VIDEO_QUEUE_REPLENISHMENT),
            0U);
  constexpr auto maintenance = KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons();
  EXPECT_NE(maintenance & CApplicationWakeSignal::ReasonBit(Reason::RENDER_MANAGER_MAINTENANCE),
            0U);

  CApplicationWakeSignal wake;
  const auto generation = wake.Snapshot();
  const auto guiWork = wake.SnapshotGuiWork();
  wake.Notify(Reason::OUTPUT_AUTHORITY_MAILBOX);
  EXPECT_NE(wake.Snapshot(), generation);
  EXPECT_EQ(wake.SnapshotGuiWork(), guiWork);
}

TEST(TestFullscreenGuiMaintenance, NativeOwnerMediaMaintenanceConsumesOnlyItsOwnReasons)
{
  CApplicationWakeSignal wake;
  uint64_t admission = 0;
  uint64_t maintenance = 0;

  wake.Notify(ApplicationWakeReason::GUI_STATE);
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerVideoAdmissionReasons(), admission, [] {}));
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons(), maintenance, [] {}));

  wake.Notify(ApplicationWakeReason::VIDEO_ADMISSION);
  EXPECT_TRUE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerVideoAdmissionReasons(), admission, [] {}));
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerVideoAdmissionReasons(), admission, [] {}));
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons(), maintenance, [] {}));

  uint64_t replenishment = 0;
  wake.Notify(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_TRUE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerVideoReplenishmentReasons(), replenishment, [] {}));
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerVideoAdmissionReasons(), admission, [] {}));

  wake.Notify(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE);
  EXPECT_TRUE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons(), maintenance, [] {}));
  EXPECT_FALSE(wake.DispatchReasonsSince(
      KODI::APPLICATION::NativeOwnerMediaMaintenanceReasons(), maintenance, [] {}));
}

TEST(TestFullscreenGuiMaintenance, RendererRetirementDoesNotInvalidateGuiWork)
{
  CApplicationWakeSignal wake;
  uint64_t retirement = 0;
  const auto guiWork = wake.SnapshotGuiWork();

  wake.Notify(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT);

  EXPECT_EQ(wake.SnapshotGuiWork(), guiWork);
  EXPECT_TRUE(wake.DispatchExactReasonSince(
      ApplicationWakeReason::RENDER_MANAGER_RETIREMENT, retirement, [] {}));
  EXPECT_FALSE(wake.DispatchExactReasonSince(
      ApplicationWakeReason::RENDER_MANAGER_RETIREMENT, retirement, [] {}));
}

TEST(TestFullscreenGuiMaintenance, OwnerDispatchDoesNotAcknowledgeLaterNotifications)
{
  using Reason = ApplicationWakeReason;
  constexpr auto all = ~CApplicationWakeSignal::ReasonMask{0};
  const auto now = GUIProcessingObservation::Clock::time_point{};
  CApplicationWakeSignal wake;
  uint64_t execution = 0;
  uint64_t messages = 0;
  const auto initial = wake.Snapshot();
  wake.Notify(Reason::GPU_COMPLETION, 1);
  const auto first = wake.WaitForReasonsUntil(initial, all, now);
  ASSERT_TRUE(first.notified);

  // Notifications during owner dispatch remain pending for the next iteration.
  ASSERT_TRUE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [&] {
    wake.Notify(Reason::GPU_COMPLETION, 2);
    wake.Notify(Reason::MESSAGE);
  }));
  EXPECT_TRUE(wake.WaitForReasonsUntil(first.generationAtReturn, all, now).notified);
  EXPECT_TRUE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
  EXPECT_FALSE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
  EXPECT_TRUE(wake.DispatchExactReasonSince(Reason::MESSAGE, messages, [] {}));
  wake.Close();
  EXPECT_TRUE(wake.WaitForReasonsUntil(wake.Snapshot(), all, now).closedAtReturn);
  EXPECT_FALSE(wake.DispatchExactReasonSince(Reason::GPU_COMPLETION, execution, [] {}));
}

TEST(TestFullscreenGuiMaintenance, CompleteStaticObservationHasNoPeriodicDeadline)
{
  using namespace KODI::APPLICATION;
  using KODI::GUILIB::GUIProcessingObservationScope;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  CApplicationWakeSignal work;
  GUIProcessingObservationScope scope(std::nullopt, true);
  const auto observation = scope.GetObservation();
  const auto generation = work.SnapshotGuiWork();
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  EXPECT_FALSE(deadline);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now, true,
                                                std::nullopt, generation));
  work.Notify(ApplicationWakeReason::GPU_COMPLETION);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(observation, deadline, now + 1s, true,
                                               generation, work.SnapshotGuiWork()));
  work.Notify(ApplicationWakeReason::GUI_STATE);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now + 1s, true,
                                                generation, work.SnapshotGuiWork()));
  GUIProcessingObservationScope::ObserveDeadline(now + 80ms);
  const auto timed = scope.GetObservation();
  const auto timedDeadline = FullscreenGuiMaintenanceDeadline(timed, now);
  EXPECT_EQ(timedDeadline, now + 80ms);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(timed, timedDeadline, now + 79ms, true, 7, 7));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(timed, timedDeadline, now + 80ms, true, 7, 7));
  GUIProcessingObservationScope::ObserveUnnotifiedInformation();
  const auto incomplete = scope.GetObservation();
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(incomplete, now), now + 32ms);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(incomplete, std::nullopt, now, true, 7, 7));
}

TEST(TestFullscreenGuiMaintenance, InformationCacheCoalescesOnlyUnreadInvalidations)
{
  class CCountingInfo : public INFO::InfoBool
  {
  public:
    explicit CCountingInfo(INFO::InfoCacheEpoch& epoch)
      : InfoBool("player.caching", 0, epoch), m_epoch(epoch)
    {
    }
    void Update(int, const CGUIListItem*) override
    {
      ++updates;
      m_value = !m_value;
      if (invalidateDuringUpdate)
      {
        invalidateDuringUpdate = false;
        m_epoch.Reset();
      }
    }
    unsigned int updates{0};
    bool invalidateDuringUpdate{false};
  private:
    INFO::InfoCacheEpoch& m_epoch;
  };
  INFO::InfoCacheEpoch epoch;
  epoch.Reset();
  epoch.Reset();
  EXPECT_EQ(epoch.ObserveRead(), 1u);
  CCountingInfo info(epoch);
  EXPECT_TRUE(info.Get(0));
  EXPECT_TRUE(info.Get(0));
  EXPECT_EQ(info.updates, 1u);
  epoch.Reset();
  epoch.Reset();
  EXPECT_EQ(epoch.ObserveRead(), 2u);
  EXPECT_FALSE(info.Get(0));
  EXPECT_EQ(info.updates, 2u);
  epoch.Reset();
  info.invalidateDuringUpdate = true;
  EXPECT_TRUE(info.Get(0));
  EXPECT_FALSE(info.Get(0));
  EXPECT_EQ(info.updates, 4u);
}

TEST(TestFullscreenGuiMaintenance, CachedSkinExpressionRetainsInformationRefresh)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  INFO::InfoCacheEpoch epoch;
  epoch.Reset();
  INFO::InfoBool condition("player.caching", 0, epoch);
  condition.Get(0); // Prime the cache outside the traversal.
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservationScope scope(std::nullopt, true);
  EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  condition.Get(0); // No provider evaluation is required, but it is a dependency.
  EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(scope.GetObservation(), now), now + 32ms);
}

TEST(TestFullscreenGuiMaintenance, AVInformationPeekDoesNotConsumePendingWork)
{
  CDataCacheCore cache;
  EXPECT_FALSE(cache.HasPendingAVInfoChanges());
  cache.SignalVideoInfoChange();
  cache.SignalAudioInfoChange();
  EXPECT_TRUE(cache.HasPendingAVInfoChanges());
  EXPECT_TRUE(cache.HasPendingAVInfoChanges());
  EXPECT_TRUE(cache.HasAVInfoChanges());
  EXPECT_FALSE(cache.HasPendingAVInfoChanges());
  cache.SignalSubtitleInfoChange();
  EXPECT_TRUE(cache.HasPendingAVInfoChanges());
  EXPECT_TRUE(cache.HasAVInfoChanges());
  EXPECT_FALSE(cache.HasAVInfoChanges());
}

TEST(TestFullscreenGuiMaintenance, NativeWaitAttributionPreservesPolicy)
{
  using namespace KODI::APPLICATION;
  const auto now = std::chrono::steady_clock::time_point{} + 1s;
  NativeOwnerWaitCause cause{};
  OwnerRenderPassOpportunity pass;
  pass.idleAwaitingVideoSelection = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 1ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::RETRY_SELECTION);
  pass = {};
  pass.idleAwaitingRelease = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 1ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::RETRY_RELEASE);
  pass = {};
  pass.ownerProducerIdle = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 15ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::PRODUCER_IDLE);
  pass = {};
  pass.idleAwaitingOutput = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 2ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::OUTPUT_FALLBACK);
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, true, &cause), OWNER_EVENT_WAIT);
  EXPECT_EQ(cause, NativeOwnerWaitCause::EXACT_EXECUTION);
}

// Callback, feedback, exact execution and an observed output completion each end on their
// own notification; none is a timer. A settled GUI and an unobserved output keep their bounds.
TEST(TestFullscreenGuiMaintenance, NotifiedWaitsHaveNoStandInTimeout)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{} + 1s;
  NativeOwnerWaitCause cause{};
  OwnerRenderPassOpportunity pass;
  pass.frameCallbackPending = true;
  pass.pendingFrameCallbackIdentity = 7;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), OWNER_EVENT_WAIT);
  EXPECT_EQ(cause, NativeOwnerWaitCause::CALLBACK);
  // The real independent deadlines still end the wait.
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = now + 9ms;
  EXPECT_EQ(BoundNativeOwnerPresentationWait(OWNER_EVENT_WAIT, deadlines, now), now + 9ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(OWNER_EVENT_WAIT, std::nullopt, std::nullopt, now + 500ms),
            now + 500ms);

  pass = {};
  pass.settledGui = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 15ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::SETTLED_GUI);

  // Output: an armed GPU completion is the event; without one, the compatibility poll remains.
  pass = {};
  pass.idleAwaitingOutput = true;
  pass.outputCompletionObserved = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), OWNER_EVENT_WAIT);
  EXPECT_EQ(cause, NativeOwnerWaitCause::OUTPUT_COMPLETION);
  pass.idleAwaitingAdmission = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 2ms)
      << "a refused begin is not waiting on the observed GPU work";
  EXPECT_EQ(cause, NativeOwnerWaitCause::OUTPUT_FALLBACK);
  pass.idleAwaitingAdmission = false;
  pass.outputCompletionObserved = false;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, {}, now, false, &cause), now + 2ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::OUTPUT_FALLBACK);
  // An exact selection or release deadline still takes precedence over the output event.
  pass.outputCompletionObserved = true;
  pass.idleAwaitingVideoSelection = true;
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, deadlines, now, false, &cause), now + 9ms);
  EXPECT_EQ(cause, NativeOwnerWaitCause::EXACT_DEADLINE);
}

TEST(TestFullscreenGuiMaintenance, AttributionDoesNotChangeInformationRefreshAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  EXPECT_FALSE(GUIProcessingObservationScope::IsInformationCandidate());
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(GUIProcessingObservationScope::IsInformationCandidate());
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    EXPECT_TRUE(GUIProcessingObservationScope::IsInformationCandidate());
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_EQ(FullscreenGuiMaintenanceDeadline(scope.GetObservation(), now), now + 32ms);
  }
  GUIProcessingObservationScope incomplete;
  EXPECT_FALSE(GUIProcessingObservationScope::IsInformationCandidate());
}

TEST(TestFullscreenGuiMaintenance, HomeAttributionCannotRetireMaintenanceDeadline)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservationScope scope(std::nullopt, true, false);
  EXPECT_TRUE(GUIProcessingObservationScope::IsInformationCandidate());
  EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  {
    GUIProcessingObservationScope::InformationReadScope read(true);
    GUIProcessingObservationScope::ObserveDeadline(now + 1s);
    const auto dependency = read.GetDependency();
    EXPECT_TRUE(dependency.complete);
    EXPECT_EQ(dependency.deadline, now + 1s);
  }
  const auto deadline = FullscreenGuiMaintenanceDeadline(scope.GetObservation(), now);
  EXPECT_EQ(deadline, now + 32ms);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(scope.GetObservation(), std::nullopt, now,
                                                 true, 4, 4));
  GUIProcessingObservationScope::ObserveDeadline(now + 5ms);
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(scope.GetObservation(), now), now + 5ms);
  GUIProcessingObservationScope::ObserveUnnotifiedInformation();
  EXPECT_TRUE(GUIProcessingObservationScope::IsInformationCandidate());
  EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
}

TEST(TestFullscreenGuiMaintenance, CachedQualifiedReadReplaysExactDeadline)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  const auto now = GUIProcessingObservation::Clock::now();
  const auto deadline = now + 3s;
  class CTimedInfo final : public INFO::InfoBool
  {
  public:
    CTimedInfo(INFO::InfoCacheEpoch& epoch, GUIProcessingObservation::Clock::time_point expiry)
      : InfoBool("test.timed", 0, epoch), m_expiry(expiry)
    {
    }
    bool CanObserveInformationDependencies() const override { return true; }
    void Update(int, const CGUIListItem*) override
    {
      ++updates;
      m_value = true;
      GUIProcessingObservationScope::ObserveDeadline(m_expiry);
    }
    unsigned int updates{0};
  private:
    GUIProcessingObservation::Clock::time_point m_expiry;
  };
  INFO::InfoCacheEpoch epoch;
  epoch.Reset();
  CTimedInfo info(epoch, deadline);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(info.Get(1));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_EQ(FullscreenGuiMaintenanceDeadline(scope.GetObservation(), now), deadline);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(info.Get(1));
    EXPECT_EQ(info.updates, 1u);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_EQ(scope.GetObservation().earliestDeadline, deadline);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(info.Get(2));
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
  epoch.Reset();
  info.Get(1); // An evaluation outside the certified traversal has no witness.
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(info.Get(1));
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
}

TEST(TestFullscreenGuiMaintenance, RecentSeekUsesOneMonotonicExpiry)
{
  CDataCacheCore cache;
  EXPECT_FALSE(cache.RecentSeekDeadline(3));
  const auto before = GUIProcessingObservation::Clock::now();
  cache.SeekFinished(42);
  const auto after = GUIProcessingObservation::Clock::now();
  const auto expiry = cache.RecentSeekDeadline(3);
  ASSERT_TRUE(expiry);
  EXPECT_GE(*expiry, before + 3s);
  EXPECT_LE(*expiry, after + 3s);
  EXPECT_EQ(cache.RecentSeekDeadline(3), expiry);
  EXPECT_TRUE(cache.HasPerformedSeek(3));
  EXPECT_FALSE(cache.HasPerformedSeek(0));
  EXPECT_FALSE(cache.HasPerformedSeek(-1));
  EXPECT_EQ(cache.GetSeekOffSet(), 42);
  cache.Reset();
  EXPECT_FALSE(cache.RecentSeekDeadline(3));
}

TEST(TestFullscreenGuiMaintenance, QualifiedSelectionRetryPromotesOnlyCurrentExactDeadline)
{
  using namespace KODI::APPLICATION;
  using Cause = NativeOwnerWaitCause;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines before, current;
  current.videoSelection = now + 25ms;
  OwnerVideoWaitObservation refreshed{current};
  const auto eligible = [&] {
    return CanPromoteQualifiedSelectionRetry(Cause::RETRY_SELECTION, true, before,
                                             refreshed, current, now);
  };
  EXPECT_TRUE(eligible());
  EXPECT_FALSE(CanPromoteQualifiedSelectionRetry(Cause::RETRY_SELECTION, false, before,
                                                 refreshed, current, now));
  EXPECT_FALSE(CanPromoteQualifiedSelectionRetry(Cause::FEEDBACK, true, before,
                                                 refreshed, current, now));
  OwnerRenderPassOpportunity pass;
  pass.idleAwaitingVideoSelection = true;
  Cause cause{};
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, before, now, false, &cause), now + 1ms);
  EXPECT_EQ(cause, Cause::RETRY_SELECTION);
  EXPECT_EQ(NativeOwnerWaitDeadline(pass, current, now, false, &cause), now + 25ms);
  EXPECT_EQ(cause, Cause::EXACT_DEADLINE);
  EXPECT_EQ(BoundOwnerWaitDeadline(*current.videoSelection, std::nullopt, std::nullopt,
                                  now + 10ms), now + 10ms);
  refreshed.retry = OwnerVideoRetry::SELECTION;
  EXPECT_FALSE(eligible());
  refreshed.retry = OwnerVideoRetry::NONE;
  refreshed.compatibilityWork = OwnerCompatibilityWork::VIDEO_PRODUCER;
  EXPECT_FALSE(eligible());
  refreshed.compatibilityWork = OwnerCompatibilityWork::NONE;
  refreshed.producerIdle = true;
  EXPECT_FALSE(eligible());
  refreshed.producerIdle = false;
  current.presentationRelease = now + 12ms;
  EXPECT_FALSE(eligible());
  current.presentationRelease.reset();
  current.videoSelection = now + 24ms;
  EXPECT_FALSE(eligible());
  current.videoSelection = refreshed.deadlines.videoSelection = now;
  EXPECT_FALSE(eligible());
}

TEST(TestFullscreenGuiMaintenance, RoutineCacheLevelSharesBoundedExactSelectionOnly)
{
  using namespace KODI::APPLICATION;
  using Cause = NativeOwnerWaitCause;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines current;
  current.videoSelection = now + 27ms;
  EXPECT_TRUE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, true, current,
                                                      now, now + 27ms));
  EXPECT_FALSE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::RETRY_SELECTION, true, current,
                                                       now, now + 1ms));
  EXPECT_FALSE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, false, current,
                                                       now, now + 27ms));
  EXPECT_FALSE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, true, current,
                                                       now, now + 28ms));
  current.videoSelection = now + 40ms;
  EXPECT_FALSE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, true, current,
                                                       now, now + 33ms));
  EXPECT_TRUE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, true, current,
                                                      now, now + 32ms));
  current.presentationRelease = now + 20ms;
  EXPECT_FALSE(CanDeferPlayerCacheLevelAtSelectionWait(Cause::EXACT_DEADLINE, true, current,
                                                       now, now + 20ms));
}

TEST(TestFullscreenGuiMaintenance, RoutineCacheLevelDoesNotRequireQueueTailAuthority)
{
  using namespace KODI::APPLICATION;
  using Cause = NativeOwnerWaitCause;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationDeadlines current;
  current.videoSelection = now + 27ms;
  const auto observe = [&](Cause cause, bool selection, bool tail, bool quiet,
                           auto until) {
    return DescribeNativeSelectionWaitDeferrals(cause, selection, tail, quiet, current, now, until);
  };
  const auto independent = observe(Cause::EXACT_DEADLINE, true, false, true, now + 27ms);
  EXPECT_FALSE(independent.queueTail);
  EXPECT_TRUE(independent.playerCacheLevel) << "CACHE_LEVEL_MUST_NOT_REQUIRE_QUEUE_TAIL_AUTHORITY";
  const auto both = observe(Cause::EXACT_DEADLINE, true, true, true, now + 27ms);
  EXPECT_TRUE(both.queueTail);
  EXPECT_TRUE(both.playerCacheLevel);
  EXPECT_FALSE(observe(Cause::EXACT_DEADLINE, false, false, true, now + 27ms).playerCacheLevel);
  EXPECT_FALSE(observe(Cause::EXACT_DEADLINE, true, false, false, now + 27ms).playerCacheLevel);
  EXPECT_FALSE(observe(Cause::RETRY_SELECTION, true, false, true, now + 1ms).playerCacheLevel);
  EXPECT_FALSE(observe(Cause::EXACT_DEADLINE, true, false, true, now + 28ms).playerCacheLevel);
  current.presentationRelease = now + 20ms;
  EXPECT_FALSE(observe(Cause::EXACT_DEADLINE, true, false, true, now + 20ms).playerCacheLevel);
}

TEST(TestFullscreenGuiMaintenance, LateTailReobservesOnlyProvisionalCompatibilityFeedback)
{
  using namespace KODI::APPLICATION;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.feedbackRequested = true;
  auto pass = DescribeOwnerRenderPass(readiness);
  const auto allowed = [&](bool quiet = true, bool exact = false, bool tail = true,
                           OwnerPresentationDeadlines deadlines = {}) {
    return CanReobserveSelectionAfterFeedbackFallback(pass, deadlines, quiet, exact, tail);
  };
  EXPECT_TRUE(allowed());
  EXPECT_FALSE(allowed(false));
  EXPECT_FALSE(allowed(true, true));
  EXPECT_FALSE(allowed(true, false, false));
  OwnerPresentationDeadlines deadlines;
  deadlines.videoSelection = GUIProcessingObservation::Clock::time_point{} + 20ms;
  EXPECT_FALSE(allowed(true, false, true, deadlines));
  deadlines.presentationRelease = deadlines.videoSelection;
  deadlines.videoSelection.reset();
  EXPECT_FALSE(allowed(true, false, true, deadlines));
  pass.readiness.ordinaryGuiFeedbackPending = true;
  EXPECT_FALSE(allowed());
  pass.readiness.ordinaryGuiFeedbackPending = false;
  pass.frameCallbackPending = true;
  EXPECT_FALSE(allowed());
  pass.frameCallbackPending = false;
  pass.idleAwaitingRelease = true;
  EXPECT_FALSE(allowed());
  pass.idleAwaitingRelease = false;
  pass.readiness.feedbackRequested = false;
  EXPECT_FALSE(allowed());
}

TEST(TestFullscreenGuiMaintenance, FeedbackFallbackProjectsOnlyFreshExactSelection)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerVideoWaitObservation observed;
  observed.deadlines.videoSelection = now + 20ms;
  auto current = observed.deadlines;
  const auto project = [&] { return DescribeFeedbackFallbackSelectionWait(observed, current, now); };
  const auto pass = project();
  ASSERT_TRUE(pass);
  EXPECT_TRUE(pass->idleAwaitingVideoSelection);
  EXPECT_FALSE(pass->idleAwaitingFeedback);
  EXPECT_EQ(pass->ownerDeadline, current.videoSelection);
  EXPECT_TRUE(CanDeferQueueTailAtSelectionWait(*pass, current, now, now + 20ms, false, true));
  current.videoSelection = now + 21ms;
  EXPECT_FALSE(project());
  current = observed.deadlines;
  observed.retry = OwnerVideoRetry::FEEDBACK;
  EXPECT_FALSE(project());
  observed.retry = OwnerVideoRetry::NONE;
  observed.compatibilityWork = OwnerCompatibilityWork::FRAME_GRAPH;
  EXPECT_FALSE(project());
  observed.compatibilityWork = OwnerCompatibilityWork::NONE;
  observed.producerIdle = true;
  EXPECT_FALSE(project());
  observed.producerIdle = false;
  current.presentationRelease = now + 1ms;
  EXPECT_FALSE(project());
  current.presentationRelease.reset();
  observed.deadlines.videoSelection = now;
  current = observed.deadlines;
  EXPECT_FALSE(project());
}

TEST(TestFullscreenGuiMaintenance, FeedbackSelectionRecoveryIsBoundedAndStaleOnly)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  const auto run = [&](bool allow, bool stopAfterRecovery, bool finalQualified)
  {
    int drains = 0;
    int observations = 0;
    const auto result = CompleteFeedbackSelectionEvaluation(
        [&] { return ++drains != 2 || !stopAfterRecovery; }, [&] { return allow; },
        [&](bool* recovered, bool staleOnly)
        {
          ++observations;
          OwnerVideoWaitObservation observed;
          observed.retry = OwnerVideoRetry::SELECTION;
          if (observations == 1)
          {
            EXPECT_TRUE(staleOnly);
            EXPECT_EQ(recovered != nullptr, allow) << "PQ_FEEDBACK_REQUIRES_STALE_ONLY_RECOVERY";
            if (recovered)
              *recovered = true;
          }
          else
          {
            EXPECT_EQ(observations, 2);
            EXPECT_FALSE(staleOnly);
            EXPECT_EQ(recovered, nullptr);
            if (finalQualified)
            {
              observed.retry = OwnerVideoRetry::NONE;
              observed.deadlines.videoSelection = now + 20ms;
            }
          }
          return observed;
        });
    EXPECT_EQ(drains, allow ? 2 : 1);
    EXPECT_EQ(observations, allow && !stopAfterRecovery ? 2 : 1);
    EXPECT_EQ(result.has_value(), !(allow && stopAfterRecovery));
    if (result)
    {
      EXPECT_EQ(result->deadlines.videoSelection.has_value(), allow && finalQualified);
    }
  };
  run(true, false, true);
  run(true, false, false);
  run(true, true, false);
  run(false, false, false);
  int drains = 0;
  int observations = 0;
  const auto refused = CompleteFeedbackSelectionEvaluation(
      [&] { ++drains; return true; }, [] { return true; },
      [&](bool* recovered, bool staleOnly) {
        ++observations;
        EXPECT_TRUE(staleOnly);
        EXPECT_NE(recovered, nullptr);
        OwnerVideoWaitObservation observed;
        observed.retry = OwnerVideoRetry::SELECTION;
        return observed;
      });
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->retry, OwnerVideoRetry::SELECTION);
  EXPECT_EQ(drains, 1);
  EXPECT_EQ(observations, 1);
  const auto stopped = CompleteFeedbackSelectionEvaluation(
      [] { return false; }, [] { return true; },
      [&](bool*, bool) { ++observations; return OwnerVideoWaitObservation{}; });
  EXPECT_FALSE(stopped);
  EXPECT_EQ(observations, 1);
}

TEST(TestFullscreenGuiMaintenance, ReleaseAdmissionContinuationRetainsExactAuthority)
{
  using namespace KODI::APPLICATION;
  const auto now = std::chrono::steady_clock::time_point{};
  OwnerPresentationDeadlines deadlines;
  deadlines.presentationRelease = now + 10ms;
  const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
  ASSERT_TRUE(pass);
  EXPECT_TRUE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                  9, 9, true, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   9, 10, true, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   0, 0, true, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 9ms,
                                                   9, 9, true, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now + 10ms, now + 10ms,
                                                   9, 9, true, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   9, 9, false, false));
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   9, 9, true, true));
  deadlines.videoSelection = now + 5ms;
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   9, 9, true, false));
  deadlines.videoSelection.reset();
  deadlines.presentationRelease.reset();
  EXPECT_FALSE(CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms,
                                                   9, 9, true, false));
}

TEST(TestFullscreenGuiMaintenance, JoinedReleaseAdmissionServicesConsumersBeforeResuming)
{
  using namespace KODI::APPLICATION;
  using Reason = ApplicationWakeReason;
  for (int interrupt = 0; interrupt < 6; ++interrupt)
  {
    SCOPED_TRACE(interrupt);
    CApplicationWakeSignal work;
    const auto observed = work.Snapshot();
    work.Notify(Reason::RENDER_MANAGER_RETIREMENT);
    uint64_t retirement = work.Snapshot(), configuration{}, preparation{};
    const auto hints = CApplicationWakeSignal::NativeMediaWaitHints::FromServicedGenerations(retirement, 0, 0);
    work.Notify(Reason::VIDEO_ADMISSION, 42);
    const auto returned = work.Snapshot();
    const auto now = std::chrono::steady_clock::time_point{};
    OwnerPresentationDeadlines deadlines;
    deadlines.presentationRelease = now + 10ms;
    const auto pass = DescribeOwnerDeadlineWait(deadlines, now, true);
    ASSERT_TRUE(pass);
    uint64_t identity = 9;
    int order = 0;
    const char* result = "unknown";
    const auto resumed = ServiceOwnerReleaseVideoAdmission(
        work, observed, returned, hints, configuration, retirement, preparation,
        [&]
        {
          return CanContinueOwnerReleaseAdmissionWait(*pass, deadlines, now, now + 10ms, 9,
                                                      identity, true, work.Snapshot() != returned);
        },
        [&]
        {
          EXPECT_EQ(++order, 1);
          EXPECT_TRUE(work.DispatchReasonsSince(
              CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION) |
                  CApplicationWakeSignal::ReasonBit(Reason::RENDER_MANAGER_RETIREMENT),
              retirement, [] {}));
          if (interrupt == 1)
            work.Notify(Reason::PRESENTATION_FEEDBACK, 81);
          if (interrupt == 2)
            identity = 10;
        },
        [&]
        {
          EXPECT_EQ(++order, 2);
          if (interrupt == 3)
            work.Notify(Reason::VIDEO_ADMISSION, 43);
        },
        [&]
        {
          EXPECT_EQ(++order, 3);
          if (interrupt != 4)
          {
            EXPECT_TRUE(work.DispatchReasonsSince(
                CApplicationWakeSignal::ReasonBit(Reason::VIDEO_ADMISSION) |
                    CApplicationWakeSignal::ReasonBit(Reason::VIDEO_QUEUE_REPLENISHMENT),
                preparation, [] {}));
          }
          return interrupt == 5; // A new publication requires ordinary dispatch.
        },
        result);
    if (interrupt == 0)
    {
      ASSERT_TRUE(resumed) << "EXACT_SERVICED_VIDEO_ADMISSION_MUST_RESUME_RELEASE_WAIT";
      EXPECT_EQ(order, 3);
      EXPECT_EQ(configuration, returned);
      EXPECT_EQ(retirement, returned);
      EXPECT_EQ(preparation, returned);
      EXPECT_STREQ(result, "qualified");
      EXPECT_FALSE(work.WaitForNativeMediaUntil(observed, now + 10ms, false, *resumed).notified);
      work.Notify(Reason::PRESENTATION_FEEDBACK, 81);
      EXPECT_TRUE(work.WaitForNativeMediaUntil(observed, now + 10ms, false, *resumed).notified);
    }
    else
    {
      EXPECT_FALSE(resumed);
      EXPECT_EQ(order, interrupt <= 2 ? 1 : interrupt == 3 ? 2 : 3);
      EXPECT_TRUE(work.WaitForNativeMediaUntil(observed, now + 10ms, false, hints).notified);
    }
  }
}

TEST(TestFullscreenGuiMaintenance, InitialReleaseWaitReconcilesRoutinePublicationBeforeObservation)
{
  using namespace KODI::APPLICATION;
  CApplicationWakeSignal work;
  const auto generation = work.Snapshot();
  bool publicationPending = true;
  int reconciliations = 0;
  int observations = 0;
  const auto identity = ObserveInitialOwnerReleaseWaitIdentity(
      true,
      [&] {
        ++reconciliations;
        publicationPending = false;
        work.Notify(ApplicationWakeReason::VIDEO_ADMISSION, 42);
      },
      [&]() -> uint64_t {
        ++observations;
        return publicationPending ? 0 : 9;
      });
  ASSERT_EQ(identity, 9u) << "ROUTINE_PUBLICATION_MUST_PRECEDE_INITIAL_RELEASE_OBSERVATION";
  EXPECT_EQ(reconciliations, 1);
  EXPECT_EQ(observations, 1);
  EXPECT_GT(work.Snapshot(), generation);
  EXPECT_GT(work.ObserveExactReason(ApplicationWakeReason::VIDEO_ADMISSION).generation, generation);
}

TEST(TestFullscreenGuiMaintenance, InitialReleasePublicationReconciliationPreservesRefusal)
{
  using namespace KODI::APPLICATION;
  for (int scenario = 0; scenario < 3; ++scenario)
  {
    SCOPED_TRACE(scenario);
    int reconciliations = 0;
    int observations = 0;
    bool pending = true;
    uint64_t release = 9;
    const auto identity = ObserveInitialOwnerReleaseWaitIdentity(
        scenario != 0,
        [&] {
          ++reconciliations;
          if (scenario == 2)
          {
            pending = false;
            release = 0; // The original release was revoked.
          }
        },
        [&] {
          ++observations;
          return pending ? uint64_t{0} : release;
        });
    EXPECT_EQ(identity, 0u);
    EXPECT_EQ(reconciliations, scenario == 0 ? 0 : 1);
    EXPECT_EQ(observations, scenario == 0 ? 0 : 1);
  }
}

TEST(TestFullscreenGuiMaintenance, OpportunisticRefreshNeverArmsAnEarlyWait)
{
  using namespace KODI::APPLICATION;
  using KODI::GUILIB::GUIProcessingObservationScope;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  GUIProcessingObservation observation;
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    GUIProcessingObservationScope::ObserveOpportunisticRefresh(now + 80ms, now + 100ms);
    observation = scope.GetObservation();
  }
  ASSERT_EQ(observation.opportunisticRefreshStart, now + 80ms);
  ASSERT_EQ(observation.earliestDeadline, now + 100ms);
  const auto deadline = FullscreenGuiMaintenanceDeadline(observation, now);
  ASSERT_EQ(deadline, now + 100ms);
  EXPECT_TRUE(CanDeferFullscreenGuiTraversal(observation, deadline, now + 79ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(observation, deadline, now + 80ms, true, 4, 4))
      << "PPI_EXISTING_OWNER_DISPATCH";
  // Wait continuations must keep the hard bound, not manufacture an early wake.
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(observation, deadline, now + 80ms, true, 4, 4));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(observation, deadline, now + 100ms, true, 4, 4));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(observation, deadline, now + 1ms, true, 4, 5));
  EXPECT_FALSE(CanDeferFullscreenGuiTraversal(observation, deadline, now + 1ms, false, 4, 4));
  observation.earliestDeadline = now + 30ms;
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(observation, now), now + 30ms);
}

// Paused hold of an exact current picture: the owner classifies it producer-idle. The loop
// waits only while the GUI reports no visible change; any GUI change (an animation step, a
// dialog, a scrolling label) draws at once. A published presentation release is serviced by its
// own deadline, never folded into the idle wait, and an overdue one admits no wait at all.
TEST(TestFullscreenGuiMaintenance, PausedHoldIdlesOnlyWhileTheGuiIsUnchanged)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerVideoWaitObservation paused;
  paused.producerIdle = true;

  const auto idle = DescribeOwnerVideoWait(paused, now, true);
  ASSERT_TRUE(idle);
  EXPECT_TRUE(idle->ownerProducerIdle);
  EXPECT_FALSE(idle->idleAwaitingRelease);
  EXPECT_TRUE(idle->idleAwaitingVideoAdmission);
  EXPECT_EQ(NativeOwnerWaitDeadline(*idle, {}, now, false), now + 15ms);

  // GUI work pending: no wait, the pass draws now.
  EXPECT_FALSE(DescribeOwnerVideoWait(paused, now, false));
  auto compatibility = paused;
  compatibility.compatibilityWork = OwnerCompatibilityWork::GUI_PUBLICATION;
  EXPECT_FALSE(DescribeOwnerVideoWait(compatibility, now, true));

  // A held release waits on its exact deadline, not as producer idle.
  auto release = paused;
  release.deadlines.presentationRelease = now + 7ms;
  const auto held = DescribeOwnerVideoWait(release, now, true);
  ASSERT_TRUE(held);
  EXPECT_FALSE(held->ownerProducerIdle);
  EXPECT_EQ(held->ownerDeadline, release.deadlines.presentationRelease);
  release.deadlines.presentationRelease = now;
  EXPECT_FALSE(DescribeOwnerVideoWait(release, now, true));
}

// The video OSD is a modal dialog: while it is open over paused video the application runs
// the dialog's ProcessRenderLoop(), whose compatibility pass reports the settled paused hold as
// the generic "awaiting output" and polled for an output that never comes (~800 passes/s).
TEST(TestFullscreenGuiMaintenance, NestedPausedHoldTakesTheOwnerProducerIdleWait)
{
  using namespace KODI::APPLICATION;
  const auto now = GUIProcessingObservation::Clock::time_point{};
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  const auto awaitingOutput = DescribeOwnerRenderPass(readiness);
  ASSERT_TRUE(awaitingOutput.idleAwaitingOutput);
  OwnerVideoWaitObservation paused;
  paused.producerIdle = true;
  const std::optional<GUIProcessingObservation> quietGui = GUIProcessingObservation{};

  const auto held = DescribeNestedPausedHoldWait(awaitingOutput, paused, quietGui, true, true, true);
  ASSERT_TRUE(held);
  EXPECT_TRUE(held->ownerProducerIdle);
  EXPECT_FALSE(held->idleAwaitingOutput);
  EXPECT_TRUE(held->idlePresentPass);
  EXPECT_EQ(NativeOwnerWaitDeadline(*held, {}, now, false), now + OWNER_PRODUCER_IDLE_BOUND);

  // SDR reserves a presentation-feedback ID it never issues; the backend's producer idle
  // already requires that no native feedback is outstanding.
  auto reserved = readiness;
  reserved.feedbackRequested = true;
  const auto awaitingFeedback = DescribeOwnerRenderPass(reserved);
  ASSERT_TRUE(awaitingFeedback.idleAwaitingFeedback);
  EXPECT_TRUE(DescribeNestedPausedHoldWait(awaitingFeedback, paused, quietGui, true, true, true));
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingFeedback, {}, quietGui, true, true, true));

  // A scheduled GUI animation still idles: its own deadline bounds the wait.
  auto animating = *quietGui;
  animating.requiresCadence = true;
  animating.animationDeadline = now + 7ms;
  EXPECT_TRUE(DescribeNestedPausedHoldWait(awaitingOutput, paused, animating, true, true, true));

  // Each missing term keeps the compatibility pass's own wait.
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, quietGui, false, true, true))
      << "a render-only pass has no current GUI observation";
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, quietGui, true, false, true))
      << "GUI or player scope not quiet";
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, quietGui, true, true, false))
      << "work arrived during the pass";
  EXPECT_FALSE(
      DescribeNestedPausedHoldWait(awaitingOutput, paused, std::nullopt, true, true, true));
  auto unscheduled = *quietGui;
  unscheduled.requiresCadence = true;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, unscheduled, true, true, true));
  unscheduled.animationDeadline = now + 7ms;
  unscheduled.requiresUnscheduledCadence = true;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, unscheduled, true, true, true));
  auto skipped = *quietGui;
  skipped.skippedOrNestedTraversal = true;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, paused, skipped, true, true, true));

  // Only the backend's positive producer-idle classification qualifies.
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, {}, quietGui, true, true, true));
  auto guiRefresh = paused;
  guiRefresh.compatibilityWork = OwnerCompatibilityWork::FRAME_GRAPH;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, guiRefresh, quietGui, true, true, true));
  auto release = paused;
  release.deadlines.presentationRelease = now + 7ms;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, release, quietGui, true, true, true));
  auto selection = paused;
  selection.deadlines.videoSelection = now + 7ms;
  EXPECT_FALSE(DescribeNestedPausedHoldWait(awaitingOutput, selection, quietGui, true, true, true));

  // Only the generic awaiting-output classification is replaced; every specific obligation the
  // compatibility pass reported keeps its own wait.
  const auto refuse = [&](auto mutate, const char* what)
  {
    auto r = readiness;
    mutate(r);
    EXPECT_FALSE(DescribeNestedPausedHoldWait(DescribeOwnerRenderPass(r), paused, quietGui, true,
                                              true, true))
        << what;
  };
  refuse([](auto& r) { r.outputRetry = true; }, "outputRetry");
  refuse([](auto& r) { r.releaseHeld = true; }, "releaseHeld");
  refuse([](auto& r) { r.sdrExecutionOutstanding = true; }, "sdrExecutionOutstanding");
  refuse([](auto& r) { r.videoAdmissionIdle = true; }, "videoAdmissionIdle");
  refuse([](auto& r) { r.settledGui = true; }, "settledGui");
  refuse([](auto& r) { r.earlyVideoSelection = true; }, "earlyVideoSelection");
  refuse([](auto& r) { r.postPresentationCallback = true; }, "postPresentationCallback");
  refuse([](auto& r) { r.steadyStateIdle = false; }, "not steady state");
  EXPECT_FALSE(DescribeNestedPausedHoldWait(
      DescribeOwnerRenderPass({}, false, OwnerRenderBoundary::CALLBACK_GATE), paused, quietGui,
      true, true, true))
      << "a refused frame-callback gate waits for its callback";
}

// Only native feedback that is still outstanding can end a feedback wait. A feedback ID reserved
// for a refused attempt requests nothing, and an unreserved pass still waits for outstanding
// feedback rather than polling for output.
TEST(TestFullscreenGuiMaintenance, FeedbackWaitIsReportedExactlyForOutstandingNativeFeedback)
{
  using namespace KODI::APPLICATION;
  static_assert(!ReportsPresentationFeedbackWait(0));
  static_assert(ReportsPresentationFeedbackWait(1));

  OwnerPresentationReadiness refused;
  refused.steadyStateIdle = true;
  refused.feedbackRequested = ReportsPresentationFeedbackWait(0);
  const auto noFeedback = DescribeOwnerRenderPass(refused);
  EXPECT_FALSE(noFeedback.idleAwaitingFeedback);
  EXPECT_TRUE(noFeedback.idleAwaitingOutput);

  refused.feedbackRequested = ReportsPresentationFeedbackWait(1);
  const auto outstanding = DescribeOwnerRenderPass(refused);
  EXPECT_TRUE(outstanding.idleAwaitingFeedback);
  EXPECT_FALSE(outstanding.idleAwaitingOutput);
  const auto now = std::chrono::steady_clock::time_point{};
  NativeOwnerWaitCause cause{};
  EXPECT_TRUE(NativeOwnerWaitDeadline(outstanding, {}, now, false, &cause));
  EXPECT_EQ(cause, NativeOwnerWaitCause::FEEDBACK) << "woken by the feedback itself";
}
