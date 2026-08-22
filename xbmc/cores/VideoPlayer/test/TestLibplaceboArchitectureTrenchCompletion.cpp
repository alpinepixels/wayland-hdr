/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboDiagnostics.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboPresenter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderOperation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.h"

#include <optional>
#include <type_traits>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{

GraphicsExecutionContextIdentity Context(uint64_t generation = 19)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}

VideoPictureIdentity PresentationIdentity()
{
  return {3, 7, 11};
}

RenderFrameHandle PrimaryHandle()
{
  return {4, 23};
}

PresentationResourceSet Resources()
{
  return PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
}

RendererWorkIdentity Work(const RendererSlotHandle& slot,
                          const PresentationResourceLease& resource,
                          uint64_t generation)
{
  return {slot, resource, generation};
}

RendererCompletionToken Completion(
    const RendererWorkIdentity& work,
    RendererCompletionState state = RendererCompletionState::COMPLETE,
    uint64_t contextGeneration = 19)
{
  return {Context(contextGeneration), work, state};
}

LibplaceboImportedResourceBundle Imported(const PresentationResourceLease& resource)
{
  return {resource,
          Context(),
          LibplaceboFrameImporterKind::SOFTWARE,
          {{0, 1920, 1080}},
          LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED};
}

LibplaceboBackendSnapshot ReadySnapshot()
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(uintptr_t{2}),
          Context(),
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 19}};
}

LibplaceboExecutionDomain ExecutionDomain(uint64_t generation = 19)
{
  return {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation};
}

pl_renderer g_renderer{reinterpret_cast<pl_renderer>(uintptr_t{3})};

pl_renderer CreateRenderer(pl_log, pl_gpu)
{
  return g_renderer;
}

void DestroyRenderer(pl_renderer* renderer)
{
  *renderer = nullptr;
}

class CTestPresenter final : public ILibplaceboPresenter
{
public:
  [[nodiscard]] LibplaceboPresentationResult Present(
      const LibplaceboPresentationRequest& request) override
  {
    return {request.work, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }
};
} // namespace

