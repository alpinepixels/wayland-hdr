/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log, g_gpu, g_format, g_texture;

pl_log Log()
{
  return reinterpret_cast<pl_log>(&g_log);
}
pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}
pl_fmt Format(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return reinterpret_cast<pl_fmt>(&g_format);
}
pl_tex Texture(pl_gpu, const pl_tex_params*)
{
  return reinterpret_cast<pl_tex>(&g_texture);
}
void Destroy(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, 17};
}
LibplaceboBackendSnapshot Backend()
{
  return {Log(), Gpu(), Context(), {false, false, true, 0}, true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 17}};
}
VideoPictureIdentity Presentation(uint64_t sequence)
{
  return {1, sequence, 3};
}
KODI::VIDEO::VideoPresentationWorkTicketIdentity TicketIdentity(uint64_t value)
{
  return {1, value};
}
PresentationResourceLease PrimaryLease(const RendererSlotHandle& slot)
{
  return PresentationResourceLease::Primary(
      {static_cast<int>(slot.index), slot.generation});
}
RendererWorkIdentity Work(RendererSlotHandle slot, uint64_t generation)
{
  return {slot, PrimaryLease(slot), generation, {}};
}

class IsolatedTargetPoolTest : public testing::Test
{
protected:
  COpenGLLibplaceboRenderTargetProvider provider{{Format, Texture, Destroy}};

