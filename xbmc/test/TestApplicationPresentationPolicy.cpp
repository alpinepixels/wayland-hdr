/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "ServiceBroker.h"
#include "application/ApplicationStackHelper.h"
#include "filesystem/DirectoryFactory.h"
#include "filesystem/StackDirectory.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingsComponent.h"
#include "video/Bookmark.h"
#include "application/Application.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPlay.h"
#include "application/ApplicationMessageHandling.h"
#include "GUIUserMessages.h"
#include "guilib/GUIMessage.h"
#include "application/ApplicationPresentationPolicy.h"
#include "messaging/ApplicationMessenger.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"

#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using KODI::WINDOWING::RuntimeContentRequirement;
using KODI::WINDOWING::RuntimeOutputDomain;
using KODI::WINDOWING::RuntimeOutputParticipants;

namespace
{
KODI::VIDEO::CurrentOutputAuthorizationCommand SystemNeutralCommand(uint64_t mailbox,
                                                                     uint64_t qualification)
{
  using namespace KODI::VIDEO;
  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::SYSTEM_NEUTRAL,
                           {},
                           RenderFrameHandle::ReservedPresentation(),
                           1,
                           1,
                           1,
                           std::nullopt};
  command.policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  command.policy.desiredOutput.mode = VideoOutputMode::SDR;
  command.policy.rendererGeneration = 1;
  command.policy.displayGeneration = 1;
  command.policy.settingsGeneration = 1;
  command.mailboxGeneration = mailbox;
  command.qualificationGeneration = qualification;
  return command;
}
} // namespace

TEST(TestApplicationPresentationPolicy, NativeOwnerMediaLoopIsReservedForCompatibilityScopes)
{
  EXPECT_FALSE(KODI::APPLICATION::ShouldDriveOwnerMediaLoop(true, true));

  // OpenGL/other compatibility backends and nested or closed-port callers retain
  // their original registered media-loop servicing contract.
  EXPECT_TRUE(KODI::APPLICATION::ShouldDriveOwnerMediaLoop(false, true));
  EXPECT_TRUE(KODI::APPLICATION::ShouldDriveOwnerMediaLoop(true, false));
  EXPECT_TRUE(KODI::APPLICATION::ShouldDriveOwnerMediaLoop(false, false));
}

TEST(TestApplicationPresentationPolicy, NativeOwnerMediaExecutionRequiresActiveVideoPlayer)
{
  EXPECT_TRUE(KODI::APPLICATION::ShouldUseNativeOwnerMediaExecution(true, true));
  EXPECT_FALSE(KODI::APPLICATION::ShouldUseNativeOwnerMediaExecution(false, true));
  EXPECT_FALSE(KODI::APPLICATION::ShouldUseNativeOwnerMediaExecution(true, false));
  EXPECT_FALSE(KODI::APPLICATION::ShouldUseNativeOwnerMediaExecution(false, false));
}

TEST(TestApplicationPresentationPolicy, ResolvesGuiAndContentPreferences)
{
  struct Case
  {
    GuiOutputMode gui;
    RuntimeContentRequirement content;
    RuntimeOutputDomain domain;
    RuntimeOutputParticipants participants;
  };
  const Case cases[]{
      {GuiOutputMode::SDR, RuntimeContentRequirement::NONE, RuntimeOutputDomain::SDR,
       RuntimeOutputParticipants::GUI_ONLY},
      {GuiOutputMode::SDR, RuntimeContentRequirement::SDR, RuntimeOutputDomain::SDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::SDR, RuntimeContentRequirement::HDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::HDR, RuntimeContentRequirement::NONE, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::GUI_ONLY},
      {GuiOutputMode::HDR, RuntimeContentRequirement::SDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
      {GuiOutputMode::HDR, RuntimeContentRequirement::HDR, RuntimeOutputDomain::HDR,
       RuntimeOutputParticipants::VIDEO_GUI},
  };

  for (const auto& test : cases)
  {
    const auto request = CApplicationPresentationPolicy::Resolve(test.gui, test.content, 7);
    EXPECT_TRUE(request.IsValid());
    EXPECT_EQ(request.generation, 7);
    EXPECT_EQ(request.domain, test.domain);
    EXPECT_EQ(request.participants, test.participants);
  }
}

TEST(TestApplicationPresentationPolicy, ProcessGuiOverrideTakesPrecedenceWithoutChangingSavedInput)
{
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::HDR, GuiOutputMode::SDR),
            GuiOutputMode::HDR);
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::SDR, GuiOutputMode::HDR),
            GuiOutputMode::SDR);
  EXPECT_EQ(CApplicationPresentationPolicy::ResolveStartupPreference(
                StartupGuiOverride::UNSPECIFIED, GuiOutputMode::HDR),
            GuiOutputMode::HDR);
}

TEST(TestApplicationPresentationPolicy, UnsupportedBackendNormalizesHdrPreferenceToSdr)
{
  CApplicationPresentationPolicy policy;

  const auto rejected = policy.SetGuiOutputMode(GuiOutputMode::HDR, false);
  EXPECT_EQ(rejected.normalizedGuiMode, GuiOutputMode::SDR);
  EXPECT_EQ(rejected.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(rejected.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_TRUE(rejected.changed);

  const auto repeated = policy.SetGuiOutputMode(GuiOutputMode::SDR, false);
  EXPECT_FALSE(repeated.changed);
  EXPECT_EQ(repeated.request.generation, rejected.request.generation);
}

TEST(TestApplicationPresentationPolicy, UnknownCapabilityPreservesEarlyHdrPreference)
{
  CApplicationPresentationPolicy policy;

  const auto pending = policy.SetGuiOutputMode(
      GuiOutputMode::HDR, KODI::WINDOWING::HDRGuiOutputCapability::UNKNOWN);
  EXPECT_EQ(pending.normalizedGuiMode, GuiOutputMode::HDR);
  EXPECT_EQ(pending.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(pending.request.participants, RuntimeOutputParticipants::GUI_ONLY);

  const auto unsupported = policy.SetGuiOutputMode(
      GuiOutputMode::HDR, KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED);
  EXPECT_EQ(unsupported.normalizedGuiMode, GuiOutputMode::SDR);
  EXPECT_EQ(unsupported.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_GT(unsupported.request.generation, pending.request.generation);
}

TEST(TestApplicationPresentationPolicy, NewPreferenceAndContentProduceExactNewGenerations)
{
  CApplicationPresentationPolicy policy;

  const auto initial = policy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  const auto guiHdr = policy.SetGuiOutputMode(GuiOutputMode::HDR, true);
  const auto video = policy.SetContentRequirement(RuntimeContentRequirement::HDR);

  EXPECT_EQ(guiHdr.request.generation, initial.request.generation + 1);
  EXPECT_EQ(guiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(guiHdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(video.request.generation, guiHdr.request.generation + 1);
  EXPECT_EQ(video.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(video.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
}

TEST(TestApplicationPresentationPolicy, VideoRemovalReResolvesPersistentGuiPreference)
{
  CApplicationPresentationPolicy policy;

  const auto guiSdr = policy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());
  const auto hdrVideo = policy.SetContentRequirement(RuntimeContentRequirement::HDR);
  EXPECT_FALSE(policy.HasCurrentGuiOnlyRequest());
  const auto stoppedWithSdrGui = policy.SetContentRequirement(RuntimeContentRequirement::NONE);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());

  EXPECT_EQ(guiSdr.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(guiSdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideo.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(hdrVideo.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
  EXPECT_EQ(stoppedWithSdrGui.request.domain, RuntimeOutputDomain::SDR);
  EXPECT_EQ(stoppedWithSdrGui.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideo.request.generation + 1, stoppedWithSdrGui.request.generation);

  const auto guiHdr = policy.SetGuiOutputMode(GuiOutputMode::HDR, true);
  const auto hdrVideoWithGuiHdr = policy.SetContentRequirement(RuntimeContentRequirement::HDR);
  EXPECT_FALSE(policy.HasCurrentGuiOnlyRequest());
  const auto stoppedWithHdrGui = policy.SetContentRequirement(RuntimeContentRequirement::NONE);
  EXPECT_TRUE(policy.HasCurrentGuiOnlyRequest());

  EXPECT_EQ(guiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(guiHdr.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.participants, RuntimeOutputParticipants::VIDEO_GUI);
  EXPECT_EQ(stoppedWithHdrGui.request.domain, RuntimeOutputDomain::HDR);
  EXPECT_EQ(stoppedWithHdrGui.request.participants, RuntimeOutputParticipants::GUI_ONLY);
  EXPECT_EQ(hdrVideoWithGuiHdr.request.generation + 1, stoppedWithHdrGui.request.generation);
}

TEST(TestApplicationPresentationPolicy, ReplacementRendererAdoptsSameSdrAndHdrRequest)
{
  struct Candidate
  {
    std::vector<KODI::WINDOWING::RuntimeOutputRequest> received;

    void Adopt(const KODI::WINDOWING::RuntimeOutputRequest& request)
    {
      received.push_back(request);
    }
  } vulkan, openGl;

  for (const auto mode : {GuiOutputMode::SDR, GuiOutputMode::HDR})
  {
    CApplicationPresentationPolicy policy;
    const auto initial = policy.SetGuiOutputMode(
        mode, KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED);
    ASSERT_TRUE(initial.changed);
    ASSERT_TRUE(ShouldDispatchGuiOutputRequest(initial.changed, false));
    vulkan.Adopt(initial.request);

    // The Vulkan candidate fails and is retired; the replacement receives the current request
    // from the same application authority even though that request itself did not change.
    const auto replacement = policy.SetGuiOutputMode(
        mode, KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED);
    EXPECT_FALSE(replacement.changed);
    EXPECT_EQ(replacement.request.generation, initial.request.generation);
    ASSERT_TRUE(ShouldDispatchGuiOutputRequest(replacement.changed, true));
    openGl.Adopt(replacement.request);
    EXPECT_EQ(vulkan.received.back(), initial.request);
    EXPECT_EQ(openGl.received.back(), initial.request);
    EXPECT_EQ(policy.CurrentRequest(), initial.request);
    EXPECT_FALSE(ShouldDispatchGuiOutputRequest(replacement.changed, false));
  }
}

TEST(TestApplicationPresentationPolicy, FailedCandidateLedgerIsCancelledAndReplaced)
{
  using namespace KODI::VIDEO;
  using LedgerResult = SystemNeutralOutputCompletionLedgerResult;

  auto retiredLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  const auto retiredCommand = SystemNeutralCommand(1, 1);
  ASSERT_TRUE(retiredCommand.IsTransportValid());
  ASSERT_EQ(retiredLedger->Prepare(retiredCommand), LedgerResult::PREPARED);
  ASSERT_EQ(retiredLedger->Accept(retiredCommand), LedgerResult::ACCEPTED);
  std::weak_ptr<SystemNeutralOutputCompletionLedger> retiredLedgerWeak = retiredLedger;
  const auto queuedCompletion = [retiredLedgerWeak](const CurrentOutputAuthorizationCommand& command)
  {
    if (const auto ledger = retiredLedgerWeak.lock())
      return ledger->Complete(command, true);
    return LedgerResult::STALE;
  };

  retiredLedger->CancelPending();
  EXPECT_EQ(queuedCompletion(retiredCommand), LedgerResult::STALE);

  auto replacementLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  EXPECT_NE(replacementLedger, retiredLedger);
  const auto replacementCommand = SystemNeutralCommand(2, 1);
  ASSERT_TRUE(replacementCommand.IsTransportValid());
  ASSERT_EQ(replacementLedger->Prepare(replacementCommand), LedgerResult::PREPARED);
  ASSERT_EQ(replacementLedger->Accept(replacementCommand), LedgerResult::ACCEPTED);

  // The stale callback still names only the retired ledger and cannot complete the successor.
  EXPECT_EQ(queuedCompletion(retiredCommand), LedgerResult::STALE);
  EXPECT_EQ(replacementLedger->Complete(replacementCommand, true), LedgerResult::COMPLETED_SUCCESS);
  retiredLedger.reset();
  EXPECT_TRUE(retiredLedgerWeak.expired());
  EXPECT_EQ(queuedCompletion(retiredCommand), LedgerResult::STALE);
}

TEST(TestApplicationPresentationPolicy, RetainedFeedbackWaitRespectsRefreshAndSelection)
{
  using KODI::APPLICATION::RetainedGuiFeedbackWaitBoundMs;
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 20'000'000),
                  1000.0f / 144.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 3'000'000), 3.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 250'000), 0.25f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 60.0f, 50.0f, 40'000'000),
                  1000.0f / 60.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 10.0f, 50.0f, 90'000'000), 50.0f);
}

TEST(TestApplicationPresentationPolicy, RetainedFeedbackWaitFallsBackWithoutQualifiedTiming)
{
  using KODI::APPLICATION::RetainedGuiFeedbackWaitBoundMs;
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, std::nullopt), 1.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(6.0f, 144.0f, 50.0f, std::nullopt), 6.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 0), 1.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 0.0f, 50.0f, 5'000'000), 1.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, -1.0f, 50.0f, 5'000'000), 1.0f);
}

TEST(TestApplicationPresentationPolicy, IndependentOwnerDeadlinesNeverExtendWait)
{
  using namespace std::chrono_literals;
  using KODI::APPLICATION::BoundOwnerWaitDeadline;
  const auto now = std::chrono::steady_clock::time_point{} + 100ms;
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 20ms, std::nullopt, std::nullopt), now + 20ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 20ms, now + 4ms, std::nullopt), now + 4ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 20ms, std::nullopt, now + 6ms), now + 6ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 20ms, now + 4ms, now + 6ms), now + 4ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 20ms, now + 6ms, now + 4ms), now + 4ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 1ms, now + 6ms, now + 4ms), now + 1ms);
}

