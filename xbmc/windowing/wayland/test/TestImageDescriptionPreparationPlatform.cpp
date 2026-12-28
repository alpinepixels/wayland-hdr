/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/ImageDescriptionPreparationPlatform.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <utility>
#include <vector>
#include <iostream>

using namespace KODI::VIDEO;
using namespace KODI::WINDOWING::WAYLAND;
using namespace std::chrono_literals;

namespace
{
class CFakeExecutor final : public IWaylandImageDescriptionOwnerExecutor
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
      try
      {
        task.execute();
      }
      catch (...)
      {
        task.reconcile();
      }
      if (task.ownerCompletionWake)
        task.ownerCompletionWake();
    }
  }

  WaylandImageDescriptionOwnerTaskEnqueueResult result{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED};
  std::deque<WaylandImageDescriptionOwnerTask> tasks;
};

class CFakeResource final : public IWaylandImageDescriptionPreparationResource
{
public:
  explicit CFakeResource(CWaylandImageDescriptionPreparationCallback callback)
    : m_callback(std::move(callback))
  {
  }

  void ArmCallbacks() override { ++armCount; }
  bool AttachOnOwnerThread() override
  {
    ++attachCount;
    return false;
  }
  bool RestoreOnOwnerThread() override { return false; }
  void DestroyOnOwnerThread() override { ++destroyCount; }
  bool ReleaseAfterTerminalFailure() override { return terminalRelease; }

  WaylandImageDescriptionCallbackResult Ready() { return m_callback.Ready(); }
  WaylandImageDescriptionCallbackResult Failed(
      WaylandImageDescriptionFailureDisposition disposition =
          WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED)
  {
    return m_callback.Failed(disposition);
  }

  unsigned int armCount{0};
  unsigned int attachCount{0};
  unsigned int destroyCount{0};
  bool terminalRelease{false};

private:
  CWaylandImageDescriptionPreparationCallback m_callback;
};

class CFakeBackend final : public IWaylandImageDescriptionPreparationBackend
{
public:
  std::shared_ptr<IWaylandImageDescriptionPreparationResource> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) override
  {
    snapshots.emplace_back(preparation);
    auto resource = std::make_shared<CFakeResource>(callback);
    resources.emplace_back(resource);
    return resource;
  }

  std::vector<std::shared_ptr<CFakeResource>> resources;
  std::vector<WaylandImageDescriptionPreparationSnapshot> snapshots;
};

class CRecordingCommitter final : public IOutputImageDescriptionPreparationCommitter
{
public:
  OutputImageDescriptionPreparationCommitResult Commit(
      const OutputImageDescriptionPreparationEvent& event,
      const OutputImageDescriptionPreparationPublication& publication) override
  {
    events.push_back(event);
    publications.push_back(publication);
    return forced.value_or(OutputImageDescriptionPreparationCommitResult{
        OutputImageDescriptionPreparationCommitStatus::PUBLISHED,
        {OutputPreparationPublicationStatus::PUBLISHED, 1}});
  }

  std::optional<OutputImageDescriptionPreparationCommitResult> forced;
  std::vector<OutputImageDescriptionPreparationEvent> events;
  std::vector<OutputImageDescriptionPreparationPublication> publications;
};

OutputImageDescriptionPreparationCommand Command(uint64_t requestGeneration = 11)
{
  OutputImageDescriptionPreparationCommand command;
  command.authorization = {OutputAuthorizationOwner::PRESENTATION,
                           {1, 2, 3},
                           {1, 4},
                           5,
                           6,
                           7, std::nullopt};
  command.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  command.desiredOutput.mode = VideoOutputMode::SDR;
  command.parameters = {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                        OutputColorTransfer::SDR, OutputColorRange::FULL, {}};
  command.outputCommandMailboxGeneration = 7;
  command.transitionGeneration = 8;
  command.collectorQualificationGeneration = 9;
  command.qualificationMode =
      OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET;
  command.executionContextGeneration = 10;
  command.requestGeneration = requestGeneration;
  return command;
}

OutputImageDescriptionPreparationCommand HdrCommand(uint64_t requestGeneration = 11)
{
  auto command = Command(requestGeneration);
  command.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  command.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  command.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  command.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  command.parameters = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                        OutputColorTransfer::PQ, OutputColorRange::FULL, {}};
  return command;
}

OutputImageDescriptionPreparationCommand DirectHdrCommand(uint64_t requestGeneration = 11)
{
  auto command = HdrCommand(requestGeneration);
  command.qualificationMode =
      OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL;
  command.executionContextGeneration = 0;
  return command;
}

CurrentOutputAuthorizationCommand CurrentOutputCommand(
    const OutputImageDescriptionPreparationCommand& preparation)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = preparation.authorization;
  command.policy.desiredOutput = preparation.desiredOutput;
  command.policy.rendererGeneration = preparation.authorization.rendererGeneration;
  command.policy.displayGeneration = preparation.authorization.displayGeneration;
  command.policy.settingsGeneration = preparation.authorization.settingsGeneration;
  command.mailboxGeneration = preparation.outputCommandMailboxGeneration;
  command.qualificationGeneration = preparation.transitionGeneration;
  return command;
}

WaylandActivationReceiverQualification Qualification(
    const OutputImageDescriptionPreparationCommand& preparation,
    const WaylandImageDescriptionPreparationOwnerSnapshot& owner,
    uint64_t preparedResourceGeneration)
{
  return {101, 201, owner.surfaceLifetimeToken, 401, owner.bindingGeneration,
          preparation.authorization, preparedResourceGeneration, false};
}

