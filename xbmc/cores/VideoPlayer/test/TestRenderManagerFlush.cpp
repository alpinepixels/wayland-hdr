/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMEFlush.h"

#include <future>
#include <gtest/gtest.h>
#include <thread>

class CTestRenderManagerFlushAccess
{
public:
  static CRenderManager::PresentationFrame MakeFrame(int index, uint64_t generation)
  {
    VideoPictureIdentity identity{1, generation, 1};
    return CRenderManager::PresentationFrame::Create(
        identity,
        generation,
        {index, generation},
        0.0,
        FS_NONE,
        CRenderManager::PRESENT_METHOD_SINGLE);
  }

  static void ConfigurePool(CRenderManager& manager, int size)
  {
    manager.m_QueueSize = size;
    manager.m_current = RenderFrameHandle::ReservedPresentation();
    manager.m_past = {};
    manager.m_queued.clear();

    for (auto& slot : manager.m_slots)
      slot = {};

    for (auto& handle : manager.m_backendHandles)
      handle = {};

    for (int index = 1; index < size; ++index)
      manager.m_slots[index].state = CRenderManager::RenderSlotState::FREE;
  }

  static void SetSubmitting(CRenderManager& manager,
                            const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state =
        CRenderManager::RenderSlotState::SUBMITTING;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static bool CancelSubmission(CRenderManager& manager,
                               const CRenderManager::PresentationFrame& frame)
  {
    return manager.CancelSubmission(frame);
  }

  static bool CancelReservation(
      CRenderManager& manager,
      const CRenderManager::PresentationReservation& reservation)
  {
    const auto frame =
        manager.GetSlotPresentation(reservation.handle,
                                    CRenderManager::RenderSlotState::SUBMITTING);
    return frame.has_value() && manager.CancelSubmission(*frame);
  }

  static bool IsSubmitting(
      const CRenderManager& manager,
      const CRenderManager::PresentationReservation& reservation)
  {
    const auto& slot = manager.m_slots[reservation.handle.index];
    return slot.state == CRenderManager::RenderSlotState::SUBMITTING &&
           slot.presentation.has_value() &&
           slot.presentation->handle == reservation.handle &&
           slot.presentation->identity.epoch == reservation.identity.epoch &&
           slot.presentation->identity.sequence == reservation.identity.sequence &&
           slot.presentation->identity.timelineGeneration ==
               reservation.identity.timelineGeneration;
  }

  static void SetRetiring(CRenderManager& manager,
                          const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state =
        CRenderManager::RenderSlotState::RETIRING;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static void SetCurrent(CRenderManager& manager,
                         const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state =
        CRenderManager::RenderSlotState::PRESENT_CURRENT;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_current = frame.handle;
  }

  static void SetPast(CRenderManager& manager,
                      const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::PRESENT_PAST;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_past = frame.handle;
  }

  static void SetQueued(CRenderManager& manager,
                        const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::QUEUED;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_queued.push_back(frame.handle);
  }

  static void Apply(CRenderManager& manager,
                    const RenderFlushRequest& request,
                    const RendererFlushResult& result)
  {
    manager.ApplyRendererFlushResult(request, result);
  }

  static bool IsFree(const CRenderManager& manager, int index)
  {
    return manager.m_slots[index].state == CRenderManager::RenderSlotState::FREE &&
           !manager.m_slots[index].presentation.has_value() &&
           manager.m_backendHandles[index] == RenderFrameHandle{};
  }

  static bool IsRetiring(const CRenderManager& manager,
                         const RenderFrameHandle& handle)
  {
    const auto& slot = manager.m_slots[handle.index];
    return slot.state == CRenderManager::RenderSlotState::RETIRING &&
           slot.presentation.has_value() &&
           slot.presentation->handle == handle &&
           manager.m_backendHandles[handle.index] == handle;
  }

  static bool IsCurrent(const CRenderManager& manager,
                        const RenderFrameHandle& handle)
  {
    const auto& slot = manager.m_slots[handle.index];
    return manager.m_current == handle &&
           slot.state == CRenderManager::RenderSlotState::PRESENT_CURRENT &&
           slot.presentation.has_value() &&
           slot.presentation->handle == handle;
  }

  static int CountTransient(const CRenderManager& manager)
  {
    return manager.CountSlots(CRenderManager::RenderSlotState::SUBMITTING) +
           manager.CountSlots(CRenderManager::RenderSlotState::RETIRING);
  }

  static bool HasPresentationReferences(const CRenderManager& manager)
  {
    return !manager.m_queued.empty() || manager.m_current.HasGeneration() ||
           manager.m_past.HasGeneration();
  }

  static bool PausedPresentationSatisfied(
      const CRenderManager& manager,
      const VideoPictureIdentity& identity,
      CRenderManager::PresentationRequestType request)
  {
    return manager.IsPausedPresentationSatisfied(identity, request);
  }

  static uint64_t NextGeneration(const CRenderManager& manager)
  {
    return manager.m_nextPictureGeneration;
  }

  static bool ReconcileForReplacement(CRenderManager& manager,
                                      const RendererFlushResult& result)
  {
    return manager.ReconcileRendererForReplacement(result);
  }

  static void SetConfigurationResult(CRenderManager& manager, bool configured)
  {
    manager.SetConfigurationResult(configured);
  }

  static bool ReconcileShutdown(
      CRenderManager& manager,
      size_t maxAttempts,
      const std::function<RendererFlushResult()>& flush,
      const std::function<bool()>& waitForRetry)
  {
    return manager.ReconcileRendererShutdown(maxAttempts, flush, waitForRetry);
  }

  static bool HasUnresolvedPhysicalOwnership(const CRenderManager& manager)
  {
    return manager.HasUnresolvedPhysicalOwnership();
  }

  static bool DeleteRenderer(CRenderManager& manager)
  {
    return manager.DeleteRenderer();
  }

  static void SetTerminalShutdownPending(CRenderManager& manager, bool pending)
  {
    manager.m_terminalShutdownPending = pending;
  }

  static bool IsPlaybackStartAllowed(const CRenderManager& manager)
  {
    return manager.IsPlaybackStartAllowed();
  }

  static void EnforceTerminalDestructorPolicy(bool hasRenderer,
                                              bool hasUnresolvedOwnership)
  {
    CRenderManager::EnforceTerminalDestructorPolicy(hasRenderer, hasUnresolvedOwnership);
  }

  static bool RequiresTerminalDestructorFailure(bool hasRenderer,
                                                bool hasUnresolvedOwnership)
  {
    return CRenderManager::RequiresTerminalDestructorFailure(hasRenderer,
                                                             hasUnresolvedOwnership);
  }

  static bool IsUnconfigured(const CRenderManager& manager)
  {
    return manager.m_renderState == CRenderManager::STATE_UNCONFIGURED;
  }
};

TEST(TestRendererDRMPRIMEFlush, TypedRequestsNeverPreserveGenerationBoundImports)
{
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::TIMELINE_INVALIDATION}));
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::RECONFIGURE}));
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::SHUTDOWN}));
}