TEST(TestApplicationPresentationPolicy, OwnerDeadlineDoesNotRestartAfterNotification)
{
  using namespace std::chrono_literals;
  using KODI::APPLICATION::BoundOwnerWaitDeadline;
  using KODI::APPLICATION::RemainingOwnerDeadlineNs;
  const auto start = std::chrono::steady_clock::time_point{} + 100ms;
  const auto release = start + 8ms;
  const auto selection = start + 5ms;
  const auto first = BoundOwnerWaitDeadline(start + 20ms, selection, release);
  EXPECT_EQ(first, selection);
  EXPECT_EQ(RemainingOwnerDeadlineNs(first, start + 3ms), 2'000'000u);
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 23ms, selection, release), first);
  EXPECT_EQ(RemainingOwnerDeadlineNs(first, start + 5ms), 0u);
  EXPECT_EQ(RemainingOwnerDeadlineNs(first, start + 6ms), 0u);
  EXPECT_EQ(RemainingOwnerDeadlineNs(std::nullopt, start), 0u);
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 20ms, start - 1ms, std::nullopt), start - 1ms);
}


TEST(TestApplicationPresentationPolicy, OwnerPresentationReadinessRetainsConcurrentObservations)
{
  using KODI::APPLICATION::DescribeOwnerRenderPass;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  readiness.releaseHeld = true;
  readiness.sdrExecutionOutstanding = true;
  readiness.feedbackRequested = true;
  readiness.ordinaryGuiFeedbackPending = true;
  const auto held = DescribeOwnerRenderPass(readiness, true);
  EXPECT_TRUE(held.idleAwaitingRelease);
  EXPECT_TRUE(held.readiness.QualifiedReleaseHold());
  EXPECT_TRUE(held.readiness.sdrExecutionOutstanding);
  EXPECT_TRUE(held.readiness.feedbackRequested);
  EXPECT_TRUE(held.readiness.ordinaryGuiFeedbackPending);
  EXPECT_FALSE(held.retainedGuiWait);
  readiness.releaseHeld = false;
  const auto output = DescribeOwnerRenderPass(readiness, true);
  EXPECT_TRUE(output.idleAwaitingOutput);
  EXPECT_TRUE(output.readiness.feedbackRequested);
  readiness.sdrExecutionOutstanding = false;
  const auto feedback = DescribeOwnerRenderPass(readiness, true);
  EXPECT_TRUE(feedback.idleAwaitingFeedback);
  EXPECT_TRUE(feedback.retainedGuiWait);
  const auto empty = DescribeOwnerRenderPass({});
  EXPECT_FALSE(empty.idlePresentPass);
  EXPECT_FALSE(empty.readiness.QualifiedReleaseHold());
  EXPECT_FALSE(empty.readiness.feedbackRequested);
}

TEST(TestApplicationPresentationPolicy, OwnerPresentationReadinessPreservesCompatibilityPriority)
{
  using namespace KODI::APPLICATION;
  enum class Previous { NONE, OUTPUT, RELEASE, ADMISSION, GUI, SELECTION, FEEDBACK, CALLBACK };
  for (unsigned mask = 0; mask < 1024; ++mask)
  {
    const auto bit = [mask](unsigned n) { return (mask & (1u << n)) != 0; };
    OwnerPresentationReadiness r;
    r.steadyStateIdle = bit(0);
    r.outputRetry = bit(1);
    r.releaseHeld = bit(2);
    r.sdrExecutionOutstanding = bit(3);
    r.videoAdmissionIdle = bit(4);
    r.settledGui = bit(5);
    r.earlyVideoSelection = bit(6);
    r.feedbackRequested = bit(7);
    r.postPresentationCallback = bit(8);
    r.ordinaryGuiFeedbackPending = bit(9);
    const auto previous = r.postPresentationCallback ? Previous::CALLBACK
        : r.outputRetry ? Previous::OUTPUT
        : !r.steadyStateIdle ? Previous::NONE
        : r.releaseHeld ? Previous::RELEASE
        : r.sdrExecutionOutstanding ? Previous::OUTPUT
        : r.videoAdmissionIdle ? Previous::ADMISSION
        : r.settledGui ? Previous::GUI
        : r.earlyVideoSelection ? Previous::SELECTION
        : r.feedbackRequested ? Previous::FEEDBACK : Previous::OUTPUT;
    const auto pass = DescribeOwnerRenderPass(r, true);
    EXPECT_EQ(pass.frameCallbackPending, previous == Previous::CALLBACK) << mask;
    EXPECT_EQ(pass.postPresentationCallback, previous == Previous::CALLBACK) << mask;
    EXPECT_EQ(pass.idleAwaitingOutput, previous == Previous::OUTPUT) << mask;
    EXPECT_EQ(pass.idleAwaitingRelease, previous == Previous::RELEASE) << mask;
    EXPECT_EQ(pass.idleAwaitingVideoAdmission, previous == Previous::ADMISSION) << mask;
    EXPECT_EQ(pass.settledGui, previous == Previous::GUI) << mask;
    EXPECT_EQ(pass.idleAwaitingVideoSelection, previous == Previous::SELECTION) << mask;
    EXPECT_EQ(pass.idleAwaitingFeedback, previous == Previous::FEEDBACK) << mask;
    EXPECT_EQ(pass.retainedGuiWait,
              previous == Previous::FEEDBACK || previous == Previous::SELECTION) << mask;
    EXPECT_EQ(pass.idlePresentPass,
              previous != Previous::NONE && previous != Previous::CALLBACK) << mask;
    EXPECT_EQ(r.QualifiedReleaseHold(),
              r.steadyStateIdle && !r.outputRetry && r.releaseHeld) << mask;
    EXPECT_EQ(pass.readiness.sdrExecutionOutstanding, r.sdrExecutionOutstanding) << mask;
    EXPECT_EQ(pass.readiness.feedbackRequested, r.feedbackRequested) << mask;
    EXPECT_EQ(pass.readiness.releaseHeld, r.releaseHeld) << mask;
    const auto refused = DescribeOwnerRenderPass(r, true, OwnerRenderBoundary::BEGIN_REFUSED);
    EXPECT_EQ(refused.idleAwaitingAdmission, previous == Previous::OUTPUT) << mask;
    EXPECT_EQ(refused.idleAwaitingOutput, previous == Previous::OUTPUT) << mask;
    EXPECT_EQ(refused.idlePresentPass, previous == Previous::OUTPUT) << mask;
    EXPECT_FALSE(refused.retainedGuiWait) << mask;
    EXPECT_FALSE(refused.frameCallbackPending) << mask;
    const auto gated = DescribeOwnerRenderPass(r, true, OwnerRenderBoundary::CALLBACK_GATE);
    EXPECT_TRUE(gated.frameCallbackPending) << mask;
    EXPECT_FALSE(gated.postPresentationCallback) << mask;
    EXPECT_FALSE(gated.idlePresentPass) << mask;
    EXPECT_FALSE(gated.retainedGuiWait) << mask;
  }
}


