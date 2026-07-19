/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include <gtest/gtest.h>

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

  static void Apply(CRenderManager& manager, const RendererFlushResult& result)
  {
    manager.ApplyRendererFlushResult(result);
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

  static bool PausedPresentationSatisfied(
      const CRenderManager& manager,
      const VideoPictureIdentity& identity,
      CRenderManager::PresentationRequestType request)
  {
    return manager.IsPausedPresentationSatisfied(identity, request);
  }
};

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
  CTestRenderManagerFlushAccess::Apply(manager, result);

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
  CTestRenderManagerFlushAccess::Apply(manager, incomplete);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back({1, 12, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(manager, complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, PreservedCurrentGenerationSurvivesFlush)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(2, 21);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  RendererFlushResult result;
  result.buffersPreserved = true;
  result.slots.push_back({2, 21, true, true, true, false});
  CTestRenderManagerFlushAccess::Apply(manager, result);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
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
  CTestRenderManagerFlushAccess::Apply(manager, stale);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back({1, 31, false, false, false, true});
  CTestRenderManagerFlushAccess::Apply(manager, complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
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
