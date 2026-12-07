/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboStablePresentation.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, 17};
}

LibplaceboStablePresentation MakeStable(uint64_t sequence,
                                        uint64_t slotGeneration,
                                        uint64_t workGeneration,
                                        uint64_t targetGeneration)
{
  const VideoPictureIdentity picture{2, sequence, 3};
  const RendererSlotHandle slot{1, slotGeneration};
  const PresentationResourceLease primary =
      PresentationResourceLease::Primary({static_cast<int>(slot.index), slot.generation});
  const RendererWorkIdentity work{slot, primary, workGeneration, {}};
  const LibplaceboRenderTargetIdentity target{Context(), targetGeneration};
  return {work,
          picture,
          {target, work, workGeneration + 100},
          {},
          target,
          {Context(), targetGeneration + 1000}};
}
} // namespace

TEST(LibplaceboStablePresentationTest, RejectsIncompleteStableRecord)
{
  CLibplaceboStablePresentationOwner owner;
  auto invalid = MakeStable(10, 20, 30, 40);
  invalid.content.contentGeneration = 0;

  EXPECT_FALSE(owner.Promote(invalid));
  EXPECT_EQ(owner.State(), LibplaceboStablePresentationState::EMPTY);
  EXPECT_FALSE(owner.Current());
}

TEST(LibplaceboStablePresentationTest, PromotionAndExactHandleMatchRemainGenerationQualified)
{
  CLibplaceboStablePresentationOwner owner;
  const auto stable = MakeStable(10, 20, 30, 40);
  ASSERT_TRUE(owner.Promote(stable));

  EXPECT_EQ(owner.State(), LibplaceboStablePresentationState::STABLE);
  EXPECT_TRUE(owner.MatchesCurrent(stable.presentation, stable.work.resource.primaryHandle.value()));
  EXPECT_FALSE(owner.MatchesCurrent(stable.presentation,
                                    {stable.work.resource.primaryHandle->index,
                                     stable.work.resource.primaryHandle->generation + 1}));
  EXPECT_FALSE(owner.MatchesCurrent({stable.presentation.epoch, stable.presentation.sequence,
                                     stable.presentation.timelineGeneration + 1},
                                    stable.work.resource.primaryHandle.value()));
}

TEST(LibplaceboStablePresentationTest, NewPromotionAtomicallyReplacesOldStableIdentity)
{
  CLibplaceboStablePresentationOwner owner;
  const auto first = MakeStable(10, 20, 30, 40);
  const auto second = MakeStable(11, 21, 31, 41);
  ASSERT_TRUE(owner.Promote(first));
  ASSERT_TRUE(owner.Promote(second));

  ASSERT_TRUE(owner.Current());
  EXPECT_EQ(owner.Current()->work, second.work);
  EXPECT_FALSE(owner.MatchesCurrent(first.presentation, first.work.resource.primaryHandle.value()));
  EXPECT_TRUE(owner.MatchesCurrent(second.presentation, second.work.resource.primaryHandle.value()));
}

TEST(LibplaceboStablePresentationTest, InvalidationReturnsExactStableOnce)
{
  CLibplaceboStablePresentationOwner owner;
  const auto stable = MakeStable(10, 20, 30, 40);
  ASSERT_TRUE(owner.Promote(stable));

  const auto retired = owner.Invalidate();
  ASSERT_TRUE(retired);
  EXPECT_EQ(retired->work, stable.work);
  EXPECT_EQ(owner.State(), LibplaceboStablePresentationState::EMPTY);
  EXPECT_FALSE(owner.Current());
  EXPECT_FALSE(owner.Invalidate());
}

TEST(LibplaceboStablePresentationTest, SameSourceLifecycleAllowsExactStableReuse)
{
  EXPECT_TRUE(IsStablePresentationSourceLifecycleCompatible({2, 10, 3}, {2, 10, 3}));
}

TEST(LibplaceboStablePresentationTest, SameSourceLifecycleAllowsDifferentSequenceFallback)
{
  EXPECT_TRUE(IsStablePresentationSourceLifecycleCompatible({2, 10, 3}, {2, 11, 3}));
}

TEST(LibplaceboStablePresentationTest, DifferentEpochRejectsStableFallback)
{
  EXPECT_FALSE(IsStablePresentationSourceLifecycleCompatible({2, 10, 3}, {3, 10, 3}));
}

TEST(LibplaceboStablePresentationTest, DifferentTimelineRejectsStableFallback)
{
  EXPECT_FALSE(IsStablePresentationSourceLifecycleCompatible({2, 10, 3}, {2, 10, 4}));
}

TEST(LibplaceboStablePresentationTest, DifferentEpochAndTimelineRejectStableFallback)
{
  EXPECT_FALSE(IsStablePresentationSourceLifecycleCompatible({2, 10, 3}, {3, 10, 4}));
}