TEST(TestApplicationPresentationPolicy, ApplicationMaintenanceIsAnIndependentAbsoluteObligation)
{
  using namespace std::chrono_literals;
  using namespace KODI::APPLICATION;
  const auto start = std::chrono::steady_clock::time_point{} + 100ms;
  const auto maintenance = start + 5ms;
  const auto gui = start + 9ms;
  EXPECT_FALSE(OwnerMaintenanceDue(std::nullopt, start));
  EXPECT_FALSE(OwnerMaintenanceDue(maintenance, start + 4ms));
  EXPECT_TRUE(OwnerMaintenanceDue(maintenance, start + 5ms));
  EXPECT_TRUE(OwnerMaintenanceDue(maintenance, start + 7ms));
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 20ms, start + 8ms, start + 10ms,
                                  maintenance, gui), maintenance);
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 25ms, start + 8ms, start + 10ms,
                                  maintenance, gui), maintenance);
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 20ms, std::nullopt, std::nullopt,
                                  maintenance, start + 2ms), start + 2ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(start + 20ms, start + 1ms, start + 2ms,
                                  maintenance, gui), start + 1ms);
}

TEST(TestApplicationPresentationPolicy, NonRenderingOwnerRetainsCadenceButHonoursMaintenance)
{
  using namespace std::chrono_literals;
  using namespace KODI::APPLICATION;
  const auto start = std::chrono::steady_clock::time_point{} + 100ms;
  EXPECT_EQ(NonRenderingOwnerDeadline(start, std::nullopt), start + 15ms);
  EXPECT_EQ(NonRenderingOwnerDeadline(start, start + 25ms), start + 15ms);
  EXPECT_EQ(NonRenderingOwnerDeadline(start, start + 4ms), start + 4ms);
  EXPECT_EQ(NonRenderingOwnerDeadline(start, start), start);
  EXPECT_EQ(NonRenderingOwnerDeadline(start, start - 1ms), start - 1ms);
  EXPECT_EQ(RemainingOwnerDeadlineNs(NonRenderingOwnerDeadline(start, start + 4ms),
                                     start + 3ms), 1'000'000u);
  EXPECT_EQ(RemainingOwnerDeadlineNs(NonRenderingOwnerDeadline(start, start + 4ms),
                                     start + 4ms), 0u);
}


TEST(TestApplicationPresentationPolicy, CurrentOwnerPresentationObligations)
{
  using namespace std::chrono_literals;
  using namespace KODI::APPLICATION;
  const auto now = std::chrono::steady_clock::time_point{} + 100ms;
  const auto choose = [&](OwnerPresentationDeadlines d, bool ready = false,
                          bool unchanged = true)
  {
    return SelectCurrentOwnerPresentationWork(d, now + 5ms, now, ready, unchanged);
  };
  EXPECT_EQ(choose({now, std::nullopt}), OwnerNativeWork::VIDEO_SELECTION);
  EXPECT_EQ(choose({now, std::nullopt}, true, false), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({now + 1ms, std::nullopt}), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({now, now}), OwnerNativeWork::PRESENTATION_RELEASE);
  EXPECT_EQ(choose({now, now + 1ms}, true), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({std::nullopt, now}, true, false), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({std::nullopt, now}), OwnerNativeWork::PRESENTATION_RELEASE);
  EXPECT_EQ(choose({}), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({}, true), OwnerNativeWork::PRESENTATION_RELEASE);
  EXPECT_EQ(choose({}, true, false), OwnerNativeWork::NONE);
  EXPECT_EQ(choose({now + 1ms, std::nullopt}, true, false), OwnerNativeWork::NONE);
  EXPECT_EQ(SelectCurrentOwnerPresentationWork({now, now}, now, now, true, true),
            OwnerNativeWork::NONE);
  // Reobserved deadlines can shorten but cannot replenish the previous budget.
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 4ms, now + 1ms, now + 8ms), now + 1ms);
  EXPECT_EQ(BoundOwnerWaitDeadline(now + 1ms, now + 7ms, std::nullopt), now + 1ms);
}


TEST(TestApplicationPresentationPolicy, ShutdownClosesPlaybackWithoutStoppingOwner)
{
  CApplication application;
  const auto player = application.GetComponent<CApplicationPlayer>();

  ASSERT_TRUE(player->IsPlaybackAdmissionOpen());
  ASSERT_TRUE(application.IsPlaybackAdmissionOpen());
  ASSERT_FALSE(application.IsStopping());

  player->ClosePlaybackAdmission();

  EXPECT_FALSE(player->IsPlaybackAdmissionOpen());
  EXPECT_FALSE(application.IsPlaybackAdmissionOpen());

  // The application owner must still be available for
  // exact renderer and platform retirement.
  EXPECT_FALSE(application.IsStopping());

  CFileItem item("plugin://shutdown.admission.test/", false);

  EXPECT_FALSE(application.PlayFile(item, "", false));
  EXPECT_FALSE(application.PlayMedia(
      item, "", KODI::PLAYLIST::Id::TYPE_NONE));
  EXPECT_FALSE(player->QueueNextFile(item));

  // A playback-start notification may already have been
  // queued before admission closed. Consume it without
  // publishing a new item, accessing retired services or
  // establishing a new playback-start wait.
  CApplicationMessageHandling handler(application);

  auto staleItem =
      std::make_shared<CFileItem>("/video/stale-start.mkv", false);

  CGUIMessage staleStart(GUI_MSG_PLAYBACK_STARTED, 0, 0,
                         0, 0, staleItem);

  EXPECT_TRUE(handler.OnMessage(staleStart));
  EXPECT_FALSE(application.IsPlaybackAdmissionOpen());
  EXPECT_FALSE(application.IsStopping());

  player->ClosePlaybackAdmission();

  EXPECT_FALSE(application.IsPlaybackAdmissionOpen());
  EXPECT_FALSE(application.IsStopping());

  // The closure is scoped to the component lifetime.
  CApplicationPlayer independentPlayer;
  EXPECT_TRUE(independentPlayer.IsPlaybackAdmissionOpen());
}

TEST(TestApplicationPresentationPolicy, QueuedPlaybackPayloadRetiresDuringCleanup)
{
  KODI::MESSAGING::CApplicationMessenger messenger;

  auto item = std::make_shared<CFileItem>("/video/queued.mkv", false);
  std::weak_ptr<CFileItem> observer = item;

  auto list = std::make_unique<CFileItemList>();
  list->Add(item);

  item.reset();

  messenger.PostMsg(TMSG_MEDIA_PLAY, -1, -1, list.release());

  ASSERT_FALSE(observer.expired());

  messenger.Stop();
  messenger.Cleanup();

  EXPECT_TRUE(observer.expired());

  // Repeated cleanup cannot retire the same payload twice.
  messenger.Cleanup();
  EXPECT_TRUE(observer.expired());
}

TEST(TestApplicationPresentationPolicy, RejectedPlaybackPayloadRetiresAtIngress)
{
  KODI::MESSAGING::CApplicationMessenger messenger;
  messenger.Stop();

  auto item = std::make_shared<CFileItem>("/video/rejected.mkv", false);
  std::weak_ptr<CFileItem> observer = item;

  auto list = std::make_unique<CFileItemList>();
  list->Add(item);

  item.reset();

  messenger.PostMsg(TMSG_MEDIA_PLAY, -1, -1, list.release());

  EXPECT_TRUE(observer.expired());
}

TEST(TestApplicationPresentationPolicy, StoppedMessengerRejectsImmediatePlaybackDispatch)
{
  class Receiver : public KODI::MESSAGING::IMessageTarget
  {
  public:
    int GetMessageMask() override { return TMSG_MASK_PLAYLISTPLAYER; }

    void OnApplicationMessage(KODI::MESSAGING::ThreadMessage*) override
    {
      ++calls;
    }

    unsigned int calls{0};
  };

  Receiver receiver;
  KODI::MESSAGING::CApplicationMessenger messenger;

  messenger.SetGUIThread(CThread::GetCurrentThreadId());
  messenger.RegisterReceiver(&receiver);

  // Positive control: ordinary immediate dispatch still works.
  messenger.SendMsg(TMSG_MEDIA_PLAY, 0, 0,
                    new CFileItem("/video/control.mkv", false));

  ASSERT_EQ(receiver.calls, 1u);

  messenger.Stop();

  EXPECT_EQ(messenger.SendMsg(TMSG_MEDIA_PLAY, 0, 0,
                             new CFileItem("/video/rejected.mkv", false)),
            -1);

  EXPECT_EQ(receiver.calls, 1u);
}