TEST(TestRendererDRMPRIMEFlush, DirectScanoutRemainsIncompleteUntilGenerationChanges)
{
  EXPECT_FALSE(DRMPRIME::DirectReleaseComplete({2, 41}, true));
  EXPECT_TRUE(DRMPRIME::DirectReleaseComplete({}, true));
  EXPECT_TRUE(DRMPRIME::DirectReleaseComplete({2, 42}, false));
}

TEST(TestRendererDRMPRIMEFlush, GLESRequiresExactFenceCompletion)
{
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(0, 0, false, false));
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(41, 0, false, false));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 40, true, true));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 41, false, false));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 41, true, false));
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(41, 41, true, true));
}

TEST(TestRenderManagerReconfigure, RetiresAllLogicalOwnersBeforeReplacement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 71);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(2, 72);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 73);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);

  RendererFlushResult complete;
  complete.slots = {{1, 71, false, false, false, true},
                    {2, 72, false, false, false, true},
                    {3, 73, false, false, false, true}};

  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, complete));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerReconfigure, NeverRequestsBufferReuse)
{
  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::RECONFIGURE}.AllowsBufferReuse());
}

TEST(TestRenderManagerReconfigure, IncompletePhysicalReleaseBlocksReplacement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 81);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult incomplete;
  incomplete.slots.push_back({1, 81, false, false, false, false});

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, incomplete));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
}

TEST(TestRenderManagerReconfigure, StaleCompletionCannotFreeNewerLifetime)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 91);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult stale;
  stale.slots.push_back({1, 90, false, false, false, true});

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, stale));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
}

