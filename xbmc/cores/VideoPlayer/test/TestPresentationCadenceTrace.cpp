/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/PresentationCadenceTrace.h"

#include <gtest/gtest.h>

#include <cstdlib>

namespace
{
using namespace KODI::VIDEO;

class PresentationCadenceTraceTest : public testing::Test
{
protected:
  void SetUp() override
  {
    unsetenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE");
    CPresentationCadenceTrace::ResetForTesting();
  }

  void TearDown() override
  {
    unsetenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE");
    CPresentationCadenceTrace::ResetForTesting();
  }

  PresentationCadenceSerials Enable()
  {
    setenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE", "1", 1);
    return CPresentationCadenceTrace::BeginRenderLoop();
  }
};

TEST_F(PresentationCadenceTraceTest, DisabledTraceDoesNotAllocateSerialsOrRecordDraws)
{
  EXPECT_EQ(CPresentationCadenceTrace::BeginRenderLoop().renderLoopSerial, 0U);
  CPresentationCadenceTrace::RecordVideoDraw();
  EXPECT_EQ(CPresentationCadenceTrace::Snapshot().videoDrawCountSincePreviousSwap, 0U);
}

TEST_F(PresentationCadenceTraceTest, VideoDrawIsAttributedToTheCurrentRenderAndSwapPass)
{
  const auto serials = Enable();
  ASSERT_EQ(serials.renderLoopSerial, 1U);
  ASSERT_EQ(serials.swapSerial, 1U);

  CPresentationCadenceTrace::RecordVideoDraw();
  const auto snapshot = CPresentationCadenceTrace::Snapshot();
  EXPECT_EQ(snapshot.videoDrawCountSincePreviousSwap, 1U);
  EXPECT_EQ(snapshot.lastVideoDrawSwapSerial, serials.swapSerial);

  CPresentationCadenceTrace::FinishSwap();
  EXPECT_EQ(CPresentationCadenceTrace::Snapshot().videoDrawCountSincePreviousSwap, 0U);
}

TEST_F(PresentationCadenceTraceTest, ZeroDrawSwapDistinguishesNoCurrentFromCurrentWithoutDraw)
{
  Enable();
  CPresentationCadenceTrace::RecordApplicationState(true, false, true);

  CPresentationCadenceTrace::RecordOwnership({-1, 0, PresentationCadenceSlotState::NONE, -1, 0,
                                              PresentationCadenceSlotState::NONE});
  auto snapshot = CPresentationCadenceTrace::Snapshot();
  EXPECT_TRUE(CPresentationCadenceTrace::IsZeroVideoDrawSwap(snapshot, false));
  EXPECT_EQ(snapshot.ownership.currentState, PresentationCadenceSlotState::NONE);

  CPresentationCadenceTrace::RecordOwnership(
      {2, 71, PresentationCadenceSlotState::PRESENT_CURRENT, 1, 70,
       PresentationCadenceSlotState::PRESENT_PAST});
  CPresentationCadenceTrace::RecordNoDraw(
      PresentationCadenceNoDrawReason::TRANSACTION_UNAVAILABLE);
  snapshot = CPresentationCadenceTrace::Snapshot();
  EXPECT_TRUE(CPresentationCadenceTrace::IsZeroVideoDrawSwap(snapshot, false));
  EXPECT_EQ(snapshot.ownership.currentState, PresentationCadenceSlotState::PRESENT_CURRENT);
  EXPECT_EQ(snapshot.lastNoDrawReason,
            PresentationCadenceNoDrawReason::TRANSACTION_UNAVAILABLE);
}

TEST_F(PresentationCadenceTraceTest, SlotGenerationsAndSerialsRemainQualifiedAndMonotonic)
{
  const auto first = Enable();
  CPresentationCadenceTrace::RecordOwnership(
      {3, 91, PresentationCadenceSlotState::PRESENT_CURRENT, 2, 90,
       PresentationCadenceSlotState::PRESENT_PAST});
  const auto firstSnapshot = CPresentationCadenceTrace::Snapshot();
  EXPECT_EQ(firstSnapshot.ownership.currentIndex, 3);
  EXPECT_EQ(firstSnapshot.ownership.currentGeneration, 91U);
  EXPECT_EQ(firstSnapshot.ownership.pastIndex, 2);
  EXPECT_EQ(firstSnapshot.ownership.pastGeneration, 90U);

  const auto second = CPresentationCadenceTrace::BeginRenderLoop();
  EXPECT_GT(second.renderLoopSerial, first.renderLoopSerial);
  EXPECT_GT(second.swapSerial, first.swapSerial);
}

TEST_F(PresentationCadenceTraceTest, NoDrawReasonsHaveStableDiagnosticNames)
{
  constexpr PresentationCadenceNoDrawReason reasons[] = {
      PresentationCadenceNoDrawReason::RENDERER_NOT_READY,
      PresentationCadenceNoDrawReason::AUTHORIZATION_INVALID,
      PresentationCadenceNoDrawReason::AUTHORIZATION_REVOKED,
      PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE,
      PresentationCadenceNoDrawReason::INVALID_FIELD_REALIZATION,
      PresentationCadenceNoDrawReason::TRANSACTION_UNAVAILABLE,
      PresentationCadenceNoDrawReason::LAYOUT_UNAVAILABLE,
      PresentationCadenceNoDrawReason::TARGET_UNAVAILABLE,
      PresentationCadenceNoDrawReason::REALIZATION_PRE_GPU_FAILURE,
      PresentationCadenceNoDrawReason::RENDER_NOT_READY,
      PresentationCadenceNoDrawReason::PRESENTER_REQUEST_INVALID,
      PresentationCadenceNoDrawReason::PRESENTER_LAYOUT_STALE,
      PresentationCadenceNoDrawReason::PRESENTER_AUTHORIZATION_REVOKED,
      PresentationCadenceNoDrawReason::PRESENTER_TARGET_STALE,
      PresentationCadenceNoDrawReason::PRESENTER_RESERVATION_UNAVAILABLE,
      PresentationCadenceNoDrawReason::PRESENTER_CONTEXT_UNAVAILABLE,
      PresentationCadenceNoDrawReason::PRESENTER_COMPLETION_UNAVAILABLE,
      PresentationCadenceNoDrawReason::PRESENTER_UNWRAP_FAILED,
      PresentationCadenceNoDrawReason::PRESENTER_DRAW_DECLINED,
      PresentationCadenceNoDrawReason::PRESENTER_SUBMISSION_DECLINED};

  for (const auto reason : reasons)
    EXPECT_STRNE(PresentationCadenceNoDrawReasonName(reason), "UNKNOWN");
}

} // unnamed namespace