TEST(LibplaceboArchitectureTrenchCompletionTest, WorkIdentitySeparatesWorkFromSlotAndResource)
{
  const RendererSlotHandle slot{2, 5};
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto first = Work(slot, resource, 17);
  const auto second = Work(slot, resource, 19);

  EXPECT_TRUE(first.IsValid());
  EXPECT_NE(first, second);
  EXPECT_EQ(first.slot, second.slot);
  EXPECT_EQ(first.resource, second.resource);
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     RetiringResourceWaitsForEveryExactOutstandingWorkUnit)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  const auto workA = Work(reservation.handle, resources.primary, 17);
  const auto workB = Work(reservation.handle, resources.primary, 19);
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(workA, Context()),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(workB, Context()),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);

  EXPECT_EQ(slots.ReconcileWorkCompletion(Completion(workA)),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(reservation.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_EQ(snapshot->resourceStates.front().outstandingWork.size(), 2U);
  EXPECT_EQ(snapshot->resourceStates.front().outstandingWork[0].state,
            RendererCompletionState::COMPLETE);
  EXPECT_EQ(snapshot->resourceStates.front().outstandingWork[1].state,
            RendererCompletionState::PENDING);

  EXPECT_EQ(slots.ReconcileWorkCompletion(Completion(workB)),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(reservation.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(reservation.handle).has_value());
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     StaleWorkSlotResourceAndContextCannotReconcileNewerOwnership)
{
  CLibplaceboRendererSlots slots(1);
  const auto firstResources = Resources();
  const auto first = slots.ReserveCurrentExecution(firstResources, Context());
  ASSERT_TRUE(first.IsAccepted());
  const auto oldWork = Work(first.handle, firstResources.primary, 17);
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(oldWork, Context()),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(
      slots.ReconcileWorkCompletion(Completion(Work(first.handle, firstResources.primary, 18))),
      RendererWorkTransitionStatus::STALE_WORK);
  EXPECT_EQ(
      slots.ReconcileWorkCompletion(Completion(Work(first.handle,
                                                    {PresentationResourceRole::ALPHA, std::nullopt,
                                                     PresentationResourceLeaseIdentity{101, 29}},
                                                    17))),
      RendererWorkTransitionStatus::STALE_RESOURCE);
  EXPECT_EQ(
      slots.ReconcileWorkCompletion(Completion(oldWork, RendererCompletionState::COMPLETE, 20)),
      RendererWorkTransitionStatus::STALE_CONTEXT);

  ASSERT_EQ(slots.Retire(first.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.ReconcileWorkCompletion(Completion(oldWork)),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(first.handle, firstResources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);

  const auto current = slots.ReserveCurrentExecution(Resources(), Context());
  ASSERT_TRUE(current.IsAccepted());
  EXPECT_EQ(slots.ReconcileWorkCompletion(Completion(oldWork)),
            RendererWorkTransitionStatus::STALE_SLOT);
  EXPECT_TRUE(slots.Snapshot(current.handle).has_value());
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     ShutdownRetainsPendingWorkAndNeverClaimsQuiescencePrematurely)
{
  CLibplaceboRendererSlots slots(1);
  const auto resources = Resources();
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());
  const auto work = Work(reservation.handle, resources.primary, 17);
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(work, Context()),
            RendererWorkTransitionStatus::ACCEPTED);

  EXPECT_EQ(slots.Shutdown(), RendererSlotShutdownStatus::PENDING_COMPLETION);
  const auto pending = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(pending.has_value());
  EXPECT_EQ(pending->state, RendererSlotLifecycleState::RETIRING);
  EXPECT_EQ(slots.ReconcileWorkCompletion(Completion(work)),
            RendererWorkTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(reservation.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.Shutdown(), RendererSlotShutdownStatus::QUIESCENT);
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     TargetGenerationIsIndependentAndStaleTargetIsDistinguishable)
{
  const LibplaceboRenderTargetIdentity first{Context(), 7};
  const LibplaceboRenderTargetIdentity replacement{Context(), 9};
  const LibplaceboRenderTargetIdentity staleContext{Context(20), 7};

  EXPECT_TRUE(first.IsValid());
  EXPECT_NE(first, replacement);
  EXPECT_EQ(first.executionContext, replacement.executionContext);
  EXPECT_NE(first, staleContext);
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     ImportedResourceBundlePreservesOneLeaseAcrossMultipleImagePlanes)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  auto imported = Imported(resource);
  imported.images.push_back({1, 960, 540});

  EXPECT_TRUE(imported.IsStructurallyValid());
  EXPECT_EQ(imported.resource, resource);
  EXPECT_EQ(imported.images.size(), 2U);
  EXPECT_EQ(imported.images[0].planeIndex, 0U);
  EXPECT_EQ(imported.images[1].planeIndex, 1U);
}

TEST(LibplaceboArchitectureTrenchCompletionTest,
     RenderAndPresentationConduitsStayBackendNeutralAndFailClosed)
{
  static_assert(std::is_abstract_v<ILibplaceboPresenter>);

  const RendererSlotHandle slot{2, 5};
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto work = Work(slot, resource, 17);
  KODI::VIDEO::VideoColorRenderRequest color;
  color.identity = PresentationIdentity();
  color.handle = PrimaryHandle();
  color.rendererGeneration = 17;
  color.rendererExecutionGeneration = 19;
  color.displayGeneration = 23;
  color.settingsGeneration = 29;
  const LibplaceboRenderTargetIdentity target{Context(), 7};
  const RenderTargetContentIdentity content{target, work, 23};
  auto imported = Imported(resource);
  const LibplaceboRenderRequest request{PresentationIdentity(), work,  {&imported}, target, content,
                                        ExecutionDomain(),      &color};
  ASSERT_TRUE(request.IsStructurallyValid());

  CLibplaceboRenderCore core{{CreateRenderer, DestroyRenderer}};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));
  const auto result = core.ExecuteRenderRequest(request);
  EXPECT_EQ(result.work, work);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(result.completion.has_value());

  auto staleDomainRequest = request;
  staleDomainRequest.executionDomain = ExecutionDomain(20);
  EXPECT_EQ(core.ExecuteRenderRequest(staleDomainRequest).status,
            LibplaceboOperationStatus::STALE_CONTEXT);

  CTestPresenter presenter;
  const auto present = presenter.Present({work, target, ExecutionDomain()});
  EXPECT_EQ(present.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(present.completion.has_value());
}

TEST(LibplaceboArchitectureTrenchCompletionTest, DiagnosticsCorrelateWorkTargetAndTypedOutcome)
{
  const auto work = Work({2, 5}, PresentationResourceLease::Primary(PrimaryHandle()), 17);
  const LibplaceboRenderTargetIdentity target{Context(), 7};
  LibplaceboRendererDiagnosticSnapshot diagnostic;
  diagnostic.stage = LibplaceboRendererDiagnosticStage::RENDER;
  diagnostic.executionDomain = ExecutionDomain();
  diagnostic.work = work;
  diagnostic.targetIdentity = target;
  diagnostic.operationStatus = LibplaceboOperationStatus::RETRY_LATER;

  ASSERT_TRUE(diagnostic.work.has_value());
  ASSERT_TRUE(diagnostic.targetIdentity.has_value());
  ASSERT_TRUE(diagnostic.operationStatus.has_value());
  EXPECT_EQ(*diagnostic.work, work);
  EXPECT_EQ(*diagnostic.targetIdentity, target);
}