TEST(TestRenderManagerReconfigure, FailedReplacementLeavesExplicitUnconfiguredState)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  CTestRenderManagerFlushAccess::SetConfigurationResult(manager, false);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsUnconfigured(manager));
  EXPECT_FALSE(manager.IsConfigured());
}

TEST(TestRenderManagerShutdownAdmission, ClosureRejectsReservationWithoutAllocatingGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const uint64_t nextGeneration = CTestRenderManagerFlushAccess::NextGeneration(manager);

  manager.ClosePresentationAdmission();

  EXPECT_FALSE(manager.ReservePresentation({1, 1, 1}).has_value());
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager), nextGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
}

TEST(TestRenderManagerShutdownAdmission, LateReservedPictureIsCancelledWithoutSubmission)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  VideoPicture picture{};
  picture.identity = {1, 7, 1};
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  manager.ClosePresentationAdmission();
  volatile std::atomic_bool stop{false};
  EXPECT_FALSE(manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation));

  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
}

TEST(TestRenderManagerReservation, SuccessfulReservationExcludesSlotFromOtherProducer)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const VideoPictureIdentity firstIdentity{1, 1, 1};
  const VideoPictureIdentity secondIdentity{1, 2, 1};
  const auto first = manager.ReservePresentation(firstIdentity);
  const auto second = manager.ReservePresentation(secondIdentity);

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(first->handle, second->handle);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *second));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *second));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerReservation, ExhaustedPoolCannotIssueObservationOnlyReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto first = manager.ReservePresentation({1, 1, 1});
  const auto second = manager.ReservePresentation({1, 2, 1});
  const auto exhausted = manager.ReservePresentation({1, 3, 1});

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_FALSE(exhausted.has_value());

  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *second));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerSubmission, RejectionReturnsReservedSlotToFree)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 7);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CancelSubmission(manager, frame));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, IncompletePhysicalReleaseRemainsRetiring)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 11);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult result;
  result.slots.push_back({1, 11, false, false, false, false});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerFlush, BoundedPhysicalCompletionFreesRetiringGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 12);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult incomplete;
  incomplete.slots.push_back({1, 12, false, false, false, false});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, incomplete);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back({1, 12, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, TimelineInvalidationRetiresLogicalOwnersWhileAllocationIsReusable)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);

  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 20);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(2, 21);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 22);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);

  RendererFlushResult result;
  result.buffersPreserved = true;
  result.slots.push_back({1, 20, true, true, true, false});
  result.slots.push_back({2, 21, true, true, true, false});
  result.slots.push_back({3, 22, true, true, true, false});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(
      RenderFlushRequest{RenderFlushReason::TIMELINE_INVALIDATION}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, queued.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, past.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 3);
}

TEST(TestRenderManagerFlush, ReconfigureRetiresOwnersAndRequiresPhysicalCompletion)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 25);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult result;
  result.slots.push_back({1, 25, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::RECONFIGURE}, result);

  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::RECONFIGURE}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
}

TEST(TestRenderManagerFlush, ShutdownClosesAdmissionAndReconcilesAllOwners)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 27);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult result;
  result.slots.push_back({1, 27, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::SHUTDOWN}, result);

  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::SHUTDOWN}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_FALSE(manager.ReservePresentation({1, 28, 1}).has_value());
}

TEST(TestRenderManagerFlush, CompletionForStaleGenerationDoesNotReleaseCurrentOwner)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 31);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult stale;
  stale.slots.push_back({1, 30, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, stale);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back({1, 31, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerShutdown, BoundedPollingCompletesBeforeRendererDeletion)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 101);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  size_t attempts = 0;
  size_t waits = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 3,
      [&]()
      {
        RendererFlushResult result;
        result.slots.push_back({1, 101, false, false, false, ++attempts == 3});
        return result;
      },
      [&]()
      {
        ++waits;
        return true;
      });

  EXPECT_TRUE(complete);
  EXPECT_EQ(attempts, 3);
  EXPECT_EQ(waits, 2);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
}

TEST(TestRenderManagerShutdown, TimeoutLeavesRetiringGenerationExplicit)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 111);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  size_t attempts = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 2,
      [&]()
      {
        ++attempts;
        RendererFlushResult result;
        result.slots.push_back({1, 111, false, false, false, false});
        return result;
      }, []() { return true; });

  EXPECT_FALSE(complete);
  EXPECT_EQ(attempts, 2);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
}