TEST(TestApplicationPresentationPolicy, ExactUnchangedNativeVideoContentRequest)
{
  CApplicationPresentationPolicy policy;
  const auto gui = policy.SetGuiOutputMode(GuiOutputMode::SDR, true);
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::NONE,
                                                          gui.request));
  const auto sdr = policy.SetContentRequirement(RuntimeContentRequirement::SDR);
  EXPECT_TRUE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::SDR,
                                                         sdr.request));
  const auto hdr = policy.SetContentRequirement(RuntimeContentRequirement::HDR);
  EXPECT_TRUE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR,
                                                         hdr.request))
      << "UNCHANGED_HDR_CONTENT_MUST_ADMIT_EXACT_ACTIVE_REQUEST";
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::SDR,
                                                          hdr.request));
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR,
                                                          sdr.request));
  auto stale = hdr.request;
  ++stale.generation;
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR, stale));
  stale = hdr.request;
  stale.participants = RuntimeOutputParticipants::GUI_ONLY;
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR, stale));
  EXPECT_EQ(policy.CurrentRequest(), std::optional{hdr.request});
  const auto guiHdr = policy.SetGuiOutputMode(GuiOutputMode::HDR, true);
  EXPECT_TRUE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR,
                                                         guiHdr.request));
  const auto processed = policy.SetContentRequirement(RuntimeContentRequirement::SDR);
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::SDR,
                                                          processed.request));
  EXPECT_FALSE(policy.HasCurrentNativeVideoContentRequest(RuntimeContentRequirement::HDR,
                                                          processed.request));
}

TEST(TestApplicationPresentationPolicy, AcceptedOutputReobservedBeforeCompletionArm)
{
  using namespace KODI::APPLICATION;
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::time_point{} + 100ms;
  const auto due = now + 8ms;
  OwnerPresentationReadiness readiness;
  readiness.steadyStateIdle = true;
  const auto pass = DescribeOwnerRenderPass(readiness);
  bool submitted = false;
  bool unchanged = true;
  unsigned observations = 0;
  const auto observe = [&]() -> std::optional<std::chrono::steady_clock::time_point> {
    ++observations;
    return submitted ? std::optional{due} : std::nullopt;
  };
  const auto current = [&] { return unchanged; };
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, {}, true, now, observe, current));
  submitted = true;
  const auto projected =
      ReobserveOwnerOutputReleaseAfterRender(pass, {}, true, now, observe, current);
  ASSERT_TRUE(projected) << "ACCEPTED_OUTPUT_MUST_REOBSERVE_RELEASE_BEFORE_ARM";
  EXPECT_TRUE(projected->idleAwaitingRelease);
  EXPECT_FALSE(projected->idleAwaitingOutput);
  EXPECT_EQ(projected->ownerDeadline, std::optional{due});
  OwnerPresentationDeadlines accepted;
  accepted.presentationRelease = due;
  NativeOwnerWaitCause cause{};
  EXPECT_EQ(NativeOwnerWaitDeadline(*projected, accepted, now, false, &cause),
            std::optional{due});
  EXPECT_EQ(cause, NativeOwnerWaitCause::EXACT_DEADLINE);
  EXPECT_EQ(NativeOwnerWaitDeadline(*projected, {}, now, false, &cause),
            std::optional{now});
  EXPECT_EQ(cause, NativeOwnerWaitCause::SUPERSEDED_DEADLINE);
  EXPECT_EQ(observations, 2U);
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, accepted, true, now, observe, current));
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, {}, false, now, observe, current));
  auto callback = pass;
  callback.frameCallbackPending = true;
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(callback, {}, true, now, observe, current));
  EXPECT_EQ(observations, 2U);
  unchanged = false;
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, {}, true, now, observe, current));
  unchanged = true;
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, {}, true, due, observe, current));
  submitted = false;
  EXPECT_FALSE(ReobserveOwnerOutputReleaseAfterRender(pass, {}, true, now, observe, current));
}

namespace
{
using namespace std::chrono_literals;
void SeedRegularCloseStack(CApplicationStackHelper& helper,
                           const std::string& stackPath,
                           std::vector<std::chrono::milliseconds> times)
{
  const auto folder{CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetDatabaseFolder()};
  const auto timeline{std::make_shared<const CApplicationStackHelper::DiscStackTimeline>(
      CApplicationStackHelper::DiscStackTimeline{stackPath, std::move(times)})};
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, timeline));
  ASSERT_TRUE(helper.InitializeStack(CFileItem(stackPath, false)));
  helper.RetirePendingTimeline(folder, timeline);
}
} // namespace

TEST(TestPlaybackCloseContext, RegularPredecessorRetainsTimelineAfterReplacement)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-context-a.mkv", "/tmp/close-context-b.mkv"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s, 200s}));
  const CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto old{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(old && old->stackSnapshot);
  // B may even be another playback of the same stack, with a different measured timeline.
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {300s, 600s}));
  helper.SetStackPartAsCurrent(1);
  const auto successor{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(successor && successor->stackSnapshot);
  ASSERT_NE(old->identity.stackItem, successor->identity.stackItem);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 15;
  bookmark.totalTimeInSeconds = 100;
  const auto result{helper.PreparePlaybackClose(old.get(), part, snapshot, bookmark, true)};
  EXPECT_EQ(result.disposition, CApplicationStackHelper::CloseDisposition::PREPARED);
  EXPECT_EQ(result.identity.stackItem, old->identity.stackItem);
  EXPECT_EQ(snapshot.GetDynPath(), path);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 115) << "PREDECESSOR_CLOSE_TIMELINE";
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 200);
  EXPECT_FALSE(helper.IsCurrentPartFinished());
  EXPECT_FALSE(helper.SetStackFileIds(result.identity, 42));
}

TEST(TestPlaybackCloseContext, OrdinaryPredecessorCannotInheritSuccessorStack)
{
  CApplicationStackHelper helper;
  const CFileItem part{"/tmp/close-context-ordinary.mkv", false};
  const auto old{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(old && !old->stackSnapshot);
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-context-first.mkv", part.GetPath()}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s, 200s}));
  helper.SetStackPartAsCurrent(1);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 15;
  bookmark.totalTimeInSeconds = 100;
  const auto result{helper.PreparePlaybackClose(old.get(), part, snapshot, bookmark, true)};
  EXPECT_EQ(result.disposition, CApplicationStackHelper::CloseDisposition::PREPARED);
  EXPECT_FALSE(result.identity.stackItem);
  EXPECT_EQ(snapshot.GetPath(), part.GetPath());
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 15) << "ORDINARY_CLOSE_NOT_STACK";
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 100);
  EXPECT_FALSE(helper.IsCurrentPartFinished());
}

TEST(TestPlaybackCloseContext, CurrentPartAndProfileLeaseRemainValid)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-context-current-a.mkv", "/tmp/close-context-current-b.mkv"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s, 200s}));
  const CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context && context->stackSnapshot);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 99.5;
  bookmark.totalTimeInSeconds = 100;
  const auto result{helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, true)};
  EXPECT_EQ(result.identity.stackItem, context->identity.stackItem);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 199.5);
  EXPECT_TRUE(helper.IsCurrentPartFinished());
  EXPECT_TRUE(helper.SetStackFileIds(result.identity, 42));
  helper.ClearPendingTimelines(); // Existing profile-transition invalidation boundary.
  helper.Clear();
  snapshot = part;
  bookmark.timeInSeconds = 15;
  bookmark.totalTimeInSeconds = 100;
  EXPECT_EQ(helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, false).disposition,
            CApplicationStackHelper::CloseDisposition::RETIRED);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 15);
}

TEST(TestPlaybackCloseContext, SupersededPartPreservesOffsetWithoutFinishingNewPart)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-context-part-a.mkv", "/tmp/close-context-part-b.mkv"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s, 200s}));
  const CFileItem first{helper.SetStackPartAsCurrent(0)};
  const auto old{helper.CapturePlaybackCloseContext(first)};
  ASSERT_TRUE(old && old->stackSnapshot);
  helper.SetStackPartAsCurrent(1);
  CFileItem snapshot{first};
  CBookmark bookmark;
  bookmark.timeInSeconds = 99;
  bookmark.totalTimeInSeconds = 100;
  const auto result{helper.PreparePlaybackClose(old.get(), first, snapshot, bookmark, true)};
  EXPECT_EQ(result.identity.stackItem, old->identity.stackItem);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 99);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 200);
  EXPECT_FALSE(helper.IsCurrentPartFinished());
  helper.Clear();
  snapshot = first;
  bookmark.timeInSeconds = 20;
  bookmark.totalTimeInSeconds = 100;
  EXPECT_EQ(helper.PreparePlaybackClose(old.get(), first, snapshot, bookmark, false).identity.stackItem,
            old->identity.stackItem);
  EXPECT_EQ(snapshot.GetDynPath(), path);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 200);
}

TEST(TestPlaybackCloseContext, DiscNavigationRetainsLegacyCloseContract)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-context-disc-a.iso", "/tmp/close-context-disc-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
  const CFileItem first{helper.GetCurrentStackPart()};
  EXPECT_TRUE(helper.CapturePlaybackCloseContext(first));
  CFileItem snapshot{first};
  CBookmark bookmark;
  bookmark.timeInSeconds = 15;
  bookmark.totalTimeInSeconds = 100;
  EXPECT_EQ(helper.PreparePlaybackClose(nullptr, first, snapshot, bookmark, false).disposition,
            CApplicationStackHelper::CloseDisposition::LEGACY_DISC);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 15);
}

