/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ImageDescriptionPreparationOwner.h"

#include <gtest/gtest.h>

#include <deque>
#include <memory>
#include <utility>

using namespace KODI::VIDEO;
using namespace KODI::WINDOWING::WAYLAND;

namespace
{
class CFakeOwnerExecutor final : public IWaylandImageDescriptionOwnerExecutor
{
public:
  WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      WaylandImageDescriptionOwnerTask task) override
  {
    if (result != WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return result;
    tasks.emplace_back(std::move(task));
    return result;
  }

  void ExecuteAll()
  {
    while (!tasks.empty())
    {
      auto task = std::move(tasks.front());
      tasks.pop_front();
      task.execute();
    }
  }

  WaylandImageDescriptionOwnerTaskEnqueueResult result{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED};
  std::deque<WaylandImageDescriptionOwnerTask> tasks;
};

class CFakeResource final : public IWaylandImageDescriptionPreparationResource
{
public:
  void ArmCallbacks() override { ++armCount; }
  bool AttachOnOwnerThread() override { return false; }
  bool RestoreOnOwnerThread() override { return false; }
  void DestroyOnOwnerThread() override { ++destroyCount; }
  bool ReleaseAfterTerminalFailure() override { return false; }

  unsigned int armCount{0};
  unsigned int destroyCount{0};
};

class CFakeBackend final : public IWaylandImageDescriptionPreparationBackend
{
public:
  std::shared_ptr<IWaylandImageDescriptionPreparationResource> Create(
      const WaylandImageDescriptionPreparationSnapshot&,
      const CWaylandImageDescriptionPreparationCallback&) override
  {
    resource = std::make_shared<CFakeResource>();
    return resource;
  }

  std::shared_ptr<CFakeResource> resource;
};

WaylandImageDescriptionPreparationRequest Request(
    const WaylandImageDescriptionPreparationOwnerSnapshot& owner)
{
  WaylandImageDescriptionPreparationRequest request;
  request.bindingGeneration = owner.bindingGeneration;
  request.surfaceLifetimeToken = owner.surfaceLifetimeToken;
  request.outputCommandMailboxGeneration = 2;
  request.transitionGeneration = 3;
  request.rendererGeneration = 4;
  request.displayGeneration = 5;
  request.settingsGeneration = 6;
  request.revocationGeneration = owner.revocationGeneration;
  request.parameters.encoding = OutputSurfaceEncoding::SDR;
  request.parameters.primaries = OutputColorPrimaries::BT709;
  request.parameters.transfer = OutputColorTransfer::SDR;
  request.parameters.range = OutputColorRange::FULL;
  request.qualification = {7, 8};
  return request;
}

VideoAuthorityDeferredTargetRequest SurfaceReplacement()
{
  return {VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER,
          {VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT,
           VideoAuthorityRevocationScope::PLATFORM_PREPARATION}};
}

std::shared_ptr<CWaylandImageDescriptionPreparation> CreatePreparation(
    CWaylandImageDescriptionPreparationOwner& owner,
    CFakeBackend& backend,
    const std::shared_ptr<CFakeOwnerExecutor>& executor)
{
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto result = factory.Create(Request(owner.GetSnapshot()));
  EXPECT_TRUE(result.IsCreated());
  executor->ExecuteAll();
  return result.preparation;
}
} // namespace

TEST(TestWaylandImageDescriptionPreparationOwner, IsProductionPreparingResourceTarget)
{
  CWaylandImageDescriptionPreparationOwner owner(41);
  EXPECT_EQ(owner.GetTarget(), VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER);
  EXPECT_EQ(owner.GetBindingKind(), VideoAuthorityDeferredBindingKind::PRODUCTION);
  EXPECT_EQ(owner.GetSnapshot().ownerIdentity, 41U);
}

TEST(TestWaylandImageDescriptionPreparationOwner, DefaultOwnerIdentityIsNonzeroAndUnique)
{
  CWaylandImageDescriptionPreparationOwner first;
  CWaylandImageDescriptionPreparationOwner second;
  EXPECT_NE(first.GetSnapshot().ownerIdentity, 0U);
  EXPECT_NE(second.GetSnapshot().ownerIdentity, 0U);
  EXPECT_NE(first.GetSnapshot().ownerIdentity, second.GetSnapshot().ownerIdentity);
}

TEST(TestWaylandImageDescriptionPreparationOwner, SurfaceLifetimeIsMonotonicAndNonzero)
{
  CWaylandImageDescriptionPreparationOwner owner;
  EXPECT_TRUE(owner.SetBindingGeneration(11));

  const uint64_t first = owner.BeginSurfaceLifetime();
  ASSERT_NE(first, 0U);
  EXPECT_EQ(owner.BeginSurfaceLifetime(), first);

  EXPECT_TRUE(owner.EndSurfaceLifetime());
  const uint64_t second = owner.BeginSurfaceLifetime();
  EXPECT_GT(second, first);
  EXPECT_EQ(owner.GetSnapshot().surfaceLifetimeToken, second);
}