TEST(TestRenderManagerShutdown, WaitInterruptionLeavesOwnershipExplicit)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 121);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  size_t attempts = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 5,
      [&]()
      {
        ++attempts;
        RendererFlushResult result;
        result.slots.push_back({1, 121, false, false, false, false});
        return result;
      }, []() { return false; });

  EXPECT_FALSE(complete);
  EXPECT_EQ(attempts, 1);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerShutdown, SubmissionIsRetiredAfterAdmissionCloses)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 131);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);

  RendererFlushResult result;
  result.slots.push_back({1, 131, false, false, false, true});
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [result]() { return result; }, []() { return true; }));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_FALSE(manager.ReservePresentation({1, 132, 1}).has_value());
}

TEST(TestRenderManagerShutdown, StaleCompletionCannotFinishNewerGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 141);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult stale;
  stale.slots.push_back({1, 140, false, false, false, true});
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [stale]() { return stale; }, []() { return true; }));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult exact;
  exact.slots.push_back({1, 141, false, false, false, true});
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [exact]() { return exact; }, []() { return true; }));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
}

TEST(TestRenderManagerShutdown, RepeatedCompletedShutdownIsSafe)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  RendererFlushResult terminal;
  terminal.gpuIdle = true;

  const auto reconcile = [&]()
  {
    return CTestRenderManagerFlushAccess::ReconcileShutdown(
        manager, 1, [terminal]() { return terminal; }, []() { return true; });
  };

  EXPECT_TRUE(reconcile());
  EXPECT_TRUE(reconcile());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
}

TEST(TestRenderManagerShutdown, BackendPollingAllowsCompletionThreadToAcquirePresentationLock)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 151);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  std::promise<void> lockAcquired;
  std::future<void> acquired = lockAcquired.get_future();
  std::thread completionThread;
  bool progressedWhileFlushWasRunning = false;

  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1,
      [&]()
      {
        completionThread = std::thread(
            [&]()
            {
              manager.ClosePresentationAdmission();
              lockAcquired.set_value();
            });
        progressedWhileFlushWasRunning = acquired.wait_for(std::chrono::seconds(1)) ==
                                         std::future_status::ready;
        RendererFlushResult result;
        result.slots.push_back({1, 151, false, false, false, true});
        return result;
      },
      []() { return true; });

  completionThread.join();
  EXPECT_TRUE(progressedWhileFlushWasRunning);
  EXPECT_TRUE(complete);
}

TEST(TestRenderManagerShutdown, TimeoutBlocksSubsequentPlaybackStart)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetTerminalShutdownPending(manager, true);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 161);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult pending;
  pending.slots.push_back({1, 161, false, false, false, false});
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [pending]() { return pending; }, []() { return true; }));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsPlaybackStartAllowed(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerShutdown, TerminalDestructorPolicyIsFailFast)
{
  EXPECT_NO_FATAL_FAILURE(
      CTestRenderManagerFlushAccess::EnforceTerminalDestructorPolicy(false, true));
  EXPECT_NO_FATAL_FAILURE(
      CTestRenderManagerFlushAccess::EnforceTerminalDestructorPolicy(true, false));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(true, true));
}

TEST(TestRenderManagerShutdown, OwnershipBeyondConfiguredQueueBlocksTerminalDestruction)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto retained = CTestRenderManagerFlushAccess::MakeFrame(5, 171);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const bool unresolved =
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager);
  EXPECT_TRUE(unresolved);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(true, unresolved));
}


TEST(TestRenderManagerFrameAdvance, NormalPausedRepeatIsSatisfiedByCurrentTimeline)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 41);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const VideoPictureIdentity next{1, 42, 1};
  EXPECT_TRUE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager, next, CRenderManager::PresentationRequestType::NORMAL));
}

TEST(TestRenderManagerFrameAdvance, NewSequenceIsNotSuppressedAsPausedRepeat)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 51);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const VideoPictureIdentity next{1, 52, 1};
  EXPECT_FALSE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager, next, CRenderManager::PresentationRequestType::FRAME_ADVANCE));
}

TEST(TestRenderManagerFrameAdvance, RetryOfSameAdvanceSequenceIsSuppressed)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 61);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager,
      current.identity,
      CRenderManager::PresentationRequestType::FRAME_ADVANCE));
}