TEST(TestPlaybackCloseContext, OptionsRetainOriginAndLegacyCallbackStillReceivesClose)
{
  class LegacyCallback : public IPlayerCallback
  {
  public:
    void OnPlayBackEnded() override {}
    void OnPlayBackStarted(const CFileItem&) override {}
    void OnPlayBackStopped() override {}
    void OnPlayBackError() override {}
    void OnQueueNextItem() override {}
    void OnPlayerCloseFile(const CFileItem& file, const CBookmark&) override
    {
      ++calls;
      path = file.GetPath();
    }
    int calls{0};
    std::string path;
  } callback;
  CApplicationStackHelper helper;
  const CFileItem file{"/tmp/close-context-legacy.mkv", false};
  CPlayerOptions options;
  options.closeContext = helper.CapturePlaybackCloseContext(file);
  ASSERT_TRUE(options.closeContext);
  const auto queued{options};
  options = {};
  helper.Clear();
  ASSERT_TRUE(queued.closeContext);
  IPlayerCallback& base{callback};
  base.OnPlayerCloseFile(file, CBookmark{}, queued.closeContext);
  EXPECT_EQ(callback.calls, 1);
  EXPECT_EQ(callback.path, file.GetPath());
}

TEST(TestPlaybackCloseContext, DiscPredecessorRetainsMeasuredTimelineAfterClear)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-disc-old-a.iso", "/tmp/close-disc-old-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context) << "DISC_CLOSE_ORIGIN";
  helper.IncreaseKnownStackParts();
  helper.SetStackPartOffsets(part, 100s, 200s);
  helper.SetStackTotalTime(200s);
  helper.Clear();
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {300s}));
  helper.SetStackPartAsCurrent(1);
  part.SetProperty("stopped_before_end", true);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 40;
  bookmark.totalTimeInSeconds = 100;
  const auto close{helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, false)};
  EXPECT_EQ(close.disposition, CApplicationStackHelper::CloseDisposition::PREPARED);
  EXPECT_EQ(snapshot.GetDynPath(), path);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 140);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 200);
  EXPECT_EQ(bookmark.partNumber, 1);
  ASSERT_TRUE(close.timeline);
  EXPECT_EQ(close.timeline->path, path);
  EXPECT_EQ(close.timeline->times, (std::vector<std::chrono::milliseconds>{100s, 200s}));
  EXPECT_EQ(helper.GetStackTotalTime(), 300s);
  EXPECT_FALSE(helper.IsCurrentPartFinished());
  EXPECT_FALSE(helper.SetStackFileIds(close.identity, 42));
}

TEST(TestPlaybackCloseContext, DiscPredecessorCannotInheritOrdinarySuccessor)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-disc-menu-a.iso", "/tmp/close-disc-menu-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
  const CFileItem part{helper.GetCurrentStackPart()};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context) << "DISC_CLOSE_ORIGIN";
  helper.Clear();
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 100;
  bookmark.totalTimeInSeconds = 100;
  const auto close{helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, true)};
  EXPECT_EQ(close.disposition, CApplicationStackHelper::CloseDisposition::PREPARED);
  EXPECT_EQ(snapshot.GetDynPath(), path);
  EXPECT_EQ(bookmark.partNumber, 1);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 1);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 2);
  EXPECT_EQ(bookmark.playerState, "<nextpart>1</nextpart>");
  EXPECT_FALSE(helper.IsPlayingStack());
  EXPECT_FALSE(helper.IsCurrentPartFinished());
  helper.ClearPendingTimelines();
  EXPECT_EQ(helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, true).disposition,
            CApplicationStackHelper::CloseDisposition::RETIRED);
}

TEST(TestPlaybackCloseContext, DiscActiveClosePublishesCurrentMeasuredState)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-disc-live-a.iso", "/tmp/close-disc-live-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context);
  helper.IncreaseKnownStackParts();
  helper.SetStackPartOffsets(part, 100s, 180s);
  helper.SetStackTotalTime(180s);
  part.SetProperty("stopped_before_end", true);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 40;
  bookmark.totalTimeInSeconds = 80;
  const auto close{helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, false)};
  ASSERT_TRUE(close.timeline);
  EXPECT_EQ(close.timeline->times, (std::vector<std::chrono::milliseconds>{100s, 180s}));
  EXPECT_EQ(helper.GetStackTotalTime(), 180s);
  EXPECT_DOUBLE_EQ(bookmark.timeInSeconds, 140);
  EXPECT_DOUBLE_EQ(bookmark.totalTimeInSeconds, 180);
  EXPECT_TRUE(helper.SetStackFileIds(close.identity, 42));
}

TEST(TestPlaybackCloseContext, DiscRetirementKeepsResolvedPathAndPublicationLease)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/close-disc-path-a.iso", "/tmp/close-disc-path-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
  CFileItem part{helper.GetCurrentStackPart()};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context);
  // A playlist selection changes the dynamic path after admission.
  part.SetDynPath("/tmp/close-disc-path-a-resolved.m2ts");
  helper.SetStackPartPath(part);
  const auto resolvedPath{helper.GetStackDynPath()};
  ASSERT_NE(resolvedPath, path);
  helper.Clear();
  part.SetProperty("stopped_before_end", true);
  CFileItem snapshot{part};
  CBookmark bookmark;
  bookmark.timeInSeconds = 40;
  bookmark.totalTimeInSeconds = 100;
  const auto close{helper.PreparePlaybackClose(context.get(), part, snapshot, bookmark, false)};
  ASSERT_TRUE(close.timeline);
  EXPECT_EQ(close.timeline->path, resolvedPath);
  EXPECT_EQ(close.identity.oldPath, path);
  EXPECT_EQ(snapshot.GetDynPath(), resolvedPath);
  EXPECT_TRUE(snapshot.GetProperty("new_stack_path").asBoolean());
  EXPECT_FALSE(helper.SetStackFileIds(close.identity, 42));
}


namespace
{
void SeedDiscNavigation(CApplicationStackHelper& helper, std::string& path)
{
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/navigation-authority-a.iso", "/tmp/navigation-authority-b.iso"}, path));
  ASSERT_NO_FATAL_FAILURE(SeedRegularCloseStack(helper, path, {100s}));
}
} // namespace

TEST(TestPlaybackCloseContext, DiscNavigationRejectsRetiredSamePath)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem oldPart{helper.SetStackPartAsCurrent(1)};
  const auto old{helper.CapturePlaybackCloseContext(oldPart)};
  ASSERT_TRUE(old);
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem next{helper.SetStackPartAsCurrent(1)};
  const auto current{helper.CapturePlaybackCloseContext(next)};
  ASSERT_TRUE(current);
  oldPart.SetDynPath("bluray://navigation-authority-b/BDMV/PLAYLIST/00002.mpls");
  helper.UpdateDiscStack(old.get(), oldPart, 90s);
  EXPECT_EQ(1, helper.GetKnownStackParts()) << "DISC_MUTATION_AUTHORITY";
  EXPECT_EQ(100s, helper.GetStackTotalTime());
  EXPECT_EQ(path, helper.GetStackDynPath());
}

TEST(TestPlaybackCloseContext, DiscNavigationRejectsSupersededSamePart)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto old{helper.CapturePlaybackCloseContext(part)};
  const auto current{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(old && current && old != current);
  helper.UpdateDiscStack(old.get(), part, 0ms);
  EXPECT_EQ(1, helper.GetKnownStackParts()) << "DISC_MUTATION_AUTHORITY";
  helper.UpdateDiscStack(current.get(), part, 0ms);
  EXPECT_EQ(2, helper.GetKnownStackParts());
}

TEST(TestPlaybackCloseContext, DiscNavigationAcceptsCurrentContextOnce)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto current{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(current);
  part.SetDynPath("bluray://navigation-authority-b/BDMV/PLAYLIST/00001.mpls");
  helper.UpdateDiscStack(current.get(), part, 80s);
  EXPECT_EQ(2, helper.GetKnownStackParts());
  EXPECT_EQ(180s, helper.GetStackTotalTime());
  EXPECT_EQ(100s, helper.GetStackPartStartTime(1));
  EXPECT_EQ(180s, helper.GetStackPartEndTime(1));
  EXPECT_NE(path, helper.GetStackDynPath());
  EXPECT_EQ(100000, part.GetStartOffset());
  EXPECT_EQ(180000, part.GetEndOffset());
  helper.UpdateDiscStack(current.get(), part, 90s);
  EXPECT_EQ(180s, helper.GetStackTotalTime());
  EXPECT_EQ(2, helper.GetKnownStackParts());
}

TEST(TestPlaybackCloseContext, DiscNavigationRejectsCrossPartAndUnknownContext)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem second{helper.SetStackPartAsCurrent(1)};
  const auto current{helper.CapturePlaybackCloseContext(second)};
  ASSERT_TRUE(current);
  helper.SetStackPartAsCurrent(0);
  helper.UpdateDiscStack(current.get(), second, 0ms);
  EXPECT_EQ(1, helper.GetKnownStackParts());
  helper.SetStackPartAsCurrent(1);
  helper.UpdateDiscStack(nullptr, second, 0ms);
  EXPECT_EQ(1, helper.GetKnownStackParts());
}

TEST(TestPlaybackCloseContext, DiscNavigationRejectsRetiredProfile)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto current{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(current);
  helper.ClearPendingTimelines();
  helper.UpdateDiscStack(current.get(), part, 0ms);
  EXPECT_EQ(1, helper.GetKnownStackParts());
}