  std::unique_ptr<LibplaceboRenderTargetResource> CreateTarget()
  {
    auto created = provider.Create(
        Backend(), {Context(), 16, 16, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
    return created.status == LibplaceboRenderTargetStatus::SUCCESS ? std::move(created.target)
                                                                    : nullptr;
  }

  static void Issue(LibplaceboRenderTargetResource& target,
                    const RendererWorkIdentity& work,
                    const VideoPictureIdentity& presentation,
                    uint64_t contentGeneration)
  {
    const RenderTargetContentIdentity content{target.Descriptor().identity, work, contentGeneration};
    ASSERT_EQ(target.ReserveContent(content, presentation, Context()),
              LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_EQ(target.CommitContent(content, Context()), LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_EQ(target.RegisterWork(work, content, presentation, Context()),
              LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_EQ(target.MarkContentSubmission(content, true, Context()),
              LibplaceboRenderTargetStatus::SUCCESS);
  }
};
} // namespace

TEST_F(IsolatedTargetPoolTest, LiveWorksUseDistinctTargetsAndCapacityDoesNotAlias)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const RendererSlotHandle firstSlot{0, 11};
  const RendererSlotHandle secondSlot{1, 12};
  const auto first = pool.Reserve(firstSlot, Presentation(1), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(first.IsAccepted());
  const auto second = pool.Reserve(secondSlot, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_EQ(first.targetIdentity, first.target->Descriptor().identity);
  EXPECT_EQ(second.targetIdentity, second.target->Descriptor().identity);
  EXPECT_NE(first.targetIdentity, second.targetIdentity);
  EXPECT_NE(first.target, second.target);

  const auto exhausted =
      pool.Reserve({2, 13}, Presentation(3), {}, [this] { return CreateTarget(); });
  EXPECT_EQ(exhausted.status, IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED);
}

TEST_F(IsolatedTargetPoolTest, ReservationRejectsMismatchedCanonicalTargetIdentity)
{
  CLibplaceboIsolatedTargetPool pool{1};
  const RendererSlotHandle slot{0, 11};
  const auto reservation = pool.Reserve(slot, Presentation(1), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const auto work = Work(slot, 101);

  auto mismatchedGeneration = reservation;
  ++mismatchedGeneration.targetIdentity.targetGeneration;
  EXPECT_FALSE(pool.Commit(mismatchedGeneration, work));

  auto mismatchedContext = reservation;
  ++mismatchedContext.targetIdentity.executionContext.contextGeneration;
  EXPECT_FALSE(pool.Commit(mismatchedContext, work));

  auto sameGenerationDifferentContext = reservation;
  sameGenerationDifferentContext.targetIdentity.executionContext.backendType =
      GraphicsBackendType::VULKAN;
  EXPECT_FALSE(pool.Commit(sameGenerationDifferentContext, work));

  EXPECT_TRUE(pool.Commit(reservation, work));
}

TEST_F(IsolatedTargetPoolTest, ExactTargetWaitsForBothProducerAndPresentationCompletion)
{
  CLibplaceboIsolatedTargetPool pool{1};
  const RendererSlotHandle slot{0, 11};
  const auto presentation = Presentation(1);
  const auto reservation = pool.Reserve(slot, presentation, {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const auto work = Work(slot, 101);
  Issue(*reservation.target, work, presentation, 201);
  ASSERT_TRUE(pool.Commit(reservation, work));

  const auto content = reservation.target->CurrentContent()->identity;
  const RendererPresentationUseIdentity use{presentation, work, content,
                                             reservation.target->Descriptor().identity, Context(), 301};
  ASSERT_EQ(reservation.target->ReservePresentationUse(use), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(reservation.target->SubmitPresentationUse(use, true),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.MarkPresentationUse(work);
  pool.RequestRelease(slot);

  pool.Reclaim(Context());
  ASSERT_EQ(pool.Find(work), reservation.target);

  ASSERT_EQ(reservation.target->ReconcileWork({Context(), work, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  ASSERT_EQ(pool.Find(work), reservation.target);

  ASSERT_EQ(reservation.target->ReconcilePresentationUse(
                {Context(), use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(work), nullptr);

  const auto next = pool.Reserve({0, 12}, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(next.IsAccepted());
  EXPECT_EQ(next.targetIdentity, reservation.targetIdentity);
  EXPECT_EQ(pool.Find(work), nullptr);
}

TEST_F(IsolatedTargetPoolTest, PreparationReadRetainsExactTargetUntilConsumerCompletion)
{
  CLibplaceboIsolatedTargetPool pool{1};
  const RendererSlotHandle slot{0, 31};
  const auto source = Presentation(31);
  const auto reservation = pool.Reserve(slot, source, {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());
  const auto work = Work(slot, 301);
  Issue(*reservation.target, work, source, 401);
  ASSERT_TRUE(pool.Commit(reservation, work));
  const auto content = reservation.target->CurrentContent()->identity;

  LibplaceboTargetPreparationReadLease incompleteRead;
  EXPECT_EQ(reservation.target->ReservePreparationRead(source, TicketIdentity(31), work, content,
                                                       Context(), incompleteRead),
            LibplaceboRenderTargetStatus::STALE_CONTENT)
      << "producer completion is required before a preparation read";
  EXPECT_FALSE(incompleteRead.IsValid());
  ASSERT_EQ(reservation.target->ReconcileWork({Context(), work, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);

  // This exact queued-source read does not mark the content CURRENT or enter
  // the presentation-reserved lifecycle.
  LibplaceboTargetPreparationReadLease read;
  EXPECT_EQ(reservation.target->ReservePreparationRead(source, {}, work, content, Context(), read),
            LibplaceboRenderTargetStatus::STALE_CONTEXT)
      << "a source without authentic work-ticket identity cannot lease completed T";
  ASSERT_EQ(reservation.target->ReservePreparationRead(source, TicketIdentity(31), work, content,
                                                       Context(), read),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(read.IsValid());
  const auto use = read.Identity();
  ASSERT_TRUE(use.IsValid());
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 1U);
  EXPECT_EQ(reservation.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::PRESENTABLE);

  // A provisional read can be canceled exactly before submission.
  auto stale = use;
  ++stale.useGeneration;
  EXPECT_EQ(reservation.target->CancelPreparationRead(stale),
            LibplaceboRenderTargetStatus::STALE_CONTENT);
  ASSERT_TRUE(read.Cancel());
  EXPECT_EQ(reservation.target->PreparationReadUseCount(), 0U);

  LibplaceboTargetPreparationReadLease submitted;
  ASSERT_EQ(reservation.target->ReservePreparationRead(source, TicketIdentity(31), work, content,
                                                       Context(), submitted),
            LibplaceboRenderTargetStatus::SUCCESS);
  const auto submittedUse = submitted.Identity();
  ASSERT_TRUE(submitted.MarkSubmitted());
  EXPECT_FALSE(submitted.IsValid());
  EXPECT_EQ(reservation.target->SubmitPreparationRead(submittedUse, true),
            LibplaceboRenderTargetStatus::INVALID_STATE);

  // Supersession/retirement requests cannot release the allocation while the
  // accepted or uncertain preparation consumer is still outstanding.
  pool.RequestRelease(slot);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(work), reservation.target);
  EXPECT_EQ(reservation.target->OutstandingUseCount(), 1U);
  EXPECT_EQ(reservation.target->ReconcilePreparationRead(submittedUse,
                                                        RendererCompletionState::PENDING),
            LibplaceboRenderTargetStatus::PENDING_BORROW);
  EXPECT_EQ(reservation.target->ReconcilePreparationRead(submittedUse,
                                                        RendererCompletionState::FAILED),
            LibplaceboRenderTargetStatus::BACKEND_OR_DEVICE_LOST);
  EXPECT_EQ(pool.Find(work), reservation.target);

  // Later exact completion resolves containment and is the only event that
  // allows ordinary target-pool reclamation.
  ASSERT_EQ(reservation.target->ReconcilePreparationRead(submittedUse,
                                                         RendererCompletionState::COMPLETE),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(reservation.target->ReconcilePreparationRead(submittedUse,
                                                        RendererCompletionState::COMPLETE),
            LibplaceboRenderTargetStatus::STALE_CONTENT);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(work), nullptr);
}


TEST_F(IsolatedTargetPoolTest, ExactCommittedTargetCanBeFoundForRepeat)
{
  CLibplaceboIsolatedTargetPool pool{1};
  const RendererSlotHandle slot{0, 11};
  const auto presentation = Presentation(1);

  const auto reservation =
      pool.Reserve(slot, presentation, {},
                   [this] { return CreateTarget(); });
  ASSERT_TRUE(reservation.IsAccepted());

  const auto work = Work(slot, 101);
  ASSERT_TRUE(work.resource.primaryHandle);

  Issue(*reservation.target, work, presentation, 201);
  ASSERT_TRUE(pool.Commit(reservation, work));

  const auto repeat =
      pool.FindRepeatable(slot,
                          *work.resource.primaryHandle,
                          presentation,
                          work.fieldRealization);

  ASSERT_TRUE(repeat);
  EXPECT_TRUE(repeat->IsValid());
  EXPECT_EQ(repeat->target, reservation.target);
  EXPECT_EQ(repeat->work, work);
  EXPECT_EQ(repeat->targetIdentity, reservation.targetIdentity);

  auto differentFrame = *work.resource.primaryHandle;
  ++differentFrame.generation;

  EXPECT_FALSE(
      pool.FindRepeatable(slot,
                          differentFrame,
                          presentation,
                          work.fieldRealization));
}

TEST_F(IsolatedTargetPoolTest,
       SamePresentationOnDifferentRendererSlotIsNotRepeatable)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const auto presentation = Presentation(1);

  const RendererSlotHandle firstSlot{0, 11};
  const auto first =
      pool.Reserve(firstSlot, presentation, {},
                   [this] { return CreateTarget(); });

  ASSERT_TRUE(first.IsAccepted());

  const auto firstWork = Work(firstSlot, 101);
  ASSERT_TRUE(firstWork.resource.primaryHandle);

  Issue(*first.target, firstWork, presentation, 201);
  ASSERT_TRUE(pool.Commit(first, firstWork));

  const RendererSlotHandle secondSlot{1, 12};
  const auto secondWork = Work(secondSlot, 102);
  ASSERT_TRUE(secondWork.resource.primaryHandle);

  // Runtime seek regression:
  // same VideoPictureIdentity does not grant a different slot/frame
  // permission to reuse the first producer target.
  EXPECT_FALSE(
      pool.FindRepeatable(secondSlot,
                          *secondWork.resource.primaryHandle,
                          presentation,
                          secondWork.fieldRealization));

  const auto second =
      pool.Reserve(secondSlot, presentation, {},
                   [this] { return CreateTarget(); });

  ASSERT_TRUE(second.IsAccepted());

  EXPECT_NE(second.target, first.target);
  EXPECT_NE(second.targetIdentity, first.targetIdentity);

  Issue(*second.target, secondWork, presentation, 202);
  ASSERT_TRUE(pool.Commit(second, secondWork));

  EXPECT_EQ(pool.Find(firstWork), first.target);
  EXPECT_EQ(pool.Find(secondWork), second.target);
}

TEST_F(IsolatedTargetPoolTest, ReleaseRequestedTargetIsNeverRepeatable)
{
  CLibplaceboIsolatedTargetPool pool{1};

  const RendererSlotHandle slot{0, 11};
  const auto presentation = Presentation(1);

  const auto reservation =
      pool.Reserve(slot, presentation, {},
                   [this] { return CreateTarget(); });

  ASSERT_TRUE(reservation.IsAccepted());

  const auto work = Work(slot, 101);
  ASSERT_TRUE(work.resource.primaryHandle);

  Issue(*reservation.target, work, presentation, 201);
  ASSERT_TRUE(pool.Commit(reservation, work));

  ASSERT_TRUE(
      pool.FindRepeatable(slot,
                          *work.resource.primaryHandle,
                          presentation,
                          work.fieldRealization));

  pool.RequestRelease(slot);

  EXPECT_FALSE(
      pool.FindRepeatable(slot,
                          *work.resource.primaryHandle,
                          presentation,
                          work.fieldRealization));
}

TEST_F(IsolatedTargetPoolTest, StableTargetRequiresExactRetirementBeforeRecycling)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const RendererSlotHandle firstSlot{0, 11};
  const auto first = pool.Reserve(firstSlot, Presentation(1), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(first.IsAccepted());
  const auto firstWork = Work(firstSlot, 101);
  Issue(*first.target, firstWork, Presentation(1), 201);
  ASSERT_TRUE(pool.Commit(first, firstWork));
  ASSERT_TRUE(pool.PromoteStable(firstWork));
  pool.RequestRelease(firstSlot); // source slot retirement alone is not target retirement.

  const RendererSlotHandle secondSlot{1, 12};
  const auto second =
      pool.Reserve(secondSlot, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_NE(first.targetIdentity, second.targetIdentity);

  const auto firstContent = first.target->CurrentContent()->identity;
  const RendererPresentationUseIdentity firstUse{Presentation(1), firstWork, firstContent,
                                                  first.target->Descriptor().identity, Context(), 301};
  ASSERT_EQ(first.target->ReservePresentationUse(firstUse), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(first.target->SubmitPresentationUse(firstUse, true),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.MarkPresentationUse(firstWork);
  ASSERT_EQ(first.target->ReconcileWork({Context(), firstWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(firstWork), first.target);

  const auto secondWork = Work(secondSlot, 102);
  Issue(*second.target, secondWork, Presentation(2), 202);
  ASSERT_TRUE(pool.Commit(second, secondWork));
  ASSERT_TRUE(pool.PromoteStable(secondWork, StableTargetPromotionPolicy::RETAIN_PREVIOUS));
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(firstWork), first.target);

  ASSERT_EQ(first.target->ReconcilePresentationUse(
                {Context(), firstUse, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(firstWork), first.target);
  pool.InvalidateStable(firstWork);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(firstWork), nullptr);
  EXPECT_EQ(pool.Find(secondWork), second.target);
}

TEST_F(IsolatedTargetPoolTest, DefaultPromotionReplacesPreviousStableTarget)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const RendererSlotHandle firstSlot{0, 21};
  const RendererSlotHandle secondSlot{1, 22};
  const auto first = pool.Reserve(firstSlot, Presentation(11), {},
                                  [this] { return CreateTarget(); });
  ASSERT_TRUE(first.IsAccepted());
  const auto firstWork = Work(firstSlot, 111);
  Issue(*first.target, firstWork, Presentation(11), 211);
  ASSERT_TRUE(pool.Commit(first, firstWork));
  ASSERT_EQ(first.target->ReconcileWork({Context(), firstWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(pool.PromoteStable(firstWork));

  const auto second = pool.Reserve(secondSlot, Presentation(12), {},
                                   [this] { return CreateTarget(); });
  ASSERT_TRUE(second.IsAccepted());
  const auto secondWork = Work(secondSlot, 112);
  Issue(*second.target, secondWork, Presentation(12), 212);
  ASSERT_TRUE(pool.Commit(second, secondWork));
  ASSERT_EQ(second.target->ReconcileWork({Context(), secondWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(pool.PromoteStable(secondWork));
  pool.Reclaim(Context());

  EXPECT_EQ(pool.Find(firstWork), nullptr);
  EXPECT_EQ(pool.Find(secondWork), second.target);
}

TEST_F(IsolatedTargetPoolTest, StaleWorkCannotFreeAReusedTarget)
{
  CLibplaceboIsolatedTargetPool pool{1};
  const RendererSlotHandle oldSlot{0, 11};
  const auto oldReservation =
      pool.Reserve(oldSlot, Presentation(1), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(oldReservation.IsAccepted());
  const auto oldWork = Work(oldSlot, 101);
  Issue(*oldReservation.target, oldWork, Presentation(1), 201);
  ASSERT_TRUE(pool.Commit(oldReservation, oldWork));
  ASSERT_EQ(oldReservation.target->ReconcileWork({Context(), oldWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.RequestRelease(oldSlot);
  pool.Reclaim(Context());

  const RendererSlotHandle newSlot{0, 12};
  const auto next = pool.Reserve(newSlot, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(next.IsAccepted());
  const auto newWork = Work(newSlot, 102);
  Issue(*next.target, newWork, Presentation(2), 202);
  ASSERT_TRUE(pool.Commit(next, newWork));

  EXPECT_EQ(pool.Find(oldWork), nullptr);
  EXPECT_EQ(pool.Find(newWork), next.target);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(newWork), next.target);
}

TEST_F(IsolatedTargetPoolTest, CancelledReservationCannotDisturbAnotherLiveWork)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const RendererSlotHandle liveSlot{0, 11};
  const auto live = pool.Reserve(liveSlot, Presentation(1), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(live.IsAccepted());
  const auto liveWork = Work(liveSlot, 101);
  Issue(*live.target, liveWork, Presentation(1), 201);
  ASSERT_TRUE(pool.Commit(live, liveWork));

  const auto cancelled =
      pool.Reserve({1, 12}, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(cancelled.IsAccepted());
  pool.Cancel(cancelled);

  EXPECT_EQ(pool.Find(liveWork), live.target);
  const auto replacement =
      pool.Reserve({1, 13}, Presentation(3), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(replacement.IsAccepted());
  EXPECT_EQ(replacement.targetIdentity, cancelled.targetIdentity);
  EXPECT_EQ(pool.Find(liveWork), live.target);
}

TEST_F(IsolatedTargetPoolTest, ReleaseAllWaitsForEveryExactWorkBeforeTargetRetirement)
{
  CLibplaceboIsolatedTargetPool pool{2};
  const RendererSlotHandle firstSlot{0, 11};
  const RendererSlotHandle secondSlot{1, 12};
  const auto first = pool.Reserve(firstSlot, Presentation(1), {}, [this] { return CreateTarget(); });
  const auto second = pool.Reserve(secondSlot, Presentation(2), {}, [this] { return CreateTarget(); });
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());
  const auto firstWork = Work(firstSlot, 101);
  const auto secondWork = Work(secondSlot, 102);
  Issue(*first.target, firstWork, Presentation(1), 201);
  Issue(*second.target, secondWork, Presentation(2), 202);
  ASSERT_TRUE(pool.Commit(first, firstWork));
  ASSERT_TRUE(pool.Commit(second, secondWork));

  pool.RequestReleaseAll();
  EXPECT_TRUE(pool.HasUnresolved());
  EXPECT_FALSE(pool.RetireAll([this](LibplaceboRenderTargetResource& target)
                               { return provider.Retire(target, Backend()); }));

  ASSERT_EQ(first.target->ReconcileWork({Context(), firstWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  EXPECT_EQ(pool.Find(firstWork), nullptr);
  EXPECT_EQ(pool.Find(secondWork), second.target);

  ASSERT_EQ(second.target->ReconcileWork({Context(), secondWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  EXPECT_FALSE(pool.HasUnresolved());
  EXPECT_TRUE(pool.RetireAll([this](LibplaceboRenderTargetResource& target)
                              { return provider.Retire(target, Backend()); }));
}

TEST_F(IsolatedTargetPoolTest, StandaloneSuccessorRetiresOnlyExactPredecessorAfterBothCompletions)
{
  using namespace KODI::VIDEO;
  const auto identity = [](uint64_t drawable)
  {
    return *BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{7},
        KODI::WINDOWING::PresentationDrawableGeneration{drawable},
        {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
         OutputColorRange::FULL, OutputEncoding::SDR_BT709},
        {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
         PresentationTargetAlphaRequirement::UNKNOWN});
  };
  PresentationTargetCoordinator coordinator;
  CStandalonePresentationRealizations owner;
  CLibplaceboIsolatedTargetPool pool{2};
  const auto aId = identity(1);
  const auto aGen = coordinator.BeginPreparing(aId);
  ASSERT_TRUE(aGen);
  const PresentationTargetUseCorrelation a{*aGen, aId};
  owner.Bind({*aGen, aId, {Context(), 123}}, coordinator.Snapshot());
  ASSERT_EQ(coordinator.Activate(*aGen), PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_TRUE(owner.Admit(a, coordinator.Snapshot()));
  const RendererSlotHandle aSlot{0, 11};
  const auto aWork = Work(aSlot, 101);
  const auto aReservation = pool.Reserve(aSlot, Presentation(1), {},
                                         [this] { return CreateTarget(); }, a);
  ASSERT_TRUE(aReservation.IsAccepted());
  Issue(*aReservation.target, aWork, Presentation(1), 201);
  ASSERT_TRUE(pool.Commit(aReservation, aWork));
  ASSERT_TRUE(pool.PromoteStable(aWork));
  const auto content = aReservation.target->CurrentContent()->identity;
  const RendererPresentationUseIdentity use{Presentation(1), aWork, content,
                                             aReservation.targetIdentity, Context(), 301};
  ASSERT_EQ(aReservation.target->ReservePresentationUse(use), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(aReservation.target->SubmitPresentationUse(use, true),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.MarkPresentationUse(aWork);

  const auto bId = identity(2);
  const auto bGen = coordinator.BeginPreparing(bId);
  ASSERT_TRUE(bGen);
  const PresentationTargetUseCorrelation b{*bGen, bId};
  owner.Bind({*bGen, bId, {Context(), 123}}, coordinator.Snapshot());
  EXPECT_FALSE(owner.Admit(b, coordinator.Snapshot()));
  ASSERT_EQ(coordinator.ActivateSuccessor(
                {*bGen, bId, PresentationTargetReadiness::READY,
                 PresentationTargetReadiness::READY, PresentationTargetReadiness::READY}, *aGen),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_TRUE(owner.Admit(b, coordinator.Snapshot()));
  const RendererSlotHandle bSlot{1, 12};
  const auto bWork = Work(bSlot, 102);
  const auto bReservation = pool.Reserve(bSlot, Presentation(2), {},
                                         [this] { return CreateTarget(); }, b);
  ASSERT_TRUE(bReservation.IsAccepted());
  Issue(*bReservation.target, bWork, Presentation(2), 202);
  ASSERT_TRUE(pool.Commit(bReservation, bWork));

  using Request = PresentationTargetRealizationRetirementRequestResult;
  EXPECT_EQ(owner.Request(b, coordinator.Snapshot()), Request::STALE_TARGET);
  EXPECT_EQ(owner.Request({*aGen, bId}, coordinator.Snapshot()), Request::STALE_TARGET);
  EXPECT_EQ(owner.Request(a, coordinator.Snapshot()), Request::REQUESTED);
  EXPECT_EQ(owner.Request(a, coordinator.Snapshot()), Request::ALREADY_REQUESTED);
  pool.RequestReleaseForTarget(a);
  owner.ObserveDrained(a, pool);
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(owner.Observe(a)));
  ASSERT_EQ(aReservation.target->ReconcileWork({Context(), aWork, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  owner.ObserveDrained(a, pool);
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(owner.Observe(a)));
  ASSERT_EQ(aReservation.target->ReconcilePresentationUse(
                {Context(), use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  pool.Reclaim(Context());
  owner.ObserveDrained(a, pool);
  EXPECT_TRUE(QualifyPresentationTargetRealizationRetirement(owner.Observe(a)));
  EXPECT_EQ(pool.Find(aWork), nullptr);
  EXPECT_EQ(pool.Find(bWork), bReservation.target);
  EXPECT_TRUE(pool.MatchesTargetUse(bWork, b));
  EXPECT_FALSE(pool.MatchesTargetUse(bWork, a));
  EXPECT_TRUE(owner.Admit(b, coordinator.Snapshot()));
  EXPECT_FALSE(owner.Admit(a, coordinator.Snapshot()));
  EXPECT_TRUE(QualifyPresentationTargetRealizationRetirement(owner.Observe(a)));
}
