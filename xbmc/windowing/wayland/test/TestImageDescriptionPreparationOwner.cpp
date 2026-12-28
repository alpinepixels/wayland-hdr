/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ActiveOutputAuthorityTarget.h"
#include "windowing/wayland/ImageDescriptionPreparationOwner.h"

#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <future>
#include <memory>
#include <thread>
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
    return attachmentHandler ? attachmentHandler() : false;
  }
  bool RestoreOnOwnerThread() override { return false; }
  void DestroyOnOwnerThread() override { ++destroyCount; }
  bool ReleaseAfterTerminalFailure() override { return false; }

  WaylandImageDescriptionCallbackResult Ready() { return m_callback.Ready(); }

  unsigned int armCount{0};
  unsigned int attachCount{0};
  unsigned int destroyCount{0};
  std::function<bool()> attachmentHandler;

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
    creationSnapshot = preparation;
    resource = std::make_shared<CFakeResource>(callback);
    return resource;
  }

  std::shared_ptr<CFakeResource> resource;
  WaylandImageDescriptionPreparationSnapshot creationSnapshot;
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

VideoAuthorityDeferredTargetRequest PreparationScopedRevocation(
    VideoAuthorityRevocationEvent event, VideoAuthorityRevocationScope scopes)
{
  return {VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER, {event, scopes}};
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

WaylandActivationReceiverQualification Qualification(uint64_t preparedResourceGeneration)
{
  WaylandActivationReceiverQualification qualification;
  qualification.surfaceMailboxRequestGeneration = 101;
  qualification.imageDescriptionMailboxRequestGeneration = 201;
  qualification.surfaceLifetimeToken = 301;
  qualification.outputLifetimeGeneration = 401;
  qualification.bindingGeneration = 501;
  qualification.authorization = {OutputAuthorizationOwner::PRESENTATION, {1, 2, 3}, {1, 4},
                                 5, 6, 7, std::nullopt};
  qualification.preparedResourceGeneration = preparedResourceGeneration;
  return qualification;
}

WaylandAuthoritativeActiveOutputSnapshot ActiveSnapshot(
    const WaylandActivationReceiverQualification& qualification)
{
  return {MakeWaylandAuthoritativeActiveOutputIdentity(qualification),
          WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
}

WaylandActivationReceiverLogicalQualification LogicalQualification(
    const WaylandActivationReceiverQualification& qualification)
{
  return {qualification.surfaceMailboxRequestGeneration,
          qualification.imageDescriptionMailboxRequestGeneration,
          qualification.surfaceLifetimeToken, qualification.outputLifetimeGeneration,
          qualification.bindingGeneration, qualification.authorization, qualification.revoked};
}

CurrentOutputAuthorizationCommand HdrOutputCommand(
    const OutputPresentationAuthorization& authorization, uint64_t mailboxGeneration,
    uint64_t qualificationGeneration)
{
  CurrentOutputAuthorizationCommand command;
  command.authorization = authorization;
  command.policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  command.policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  command.policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  command.policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  command.policy.rendererGeneration = authorization.rendererGeneration;
  command.policy.displayGeneration = authorization.displayGeneration;
  command.policy.settingsGeneration = authorization.settingsGeneration;
  command.mailboxGeneration = mailboxGeneration;
  command.qualificationGeneration = qualificationGeneration;
  return command;
}

GuiCompositePreparationRequest GuiRequest(const OutputPresentationAuthorization& authorization)
{
  OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = authorization.displayGeneration;
  environment.settingsGeneration = authorization.settingsGeneration;
  return {authorization, environment,
          {GuiCompositeEncoding::SDR_IN_PQ, 203.0F, OutputColorRange::FULL}};
}

OutputImageDescriptionPreparationCommand PhysicalCommand(
    const CurrentOutputAuthorizationCommand& command, uint64_t requestGeneration)
{
  OutputImageDescriptionPreparationCommand preparation{
      command.authorization,
      command.policy.desiredOutput,
      {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
       OutputColorRange::FULL, {}},
      command.mailboxGeneration,
      command.qualificationGeneration,
      1,
      OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL,
      0,
      requestGeneration};
  return preparation;
}
} // namespace

TEST(TestWaylandImageDescriptionPreparationOwner, IsProductionPreparingResourceTarget)
{
  CWaylandImageDescriptionPreparationOwner owner(41);
  EXPECT_EQ(owner.GetTarget(), VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER);
  EXPECT_EQ(owner.GetBindingKind(), VideoAuthorityDeferredBindingKind::PRODUCTION);
  EXPECT_EQ(owner.GetSnapshot().ownerIdentity, 41U);
}

TEST(TestWaylandImageDescriptionPreparationOwner,
     RequiredLifecycleEventsReachPreparingOwnerWithPlatformPreparation)
{
  CWaylandImageDescriptionPreparationOwner owner;
  using Event = VideoAuthorityRevocationEvent;
  using Scope = VideoAuthorityRevocationScope;

  const std::array requests{
      PreparationScopedRevocation(Event::SHUTDOWN,
                                  Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
                                      Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION),
      PreparationScopedRevocation(Event::RENDERER_RECONFIGURE,
                                  Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
                                      Scope::OUTPUT_AUTHORITY | Scope::POLICY_QUALIFICATION |
                                      Scope::PLATFORM_PREPARATION),
      PreparationScopedRevocation(Event::FLUSH_INVALIDATE,
                                  Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
                                      Scope::OUTPUT_AUTHORITY | Scope::POLICY_QUALIFICATION |
                                      Scope::PLATFORM_PREPARATION),
  };
  for (const auto& request : requests)
  {
    const auto result = owner.Revoke(request);
    EXPECT_NE(result.failureReason, VideoAuthorityTargetFailureReason::INVALID_RESULT);
  }

  const auto malformed = owner.Revoke(PreparationScopedRevocation(
      Event::SHUTDOWN, Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
                           Scope::OUTPUT_AUTHORITY));
  EXPECT_EQ(malformed.outcome, VideoAuthorityTargetOutcome::FAILED);
  EXPECT_EQ(malformed.failureReason, VideoAuthorityTargetFailureReason::INVALID_RESULT);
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

TEST(TestWaylandImageDescriptionPreparationOwner,
     AttachmentHandlerPromotesTheCapturedPreparingSnapshotAfterNativeSuccess)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(45);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(preparation);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));
  ASSERT_EQ(backend.resource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(preparation->GetSnapshot().state, WaylandImageDescriptionPreparationState::READY);
  ASSERT_EQ(backend.creationSnapshot.state, WaylandImageDescriptionPreparationState::PREPARING);

  auto wrongGeneration = backend.creationSnapshot;
  ++wrongGeneration.preparedResourceGeneration;
  EXPECT_EQ(owner.TransferReadyForPromotion(wrongGeneration).status,
            WaylandImageDescriptionPromotionTransferStatus::STALE);
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration,
            preparation->GetSnapshot().preparedResourceGeneration);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  bool nativeMutationSucceeded{false};
  WaylandActiveOutputPromotionStatus reservation{WaylandActiveOutputPromotionStatus::STALE};
  WaylandImageDescriptionPromotionTransferStatus transfer{
      WaylandImageDescriptionPromotionTransferStatus::STALE};
  WaylandActiveOutputPromotionStatus publication{WaylandActiveOutputPromotionStatus::STALE};
  WaylandActiveOutputPromotionQualificationStatus finalQualification{
      WaylandActiveOutputPromotionQualificationStatus::INVALID};
  WaylandActiveOutputPromotionQualificationStatus wrongProvisionalQualification{
      WaylandActiveOutputPromotionQualificationStatus::QUALIFIED};
  WaylandActiveOutputPromotionStatus commit{WaylandActiveOutputPromotionStatus::STALE};
  bool ownerRelinquished{false};

  backend.resource->attachmentHandler = [&]
  {
    nativeMutationSucceeded = true;
    EXPECT_TRUE(coordinator.QualifyCandidate(qualification, WaylandActivationReceiverStatus::READY));
    WaylandActiveOutputPromotionLease lease;
    reservation = coordinator.ReservePromotion(ActiveSnapshot(qualification), qualification, lease);
    if (reservation != WaylandActiveOutputPromotionStatus::RESERVED)
      return false;

    auto result = owner.TransferReadyForPromotion(backend.creationSnapshot);
    transfer = result.status;
    if (!result.IsTransferred())
      return false;
    ownerRelinquished = owner.GetSnapshot().preparedResourceGeneration == 0;

    auto handle = std::move(*result.handle);
    publication = coordinator.PublishProvisional(lease, handle);
    if (publication != WaylandActiveOutputPromotionStatus::PUBLISHED)
      return false;

    auto wrongLease = lease;
    if (!wrongLease.identity.imageDescription)
      return false;
    ++wrongLease.identity.imageDescription->preparedResourceGeneration;
    wrongProvisionalQualification =
        coordinator.QualifyProvisionalPromotion(wrongLease, LogicalQualification(qualification)).status;

    const auto qualified =
        coordinator.QualifyProvisionalPromotion(lease, LogicalQualification(qualification));
    finalQualification = qualified.status;
    if (!qualified.IsQualified())
      return false;
    EXPECT_EQ(qualified.qualification->preparedResourceGeneration,
              qualification.preparedResourceGeneration);
    commit = coordinator.CommitPromotion(ActiveSnapshot(qualification), *qualified.qualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                 .status;
    return commit == WaylandActiveOutputPromotionStatus::COMMITTED;
  };

  ASSERT_EQ(owner.RequestAttachment(qualification.preparedResourceGeneration),
            WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->ExecuteAll();

  EXPECT_TRUE(nativeMutationSucceeded);
  EXPECT_EQ(reservation, WaylandActiveOutputPromotionStatus::RESERVED);
  EXPECT_EQ(transfer, WaylandImageDescriptionPromotionTransferStatus::TRANSFERRED);
  EXPECT_EQ(publication, WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_TRUE(ownerRelinquished);
  EXPECT_EQ(finalQualification, WaylandActiveOutputPromotionQualificationStatus::QUALIFIED);
  EXPECT_EQ(wrongProvisionalQualification,
            WaylandActiveOutputPromotionQualificationStatus::STALE);
  EXPECT_EQ(commit, WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_EQ(backend.resource->attachCount, 1U);
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration, 0U);
  EXPECT_EQ(owner.RequestAttachment(qualification.preparedResourceGeneration),
            WaylandImageDescriptionAttachmentResult::STALE);
  EXPECT_EQ(backend.resource->attachCount, 1U);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
            qualification.preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparationOwner,
     EquivalentActiveSuccessorsRetainThePromotedPhysicalResource)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(46);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));
  ASSERT_EQ(backend.resource->Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  auto currentA = HdrOutputCommand(qualification.authorization, 11, 21);
  auto physicalA = PhysicalCommand(currentA, 31);
  ASSERT_TRUE(physicalA.IsValid());
  ASSERT_TRUE(coordinator.RecordReadyPhysicalPreparation(physicalA,
                                                          qualification.preparedResourceGeneration));
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(currentA),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_TRUE(coordinator.QualifyCandidate(qualification, WaylandActivationReceiverStatus::READY));
  WaylandActiveOutputPromotionLease lease;
  ASSERT_EQ(coordinator.ReservePromotion(ActiveSnapshot(qualification), qualification, lease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto transferred = owner.TransferReadyForPromotion(backend.creationSnapshot);
  ASSERT_TRUE(transferred.IsTransferred());
  auto handle = std::move(*transferred.handle);
  ASSERT_EQ(coordinator.PublishProvisional(lease, handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  const auto final = coordinator.QualifyProvisionalPromotion(lease, LogicalQualification(qualification));
  ASSERT_TRUE(final.IsQualified());
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(qualification), *final.qualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const uint64_t resource = qualification.preparedResourceGeneration;
  auto successorB = currentA;
  ++successorB.authorization.identity.sequence;
  ++successorB.authorization.handle.generation;
  ++successorB.mailboxGeneration;
  ++successorB.qualificationGeneration;
  auto physicalB = PhysicalCommand(successorB, 32);
  auto logicalB = LogicalQualification(qualification);
  logicalB.authorization = successorB.authorization;
  ++logicalB.surfaceMailboxRequestGeneration;
  ++logicalB.imageDescriptionMailboxRequestGeneration;
  ASSERT_TRUE(HasSameOutputImageDescriptionPhysicalPreparation(physicalA, physicalB));
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorB),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto guiB = GuiRequest(successorB.authorization);
  ASSERT_EQ(coordinator.RequestGuiCandidate(guiB), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(coordinator.ReportGuiCandidatePreparation(
                guiB, GuiCompositeBackendPreparationResult::READY, GuiCompositeResourceIdentity{9001}),
            GuiCompositeParticipantStatus::READY);
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalB, logicalB),
            WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED);
  const auto committedGuiB = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(committedGuiB);
  ASSERT_TRUE(committedGuiB->active);
  EXPECT_EQ(committedGuiB->active->resource.generation, 9001U);
  EXPECT_TRUE(committedGuiB->retiring.empty());

  auto successorC = successorB;
  ++successorC.authorization.identity.sequence;
  ++successorC.authorization.handle.generation;
  ++successorC.mailboxGeneration;
  ++successorC.qualificationGeneration;
  auto physicalC = PhysicalCommand(successorC, 33);
  auto logicalC = logicalB;
  logicalC.authorization = successorC.authorization;
  ++logicalC.surfaceMailboxRequestGeneration;
  ++logicalC.imageDescriptionMailboxRequestGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorC),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalC, logicalC),
            WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED);

  // Case A: C carries the active B GUI contract, so the exact active GUI
  // resource is requalified without another backend resource generation.
  const auto requalifiedGui = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(requalifiedGui && requalifiedGui->active);
  EXPECT_EQ(requalifiedGui->active->resource.generation, 9001U);

  auto successorD = successorC;
  ++successorD.authorization.identity.sequence;
  ++successorD.authorization.handle.generation;
  ++successorD.mailboxGeneration;
  ++successorD.qualificationGeneration;
  auto physicalD = PhysicalCommand(successorD, 34);
  auto logicalD = logicalC;
  logicalD.authorization = successorD.authorization;
  ++logicalD.surfaceMailboxRequestGeneration;
  ++logicalD.imageDescriptionMailboxRequestGeneration;
  // Case B: the image-description facts remain F-01 equivalent, but a
  // reference-white change makes GUI D a different required physical
  // contract. Atomic successor admission installs D as PREPARING before the
  // owner-thread path can observe the successor. PREPARING neither permits
  // native image admission nor a final equivalent-successor commit.
  successorD.guiPreparation = GuiRequest(successorD.authorization);
  successorD.guiPreparation->environment.guiReferenceWhiteNits = 204.0F;
  successorD.guiPreparation->contract.sdrReferenceWhiteNits = 204.0F;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorD, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_FALSE(coordinator.CanBeginImagePromotionWithGui(successorD.authorization));
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalD, logicalD),
            WaylandActiveOutputEquivalentSuccessorStatus::STALE);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_TRUE(SameActivationAuthorization(coordinator.GetSnapshot()->identity.authorization,
                                          successorC.authorization));

  ASSERT_EQ(coordinator.ReportGuiCandidatePreparation(
                *successorD.guiPreparation, GuiCompositeBackendPreparationResult::READY,
                GuiCompositeResourceIdentity{9002}),
            GuiCompositeParticipantStatus::READY);
  EXPECT_TRUE(coordinator.CanBeginImagePromotionWithGui(successorD.authorization));
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalD, logicalD),
            WaylandActiveOutputEquivalentSuccessorStatus::REQUALIFIED);
  const auto committedGuiD = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(committedGuiD && committedGuiD->active);
  EXPECT_EQ(committedGuiD->active->resource.generation, 9002U);

  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(), resource);
  EXPECT_TRUE(SameActivationAuthorization(coordinator.GetSnapshot()->identity.authorization,
                                          successorD.authorization));
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration, 0U);
  EXPECT_EQ(backend.resource->attachCount, 0U);

  auto successorE = successorD;
  ++successorE.authorization.identity.sequence;
  ++successorE.authorization.handle.generation;
  ++successorE.mailboxGeneration;
  ++successorE.qualificationGeneration;
  auto changedPhysical = PhysicalCommand(successorE, 35);
  changedPhysical.parameters.range = OutputColorRange::LIMITED;
  auto logicalE = logicalD;
  logicalE.authorization = successorE.authorization;
  ++logicalE.surfaceMailboxRequestGeneration;
  ++logicalE.imageDescriptionMailboxRequestGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorE),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(changedPhysical, logicalE),
            WaylandActiveOutputEquivalentSuccessorStatus::NOT_EQUIVALENT);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(), resource);
  EXPECT_TRUE(SameActivationAuthorization(coordinator.GetSnapshot()->identity.authorization,
                                          successorD.authorization));

  auto successorF = successorE;
  ++successorF.authorization.identity.sequence;
  ++successorF.authorization.handle.generation;
  ++successorF.mailboxGeneration;
  ++successorF.qualificationGeneration;
  auto physicalF = PhysicalCommand(successorF, 36);
  auto logicalF = logicalE;
  logicalF.authorization = successorF.authorization;
  ++logicalF.surfaceMailboxRequestGeneration;
  ++logicalF.imageDescriptionMailboxRequestGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorF),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  auto revokedF = logicalF;
  revokedF.revoked = true;
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalF, revokedF),
            WaylandActiveOutputEquivalentSuccessorStatus::INVALID);
  auto staleLifetimeF = logicalF;
  ++staleLifetimeF.bindingGeneration;
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalF, staleLifetimeF),
            WaylandActiveOutputEquivalentSuccessorStatus::STALE);
  EXPECT_EQ(coordinator.RequalifyEquivalentActiveSuccessor(physicalD, logicalD),
            WaylandActiveOutputEquivalentSuccessorStatus::STALE);

  const auto closed = coordinator.CloseAndExtract();
  EXPECT_TRUE(closed.logicalAuthorityRevoked);
  ASSERT_TRUE(coordinator.GetCleanupObservation(0));
  EXPECT_EQ(coordinator.GetCleanupObservation(0)->preparedResourceGeneration, resource);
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

  // The failure above intentionally preserves the cleanup obligation. Reopen
  // this fake executor only after checking it, and retire that exact resource.
  executor->result = WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->ExecuteAll();
  EXPECT_TRUE(preparation->GetPhysicalCompletionRecord()->GetSnapshot().complete);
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
  // A timed-out close is not completion: the exact preparation owner remains
  // alive and retains the resource so a late owner-thread retirement can
  // reconcile it safely.
  EXPECT_TRUE(owner.GetSnapshot().shutdownPending);
  EXPECT_EQ(owner.GetSnapshot().preparedResourceGeneration,
            preparation->GetSnapshot().preparedResourceGeneration);
  EXPECT_FALSE(preparation->GetPhysicalCompletionRecord()->GetSnapshot().complete);
  executor->ExecuteAll();
  EXPECT_TRUE(owner.PrepareForOwnerAdmissionClose(std::chrono::milliseconds{0}));
  EXPECT_TRUE(owner.GetSnapshot().shutdownComplete);
  EXPECT_EQ(backend.resource->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationOwner,
     FinalCloseWaitsForAcceptedPhysicalRetirementWithoutATimer)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakeBackend backend;
  CWaylandImageDescriptionPreparationOwner owner(76);
  ASSERT_TRUE(owner.SetBindingGeneration(11));
  ASSERT_NE(owner.BeginSurfaceLifetime(), 0U);

  const auto preparation = CreatePreparation(owner, backend, executor);
  ASSERT_TRUE(owner.AdoptPreparation(preparation));
  const auto retirement = owner.Revoke(SurfaceReplacement());
  ASSERT_EQ(retirement.outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  ASSERT_EQ(executor->tasks.size(), 1U);

  std::promise<bool> closePromise;
  auto closeResult = closePromise.get_future();
  std::thread closer([&owner, promise = std::move(closePromise)]() mutable
                     { promise.set_value(owner.PrepareForOwnerAdmissionClose()); });

  // Complete the exact already-accepted owner task. The close waits on its completion record;
  // no duration or retry loop authorizes releasing the preparation owner.
  executor->ExecuteAll();
  EXPECT_TRUE(closeResult.get());
  closer.join();
  EXPECT_TRUE(owner.GetSnapshot().shutdownComplete);
  EXPECT_TRUE(preparation->GetPhysicalCompletionRecord()->GetSnapshot().complete);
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