TEST(TestPlaybackCloseContext, AbandonedPreparationPreservesActiveStack)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CFileItem part{helper.SetStackPartAsCurrent(1)};
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context);
  {
    const auto prepared{helper.BeginPreparation()};
    ASSERT_TRUE(prepared);
    EXPECT_FALSE(prepared->IsPlayingStack());
    EXPECT_EQ(path, helper.GetStackDynPath());
    EXPECT_EQ(1, helper.GetCurrentPartNumber());
    EXPECT_FALSE(prepared->CapturePlaybackCloseContext(part));
  }
  part.SetDynPath("bluray://navigation-authority-b/BDMV/PLAYLIST/00001.mpls");
  helper.UpdateDiscStack(context.get(), part, 80s);
  EXPECT_EQ(2, helper.GetKnownStackParts());
  EXPECT_EQ(180s, helper.GetStackTotalTime());
}

TEST(TestPlaybackCloseContext, PreparedStackUsesPendingTimelineAndPromotesOnce)
{
  CApplicationStackHelper helper;
  std::string oldPath;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, oldPath));
  std::string path;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {"/tmp/preparation-a.iso", "/tmp/preparation-b.iso"}, path));
  const auto folder{CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetDatabaseFolder()};
  const auto timeline{std::make_shared<const CApplicationStackHelper::DiscStackTimeline>(
      CApplicationStackHelper::DiscStackTimeline{path, {120s}})};
  ASSERT_TRUE(helper.PublishPendingTimeline(folder, timeline));
  const auto prepared{helper.BeginPreparation()};
  ASSERT_TRUE(prepared->InitializeStack(CFileItem(path, false)));
  CFileItem part{prepared->SetStackPartAsCurrent(1)};
  EXPECT_EQ(oldPath, helper.GetStackDynPath());
  EXPECT_EQ(120s, prepared->GetStackTotalTime());
  ASSERT_TRUE(helper.PromotePreparation(*prepared));
  EXPECT_EQ(path, helper.GetStackDynPath());
  EXPECT_EQ(1, helper.GetCurrentPartNumber());
  EXPECT_EQ(120s, helper.GetStackTotalTime());
  EXPECT_EQ(timeline, helper.GetPendingTimeline(folder, path));
  EXPECT_FALSE(helper.PromotePreparation(*prepared));
  const auto context{helper.CapturePlaybackCloseContext(part)};
  ASSERT_TRUE(context);
  part.SetDynPath("bluray://preparation-b/BDMV/PLAYLIST/00001.mpls");
  helper.UpdateDiscStack(context.get(), part, 60s);
  EXPECT_EQ(180s, helper.GetStackTotalTime());
}

TEST(TestPlaybackCloseContext, SupersededPreparationCannotReplaceActiveStack)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  const auto first{helper.BeginPreparation()};
  const auto second{helper.BeginPreparation()};
  EXPECT_FALSE(helper.PromotePreparation(*first));
  EXPECT_EQ(path, helper.GetStackDynPath());
  helper.SupersedePreparation();
  EXPECT_FALSE(helper.PromotePreparation(*second));
  EXPECT_EQ(path, helper.GetStackDynPath());
  const auto third{helper.BeginPreparation()};
  EXPECT_TRUE(helper.PromotePreparation(*third));
  EXPECT_FALSE(helper.IsPlayingStack());
}

TEST(TestPlaybackCloseContext, PreparedStackRejectsForeignAndRetiredProfile)
{
  CApplicationStackHelper helper;
  std::string path;
  ASSERT_NO_FATAL_FAILURE(SeedDiscNavigation(helper, path));
  CApplicationStackHelper other;
  const auto foreign{other.BeginPreparation()};
  EXPECT_FALSE(helper.PromotePreparation(*foreign));
  const auto prepared{helper.BeginPreparation()};
  helper.ClearPendingTimelines();
  EXPECT_FALSE(helper.PromotePreparation(*prepared));
  EXPECT_EQ(path, helper.GetStackDynPath());
}


TEST(TestApplicationPresentationPolicy, PlaybackNotificationAuthorityFollowsActivation)
{
  CApplicationPlayer player;
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  EXPECT_FALSE(player.IsPlaybackNotificationCurrent(a));
  player.ActivatePlaybackNotificationRequest(a);
  EXPECT_TRUE(player.IsPlaybackNotificationCurrent(a));
  // Merely allocating a successor does not invalidate the terminal notification
  // required to advance a deferred cross-core request.
  EXPECT_FALSE(player.IsPlaybackNotificationCurrent(b));
  player.ActivatePlaybackNotificationRequest(b);
  EXPECT_FALSE(player.IsPlaybackNotificationCurrent(a));
  EXPECT_TRUE(player.IsPlaybackNotificationCurrent(b));
  player.ActivatePlaybackNotificationRequest({});
  EXPECT_FALSE(player.IsPlaybackNotificationCurrent(a));
  EXPECT_FALSE(player.IsPlaybackNotificationCurrent(b));
  EXPECT_TRUE(player.IsPlaybackNotificationCurrent({}));
}

TEST(TestApplicationPresentationPolicy, ObsoletePlaybackNotificationsAreConsumedBeforeApplicationEffects)
{
  CApplication application;
  CApplicationMessageHandling handler(application);
  const auto player = application.GetComponent<CApplicationPlayer>();
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  player->ActivatePlaybackNotificationRequest(a);
  auto item = std::make_shared<CFileItem>("/video/same-path.mkv", false);
  CGUIMessage start(GUI_MSG_PLAYBACK_STARTED, 0, 0, 0, 0, item);
  start.SetPlaybackRequestIdentity(a);
  // The identity carried in an already-copied message must be rechecked after promotion.
  EXPECT_TRUE(player->IsPlaybackNotificationCurrent(start.GetPlaybackRequestIdentity()));
  player->ActivatePlaybackNotificationRequest(b);
  EXPECT_FALSE(player->IsPlaybackNotificationCurrent(start.GetPlaybackRequestIdentity()));
  EXPECT_TRUE(handler.OnMessage(start));
  for (const int type : {GUI_MSG_PLAYBACK_AVSTARTED, GUI_MSG_PLAYBACK_AVCHANGE,
                         GUI_MSG_PLAYBACK_STOPPED, GUI_MSG_PLAYBACK_ENDED,
                         GUI_MSG_PLAYBACK_ERROR})
  {
    CGUIMessage message(type, 0, 0);
    message.SetPlaybackRequestIdentity(a);
    EXPECT_TRUE(handler.OnMessage(message));
    EXPECT_TRUE(player->IsPlaybackNotificationCurrent(b));
  }
}


TEST(TestApplicationPresentationPolicy, PlaybackStartupCompletionIsStickyAndRequestOwned)
{
  using namespace std::chrono_literals;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  EXPECT_FALSE(a->GetStartupWaitEvent().Wait(0ms));
  EXPECT_FALSE(b->GetStartupWaitEvent().Wait(0ms));
  a->ResolveStartupWait(Completion::AV_STARTED);
  // Readiness may precede the start recipient's wait. Both a late waiter and
  // another observation must see the same manual-reset completion.
  EXPECT_TRUE(a->GetStartupWaitEvent().Wait(0ms));
  EXPECT_TRUE(a->GetStartupWaitEvent().Wait(0ms));
  a->ResolveStartupWait(Completion::TERMINAL);
  EXPECT_EQ(Completion::AV_STARTED, a->GetStartupCompletion());
  EXPECT_EQ(Completion::PENDING, b->GetStartupCompletion());
  EXPECT_FALSE(b->GetStartupWaitEvent().Wait(0ms));
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupTerminalBeforeReadyStaysTerminal)
{
  using namespace std::chrono_literals;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  const auto request = std::make_shared<const CPlaybackRequestIdentity>();
  request->ResolveStartupWait(Completion::TERMINAL);
  request->ResolveStartupWait(Completion::AV_STARTED);
  request->ResolveStartupWait(Completion::TERMINAL);
  EXPECT_EQ(Completion::TERMINAL, request->GetStartupCompletion());
  EXPECT_TRUE(request->GetStartupWaitEvent().Wait(0ms));
  EXPECT_TRUE(request->GetStartupWaitEvent().Wait(0ms));
}