WaylandActivationReceiverLogicalQualification LogicalQualification(
    const WaylandActivationReceiverQualification& qualification,
    const OutputPresentationAuthorization& authorization)
{
  auto result = WaylandActivationReceiverLogicalQualification{
      qualification.surfaceMailboxRequestGeneration,
      qualification.imageDescriptionMailboxRequestGeneration,
      qualification.surfaceLifetimeToken, qualification.outputLifetimeGeneration,
      qualification.bindingGeneration, authorization, false};
  ++result.surfaceMailboxRequestGeneration;
  ++result.imageDescriptionMailboxRequestGeneration;
  return result;
}

WaylandAuthoritativeActiveOutputSnapshot ActiveSnapshot(
    const WaylandActivationReceiverQualification& qualification)
{
  return {MakeWaylandAuthoritativeActiveOutputIdentity(qualification),
          WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
}

struct PlatformFixture
{
  PlatformFixture()
  {
    EXPECT_TRUE(owner->SetBindingGeneration(21));
    EXPECT_NE(owner->BeginSurfaceLifetime(), 0U);
    platform = CWaylandImageDescriptionPreparationPlatform::Create(owner);
    EXPECT_TRUE(platform);
    factory = std::make_unique<CWaylandImageDescriptionPreparationFactory>(
        backend, executor, platform->GetEventDispatcher());
    platform->BindFactory(factory.get());
    platform->SetCommitter(committer);
  }

  ~PlatformFixture()
  {
    platform->UnbindFactory(factory.get());
    factory.reset();
    // Releasing the platform and its logical owner can enqueue physical cleanup.
    // The fake owner thread must execute those obligations before it disappears.
    platform.reset();
    owner.reset();
    executor->ExecuteAll();
    EXPECT_TRUE(executor->tasks.empty());
  }

  std::shared_ptr<CWaylandImageDescriptionPreparationOwner> owner{
      std::make_shared<CWaylandImageDescriptionPreparationOwner>(31)};
  std::shared_ptr<CFakeExecutor> executor{std::make_shared<CFakeExecutor>()};
  CFakeBackend backend;
  std::shared_ptr<CRecordingCommitter> committer{std::make_shared<CRecordingCommitter>()};
  std::shared_ptr<CWaylandImageDescriptionPreparationPlatform> platform;
  std::unique_ptr<CWaylandImageDescriptionPreparationFactory> factory;
};
} // namespace