TEST(TestWaylandImageDescriptionPreparationOwner, ExactRequestValidationUsesIndependentAuthorities)
{
  CWaylandImageDescriptionPreparationOwner owner;
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  auto request = Request(owner.GetSnapshot());
  EXPECT_TRUE(owner.ValidateRequest(request));

  ++request.bindingGeneration;
  EXPECT_FALSE(owner.ValidateRequest(request));
  request = Request(owner.GetSnapshot());
  ++request.surfaceLifetimeToken;
  EXPECT_FALSE(owner.ValidateRequest(request));
  request = Request(owner.GetSnapshot());
  ++request.revocationGeneration;
  EXPECT_FALSE(owner.ValidateRequest(request));
}

TEST(TestWaylandImageDescriptionPreparationOwner, RevocationReportsPendingThenExactCompletion)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(51);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(preparation);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));

  const auto pending = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(pending.outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  ASSERT_TRUE(pending.cleanup);
  EXPECT_EQ(pending.cleanup->state, VideoAuthorityCleanupState::PENDING);
  EXPECT_EQ(pending.cleanup->identity->ownerIdentity, 51U);
  EXPECT_EQ(pending.cleanup->identity->resourceGeneration,
            preparation->GetSnapshot().preparedResourceGeneration);

  executor->ExecuteAll();
  EXPECT_EQ(backend.resource->destroyCount, 1U);

  const auto complete = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(complete.outcome, VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
  ASSERT_TRUE(complete.cleanup);
  EXPECT_EQ(complete.cleanup->state, VideoAuthorityCleanupState::COMPLETE);
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration, 0U);
}

TEST(TestWaylandImageDescriptionPreparationOwner, AdmissionClosedCleanupFailureRemainsVisible)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(61);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));
  executor->result = WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED;

  const auto result = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::FAILED);
  EXPECT_EQ(result.failureReason, VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED);
  ASSERT_TRUE(result.cleanup);
  EXPECT_EQ(result.cleanup->state, VideoAuthorityCleanupState::PENDING);
  EXPECT_FALSE(preparation->GetPhysicalCompletionRecord()->GetSnapshot().complete);
}

TEST(TestWaylandImageDescriptionPreparationOwner, PreCloseWaitRequiresPhysicalCompletion)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(71);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));

  EXPECT_FALSE(owner.PrepareForOwnerAdmissionClose(std::chrono::milliseconds{0}));
  executor->ExecuteAll();
  EXPECT_TRUE(owner.PrepareForOwnerAdmissionClose(std::chrono::milliseconds{0}));
  EXPECT_TRUE(owner.GetSnapshot().shutdownComplete);
  EXPECT_EQ(backend.resource->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationOwner,
     BindingChangeKeepsRejectedCleanupVisibleAndRetryable)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(81);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));
  const uint64_t preparedGeneration =
      preparation->GetSnapshot().preparedResourceGeneration;

  executor->result = WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED;
  EXPECT_FALSE(owner.SetBindingGeneration(12));

  auto snapshot = owner.GetSnapshot();
  EXPECT_EQ(snapshot.bindingGeneration, 12U);
  EXPECT_EQ(snapshot.preparedResourceGeneration, preparedGeneration);
  EXPECT_FALSE(preparation->GetPhysicalCompletionRecord()->GetSnapshot().complete);

  const auto failed = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(failed.outcome, VideoAuthorityTargetOutcome::FAILED);
  ASSERT_TRUE(failed.cleanup);
  EXPECT_EQ(failed.cleanup->state, VideoAuthorityCleanupState::PENDING);
  ASSERT_TRUE(failed.cleanup->identity);
  EXPECT_EQ(failed.cleanup->identity->resourceGeneration, preparedGeneration);

  executor->result = WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  const auto pending = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(pending.outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  executor->ExecuteAll();

  const auto complete = owner.Revoke(SurfaceReplacement());
  EXPECT_EQ(complete.outcome, VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration, 0U);
}

TEST(TestWaylandImageDescriptionPreparationOwner,
     ExactPreCloseCanReopenForANewerSurfaceLifetime)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(91);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  const uint64_t firstSurface = owner.BeginSurfaceLifetime();
  ASSERT_NE(firstSurface, 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));

  EXPECT_FALSE(owner.PrepareForOwnerAdmissionClose(std::chrono::milliseconds{0}));
  EXPECT_FALSE(owner.ResumeAfterOwnerAdmissionOpen());

  executor->ExecuteAll();
  EXPECT_TRUE(owner.PrepareForOwnerAdmissionClose(std::chrono::milliseconds{0}));
  EXPECT_TRUE(owner.GetSnapshot().shutdownComplete);
  EXPECT_TRUE(owner.ResumeAfterOwnerAdmissionOpen());

  const uint64_t secondSurface = owner.BeginSurfaceLifetime();
  EXPECT_GT(secondSurface, firstSurface);
  EXPECT_FALSE(owner.GetSnapshot().shutdownComplete);
}