TEST(TestApplicationPresentationPolicy, PlaybackActivationReleasesOnlySupersededStartupWait)
{
  using namespace std::chrono_literals;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  CApplicationPlayer player;
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  player.ActivatePlaybackNotificationRequest(a);
  EXPECT_FALSE(a->GetStartupWaitEvent().Wait(0ms));
  // Allocation of a queued request is not activation.
  EXPECT_EQ(Completion::PENDING, a->GetStartupCompletion());
  player.ActivatePlaybackNotificationRequest(b);
  EXPECT_EQ(Completion::SUPERSEDED, a->GetStartupCompletion());
  EXPECT_TRUE(a->GetStartupWaitEvent().Wait(0ms));
  EXPECT_FALSE(b->GetStartupWaitEvent().Wait(0ms));
  player.ActivatePlaybackNotificationRequest(b);
  EXPECT_EQ(Completion::PENDING, b->GetStartupCompletion());
  a->ResolveStartupWait(Completion::AV_STARTED);
  EXPECT_EQ(Completion::SUPERSEDED, a->GetStartupCompletion());
  EXPECT_FALSE(b->GetStartupWaitEvent().Wait(0ms));
  // Actual activation of a legacy core also retires the qualified predecessor.
  player.ActivatePlaybackNotificationRequest({});
  EXPECT_EQ(Completion::SUPERSEDED, b->GetStartupCompletion());
  EXPECT_TRUE(b->GetStartupWaitEvent().Wait(0ms));
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupObsoleteMessagesCannotReleaseSuccessor)
{
  using namespace std::chrono_literals;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  CApplication application;
  CApplicationMessageHandling handler(application);
  const auto player = application.GetComponent<CApplicationPlayer>();
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  player->ActivatePlaybackNotificationRequest(a);
  player->ActivatePlaybackNotificationRequest(b);
  for (const int type : {GUI_MSG_PLAYBACK_AVSTARTED, GUI_MSG_PLAYBACK_STOPPED,
                         GUI_MSG_PLAYBACK_ENDED, GUI_MSG_PLAYBACK_ERROR})
  {
    CGUIMessage message(type, 0, 0);
    message.SetPlaybackRequestIdentity(a);
    EXPECT_TRUE(handler.OnMessage(message));
    EXPECT_EQ(Completion::SUPERSEDED, a->GetStartupCompletion());
    EXPECT_EQ(Completion::PENDING, b->GetStartupCompletion());
    EXPECT_FALSE(b->GetStartupWaitEvent().Wait(0ms));
  }
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupShutdownReleasesCurrentAndRacingActivation)
{
  using namespace std::chrono_literals;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  {
    CApplicationPlayer player;
    const auto a = std::make_shared<const CPlaybackRequestIdentity>();
    const auto b = std::make_shared<const CPlaybackRequestIdentity>();
    player.ActivatePlaybackNotificationRequest(a);
    player.ClosePlaybackAdmission();
    EXPECT_EQ(Completion::ADMISSION_CLOSED, a->GetStartupCompletion());
    EXPECT_TRUE(a->GetStartupWaitEvent().Wait(0ms));
    player.ActivatePlaybackNotificationRequest(b);
    EXPECT_EQ(Completion::ADMISSION_CLOSED, b->GetStartupCompletion());
    EXPECT_TRUE(b->GetStartupWaitEvent().Wait(0ms));
  }
  for (int i = 0; i < 16; ++i)
  {
    CApplicationPlayer player;
    const auto request = std::make_shared<const CPlaybackRequestIdentity>();
    CEvent go{true, false};
    std::thread activate([&]
    {
      go.Wait();
      player.ActivatePlaybackNotificationRequest(request);
    });
    std::thread close([&]
    {
      go.Wait();
      player.ClosePlaybackAdmission();
    });
    go.Set();
    activate.join();
    close.join();
    EXPECT_EQ(Completion::ADMISSION_CLOSED, request->GetStartupCompletion());
    EXPECT_TRUE(request->GetStartupWaitEvent().Wait(0ms));
  }
}


namespace
{
// Exercise the actual owner-side one-shot service with an exclusive fake dialog lease.
struct StartupIndicatorFixture
{
  using Clock = CPlaybackStartupIndicator::Clock;
  using Token = CPlaybackStartupIndicator::Token;
  using Completion = CPlaybackRequestIdentity::StartupCompletion;
  CPlaybackStartupIndicator indicator;
  PlaybackRequestIdentity current;
  Token visible;
  Clock::time_point now{};
  int begins{};
  int ends{};
  bool available{true};
  auto End()
  {
    return [this](const Token& token)
    {
      if (visible == token)
      {
        visible.reset();
        ++ends;
      }
    };
  }
  void Arm(const PlaybackRequestIdentity& request)
  {
    current = request;
    indicator.Arm(request, now, End());
  }
  void Service()
  {
    indicator.Service(now, [&](const auto& request) { return request == current; },
                      [] { return std::make_shared<CFileItem>(); },
                      [&](const Token& token)
                      {
                        ++begins;
                        if (!available || visible)
                          return false;
                        visible = token;
                        return true;
                      }, End());
  }
};
} // namespace

TEST(TestApplicationPresentationPolicy, PlaybackStartupIndicatorUsesOneShotDeadline)
{
  using namespace std::chrono_literals;
  StartupIndicatorFixture f;
  const auto request = std::make_shared<const CPlaybackRequestIdentity>();
  f.Arm(request);
  ASSERT_EQ(f.now + 100ms, f.indicator.Deadline());
  EXPECT_EQ(0, f.begins);
  f.now += 99ms;
  f.Service();
  EXPECT_EQ(0, f.begins);
  f.now += 1ms;
  f.Service();
  ASSERT_TRUE(f.visible);
  EXPECT_FALSE(f.indicator.Deadline());
  f.Service();
  EXPECT_EQ(1, f.begins);
  request->ResolveStartupWait(StartupIndicatorFixture::Completion::AV_STARTED);
  f.Service();
  EXPECT_FALSE(f.visible);
  EXPECT_EQ(1, f.ends);
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupIndicatorEarlyCompletionNeverOpens)
{
  using namespace std::chrono_literals;
  for (auto completion : {StartupIndicatorFixture::Completion::AV_STARTED,
                          StartupIndicatorFixture::Completion::TERMINAL,
                          StartupIndicatorFixture::Completion::ADMISSION_CLOSED})
  {
    StartupIndicatorFixture f;
    const auto request = std::make_shared<const CPlaybackRequestIdentity>();
    f.Arm(request);
    request->ResolveStartupWait(completion);
    f.now += 100ms;
    f.Service();
    EXPECT_EQ(0, f.begins);
    EXPECT_FALSE(f.indicator.Deadline());
    f.Arm(request);
    EXPECT_FALSE(f.indicator.Deadline());
  }
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupIndicatorSupersessionReleasesOnlyOldLease)
{
  using namespace std::chrono_literals;
  StartupIndicatorFixture f;
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  f.Arm(a);
  f.now += 100ms;
  f.Service();
  const auto old = f.visible;
  ASSERT_TRUE(old);
  f.current = b; // Activation may arrive before the successor's start message.
  f.Service();
  EXPECT_FALSE(f.visible);
  f.Arm(b);
  f.now += 100ms;
  f.Service();
  ASSERT_TRUE(f.visible);
  EXPECT_NE(old, f.visible);
  a->ResolveStartupWait(StartupIndicatorFixture::Completion::TERMINAL);
  f.End()(old);
  f.Service();
  EXPECT_TRUE(f.visible);
  EXPECT_EQ(1, f.ends);
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupIndicatorDoesNotRetryDismissedOrUnavailableLease)
{
  using namespace std::chrono_literals;
  for (const bool available : {false, true})
  {
    StartupIndicatorFixture f;
    f.available = available;
    const auto request = std::make_shared<const CPlaybackRequestIdentity>();
    f.Arm(request);
    f.now += 100ms;
    f.Service();
    ASSERT_EQ(1, f.begins);
    f.visible.reset(); // The dialog's own Back/close releases its lease.
    f.available = true;
    f.Arm(request); // Duplicate start must not reset the delay or reopen it.
    f.now += 500ms;
    f.Service();
    EXPECT_EQ(1, f.begins);
    EXPECT_FALSE(f.visible);
    EXPECT_FALSE(f.indicator.Deadline());
    f.indicator.Retire(f.End());
    EXPECT_EQ(0, f.ends);
  }
}

TEST(TestApplicationPresentationPolicy, PlaybackStartupIndicatorReentrantBeginCannotRetainObsoleteLease)
{
  using namespace std::chrono_literals;
  StartupIndicatorFixture f;
  const auto a = std::make_shared<const CPlaybackRequestIdentity>();
  const auto b = std::make_shared<const CPlaybackRequestIdentity>();
  f.Arm(a);
  f.now += 100ms;
  f.indicator.Service(f.now, [&](const auto& request) { return request == f.current; },
                      [] { return std::make_shared<CFileItem>(); },
                      [&](const StartupIndicatorFixture::Token& token)
                      {
                        f.visible = token;
                        f.Arm(b);
                        return true;
                      }, f.End());
  EXPECT_FALSE(f.visible);
  EXPECT_EQ(f.now + 100ms, f.indicator.Deadline());
  f.now += 100ms;
  f.Service();
  EXPECT_TRUE(f.visible);
}


TEST(TestApplicationPresentationPolicy, StartupGuiCoalescesOnlyCompletedIdenticalFrame)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> frame{{12005, 38844, 100}};
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, std::nullopt, false, false));
  EXPECT_TRUE(CanCoalesceStartupGuiFrame(frame, frame, false, false));
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(std::nullopt, frame, false, false));
}

TEST(TestApplicationPresentationPolicy, StartupGuiNewTimeWindowOrWorkRequiresRecording)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> completed{{12005, 38844, 100}};
  for (const auto& next : {StartupGuiFrameWitness{12005, 38851, 100},
                           StartupGuiFrameWitness{10000, 38844, 100},
                           StartupGuiFrameWitness{12005, 38844, 101}})
    EXPECT_FALSE(CanCoalesceStartupGuiFrame(next, completed, false, false));
}

TEST(TestApplicationPresentationPolicy, StartupGuiExplicitObligationsBypassCoalescing)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> frame{{12005, 38844, 100}};
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, frame, true, false));
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, frame, false, true));
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, frame, true, true));
}


TEST(TestApplicationPresentationPolicy, StartupGuiTargetReconstructionConsumedByRecording)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> frame{{12005, 38844, 100}};
  // Native front/back target admission requests full reconstruction. The
  // window manager consumes it in this recording, before successful EndRender.
  const auto completed = ReconcileStartupGuiFrameWitness(
      frame, std::nullopt, true, true, true, true, false);
  EXPECT_EQ(completed, frame);
  EXPECT_TRUE(CanCoalesceStartupGuiFrame(frame, completed, false, false));
  // A completion wake alone must not reopen a producer for the same frame.
  const auto retained = ReconcileStartupGuiFrameWitness(
      frame, completed, true, false, false, false, false);
  EXPECT_EQ(retained, frame);
  EXPECT_TRUE(CanCoalesceStartupGuiFrame(frame, retained, false, false));
}