TEST(LibplaceboStablePresentationTest, RejectedLifecycleInvalidatesStablePresentation)
{
  CLibplaceboStablePresentationOwner owner;
  const auto stable = MakeStable(10, 20, 30, 40);
  ASSERT_TRUE(owner.Promote(stable));
  ASSERT_FALSE(IsStablePresentationSourceLifecycleCompatible(stable.presentation, {3, 10, 3}));

  const auto invalidated = owner.Invalidate();
  ASSERT_TRUE(invalidated);
  EXPECT_EQ(invalidated->work, stable.work);
  EXPECT_FALSE(owner.Current());
}

TEST(LibplaceboStablePresentationTest, StableFallbackDrawEvidenceKeepsStableIdentity)
{
  const auto stable = MakeStable(10, 20, 30, 40);
  const VideoPictureIdentity current{2, 11, 3};
  const RenderFrameHandle currentHandle{2, 21};

  RendererFrameRealizationResult fallback;
  fallback.handle = currentHandle;
  fallback.identity = current;
  fallback.rendererExecutionGeneration = 9;
  fallback.presentationDraw = RendererPresentationDrawObservation{
      stable.presentation, *stable.work.resource.primaryHandle, 9};

  EXPECT_FALSE(fallback.HasPresentationDraw());

  fallback.presentationDraw =
      RendererPresentationDrawObservation{current, currentHandle, 9};
  EXPECT_TRUE(fallback.HasPresentationDraw());
}

TEST(LibplaceboStablePresentationTest, ExactStableRedrawReportsCompleteDrawEvidence)
{
  const auto stable = MakeStable(10, 20, 30, 40);
  const auto handle = *stable.work.resource.primaryHandle;
  const RendererPresentationAuthorization authorization{stable.presentation, handle, 9, {}};
  const RendererPresentationDrawObservation draw{stable.presentation, handle, 9};

  // A stable repeat does not import another picture. The realization envelope
  // starts empty, but the native draw still has an exact selected-picture identity.
  RendererFrameRealizationResult result;
  RecordExactLibplaceboPresentationDraw(result, authorization, draw);
  EXPECT_TRUE(result.HasPresentationDraw());
  EXPECT_EQ(result.identity, stable.presentation);
  EXPECT_EQ(result.handle, handle);
  EXPECT_EQ(result.rendererExecutionGeneration, 9u);
  EXPECT_FALSE(result.HasImportedRepresentation());
  EXPECT_EQ(result.status, RendererFrameRealizationStatus::NOT_REPORTED);
}

TEST(LibplaceboStablePresentationTest, ExactDrawEvidenceRejectsForeignOrFailedRealization)
{
  const auto stable = MakeStable(10, 20, 30, 40);
  const auto handle = *stable.work.resource.primaryHandle;
  const RendererPresentationAuthorization authorization{stable.presentation, handle, 9, {}};
  const RendererPresentationDrawObservation draw{stable.presentation, handle, 9};
  RendererFrameRealizationResult result;
  auto foreign = draw;
  ++foreign.identity.sequence;
  RecordExactLibplaceboPresentationDraw(result, authorization, foreign);
  EXPECT_FALSE(result.presentationDraw);
  foreign = draw;
  ++foreign.handle.generation;
  RecordExactLibplaceboPresentationDraw(result, authorization, foreign);
  EXPECT_FALSE(result.presentationDraw);
  foreign = draw;
  ++foreign.rendererExecutionGeneration;
  RecordExactLibplaceboPresentationDraw(result, authorization, foreign);
  EXPECT_FALSE(result.presentationDraw);

  // Existing provenance must not be rewritten to make a mismatched result valid.
  result.handle = handle;
  result.identity = {2, 11, 3};
  result.rendererExecutionGeneration = 9;
  RecordExactLibplaceboPresentationDraw(result, authorization, draw);
  EXPECT_FALSE(result.presentationDraw);
  EXPECT_EQ(result.identity.sequence, 11u);
  EXPECT_FALSE(result.HasPresentationDraw());

  RendererFrameRealizationResult failed;
  failed.status = RendererFrameRealizationStatus::PRE_GPU_FAILURE;
  failed.identity = draw.identity;
  failed.handle = draw.handle;
  failed.rendererExecutionGeneration = draw.rendererExecutionGeneration;
  RecordExactLibplaceboPresentationDraw(failed, authorization, draw);
  EXPECT_FALSE(failed.presentationDraw);
  EXPECT_EQ(failed.status, RendererFrameRealizationStatus::PRE_GPU_FAILURE);

  RendererFrameRealizationResult existing;
  existing.identity = draw.identity;
  existing.handle = draw.handle;
  existing.rendererExecutionGeneration = draw.rendererExecutionGeneration;
  RecordExactLibplaceboPresentationDraw(existing, authorization, draw);
  EXPECT_TRUE(existing.HasPresentationDraw());
}