TEST(TestWaylandImageDescriptionPreparationPlatform,
     ReadyPublishesExactImmutableCommandAndResource)
{
  PlatformFixture fixture;
  const auto command = Command();
  EXPECT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(fixture.committer->events.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(
      fixture.committer->events.front().command, command));
  EXPECT_EQ(fixture.committer->events.front().kind,
            OutputImageDescriptionPreparationEventKind::READY);
  EXPECT_NE(fixture.committer->events.front().preparedResourceGeneration, 0U);
  ASSERT_EQ(fixture.committer->publications.size(), 1U);
  EXPECT_EQ(fixture.committer->publications.front().availability,
            OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(fixture.committer->publications.front().preparedResourceGeneration,
            fixture.committer->events.front().preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     PhysicalCandidateAdmissionReceivesTheExactPendingCommand)
{
  PlatformFixture fixture;
  const auto command = Command(19);
  bool observed{false};
  fixture.platform->SetPhysicalCandidateAdmission(
      [&command, &observed](const OutputImageDescriptionPreparationCommand& candidate)
      {
        observed = HasSameOutputImageDescriptionPreparationCommand(candidate, command);
        return observed;
      });

  EXPECT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  EXPECT_TRUE(observed);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform, ExactDuplicateDoesNotCreateAgain)
{
  PlatformFixture fixture;
  const auto command = Command();
  EXPECT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::DUPLICATE);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     DirectQualificationRejectsProcessedTargetContext)
{
  auto command = DirectHdrCommand();
  EXPECT_TRUE(command.IsValid());
  command.executionContextGeneration = 10;
  EXPECT_FALSE(command.IsValid());

  auto processed = HdrCommand();
  EXPECT_TRUE(processed.IsValid());
  processed.executionContextGeneration = 0;
  EXPECT_FALSE(processed.IsValid());
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     FailedPublicationIsUnsupportedAndCarriesNoResourceAuthority)
{
  PlatformFixture fixture;
  EXPECT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(fixture.backend.resources.front()->Failed(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(fixture.committer->events.size(), 1U);
  EXPECT_EQ(fixture.committer->events.front().kind,
            OutputImageDescriptionPreparationEventKind::FAILED);
  ASSERT_EQ(fixture.committer->publications.size(), 1U);
  EXPECT_EQ(fixture.committer->publications.front().availability,
            OutputPreparationAvailability::UNSUPPORTED);
  EXPECT_EQ(fixture.committer->publications.front().preparedResourceGeneration, 0U);
}


TEST(TestWaylandImageDescriptionPreparationPlatform,
     EquivalentLogicalRequalificationReusesInFlightPhysicalResource)
{
  PlatformFixture fixture;

  const auto first = Command(11);
  auto second = Command(12);

  ++second.authorization.identity.sequence;
  ++second.authorization.handle.generation;
  ++second.transitionGeneration;
  ++second.outputCommandMailboxGeneration;
  // Pure NEWER stays in the same collector lifetime.
  EXPECT_EQ(second.collectorQualificationGeneration,
            first.collectorQualificationGeneration);

  EXPECT_FALSE(HasSameOutputImageDescriptionPreparationCommand(first, second));
  EXPECT_NE(second.outputCommandMailboxGeneration, first.outputCommandMailboxGeneration);
  EXPECT_TRUE(HasSameOutputImageDescriptionPhysicalPreparation(first, second));
  EXPECT_TRUE(HasSameOutputImageDescriptionContract(first.parameters,
                                                    second.parameters));
  EXPECT_EQ(first.desiredOutput.encoding, second.desiredOutput.encoding);
  EXPECT_EQ(first.desiredOutput.mode, second.desiredOutput.mode);
  EXPECT_EQ(first.authorization.rendererGeneration,
            second.authorization.rendererGeneration);
  EXPECT_EQ(first.authorization.displayGeneration,
            second.authorization.displayGeneration);
  EXPECT_EQ(first.authorization.settingsGeneration,
            second.authorization.settingsGeneration);
  EXPECT_EQ(first.executionContextGeneration,
            second.executionContextGeneration);

  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);

  auto resource = fixture.backend.resources.front();
  const auto ownerBefore = fixture.owner->GetSnapshot();
  ASSERT_NE(ownerBefore.preparedResourceGeneration, 0U);

  EXPECT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);

  const auto ownerAfterRequalification = fixture.owner->GetSnapshot();
  EXPECT_EQ(ownerAfterRequalification.preparedResourceGeneration,
            ownerBefore.preparedResourceGeneration);
  EXPECT_EQ(ownerAfterRequalification.revocationGeneration,
            ownerBefore.revocationGeneration);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(resource->destroyCount, 0U);

  EXPECT_EQ(resource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(fixture.committer->events.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(
      fixture.committer->events.front().command, second));
  EXPECT_EQ(fixture.committer->events.front().preparedResourceGeneration,
            ownerBefore.preparedResourceGeneration);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(resource->destroyCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     EquivalentSuccessorReusesCoordinatorOwnedActivePhysicalResource)
{
  PlatformFixture fixture;
  const auto first = DirectHdrCommand(41);
  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.snapshots.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  const uint64_t resource = fixture.backend.snapshots.front().preparedResourceGeneration;
  auto qualification = Qualification(first, fixture.owner->GetSnapshot(), resource);
  ASSERT_TRUE(coordinator.RecordReadyPhysicalPreparation(first, resource));
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(CurrentOutputCommand(first)),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_TRUE(coordinator.QualifyCandidate(qualification, WaylandActivationReceiverStatus::READY));
  WaylandActiveOutputPromotionLease lease;
  ASSERT_EQ(coordinator.ReservePromotion(ActiveSnapshot(qualification), qualification, lease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto transfer = fixture.owner->TransferReadyForPromotion(fixture.backend.snapshots.front());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_TRUE(
      fixture.platform->RecordPromotedPhysicalOwnershipTransfer(fixture.backend.snapshots.front()));
  const auto transferredLiveness = fixture.platform->GetLivenessSnapshot(
      std::chrono::steady_clock::now(), {10ms, 20ms});
  ASSERT_EQ(transferredLiveness.operations.size(), 1U);
  EXPECT_EQ(transferredLiveness.operations.front().state,
            OutputImageDescriptionPreparationLivenessState::PROMOTED);
  EXPECT_EQ(transferredLiveness.operations.front().lastProgressCause,
            OutputImageDescriptionPreparationProgressCause::PHYSICAL_OWNERSHIP_TRANSFERRED);
  EXPECT_FALSE(transferredLiveness.operations.front().outstandingPhysicalWork);
  EXPECT_FALSE(transferredLiveness.operations.front().canStillProgress);
  auto handle = std::move(*transfer.handle);
  ASSERT_EQ(coordinator.PublishProvisional(lease, handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  const auto final = coordinator.QualifyProvisionalPromotion(
      lease, {qualification.surfaceMailboxRequestGeneration,
              qualification.imageDescriptionMailboxRequestGeneration,
              qualification.surfaceLifetimeToken, qualification.outputLifetimeGeneration,
              qualification.bindingGeneration, qualification.authorization, false});
  ASSERT_TRUE(final.IsQualified());
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(qualification), *final.qualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_EQ(fixture.owner->GetSnapshot().preparedResourceGeneration, 0U);

  unsigned int activeRouterCalls{0};
  WaylandActiveOutputEquivalentSuccessorStatus activeResult{
      WaylandActiveOutputEquivalentSuccessorStatus::INVALID};
  fixture.platform->SetActiveEquivalentSuccessorRouter(
      [&coordinator, &qualification, &activeRouterCalls, &activeResult](
          const OutputImageDescriptionPreparationCommand& successor,
          uint64_t preparedResourceGeneration)
      {
        ++activeRouterCalls;
        if (preparedResourceGeneration != qualification.preparedResourceGeneration)
          return WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
        activeResult = coordinator.RequalifyEquivalentActiveSuccessor(
            successor, LogicalQualification(qualification, successor.authorization));
        return activeResult == WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED
                   ? WaylandActiveEquivalentSuccessorRoutingStatus::REQUALIFIED
                   : activeResult == WaylandActiveOutputEquivalentSuccessorStatus::NOT_EQUIVALENT
                         ? WaylandActiveEquivalentSuccessorRoutingStatus::NOT_EQUIVALENT
                         : WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER;
      });

  auto successor = first;
  ++successor.authorization.identity.sequence;
  ++successor.authorization.handle.generation;
  ++successor.outputCommandMailboxGeneration;
  ++successor.transitionGeneration;
  ++successor.collectorQualificationGeneration;
  ++successor.requestGeneration;
  ASSERT_TRUE(HasSameOutputImageDescriptionPhysicalPreparation(first, successor));
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(CurrentOutputCommand(successor)),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(fixture.platform->Submit(successor),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  EXPECT_EQ(activeRouterCalls, 1U);
  EXPECT_EQ(activeResult, WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(fixture.backend.resources.front()->attachCount, 0U);
  EXPECT_EQ(fixture.backend.resources.front()->destroyCount, 0U);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(), resource);
  EXPECT_TRUE(SameActivationAuthorization(coordinator.GetSnapshot()->identity.authorization,
                                          successor.authorization));

  auto changed = successor;
  changed.parameters.range = OutputColorRange::LIMITED;
  ++changed.requestGeneration;
  ASSERT_FALSE(HasSameOutputImageDescriptionPhysicalPreparation(successor, changed));
  EXPECT_EQ(fixture.platform->Submit(changed),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(fixture.backend.resources.size(), 2U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     SupersessionRetiresOldResourceBeforeStartingNewCommand)
{
  PlatformFixture fixture;
  const auto first = Command(11);
  auto second = Command(12);
  second.transitionGeneration = 12;
  // Genuine physical contract change; not merely logical requalification.
  second.parameters.range = OutputColorRange::LIMITED;

  EXPECT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto oldResource = fixture.backend.resources.front();

  EXPECT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER);
  EXPECT_NE(oldResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(oldResource->destroyCount, 1U);

  static_cast<void>(fixture.platform->ProcessEvents(4));
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 2U);
  EXPECT_EQ(fixture.backend.resources.back()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  ASSERT_EQ(fixture.committer->events.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(
      fixture.committer->events.front().command, second));
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     CentralStalenessResultPassesThroughHandoff)
{
  PlatformFixture fixture;
  fixture.committer->forced = OutputImageDescriptionPreparationCommitResult{
      OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION, {}};
  EXPECT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  EXPECT_EQ(fixture.committer->events.size(), 1U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     QueuedReadyAfterBindingRemovalIsRejectedBeforeCentralInvalidation)
{
  PlatformFixture fixture;
  EXPECT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto resource = fixture.backend.resources.front();

  EXPECT_EQ(resource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_TRUE(fixture.owner->ClearBindingGeneration(21));
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  EXPECT_TRUE(fixture.committer->events.empty());

  fixture.executor->ExecuteAll();
  EXPECT_EQ(resource->destroyCount, 1U);
  EXPECT_TRUE(fixture.owner->ReleaseCompletedPreparation());
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     QueuedFailedAfterSurfaceEndIsRejectedBeforeCentralInvalidation)
{
  PlatformFixture fixture;
  EXPECT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto resource = fixture.backend.resources.front();

  EXPECT_EQ(resource->Failed(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_TRUE(fixture.owner->EndSurfaceLifetime());
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  EXPECT_TRUE(fixture.committer->events.empty());

  fixture.executor->ExecuteAll();
  EXPECT_EQ(resource->destroyCount, 1U);
  EXPECT_TRUE(fixture.owner->ReleaseCompletedPreparation());
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     ReconnectRejectsOldQueuedReadyAndWaitsForPhysicalCompletion)
{
  PlatformFixture fixture;
  const auto first = Command(11);
  auto second = Command(12);
  second.transitionGeneration = 12;

  EXPECT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto oldResource = fixture.backend.resources.front();
  EXPECT_EQ(oldResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  EXPECT_TRUE(fixture.owner->ClearBindingGeneration(21));
  fixture.platform->UnbindFactory(fixture.factory.get());
  EXPECT_TRUE(fixture.owner->SetBindingGeneration(22));
  ASSERT_NE(fixture.owner->BeginSurfaceLifetime(), 0U);
  fixture.platform->BindFactory(fixture.factory.get());

  EXPECT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  EXPECT_TRUE(fixture.committer->events.empty());
  EXPECT_EQ(fixture.backend.resources.size(), 1U);

  fixture.executor->ExecuteAll();
  EXPECT_EQ(oldResource->destroyCount, 1U);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 0U);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 2U);

  auto newResource = fixture.backend.resources.back();
  EXPECT_EQ(newResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  ASSERT_EQ(fixture.committer->events.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(
      fixture.committer->events.front().command, second));
  EXPECT_NE(fixture.committer->events.front().preparedResourceGeneration, 0U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     SurfaceRecreationCreatesNewPhysicalResourceForSameMetadata)
{
  PlatformFixture fixture;
  const auto first = Command(11);
  auto second = Command(12);
  second.transitionGeneration = 12;

  EXPECT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto firstResource = fixture.backend.resources.front();
  EXPECT_EQ(firstResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  ASSERT_EQ(fixture.committer->events.size(), 1U);
  const uint64_t firstGeneration =
      fixture.committer->events.front().preparedResourceGeneration;

  EXPECT_TRUE(fixture.owner->EndSurfaceLifetime());
  fixture.executor->ExecuteAll();
  EXPECT_EQ(firstResource->destroyCount, 1U);
  ASSERT_NE(fixture.owner->BeginSurfaceLifetime(), 0U);

  EXPECT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 2U);
  auto secondResource = fixture.backend.resources.back();
  EXPECT_EQ(secondResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(fixture.committer->events.size(), 2U);
  EXPECT_NE(fixture.committer->events.back().preparedResourceGeneration,
            firstGeneration);
  ASSERT_EQ(fixture.committer->publications.size(), 2U);
  EXPECT_EQ(fixture.committer->publications.front().encoding,
            fixture.committer->publications.back().encoding);
  EXPECT_EQ(fixture.committer->publications.front().primaries,
            fixture.committer->publications.back().primaries);
  EXPECT_EQ(fixture.committer->publications.front().transfer,
            fixture.committer->publications.back().transfer);
  EXPECT_EQ(fixture.committer->publications.front().range,
            fixture.committer->publications.back().range);

  std::cout << "PHASE7G_TRACE_PLATFORM_SURFACE_RECREATION"
            << " firstResource=" << firstGeneration
            << " secondResource=" << fixture.committer->events.back().preparedResourceGeneration
            << " oldDestroyCount=" << firstResource->destroyCount
            << " physicalResourceReplaced=true"
            << " metadataEquivalent=true"
            << '\n';
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     MetadataOnlyReplacementCreatesNewPhysicalResource)
{
  PlatformFixture fixture;
  const auto first = Command(11);
  auto second = Command(12);
  second.transitionGeneration = 12;
  second.parameters.range = OutputColorRange::LIMITED;

  EXPECT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto firstResource = fixture.backend.resources.front();
  EXPECT_EQ(firstResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  ASSERT_EQ(fixture.committer->events.size(), 1U);
  const uint64_t firstGeneration =
      fixture.committer->events.front().preparedResourceGeneration;

  EXPECT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(firstResource->destroyCount, 1U);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 0U);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 2U);

  auto secondResource = fixture.backend.resources.back();
  EXPECT_EQ(secondResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  ASSERT_EQ(fixture.committer->events.size(), 2U);
  EXPECT_NE(fixture.committer->events.back().preparedResourceGeneration,
            firstGeneration);
  ASSERT_EQ(fixture.committer->publications.size(), 2U);
  ASSERT_TRUE(fixture.committer->publications.front().range);
  ASSERT_TRUE(fixture.committer->publications.back().range);
  EXPECT_EQ(*fixture.committer->publications.front().range,
            OutputColorRange::FULL);
  EXPECT_EQ(*fixture.committer->publications.back().range,
            OutputColorRange::LIMITED);

  std::cout << "PHASE7G_TRACE_PLATFORM_METADATA_ONLY"
            << " firstResource=" << firstGeneration
            << " secondResource=" << fixture.committer->events.back().preparedResourceGeneration
            << " oldDestroyCount=" << firstResource->destroyCount
            << " oldRange=FULL"
            << " newRange=LIMITED"
            << " physicalResourceReplaced=true"
            << '\n';
}


TEST(TestWaylandImageDescriptionPreparationPlatform,
     AcceptedReadyInvokesActivationRouterAfterCentralCommit)
{
  PlatformFixture fixture;
  std::vector<OutputImageDescriptionPreparationCommand> commands;
  std::vector<uint64_t> resources;
  fixture.platform->SetReadyActivationRouter(
      [&](const OutputImageDescriptionPreparationCommand& command, uint64_t resource,
          uint64_t binding, uint64_t surface)
      {
        commands.push_back(command);
        resources.push_back(resource);
        EXPECT_EQ(binding, fixture.owner->GetSnapshot().bindingGeneration);
        EXPECT_EQ(surface, fixture.owner->GetSnapshot().surfaceLifetimeToken);
      });

  const auto command = Command();
  ASSERT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(commands.size(), 1U);
  ASSERT_EQ(resources.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(commands.front(), command));
  EXPECT_EQ(resources.front(), fixture.committer->events.front().preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     RejectedCentralCommitDoesNotInvokeActivationRouter)
{
  PlatformFixture fixture;
  unsigned int routeCount{0};
  fixture.platform->SetReadyActivationRouter(
      [&](const OutputImageDescriptionPreparationCommand&, uint64_t, uint64_t, uint64_t)
      { ++routeCount; });
  fixture.committer->forced = OutputImageDescriptionPreparationCommitResult{
      OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION, {}};

  ASSERT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);
  EXPECT_EQ(routeCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     LogicalRequalificationRoutesLatestAuthorizationOnSamePhysicalResource)
{
  PlatformFixture fixture;
  std::vector<OutputImageDescriptionPreparationCommand> commands;
  std::vector<uint64_t> resources;
  fixture.platform->SetReadyActivationRouter(
      [&](const OutputImageDescriptionPreparationCommand& command, uint64_t resource,
          uint64_t, uint64_t)
      {
        commands.push_back(command);
        resources.push_back(resource);
      });

  const auto first = Command(11);
  auto second = Command(12);
  ++second.authorization.identity.sequence;
  ++second.authorization.handle.generation;
  ++second.transitionGeneration;
  ++second.outputCommandMailboxGeneration;

  EXPECT_NE(second.outputCommandMailboxGeneration, first.outputCommandMailboxGeneration);
  EXPECT_TRUE(HasSameOutputImageDescriptionPhysicalPreparation(first, second));

  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  const auto resourceGeneration = fixture.owner->GetSnapshot().preparedResourceGeneration;
  ASSERT_NE(resourceGeneration, 0U);
  auto resource = fixture.backend.resources.front();

  ASSERT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 1U);

  ASSERT_EQ(commands.size(), 1U);
  ASSERT_EQ(resources.size(), 1U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPreparationCommand(commands.front(), second));
  EXPECT_FALSE(HasSameOutputImageDescriptionPreparationCommand(commands.front(), first));
  EXPECT_EQ(resources.front(), resourceGeneration);
  EXPECT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(resource->destroyCount, 0U);
}



TEST(TestWaylandImageDescriptionPreparationPlatform,
     OwnerAttachmentRequestRequiresExactPreparedResourceGeneration)
{
  PlatformFixture fixture;
  ASSERT_EQ(fixture.platform->Submit(Command()),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto generation = fixture.owner->GetSnapshot().preparedResourceGeneration;
  ASSERT_NE(generation, 0U);

  EXPECT_EQ(fixture.owner->RequestAttachment(generation + 1),
            WaylandImageDescriptionAttachmentResult::STALE);
  EXPECT_EQ(fixture.owner->RequestAttachment(generation),
            WaylandImageDescriptionAttachmentResult::ACCEPTED);
  EXPECT_EQ(fixture.owner->RequestAttachment(generation),
            WaylandImageDescriptionAttachmentResult::DUPLICATE);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     ProductionRouterHelperArmsActivationPairOnlyAfterReady)
{
  PlatformFixture fixture;
  auto surfaceMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  auto imageDescriptionMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto authorizationState = std::make_shared<CWaylandCurrentActivationAuthorizationState>();

  const auto ownerBefore = fixture.owner->GetSnapshot();
  ASSERT_NE(ownerBefore.bindingGeneration, 0U);
  ASSERT_NE(ownerBefore.surfaceLifetimeToken, 0U);

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 88;
  output.queryGeneration = 99;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;

  InstallWaylandImageDescriptionActivationRouter(
      fixture.platform, fixture.owner, surfaceMailbox, imageDescriptionMailbox,
      authorizationState, [output]() { return output; });

  const auto command = DirectHdrCommand(41);
  ASSERT_TRUE(command.IsValid());
  ASSERT_EQ(command.qualificationMode,
            OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL);
  ASSERT_EQ(command.executionContextGeneration, 0U);
  ASSERT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_FALSE(surfaceMailbox->GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(imageDescriptionMailbox->GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(authorizationState->GetSnapshot().has_value());

  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
  const auto imageDescriptionSnapshot = imageDescriptionMailbox->GetMailboxSnapshot();
  ASSERT_TRUE(surfaceSnapshot.currentRequest.has_value());
  ASSERT_TRUE(imageDescriptionSnapshot.currentRequest.has_value());
  EXPECT_EQ(surfaceSnapshot.lastMailboxRequestGeneration, 1U);
  EXPECT_EQ(imageDescriptionSnapshot.lastMailboxRequestGeneration, 1U);
  EXPECT_EQ(surfaceSnapshot.currentRequest->preparedResourceGeneration, 0U);
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->preparedResourceGeneration,
            fixture.committer->events.front().preparedResourceGeneration);
  EXPECT_EQ(surfaceSnapshot.currentRequest->surfaceLifetimeToken, ownerBefore.surfaceLifetimeToken);
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->surfaceLifetimeToken,
            ownerBefore.surfaceLifetimeToken);
  EXPECT_EQ(surfaceSnapshot.currentRequest->bindingGeneration, ownerBefore.bindingGeneration);
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->bindingGeneration,
            ownerBefore.bindingGeneration);
  EXPECT_EQ(surfaceSnapshot.currentRequest->outputLifetimeGeneration,
            output.outputLifetimeGeneration);
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->outputLifetimeGeneration,
            output.outputLifetimeGeneration);
  EXPECT_TRUE(SameActivationAuthorization(surfaceSnapshot.currentRequest->authorization,
                                          command.authorization));
  EXPECT_TRUE(SameActivationAuthorization(imageDescriptionSnapshot.currentRequest->authorization,
                                          command.authorization));
  const auto authorization = authorizationState->GetSnapshot();
  ASSERT_TRUE(authorization);
  EXPECT_TRUE(SameActivationAuthorization(*authorization, command.authorization));
  EXPECT_EQ(fixture.owner->RequestAttachment(
                fixture.committer->events.front().preparedResourceGeneration),
            WaylandImageDescriptionAttachmentResult::ACCEPTED);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(fixture.backend.resources.front()->attachCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     DelayedReadyArmsOnlyTheCurrentRequalifiedActivationPair)
{
  PlatformFixture fixture;
  auto surfaceMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  auto imageDescriptionMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto authorizationState = std::make_shared<CWaylandCurrentActivationAuthorizationState>();

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 88;
  output.queryGeneration = 99;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;
  InstallWaylandImageDescriptionActivationRouter(
      fixture.platform, fixture.owner, surfaceMailbox, imageDescriptionMailbox,
      authorizationState, [output]() { return output; });

  const auto first = Command(41);
  auto second = Command(42);
  ++second.authorization.identity.sequence;
  ++second.authorization.handle.generation;
  ++second.transitionGeneration;
  ++second.outputCommandMailboxGeneration;

  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto resource = fixture.backend.resources.front();

  ASSERT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  EXPECT_FALSE(surfaceMailbox->GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(imageDescriptionMailbox->GetMailboxSnapshot().currentRequest.has_value());
  EXPECT_FALSE(authorizationState->GetSnapshot().has_value());

  ASSERT_EQ(resource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
  const auto imageDescriptionSnapshot = imageDescriptionMailbox->GetMailboxSnapshot();
  ASSERT_TRUE(surfaceSnapshot.currentRequest.has_value());
  ASSERT_TRUE(imageDescriptionSnapshot.currentRequest.has_value());
  EXPECT_TRUE(SameActivationAuthorization(surfaceSnapshot.currentRequest->authorization,
                                          second.authorization));
  EXPECT_TRUE(SameActivationAuthorization(imageDescriptionSnapshot.currentRequest->authorization,
                                          second.authorization));
  EXPECT_FALSE(SameActivationAuthorization(surfaceSnapshot.currentRequest->authorization,
                                           first.authorization));
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->preparedResourceGeneration,
            fixture.committer->events.front().preparedResourceGeneration);
  EXPECT_EQ(resource->attachCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     MetadataOnlyHdrReadyReusesSurfaceLifetimeForActivationPair)
{
  PlatformFixture fixture;
  auto surfaceMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);
  auto imageDescriptionMailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto authorizationState = std::make_shared<CWaylandCurrentActivationAuthorizationState>();

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 88;
  output.queryGeneration = 99;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;
  InstallWaylandImageDescriptionActivationRouter(
      fixture.platform, fixture.owner, surfaceMailbox, imageDescriptionMailbox,
      authorizationState, [output]() { return output; });

  const auto first = HdrCommand(41);
  auto second = HdrCommand(42);
  ++second.authorization.identity.sequence;
  ++second.authorization.handle.generation;
  ++second.transitionGeneration;
  ++second.outputCommandMailboxGeneration;
  second.parameters.range = OutputColorRange::LIMITED;

  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  auto firstResource = fixture.backend.resources.front();
  ASSERT_EQ(firstResource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);
  const auto firstOwner = fixture.owner->GetSnapshot();

  ASSERT_EQ(fixture.platform->Submit(second),
            OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER);
  fixture.executor->ExecuteAll();
  EXPECT_EQ(firstResource->destroyCount, 1U);
  EXPECT_EQ(fixture.platform->ProcessEvents(4), 0U);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.size(), 2U);
  ASSERT_EQ(fixture.backend.resources.back()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto secondOwner = fixture.owner->GetSnapshot();
  const auto surfaceSnapshot = surfaceMailbox->GetMailboxSnapshot();
  const auto imageDescriptionSnapshot = imageDescriptionMailbox->GetMailboxSnapshot();
  ASSERT_TRUE(surfaceSnapshot.currentRequest.has_value());
  ASSERT_TRUE(imageDescriptionSnapshot.currentRequest.has_value());
  EXPECT_EQ(secondOwner.surfaceLifetimeToken, firstOwner.surfaceLifetimeToken);
  EXPECT_EQ(secondOwner.bindingGeneration, firstOwner.bindingGeneration);
  EXPECT_TRUE(SameActivationAuthorization(surfaceSnapshot.currentRequest->authorization,
                                          second.authorization));
  EXPECT_TRUE(SameActivationAuthorization(imageDescriptionSnapshot.currentRequest->authorization,
                                          second.authorization));
  EXPECT_EQ(imageDescriptionSnapshot.currentRequest->preparedResourceGeneration,
            fixture.committer->events.back().preparedResourceGeneration);
}


TEST(TestWaylandImageDescriptionPreparationPlatform,
     SurfaceActivationHelperSnapshotsCurrentLifetimes)
{
  PlatformFixture fixture;
  auto mailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);

  const auto owner = fixture.owner->GetSnapshot();
  ASSERT_NE(owner.bindingGeneration, 0U);
  ASSERT_NE(owner.surfaceLifetimeToken, 0U);

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 77;
  output.outputLifetimeGeneration = 88;
  output.queryGeneration = 99;
  output.status = WaylandCurrentOutputCapabilityQueryStatus::READY;

  const auto authorization = Command(51).authorization;
  ASSERT_EQ(SubmitWaylandSurfaceActivationMailbox(fixture.owner, mailbox, output, authorization),
            WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto snapshot = mailbox->GetMailboxSnapshot();
  ASSERT_TRUE(snapshot.currentRequest.has_value());
  EXPECT_EQ(snapshot.currentRequest->operation, WaylandActivationMailboxOperation::SURFACE_CURRENT);
  EXPECT_EQ(snapshot.currentRequest->mailboxRequestGeneration, 1U);
  EXPECT_EQ(snapshot.currentRequest->surfaceLifetimeToken, owner.surfaceLifetimeToken);
  EXPECT_EQ(snapshot.currentRequest->bindingGeneration, owner.bindingGeneration);
  EXPECT_EQ(snapshot.currentRequest->outputLifetimeGeneration, output.outputLifetimeGeneration);
  EXPECT_EQ(snapshot.currentRequest->preparedResourceGeneration, 0U);
  EXPECT_TRUE(SameActivationAuthorization(snapshot.currentRequest->authorization, authorization));
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     SurfaceActivationHelperAllowsMissingOutputLifetime)
{
  PlatformFixture fixture;
  auto mailbox = std::make_shared<CWaylandActivationMailboxAuthorityTarget>(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX);

  const auto owner = fixture.owner->GetSnapshot();
  ASSERT_NE(owner.bindingGeneration, 0U);
  ASSERT_NE(owner.surfaceLifetimeToken, 0U);

  WaylandCurrentOutputCapabilityQuerySnapshot output;
  output.outputGlobalName = 0;
  output.outputLifetimeGeneration = 0;
  output.queryGeneration = 0;

  const auto authorization = Command(52).authorization;

  ASSERT_EQ(
      SubmitWaylandSurfaceActivationMailbox(
          fixture.owner, mailbox, output, authorization),
      WaylandActivationMailboxSubmissionStatus::ACCEPTED);

  const auto snapshot = mailbox->GetMailboxSnapshot();
  ASSERT_TRUE(snapshot.currentRequest.has_value());
  EXPECT_EQ(snapshot.currentRequest->operation,
            WaylandActivationMailboxOperation::SURFACE_CURRENT);
  EXPECT_EQ(snapshot.currentRequest->surfaceLifetimeToken,
            owner.surfaceLifetimeToken);
  EXPECT_EQ(snapshot.currentRequest->bindingGeneration,
            owner.bindingGeneration);
  EXPECT_EQ(snapshot.currentRequest->outputLifetimeGeneration, 0U);
  EXPECT_EQ(snapshot.currentRequest->preparedResourceGeneration, 0U);
  EXPECT_TRUE(snapshot.currentRequest->IsValid());
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     LivenessSnapshotTracksExternalCallbackWithoutObservationProgress)
{
  PlatformFixture fixture;
  const auto command = Command(61);
  ASSERT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();

  const auto origin = std::chrono::steady_clock::now();
  const OutputImageDescriptionPreparationLivenessThresholds thresholds{10ms, 20ms};
  const auto waiting = fixture.platform->GetLivenessSnapshot(origin + 5ms, thresholds);
  ASSERT_EQ(waiting.operations.size(), 1U);
  EXPECT_EQ(waiting.operations.front().state,
            OutputImageDescriptionPreparationLivenessState::WAITING_EXTERNAL);
  EXPECT_TRUE(waiting.operations.front().canStillProgress);
  EXPECT_TRUE(waiting.operations.front().outstandingPhysicalWork);
  const auto progressSequence = waiting.operations.front().progressSequence;

  const auto observedAgain = fixture.platform->GetLivenessSnapshot(origin + 25ms, thresholds);
  ASSERT_EQ(observedAgain.operations.size(), 1U);
  EXPECT_EQ(observedAgain.operations.front().progressSequence, progressSequence);
  EXPECT_EQ(observedAgain.operations.front().escalation,
            OutputImageDescriptionPreparationLivenessEscalation::STALLED);

  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);
  const auto ready = fixture.platform->GetLivenessSnapshot(std::chrono::steady_clock::now(),
                                                            thresholds);
  ASSERT_EQ(ready.operations.size(), 1U);
  EXPECT_EQ(ready.operations.front().state, OutputImageDescriptionPreparationLivenessState::READY);
  EXPECT_GT(ready.operations.front().progressSequence, progressSequence);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     StalledExternalPreparationRemainsPhysicallyOutstandingUntilExactCallback)
{
  PlatformFixture fixture;
  const auto command = Command(71);
  ASSERT_EQ(fixture.platform->Submit(command),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();

  const auto origin = std::chrono::steady_clock::now();
  const OutputImageDescriptionPreparationLivenessThresholds thresholds{10ms, 20ms};
  const auto stalled = fixture.platform->GetLivenessSnapshot(origin + 25ms, thresholds);
  ASSERT_EQ(stalled.operations.size(), 1U);
  EXPECT_EQ(stalled.operations.front().state,
            OutputImageDescriptionPreparationLivenessState::WAITING_EXTERNAL);
  EXPECT_EQ(stalled.operations.front().escalation,
            OutputImageDescriptionPreparationLivenessEscalation::STALLED);
  EXPECT_TRUE(stalled.operations.front().outstandingPhysicalWork);
  EXPECT_TRUE(stalled.operations.front().canStillProgress);

  // Observing a stall neither publishes authority nor fabricates completion.
  const auto repeated = fixture.platform->GetLivenessSnapshot(origin + 26ms, thresholds);
  ASSERT_EQ(repeated.operations.size(), 1U);
  EXPECT_EQ(repeated.operations.front().progressSequence,
            stalled.operations.front().progressSequence);
  ASSERT_EQ(fixture.backend.resources.size(), 1U);
  EXPECT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);
  const auto completed = fixture.platform->GetLivenessSnapshot(std::chrono::steady_clock::now(),
                                                                thresholds);
  ASSERT_EQ(completed.operations.size(), 1U);
  EXPECT_EQ(completed.operations.front().state,
            OutputImageDescriptionPreparationLivenessState::READY);
  EXPECT_GT(completed.operations.front().progressSequence,
            stalled.operations.front().progressSequence);
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     PromotedPreparationLivenessIsBoundedAndNeverStallsAsPlatformWork)
{
  PlatformFixture fixture;

  for (uint64_t generation = 1; generation <= 17; ++generation)
  {
    auto command = Command(100 + generation);
    command.authorization.identity.sequence += generation;
    ASSERT_EQ(fixture.platform->Submit(command),
              OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
    fixture.executor->ExecuteAll();
    ASSERT_EQ(fixture.backend.resources.back()->Ready(),
              WaylandImageDescriptionCallbackResult::ACCEPTED);
    ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

    const auto& snapshot = fixture.backend.snapshots.back();
    auto transfer = fixture.owner->TransferReadyForPromotion(snapshot);
    ASSERT_TRUE(transfer.IsTransferred());
    ASSERT_TRUE(fixture.platform->RecordPromotedPhysicalOwnershipTransfer(snapshot));

    // This local test substitute is the promoted physical owner. It retires
    // exactly its own resource before the next candidate is created.
    ASSERT_EQ(transfer.handle->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    fixture.executor->ExecuteAll();
  }

  const auto liveness = fixture.platform->GetLivenessSnapshot(
      std::chrono::steady_clock::now(), {10ms, 20ms});
  EXPECT_LE(liveness.operations.size(), 16U);
  for (const auto& record : liveness.operations)
  {
    EXPECT_EQ(record.state, OutputImageDescriptionPreparationLivenessState::PROMOTED);
    EXPECT_FALSE(record.outstandingPhysicalWork);
    EXPECT_FALSE(record.canStillProgress);
    EXPECT_NE(record.escalation, OutputImageDescriptionPreparationLivenessEscalation::STALLED);
  }
}

TEST(TestWaylandImageDescriptionPreparationPlatform,
     PromotedPredecessorRetirementCannotRefreshSuccessorLiveness)
{
  PlatformFixture fixture;
  const auto first = Command(201);
  ASSERT_EQ(fixture.platform->Submit(first),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.front()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto firstSnapshot = fixture.backend.snapshots.front();
  auto transfer = fixture.owner->TransferReadyForPromotion(firstSnapshot);
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_TRUE(fixture.platform->RecordPromotedPhysicalOwnershipTransfer(firstSnapshot));

  auto successor = Command(202);
  successor.authorization.identity.sequence++;
  ASSERT_EQ(fixture.platform->Submit(successor),
            OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED);
  fixture.executor->ExecuteAll();
  ASSERT_EQ(fixture.backend.resources.back()->Ready(),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(fixture.platform->ProcessEvents(4), 1U);

  const auto successorResource = fixture.backend.snapshots.back().preparedResourceGeneration;
  const auto before = fixture.platform->GetLivenessSnapshot(std::chrono::steady_clock::now(),
                                                             {10ms, 20ms});
  const auto successorBefore = std::find_if(
      before.operations.cbegin(), before.operations.cend(), [successorResource](const auto& record)
      { return record.preparedResourceGeneration == successorResource; });
  ASSERT_NE(successorBefore, before.operations.cend());
  const auto progressBefore = successorBefore->progressSequence;

  ASSERT_EQ(transfer.handle->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  fixture.executor->ExecuteAll();

  const auto after = fixture.platform->GetLivenessSnapshot(std::chrono::steady_clock::now(),
                                                            {10ms, 20ms});
  const auto successorAfter = std::find_if(
      after.operations.cbegin(), after.operations.cend(), [successorResource](const auto& record)
      { return record.preparedResourceGeneration == successorResource; });
  ASSERT_NE(successorAfter, after.operations.cend());
  EXPECT_EQ(successorAfter->state, OutputImageDescriptionPreparationLivenessState::READY);
  EXPECT_EQ(successorAfter->progressSequence, progressBefore);
}