TEST(TestApplicationPresentationPolicy, StartupGuiUnresolvedReconstructionRevokesWitness)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> frame{{12005, 38844, 100}};
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(frame, frame, false, true, true, true, false));
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(frame, frame, true, true, false, true, false));
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(frame, frame, true, false, false, true, false));
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(frame, frame, true, true, true, true, true));
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(frame, frame, true, true, false, false, false));
  EXPECT_FALSE(ReconcileStartupGuiFrameWitness(std::nullopt, frame, true, false, false, false, false));
}

TEST(TestApplicationPresentationPolicy, StartupGuiCompletedWitnessDoesNotConsumeLaterWork)
{
  using namespace KODI::APPLICATION;
  const std::optional<StartupGuiFrameWitness> frame{{12005, 38844, 100}};
  const std::optional<StartupGuiFrameWitness> newWork{{12005, 38844, 101}};
  EXPECT_EQ(ReconcileStartupGuiFrameWitness(frame, std::nullopt, true, true, true, false, false),
            frame);
  EXPECT_EQ(ReconcileStartupGuiFrameWitness(newWork, frame, true, true, true, false, false),
            newWork);
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(newWork, frame, false, false));
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, frame, true, false));
  EXPECT_FALSE(CanCoalesceStartupGuiFrame(frame, frame, false, true));
}


TEST(TestApplicationPresentationPolicy, PostedMimePreparationRejectsObsoleteSamePath)
{
  CPlaybackMimePreparationAuthority authority;
  CFileItem item("https://example.invalid/video.mp4", false);
  auto first = std::make_shared<CPlaybackMimePreparation>(item, 1, "agent", false);
  auto second = std::make_shared<CPlaybackMimePreparation>(item, 1, "agent", true);
  EXPECT_FALSE(authority.Replace(first));
  EXPECT_EQ(authority.Replace(second), first);
  EXPECT_TRUE(first->cancelled.load());
  EXPECT_FALSE(authority.Consume(first));
  EXPECT_TRUE(authority.Consume(second));
  EXPECT_FALSE(authority.Consume(second));
}

TEST(TestApplicationPresentationPolicy, PostedMimePreparationStopRevokesPendingResult)
{
  CPlaybackMimePreparationAuthority authority;
  CFileItem item("https://example.invalid/video.mp4", false);
  auto request = std::make_shared<CPlaybackMimePreparation>(item, 1, "agent", false);
  authority.Replace(request);
  EXPECT_EQ(authority.Replace({}), request);
  EXPECT_TRUE(request->cancelled.load());
  EXPECT_FALSE(authority.Consume(request));
}

TEST(TestApplicationPresentationPolicy, PostedMimePreparationRequiresExactAttemptContext)
{
  CFileItem item("https://example.invalid/video.mp4", false);
  item.SetMimeType("");
  CPlaybackMimePreparation request(item, 1, "agent", true);
  EXPECT_FALSE(request.Matches(item, "agent"));
  request.attempted = true;
  EXPECT_TRUE(request.Matches(item, "agent"));
  EXPECT_FALSE(request.Matches(item, "different-agent"));
  CFileItem changed(item);
  changed.SetDynPath("https://example.invalid/other.mp4");
  EXPECT_FALSE(request.Matches(changed, "agent"));
  changed = item;
  changed.SetContentLookup(!item.ContentLookup());
  EXPECT_FALSE(request.Matches(changed, "agent"));
  changed = item;
  changed.SetMimeType("video/mp4");
  EXPECT_FALSE(request.Matches(changed, "agent"));
}


TEST(TestApplicationPresentationPolicy, PostedMimePreparationLateCompletionUsesCurrentAuthority)
{
  class Receiver : public KODI::MESSAGING::IMessageTarget
  {
  public:
    int GetMessageMask() override { return TMSG_MASK_APPLICATION; }
    void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* message) override
    {
      if (message->dwMessage == TMSG_PLAYBACK_MIME_READY &&
          authority.Consume(std::static_pointer_cast<CPlaybackMimePreparation>(message->sharedPayload)))
        ++admitted;
    }
    CPlaybackMimePreparationAuthority authority;
    unsigned int admitted{0};
  } receiver;

  KODI::MESSAGING::CApplicationMessenger messenger;
  messenger.SetGUIThread(CThread::GetCurrentThreadId());
  messenger.RegisterReceiver(&receiver);
  CFileItem item("https://example.invalid/video.mp4", false);
  auto old = std::make_shared<CPlaybackMimePreparation>(item, 1, "agent", false);
  auto next = std::make_shared<CPlaybackMimePreparation>(item, 1, "agent", true);
  receiver.authority.Replace(old);
  receiver.authority.Replace(next);
  std::thread worker([&]
  {
    // Deliver obsolete work after the new request owns preparation, including duplicates.
    for (const auto& request : {old, next, next})
    {
      KODI::MESSAGING::ThreadMessage message{TMSG_PLAYBACK_MIME_READY};
      message.sharedPayload = request;
      messenger.PostMsg(std::move(message));
    }
  });
  worker.join();
  messenger.ProcessMessages();
  EXPECT_EQ(receiver.admitted, 1u);
}


TEST(TestApplicationPresentationPolicy, PostedMimePreparationRejectsForeignProfile)
{
  const auto profiles = CServiceBroker::GetSettingsComponent()->GetProfileManager();
  ASSERT_TRUE(profiles);
  bool ran = false;
  EXPECT_FALSE(profiles->RunPlaybackMimePreparation(std::numeric_limits<int>::min(),
                                                     [&] { ran = true; }));
  EXPECT_FALSE(ran);
}


TEST(TestApplicationPresentationPolicy, PostedMimePreparationAdmitsOpaqueUnclassifiedHttp)
{
  CFileItem item("https://example.invalid/dld/opaque", false);
  item.SetMimeType("");
  item.SetContentLookup(true);
  ASSERT_FALSE(item.HasVideoInfoTag());
  EXPECT_TRUE(CPlaybackMimePreparation::CanPrepare(item));
  const CFileItem posted(item);
  EXPECT_TRUE(CPlaybackMimePreparation::CanPrepare(posted));
}

TEST(TestApplicationPresentationPolicy, PostedMimePreparationHonorsDisabledLookup)
{
  CFileItem item("https://example.invalid/dld/opaque", false);
  item.SetMimeType("");
  item.SetContentLookup(false);
  EXPECT_FALSE(CPlaybackMimePreparation::CanPrepare(item));
  CPlaybackMimeTypeObservation observation;
  CApplicationPlay::FillInitialMimeType(item, observation);
  EXPECT_TRUE(item.GetMimeType().empty());
  EXPECT_FALSE(observation.IsValid());
  EXPECT_FALSE(item.ContentLookup());
}

TEST(TestApplicationPresentationPolicy, PostedMimePreparationPreservesMimeHintAndSpecialRoutes)
{
  CFileItem item("https://example.invalid/dld/opaque", false);
  item.SetMimeType("video/mp4");
  item.SetContentLookup(false);
  EXPECT_FALSE(CPlaybackMimePreparation::CanPrepare(item));
  CPlaybackMimeTypeObservation observation;
  CApplicationPlay::FillInitialMimeType(item, observation);
  EXPECT_EQ(item.GetMimeType(), "video/mp4");
  EXPECT_FALSE(observation.IsValid());

  CFileItem playlist("https://example.invalid/list.m3u", false);
  playlist.SetMimeType("");
  playlist.SetContentLookup(true);
  EXPECT_FALSE(CPlaybackMimePreparation::CanPrepare(playlist));
  CFileItem plugin("plugin://example.invalid/play", false);
  plugin.SetMimeType("");
  plugin.SetContentLookup(true);
  EXPECT_FALSE(CPlaybackMimePreparation::CanPrepare(plugin));
}

TEST(TestApplicationPresentationPolicy, PlaybackFileDirectoryDiscoverySkipsOpaqueVideo)
{
  for (const auto* path : {"https://example.invalid/dld/opaque", "http://example.invalid/token"})
  {
    CFileItem item(path, false);
    item.GetVideoInfoTag();
    item.SetMimeType("");
    item.SetContentLookup(false);
    EXPECT_FALSE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
    item.SetContentLookup(true);
    EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
    item.SetContentLookup(false);
    item.SetMimeType("video/mp4");
    EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
  }
}

TEST(TestApplicationPresentationPolicy, PlaybackFileDirectoryDiscoveryPreservesSpecialRoutes)
{
  for (const auto* path : {"https://example.invalid/list.m3u", "https://example.invalid/file.zip",
                          "https://example.invalid/disc.iso", "https://example.invalid/book.m4b",
                          "https://example.invalid/movie.mkv", "https://example.invalid/folder/",
                          "plugin://example.invalid/play", "smb://example.invalid/share/opaque"})
  {
    CFileItem item(path, false);
    item.GetVideoInfoTag();
    item.SetMimeType("");
    item.SetContentLookup(false);
    EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item)) << path;
  }
}

TEST(TestApplicationPresentationPolicy, PlaybackFileDirectoryDiscoveryUsesResolvedItem)
{
  CFileItem item("https://example.invalid/dld/opaque", false);
  item.SetMimeType("");
  item.SetContentLookup(false);
  EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
  item.GetVideoInfoTag();
  EXPECT_FALSE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
  item.SetDynPath("https://example.invalid/disc.iso");
  EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
  CURL hintedUrl("https://example.invalid/opaque");
  hintedUrl.SetOption("mimetype", "audio/x-mpegurl");
  item.SetDynPath(hintedUrl.Get());
  EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
  item.SetDynPath("https://example.invalid/dld/opaque");
  item.SetFolder(true);
  EXPECT_TRUE(XFILE::CDirectoryFactory::NeedsFileDirectoryDiscoveryForPlayback(item));
}
