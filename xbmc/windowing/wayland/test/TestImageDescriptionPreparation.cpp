/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "windowing/wayland/ActiveOutputAuthorityTarget.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/Connection.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"

#include <chrono>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
using KODI::VIDEO::OutputColorPrimaries;
using KODI::VIDEO::OutputColorRange;
using KODI::VIDEO::OutputColorTransfer;
using KODI::VIDEO::OutputSurfaceEncoding;

class CRecordingEventDispatcher final : public IWaylandImageDescriptionPreparationEventDispatcher
{
public:
  void Post(WaylandImageDescriptionPreparationEvent event) override
  {
    events.emplace_back(std::move(event));
  }

  std::vector<WaylandImageDescriptionPreparationEvent> events;
};

class CFakeOwnerExecutor final : public IWaylandImageDescriptionOwnerExecutor
{
public:
  WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      WaylandImageDescriptionOwnerTask task) override
  {
    if (!task.execute || !task.reconcile)
      return WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
    if (m_forcedResult != WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return m_forcedResult;
    if (m_executeInline)
    {
      m_onOwnerThread = true;
      try
      {
        task.execute();
      }
      catch (...)
      {
        try
        {
          task.reconcile();
        }
        catch (...)
        {
        }
      }
      if (task.ownerCompletionWake)
        task.ownerCompletionWake();
      m_onOwnerThread = false;
      return WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
    }
    m_work.emplace_back(std::move(task));
    return WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  }

  void Drain()
  {
    while (!m_work.empty())
    {
      DrainOne();
    }
  }

  void DrainOne()
  {
    if (m_work.empty())
      return;
    auto task = std::move(m_work.front());
    m_work.erase(m_work.begin());
    m_onOwnerThread = true;
    try
    {
      task.execute();
    }
    catch (...)
    {
      try
      {
        task.reconcile();
      }
      catch (...)
      {
      }
    }
    if (task.ownerCompletionWake)
      task.ownerCompletionWake();
    m_onOwnerThread = false;
  }

  void SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult result)
  {
    m_forcedResult = result;
  }

  void SetExecuteInline(bool executeInline) { m_executeInline = executeInline; }

  [[nodiscard]] bool IsOnOwnerThread() const { return m_onOwnerThread; }
  [[nodiscard]] size_t Pending() const { return m_work.size(); }

private:
  std::vector<WaylandImageDescriptionOwnerTask> m_work;
  WaylandImageDescriptionOwnerTaskEnqueueResult m_forcedResult{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED};
  bool m_executeInline{false};
  bool m_onOwnerThread{false};
};

class CScopedExecutorDrain
{
public:
  explicit CScopedExecutorDrain(std::shared_ptr<CFakeOwnerExecutor> executor)
    : m_executor(std::move(executor))
  {
  }

  ~CScopedExecutorDrain()
  {
    m_executor->Drain();
    EXPECT_EQ(m_executor->Pending(), 0U);
  }

private:
  std::shared_ptr<CFakeOwnerExecutor> m_executor;
};

struct ResourceFacts
{
  uint32_t armCount{0};
  uint32_t attachCount{0};
  uint32_t restoreCount{0};
  uint32_t destroyAttemptCount{0};
  uint32_t destroyCount{0};
  uint32_t releaseAfterTerminalFailureCount{0};
  bool armedOffOwnerThread{false};
  bool attachedOffOwnerThread{false};
  bool destroyedOffOwnerThread{false};
  bool throwOnArm{false};
  bool attachSucceeds{true};
  bool throwOnDestroy{false};
  bool terminalFailureProvedNoOwnership{false};
  std::function<void()> terminalFailureHook;
};

class CFakePreparationResource final : public IWaylandImageDescriptionPreparationResource
{
public:
  CFakePreparationResource(std::shared_ptr<ResourceFacts> facts, CFakeOwnerExecutor& executor)
    : m_facts(std::move(facts)),
      m_executor(executor)
  {
  }

  void ArmCallbacks() override
  {
    if (!m_executor.IsOnOwnerThread())
      m_facts->armedOffOwnerThread = true;
    ++m_facts->armCount;
    if (m_facts->throwOnArm)
      throw std::runtime_error("expected callback arming failure");
  }

  bool AttachOnOwnerThread() override
  {
    if (!m_executor.IsOnOwnerThread())
      m_facts->attachedOffOwnerThread = true;
    ++m_facts->attachCount;
    return m_facts->attachSucceeds;
  }

  bool RestoreOnOwnerThread() override
  {
    if (!m_executor.IsOnOwnerThread())
      m_facts->attachedOffOwnerThread = true;
    ++m_facts->restoreCount;
    return m_facts->attachSucceeds;
  }

  void DestroyOnOwnerThread() override
  {
    if (!m_executor.IsOnOwnerThread())
      m_facts->destroyedOffOwnerThread = true;
    ++m_facts->destroyAttemptCount;
    if (m_facts->throwOnDestroy)
      throw std::runtime_error("expected owner-thread destruction failure");
    ++m_facts->destroyCount;
  }

  bool ReleaseAfterTerminalFailure() override
  {
    ++m_facts->releaseAfterTerminalFailureCount;
    if (m_facts->terminalFailureHook)
      m_facts->terminalFailureHook();
    return m_executor.IsOnOwnerThread() && m_facts->terminalFailureProvedNoOwnership;
  }

private:
  std::shared_ptr<ResourceFacts> m_facts;
  CFakeOwnerExecutor& m_executor;
};

class CFakePreparationBackend final : public IWaylandImageDescriptionPreparationBackend
{
public:
  explicit CFakePreparationBackend(CFakeOwnerExecutor& executor) : m_executor(executor) {}

  std::shared_ptr<IWaylandImageDescriptionPreparationResource> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) override
  {
    ++createCount;
    attempted.push_back(preparation);
    callbacks.push_back(callback);
    if (failCreate)
      return {};
    auto resourceFacts = std::make_shared<ResourceFacts>();
    facts.push_back(resourceFacts);
    return std::make_shared<CFakePreparationResource>(resourceFacts, m_executor);
  }

  void QueueTerminalFailure(size_t index, bool provesTerminalCompletion = true)
  {
    const auto callback = callbacks.at(index);
    const auto resourceFacts = facts.at(index);
    static_cast<void>(m_executor.Enqueue(
        {[callback, resourceFacts, provesTerminalCompletion]
         {
           resourceFacts->terminalFailureProvedNoOwnership = provesTerminalCompletion;
           static_cast<void>(callback.Failed(
               WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE));
         },
         [] {}}));
  }

  CFakeOwnerExecutor& m_executor;
  bool failCreate{false};
  uint32_t createCount{0};
  std::vector<WaylandImageDescriptionPreparationSnapshot> attempted;
  std::vector<CWaylandImageDescriptionPreparationCallback> callbacks;
  std::vector<std::shared_ptr<ResourceFacts>> facts;
};

WaylandImageDescriptionPreparationRequest Request(uint64_t binding = 11,
                                                  uint64_t surface = 12,
                                                  uint64_t request = 13,
                                                  uint64_t qualification = 14)
{
  WaylandImageDescriptionPreparationRequest result;
  result.bindingGeneration = binding;
  result.surfaceLifetimeToken = surface;
  result.outputCommandMailboxGeneration = 14;
  result.transitionGeneration = 15;
  result.rendererGeneration = 16;
  result.displayGeneration = 17;
  result.settingsGeneration = 18;
  result.revocationGeneration = 19;
  result.parameters.encoding = OutputSurfaceEncoding::PQ;
  result.parameters.primaries = OutputColorPrimaries::BT2020;
  result.parameters.transfer = OutputColorTransfer::PQ;
  result.parameters.range = OutputColorRange::FULL;
  result.qualification = {request, qualification};
  return result;
}

WaylandCandidateImageDescriptionIdentity CandidateIdentity(uint64_t capabilityGeneration = 12)
{
  return {{100}, 2, {3, 4}, 5, 6, 7, capabilityGeneration, {8}, {9}};
}

WaylandCandidateImageDescriptionAuthoritySnapshot CandidateAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  WaylandColorCapabilityPublication publication;
  publication.snapshot.status = WaylandColorCapabilityStatus::AVAILABLE;
  publication.snapshot.supportsParametricImageDescription = true;
  publication.snapshot.supportsPqTransfer = true;
  publication.snapshot.supportsBt2020Primaries = true;
  publication.snapshot.supportsPerceptualRenderingIntent = true;
  publication.snapshot.generation = identity.capabilityGeneration;
  publication.activeGlobalName = identity.capabilityGlobalName;
  publication.activeBindingGeneration = identity.capabilityBindingGeneration;
  return {publication, identity.colorManagerOwnerIdentity};
}

std::shared_ptr<CWaylandImageDescriptionPreparation> Create(
    CWaylandImageDescriptionPreparationFactory& factory,
    CFakeOwnerExecutor& executor,
    const WaylandImageDescriptionPreparationRequest& request = Request())
{
  const auto result = factory.Create(request);
  EXPECT_EQ(result.status, WaylandImageDescriptionPreparationCreateStatus::CREATED);
  EXPECT_TRUE(result.IsCreated());
  executor.Drain();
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
  qualification.authorization = {KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION,
                                 {1, 2, 3}, {1, 4}, 5, 6, 7, std::nullopt};
  qualification.preparedResourceGeneration = preparedResourceGeneration;
  return qualification;
}

WaylandAuthoritativeActiveOutputSnapshot ActiveSnapshot(
    const WaylandActivationReceiverQualification& qualification)
{
  return {MakeWaylandAuthoritativeActiveOutputIdentity(qualification),
          WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};
}

WaylandSdrUnsetOutputQualification SdrQualification()
{
  WaylandSdrUnsetOutputQualification qualification;
  qualification.surfaceMailboxRequestGeneration = 101;
  qualification.surfaceLifetimeToken = 301;
  qualification.outputLifetimeGeneration = 401;
  qualification.bindingGeneration = 501;
  qualification.surfaceIdentity = {601};
  qualification.drawable = {701};
  qualification.authorization = {KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION,
                                 {1, 2, 3}, {1, 4}, 5, 6, 7, std::nullopt};
  return qualification;
}

KODI::VIDEO::CurrentOutputAuthorizationCommand SdrCommand(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization,
    uint64_t mailboxGeneration,
    uint64_t qualificationGeneration)
{
  KODI::VIDEO::CurrentOutputAuthorizationCommand command;
  command.authorization = authorization;
  command.policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  command.policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  command.policy.rendererGeneration = authorization.rendererGeneration;
  command.policy.displayGeneration = authorization.displayGeneration;
  command.policy.settingsGeneration = authorization.settingsGeneration;
  command.mailboxGeneration = mailboxGeneration;
  command.qualificationGeneration = qualificationGeneration;
  return command;
}

KODI::VIDEO::CurrentOutputAuthorizationCommand HdrCommand(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization,
    uint64_t mailboxGeneration,
    uint64_t qualificationGeneration)
{
  auto command = SdrCommand(authorization, mailboxGeneration, qualificationGeneration);
  command.policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  command.policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  command.policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  command.policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  return command;
}

KODI::VIDEO::GuiCompositePreparationRequest GuiRequest(
    const KODI::VIDEO::OutputPresentationAuthorization& authorization)
{
  KODI::VIDEO::OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = KODI::VIDEO::OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = authorization.displayGeneration;
  environment.settingsGeneration = authorization.settingsGeneration;
  return {authorization, environment,
          {KODI::VIDEO::GuiCompositeEncoding::SDR_IN_PQ, 203.0F,
           KODI::VIDEO::OutputColorRange::FULL}};
}

KODI::VIDEO::OutputImageDescriptionPreparationCommand HdrPreparationCommand(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  return {command.authorization, command.policy.desiredOutput, {}, command.mailboxGeneration,
          command.qualificationGeneration, 1,
          KODI::VIDEO::OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET,
          1, 1};
}

WaylandSdrTransitionQualification SdrTransitionQualification(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    const WaylandSdrUnsetOutputQualification& desired,
    const WaylandAuthoritativeActiveOutputIdentity& predecessor)
{
  return {command, desired,
          {WaylandSdrTransitionPredecessorKind::HDR_ACTIVE, predecessor}};
}

WaylandActiveOutputPromotionLease Reserve(
    CWaylandActiveOutputTransactionCoordinator& coordinator,
    const WaylandActivationReceiverQualification& qualification)
{
  EXPECT_TRUE(coordinator.QualifyCandidate(qualification, WaylandActivationReceiverStatus::READY));
  WaylandActiveOutputPromotionLease lease;
  EXPECT_EQ(coordinator.ReservePromotion(ActiveSnapshot(qualification), qualification, lease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  return lease;
}

KODI::VIDEO::VideoAuthorityDeferredTargetRequest RevocationRequest(
    KODI::VIDEO::VideoAuthorityRevocationTarget target)
{
  return {target,
          {KODI::VIDEO::VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT,
           KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
               KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
               KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION}};
}
} // namespace

#ifdef HAS_WAYLAND_COLOR_MANAGEMENT
class CColorManagerTestAccess
{
public:
  static std::unique_ptr<CColorManager> Create(CConnection& connection)
  {
    return std::unique_ptr<CColorManager>(
        new CColorManager(connection, CColorManager::TestHarnessTag{}));
  }

  static bool PromoteReadyGuiParticipantAfterPresented(
      CColorManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    using namespace KODI::VIDEO;
    auto& coordinator = *manager.m_activeOutputTransactionCoordinator;
    if (!command.IsTransportValid() || !command.preparation || !command.guiPreparation)
      return false;
    auto physicalPreparation = HdrPreparationCommand(command);
    physicalPreparation.parameters.encoding = command.preparation->metadata.encoding;
    physicalPreparation.parameters.primaries = command.preparation->metadata.primaries;
    physicalPreparation.parameters.transfer = command.preparation->metadata.transfer;
    physicalPreparation.parameters.range = command.preparation->metadata.range;
    if (!physicalPreparation.IsValid())
      return false;

    const auto pending = coordinator.GetPendingOutputSuccessor();
    const auto guiBefore = coordinator.GetGuiParticipantSnapshot();
    if (!pending || pending->command.mailboxGeneration != command.mailboxGeneration ||
        pending->command.qualificationGeneration != command.qualificationGeneration ||
        !SameActivationAuthorization(pending->command.authorization, command.authorization) ||
        !guiBefore || !guiBefore->ready ||
        !SameGuiCompositePreparationRequest(guiBefore->ready->request,
                                            *command.guiPreparation) ||
        !guiBefore->ready->resource.IsValid())
      return false;

    // The Vulkan joined path already exercised native submission and matching PRESENTED feedback
    // for this exact authorization. Complete the ColorManager's own production coordinator
    // promotion with its actual READY GUI candidate, as the Wayland activation owner does; do
    // not manufacture GUI ACTIVE snapshot state or bypass the coordinator's promotion lease.
    auto executor = std::make_shared<CFakeOwnerExecutor>();
    executor->SetExecuteInline(true);
    CFakePreparationBackend backend{*executor};
    CWaylandImageDescriptionPreparationFactory factory{backend, executor};
    WaylandImageDescriptionPreparationRequest preparationRequest;
    preparationRequest.bindingGeneration = 501;
    preparationRequest.surfaceLifetimeToken = 301;
    preparationRequest.outputCommandMailboxGeneration =
        physicalPreparation.outputCommandMailboxGeneration;
    preparationRequest.transitionGeneration = physicalPreparation.transitionGeneration;
    preparationRequest.rendererGeneration = command.authorization.rendererGeneration;
    preparationRequest.displayGeneration = command.authorization.displayGeneration;
    preparationRequest.settingsGeneration = command.authorization.settingsGeneration;
    preparationRequest.revocationGeneration =
        physicalPreparation.collectorQualificationGeneration;
    preparationRequest.parameters = physicalPreparation.parameters;
    preparationRequest.qualification = {physicalPreparation.requestGeneration,
                                        physicalPreparation.collectorQualificationGeneration};
    if (!preparationRequest.IsValid())
      return false;

    const auto created = factory.Create(preparationRequest);
    if (!created.IsCreated())
      return false;
    const auto prepared = created.preparation;
    if (backend.callbacks.empty() ||
        backend.callbacks.back().Ready() != WaylandImageDescriptionCallbackResult::ACCEPTED ||
        prepared->RequestAttachment() != WaylandImageDescriptionAttachmentResult::ACCEPTED)
      return false;

    const auto preparedSnapshot = prepared->GetSnapshot();
    if (preparedSnapshot.state != WaylandImageDescriptionPreparationState::READY ||
        !coordinator.RecordReadyPhysicalPreparation(physicalPreparation,
                                                    preparedSnapshot.preparedResourceGeneration))
      return false;

    WaylandActivationReceiverQualification qualification =
        Qualification(preparedSnapshot.preparedResourceGeneration);
    qualification.surfaceMailboxRequestGeneration = command.mailboxGeneration;
    qualification.imageDescriptionMailboxRequestGeneration =
        physicalPreparation.requestGeneration;
    qualification.surfaceLifetimeToken = preparationRequest.surfaceLifetimeToken;
    qualification.outputLifetimeGeneration = 401;
    qualification.bindingGeneration = preparationRequest.bindingGeneration;
    qualification.authorization = command.authorization;

    const auto candidate = ActiveSnapshot(qualification);
    if (!coordinator.QualifyCandidate(
            qualification, WaylandActivationReceiverStatus::READY,
            physicalPreparation.transitionGeneration, command.mailboxGeneration))
      return false;
    WaylandActiveOutputPromotionLease lease;
    if (coordinator.ReservePromotion(candidate, qualification, lease) !=
        WaylandActiveOutputPromotionStatus::RESERVED)
      return false;
    auto transfer = prepared->TransferReadyForPromotion(preparedSnapshot);
    if (!transfer.IsTransferred() || !transfer.handle ||
        coordinator.PublishProvisional(lease, *transfer.handle) !=
            WaylandActiveOutputPromotionStatus::PUBLISHED)
      return false;

    GuiCompositePromotionLease guiLease;
    const auto guiStatus = coordinator.QualifyReadyGuiPromotion(lease, guiLease);
    if (guiStatus != GuiCompositeParticipantStatus::QUALIFIED &&
        guiStatus != GuiCompositeParticipantStatus::DUPLICATE)
      return false;
    const auto committed = coordinator.CommitPromotion(
        candidate, qualification, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS,
        &guiLease);
    if (committed.status != WaylandActiveOutputPromotionStatus::COMMITTED)
      return false;

    const auto active = coordinator.GetSnapshot();
    const auto guiAfter = coordinator.GetGuiParticipantSnapshot();
    return active && SameActivationAuthorization(active->identity.authorization,
                                                  command.authorization) &&
           guiAfter && guiAfter->active && guiAfter->activePhysicalResourceAvailable &&
           guiAfter->active->resource == guiBefore->ready->resource &&
           SameGuiCompositePreparationRequest(guiAfter->active->request,
                                              *command.guiPreparation);
  }

  static uint64_t InstallIssuedReservation(
      CColorManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      const WaylandSdrUnsetOutputQualification& desired,
      const WaylandSdrTransitionPredecessor& predecessor,
      const WaylandSdrPresentationBinding& binding)
  {
    auto& coordinator = *manager.m_activeOutputTransactionCoordinator;
    if (coordinator.SubmitPendingOutputSuccessor(command) !=
        WaylandPendingOutputSuccessorStatus::ACCEPTED)
      return 0;
    const WaylandSdrTransitionQualification qualification{command, desired, predecessor};
    WaylandSdrTransitionLease lease;
    if (coordinator.ReserveSdrTransition(qualification, lease) !=
            WaylandSdrTransitionReservationStatus::RESERVED ||
        !coordinator.BindSdrTransitionPresentation(lease, qualification, binding))
      return 0;

    const auto claim = manager.m_activationMutationTicketTracker->ClaimOutputMutation(
        WaylandActivationMutationOperation::SDR_UNSET_TRANSITION);
    if (claim.outcome != WaylandActivationMutationOutcome::CLAIMED || claim.ticketId == 0 ||
        !coordinator.BindSdrTransitionTicket(lease, claim.ticketId) ||
        manager.m_activationMutationTicketTracker->BeginMutation(claim.ticketId).outcome !=
            WaylandActivationMutationOutcome::MUTATION_BEGUN)
      return 0;

    manager.m_vulkanRuntimeOwnsSurfaceTransaction = true;
    manager.m_vulkanOwnedSdrTransition = CColorManager::VulkanOwnedSdrTransition{
        lease, [qualification] { return qualification; }, claim.ticketId, false, true, binding};
    return claim.ticketId;
  }

  static bool InstallUnissuedReservation(
      CColorManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      const WaylandSdrUnsetOutputQualification& desired,
      const WaylandSdrTransitionPredecessor& predecessor)
  {
    auto& coordinator = *manager.m_activeOutputTransactionCoordinator;
    if (coordinator.SubmitPendingOutputSuccessor(command) !=
        WaylandPendingOutputSuccessorStatus::ACCEPTED)
      return false;
    const WaylandSdrTransitionQualification qualification{command, desired, predecessor};
    WaylandSdrTransitionLease lease;
    if (coordinator.ReserveSdrTransition(qualification, lease) !=
        WaylandSdrTransitionReservationStatus::RESERVED)
      return false;
    manager.m_vulkanRuntimeOwnsSurfaceTransaction = true;
    manager.m_vulkanOwnedSdrTransition = CColorManager::VulkanOwnedSdrTransition{
        lease, [qualification] { return qualification; }, 0, false, false, std::nullopt};
    return true;
  }

  static CWaylandActiveOutputTransactionCoordinator& Coordinator(
      CColorManager& manager)
  {
    return *manager.m_activeOutputTransactionCoordinator;
  }

  static void RevokeMutationAuthority(CColorManager& manager)
  {
    manager.m_activationMutationTicketTracker->Revoke();
  }

  static void TerminateForSurface(CColorManager& manager, PresentationSurfaceIdentity surface)
  {
    manager.UnsetSurfaceForIdentity(surface);
  }

  static std::optional<WaylandActivationMutationTicketSnapshot> Ticket(
      const CColorManager& manager, uint64_t ticketId)
  {
    return manager.m_activationMutationTicketTracker->GetSnapshot(ticketId);
  }
};

std::unique_ptr<CColorManager> CreateColorManagerTestHarness(CConnection& connection)
{
  return CColorManagerTestAccess::Create(connection);
}

bool PromoteColorManagerReadyGuiParticipantAfterPresentedForTesting(
    CColorManager& manager,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  return CColorManagerTestAccess::PromoteReadyGuiParticipantAfterPresented(manager, command);
}

namespace
{
WaylandSdrPresentationBinding SdrPresentationBinding(
    const WaylandSdrUnsetOutputQualification& desired, uint64_t feedbackId,
    uint64_t imageGeneration)
{
  const KODI::VIDEO::PresentationTargetIdentity target{
      desired.surfaceIdentity,
      desired.drawable,
      {KODI::VIDEO::OutputSurfaceEncoding::SDR,
       KODI::VIDEO::OutputColorPrimaries::BT709,
       KODI::VIDEO::OutputColorTransfer::SDR,
       KODI::VIDEO::OutputColorRange::FULL,
       KODI::VIDEO::OutputEncoding::SDR_BT709},
      {KODI::VIDEO::PresentationTargetComponentModel::RGB,
       KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
       KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN}};
  return {feedbackId, desired.surfaceIdentity, {903}, 904, {905}, target, 907,
          imageGeneration};
}
} // namespace

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrDiscardedFeedbackCanRebindAndSettleExactLaterPresentation)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 171, 31);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  const auto discarded = SdrPresentationBinding(desired, 1001, 2001);
  const auto ticket = CColorManagerTestAccess::InstallIssuedReservation(
      *manager, command, desired, predecessor, discarded);
  ASSERT_NE(ticket, 0U);

  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(discarded, false));
  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->GetActiveOutputSnapshot());
  ASSERT_TRUE(CColorManagerTestAccess::Ticket(*manager, ticket));
  EXPECT_EQ(CColorManagerTestAccess::Ticket(*manager, ticket)->state,
            WaylandActivationMutationTicketState::MUTATION_BEGUN);

  const auto presented = SdrPresentationBinding(desired, 1002, 2002);
  ASSERT_TRUE(manager->IssueVulkanOwnedSdrUnset(presented));
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(presented, true));
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  const auto active = manager->GetActiveOutputSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(active->identity.IsSdrUnset());
  EXPECT_EQ(active->identity.surfaceMailboxRequestGeneration,
            desired.surfaceMailboxRequestGeneration);
  ASSERT_TRUE(CColorManagerTestAccess::Ticket(*manager, ticket));
  EXPECT_EQ(CColorManagerTestAccess::Ticket(*manager, ticket)->terminalOutcome,
            WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
}

// F10: a reserved SDR authority transition may be realized by the exact commit carrying the
// runtime's attached linear SDR description. It commits logical SDR and records that physical
// representation; it never marshals an unset for that commit.
TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrTransitionSettlesWithAttachedLinearSdrDescriptionWitness)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  auto& coordinator = CColorManagerTestAccess::Coordinator(*manager);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 181, 41);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  const auto discarded = SdrPresentationBinding(desired, 1101, 2101);
  const auto ticket = CColorManagerTestAccess::InstallIssuedReservation(
      *manager, command, desired, predecessor, discarded);
  ASSERT_NE(ticket, 0U);
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(discarded, false));

  auto linear = SdrPresentationBinding(desired, 1102, 2102);
  linear.surfaceRepresentation = WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION;
  ASSERT_TRUE(linear.IsValid());
  EXPECT_FALSE(manager->IssueVulkanOwnedSdrUnset(linear))
      << "the unset entry point never accepts a linear representation";
  auto runtimeOwned = linear;
  runtimeOwned.settlementOwner =
      WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET;
  EXPECT_FALSE(runtimeOwned.IsValid()) << "a runtime-owned settlement is always an unset";
  auto runtimeUnset = SdrPresentationBinding(desired, 1103, 2103);
  runtimeUnset.settlementOwner =
      WaylandSdrPresentationSettlementOwner::RUNTIME_DESCRIPTION_UNSET;
  ASSERT_TRUE(runtimeUnset.IsValid());
  EXPECT_FALSE(manager->BindVulkanOwnedSdrDescriptionPresentation(runtimeUnset));
  const auto lease = coordinator.GetSdrTransitionLease();
  ASSERT_TRUE(lease);
  EXPECT_FALSE(coordinator.BindSdrTransitionPresentation(*lease, lease->qualification,
                                                         runtimeUnset))
      << "a runtime-only unset is never an output-authority witness";

  ASSERT_TRUE(manager->BindVulkanOwnedSdrDescriptionPresentation(linear));
  EXPECT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(linear, true));
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));

  const auto active = manager->GetActiveOutputSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(active->identity.IsSdrUnset()) << "logical authority remains SDR";
  ASSERT_TRUE(active->sdrPhysicalCompletion);
  EXPECT_EQ(active->sdrPhysicalCompletion->surfaceRepresentation,
            WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION);
  ASSERT_TRUE(CColorManagerTestAccess::Ticket(*manager, ticket));
  EXPECT_EQ(CColorManagerTestAccess::Ticket(*manager, ticket)->terminalOutcome,
            WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
}

// F10: after a linear witness is DISCARDED, a nonlinear SDR frame cannot reuse the transition's
// earlier mutation. It must marshal a real unset for its own commit; without a surface (this
// fixture) that fails and nothing is bound.
TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrLinearWitnessNeverCoversNonlinearSuccessorWithoutUnset)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  auto& coordinator = CColorManagerTestAccess::Coordinator(*manager);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 191, 51);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  const auto first = SdrPresentationBinding(desired, 1201, 2201);
  ASSERT_NE(CColorManagerTestAccess::InstallIssuedReservation(*manager, command, desired,
                                                              predecessor, first),
            0U);
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(first, false));

  auto linear = SdrPresentationBinding(desired, 1202, 2202);
  linear.surfaceRepresentation = WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION;
  ASSERT_TRUE(manager->BindVulkanOwnedSdrDescriptionPresentation(linear));
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(linear, false));

  const auto nonlinear = SdrPresentationBinding(desired, 1203, 2203);
  EXPECT_FALSE(manager->IssueVulkanOwnedSdrUnset(nonlinear));
  EXPECT_FALSE(coordinator.GetSdrTransitionPresentationBinding());
  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));

  // A later linear frame may still settle the transition truthfully.
  auto laterLinear = SdrPresentationBinding(desired, 1204, 2204);
  laterLinear.surfaceRepresentation =
      WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION;
  ASSERT_TRUE(manager->BindVulkanOwnedSdrDescriptionPresentation(laterLinear));
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(laterLinear, true));
  const auto active = manager->GetActiveOutputSnapshot();
  ASSERT_TRUE(active && active->sdrPhysicalCompletion);
  EXPECT_EQ(active->sdrPhysicalCompletion->surfaceRepresentation,
            WaylandSdrSurfaceRepresentation::ATTACHED_LINEAR_SDR_DESCRIPTION);
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSupersededSdrDiscardedMutationSettlesWithoutLogicalPromotion)
{
  for (const bool revokeTicket : {false, true})
  {
    SCOPED_TRACE(revokeTicket ? "revoked ticket" : "superseded command");

    CConnection connection;
    auto manager = CColorManagerTestAccess::Create(connection);
    auto& coordinator = CColorManagerTestAccess::Coordinator(*manager);

    const auto desired = SdrQualification();
    const auto command = SdrCommand(desired.authorization, 201, 61);
    const WaylandSdrTransitionPredecessor predecessor{
        WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};

    const auto discarded = SdrPresentationBinding(desired, 3001, 4001);
    const auto ticket = CColorManagerTestAccess::InstallIssuedReservation(
        *manager, command, desired, predecessor, discarded);
    ASSERT_NE(ticket, 0U);

    ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(discarded, false));
    ASSERT_FALSE(coordinator.GetSdrTransitionPresentationBinding());

    auto newer = command;
    ++newer.mailboxGeneration;
    ++newer.qualificationGeneration;
    ++newer.authorization.identity.sequence;
    ++newer.authorization.handle.generation;

    ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(newer),
              WaylandPendingOutputSuccessorStatus::ACCEPTED);

    if (revokeTicket)
      CColorManagerTestAccess::RevokeMutationAuthority(*manager);

    const auto lease = coordinator.GetSdrTransitionLease();
    ASSERT_TRUE(lease);

    EXPECT_FALSE(coordinator.ValidateSdrTransitionLease(
        *lease, lease->qualification))
        << "obsolete logical authority must remain invalid";

    ASSERT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
    EXPECT_FALSE(manager->GetActiveOutputSnapshot());
    EXPECT_FALSE(coordinator.GetSupersessionDivergence());

    auto foreignDrawable = desired;
    ++foreignDrawable.drawable.value;

    EXPECT_FALSE(manager->IssueVulkanOwnedSdrUnset(
        SdrPresentationBinding(foreignDrawable, 3002, 4002)))
        << "settlement must not cross drawable authority";

    const auto retry = SdrPresentationBinding(desired, 3003, 4003);

    ASSERT_TRUE(manager->IssueVulkanOwnedSdrUnset(retry))
        << "SUPERSEDED_SDR_SETTLEMENT_REBIND";

    EXPECT_FALSE(coordinator.ValidateSdrTransitionLease(
        *lease, lease->qualification));

    ASSERT_TRUE(coordinator.GetSdrTransitionPresentationBinding());
    EXPECT_EQ(*coordinator.GetSdrTransitionPresentationBinding(), retry);

    const auto pendingTicket =
        CColorManagerTestAccess::Ticket(*manager, ticket);
    ASSERT_TRUE(pendingTicket);
    EXPECT_EQ(pendingTicket->state,
              WaylandActivationMutationTicketState::MUTATION_BEGUN);

    // The old discarded witness cannot settle the newly bound mutation.
    EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(discarded, true));
    EXPECT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(
        desired.surfaceIdentity));

    // Nor may another frame replace the outstanding exact witness.
    EXPECT_FALSE(manager->IssueVulkanOwnedSdrUnset(
        SdrPresentationBinding(desired, 3004, 4004)));

    ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(retry, true))
        << "SUPERSEDED_SDR_PHYSICAL_SETTLEMENT";

    EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
    EXPECT_FALSE(coordinator.GetSdrTransitionLease());
    EXPECT_FALSE(coordinator.GetSdrTransitionPresentationBinding());
    EXPECT_FALSE(manager->GetActiveOutputSnapshot());

    const auto divergence = coordinator.GetSupersessionDivergence();
    ASSERT_TRUE(divergence);
    ASSERT_TRUE(divergence->physicalCompletion);
    EXPECT_EQ(divergence->physicalCompletion->ticketId, ticket);
    ASSERT_TRUE(divergence->transitionPredecessor);
    EXPECT_EQ(divergence->transitionPredecessor->kind,
              WaylandSdrTransitionPredecessorKind::ABSENT);

    const auto successor = coordinator.GetConvergenceSuccessor();
    ASSERT_TRUE(successor);
    EXPECT_EQ(successor->command.mailboxGeneration, newer.mailboxGeneration);
    EXPECT_EQ(successor->command.qualificationGeneration,
              newer.qualificationGeneration);

    const auto completed = CColorManagerTestAccess::Ticket(*manager, ticket);
    ASSERT_TRUE(completed);
    EXPECT_EQ(completed->state, WaylandActivationMutationTicketState::COMPLETE);
    EXPECT_EQ(completed->terminalOutcome,
              revokeTicket
                  ? WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE
                  : WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);

    EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(retry, true));

    GTEST_LOG_(INFO)
        << "SUPERSEDED_SDR_SETTLEMENT_COMPLETE ticket=" << ticket
        << " revoked=" << revokeTicket
        << " successor=" << newer.mailboxGeneration;
  }
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedDiscardedSdrMutationCanSettleOnLaterRuntime)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 211, 71);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};

  const auto previous = SdrPresentationBinding(desired, 3101, 4101);
  const auto ticket = CColorManagerTestAccess::InstallIssuedReservation(
      *manager, command, desired, predecessor, previous);

  ASSERT_NE(ticket, 0U);
  ASSERT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));

  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(previous, false));

  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->GetActiveOutputSnapshot());

  auto successor = previous;
  ++successor.runtimeOwner.value;
  ++successor.runtimeGeneration;
  ++successor.targetGeneration.value;
  ++successor.swapchainGeneration;
  ++successor.feedbackId;
  ++successor.imageGeneration;

  ASSERT_TRUE(manager->IssueVulkanOwnedSdrUnset(successor));

  EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(previous, true));
  EXPECT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));

  const auto pending = CColorManagerTestAccess::Ticket(*manager, ticket);
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->state, WaylandActivationMutationTicketState::MUTATION_BEGUN);

  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(successor, true));

  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));

  const auto active = manager->GetActiveOutputSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(active->identity.IsSdrUnset());

  const auto completed = CColorManagerTestAccess::Ticket(*manager, ticket);
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->terminalOutcome,
            WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);

  EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(successor, true));
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrPendingFeedbackIdentityCannotBeReplacedByLaterFrame)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 172, 32);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  const auto first = SdrPresentationBinding(desired, 1101, 2101);
  const auto ticket = CColorManagerTestAccess::InstallIssuedReservation(
      *manager, command, desired, predecessor, first);
  ASSERT_NE(ticket, 0U);
  ASSERT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));

  const auto later = SdrPresentationBinding(desired, 1102, 2102);
  EXPECT_FALSE(manager->IssueVulkanOwnedSdrUnset(later));
  EXPECT_TRUE(manager->HasPendingVulkanOwnedSdrPresentation(desired.surfaceIdentity));
  ASSERT_TRUE(manager->ReconcileVulkanOwnedSdrPresentation(first, true));
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(later, true));
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrSurfaceTerminationReleasesOnlyExactGenerationReservation)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  auto oldDesired = SdrQualification();
  const auto oldCommand = SdrCommand(oldDesired.authorization, 181, 41);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  const auto oldBinding = SdrPresentationBinding(oldDesired, 1101, 2101);
  const auto oldTicket = CColorManagerTestAccess::InstallIssuedReservation(
      *manager, oldCommand, oldDesired, predecessor, oldBinding);
  ASSERT_NE(oldTicket, 0U);

  auto replacementSurface = oldDesired.surfaceIdentity;
  ++replacementSurface.generation;
  CColorManagerTestAccess::TerminateForSurface(*manager, replacementSurface);
  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(oldDesired.surfaceIdentity));

  CColorManagerTestAccess::TerminateForSurface(*manager, oldDesired.surfaceIdentity);
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(oldDesired.surfaceIdentity));
  EXPECT_FALSE(manager->GetActiveOutputSnapshot())
      << "surface termination releases the pending reservation without committing it";
  ASSERT_TRUE(CColorManagerTestAccess::Ticket(*manager, oldTicket));
  EXPECT_EQ(CColorManagerTestAccess::Ticket(*manager, oldTicket)->terminalOutcome,
            WaylandActivationMutationOutcome::MUTATION_FAILED);

  auto newDesired = oldDesired;
  newDesired.surfaceIdentity = replacementSurface;
  ++newDesired.surfaceMailboxRequestGeneration;
  ++newDesired.surfaceLifetimeToken;
  ++newDesired.drawable.value;
  const auto newCommand = SdrCommand(newDesired.authorization, 182, 42);
  const auto newBinding = SdrPresentationBinding(newDesired, 1102, 2102);
  ASSERT_NE(CColorManagerTestAccess::InstallIssuedReservation(
                *manager, newCommand, newDesired, predecessor, newBinding),
            0U);

  // A late teardown notification for the old surface cannot consume or block the new generation.
  CColorManagerTestAccess::TerminateForSurface(*manager, oldDesired.surfaceIdentity);
  EXPECT_FALSE(manager->ReconcileVulkanOwnedSdrPresentation(oldBinding, true));
  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(replacementSurface));
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(oldDesired.surfaceIdentity));

  CColorManagerTestAccess::TerminateForSurface(*manager, replacementSurface);
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(replacementSurface));
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedUnissuedSdrReservationSurvivesUntilSupersessionOrSurfaceTeardown)
{
  CConnection connection;
  auto manager = CColorManagerTestAccess::Create(connection);
  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 191, 51);
  const WaylandSdrTransitionPredecessor predecessor{
      WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt};
  ASSERT_TRUE(CColorManagerTestAccess::InstallUnissuedReservation(
      *manager, command, desired, predecessor));

  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->GetActiveOutputSnapshot())
      << "opening an unsent reservation does not publish physical colour authority";

  auto otherSurface = desired.surfaceIdentity;
  ++otherSurface.generation;
  CColorManagerTestAccess::TerminateForSurface(*manager, otherSurface);
  EXPECT_TRUE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity))
      << "an unrelated surface teardown cannot consume the reservation";

  CColorManagerTestAccess::TerminateForSurface(*manager, desired.surfaceIdentity);
  EXPECT_FALSE(manager->HasOpenVulkanSdrReservation(desired.surfaceIdentity));
  EXPECT_FALSE(manager->GetActiveOutputSnapshot())
      << "surface teardown retires the unissued obligation without claiming SDR was presented";
}
#endif // HAS_WAYLAND_COLOR_MANAGEMENT

TEST(TestWaylandImageDescriptionPreparation, CreationAllocatesOnePhysicalLifetimeAndPrepares)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto snapshot = preparation->GetSnapshot();
  EXPECT_EQ(snapshot.state, WaylandImageDescriptionPreparationState::PREPARING);
  EXPECT_EQ(snapshot.preparedResourceGeneration, 1U);
  ASSERT_EQ(backend.facts.size(), 1U);
  EXPECT_EQ(backend.facts.front()->armCount, 1U);
  EXPECT_EQ(backend.createCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, ValidationAndCreateFailureDoNotConsumeGeneration)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto invalid = Request();
  invalid.bindingGeneration = 0;
  EXPECT_EQ(factory.Create(invalid).status,
            WaylandImageDescriptionPreparationCreateStatus::INVALID_REQUEST);
  EXPECT_EQ(backend.createCount, 0U);

  backend.failCreate = true;
  EXPECT_EQ(factory.Create(Request()).status,
            WaylandImageDescriptionPreparationCreateStatus::PHYSICAL_CREATE_FAILED);
  backend.failCreate = false;
  const auto preparation = Create(factory, *executor);
  EXPECT_EQ(preparation->GetSnapshot().preparedResourceGeneration, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, ReadyAndPlainFailedAreOneWay)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto ready = Create(factory, *executor);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::DUPLICATE);
  EXPECT_EQ(backend.callbacks[0].Failed(), WaylandImageDescriptionCallbackResult::STALE);
  EXPECT_EQ(ready->GetSnapshot().state, WaylandImageDescriptionPreparationState::READY);

  const auto failed = Create(factory, *executor);
  EXPECT_EQ(backend.callbacks[1].Failed(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(backend.callbacks[1].Failed(), WaylandImageDescriptionCallbackResult::DUPLICATE);
  EXPECT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::STALE);
  EXPECT_EQ(failed->GetSnapshot().state, WaylandImageDescriptionPreparationState::FAILED);
  EXPECT_FALSE(failed->GetPhysicalCompletionRecord()->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[1]->releaseAfterTerminalFailureCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparation, ReadyAttachmentQueuesAndExecutesOnOwnerThread)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);

  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  unsigned int completionCount{};
  bool completionObservedMarshalled{};
  EXPECT_EQ(preparation->RequestAttachment([&] {
              ++completionCount;
              completionObservedMarshalled =
                  preparation->CandidateAttachmentState() ==
                  WaylandCandidateImageDescriptionAttachmentState::MARSHALLED;
            }),
            WaylandImageDescriptionAttachmentResult::ACCEPTED);
  EXPECT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::DUPLICATE);
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
  EXPECT_EQ(completionCount, 0U) << "owner completion must not run before task dispatch";

  executor->Drain();
  EXPECT_EQ(backend.facts[0]->attachCount, 1U);
  EXPECT_FALSE(backend.facts[0]->attachedOffOwnerThread);
  EXPECT_EQ(completionCount, 1U);
  EXPECT_TRUE(completionObservedMarshalled)
      << "owner completion must observe the publication made by the attachment task";
  EXPECT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::DUPLICATE);
}

TEST(TestWaylandImageDescriptionPreparation,
     ReadyPromotionTransferIsOneShotAndPromotedDestructorDoesNotRetire)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  const auto expected = preparation->GetSnapshot();
  auto transfer = preparation->TransferReadyForPromotion(expected);
  ASSERT_TRUE(transfer.IsTransferred());
  EXPECT_EQ(preparation->GetSnapshot().state, WaylandImageDescriptionPreparationState::PROMOTED);
  EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::STALE);
  EXPECT_EQ(preparation->TransferReadyForPromotion(expected).status,
            WaylandImageDescriptionPromotionTransferStatus::DUPLICATE);

  preparation.reset();
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  ASSERT_TRUE(transfer.handle);
  EXPECT_EQ(transfer.handle->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     CoordinatorRevocationAfterTransferRetiresProvisionalWithoutLogicalPromotion)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto lease = Reserve(coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_TRUE(transfer.handle);
  ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);

  auto revoked = coordinator.RevokeTransaction();
  EXPECT_TRUE(revoked.logicalAuthorityRevoked == false);
  EXPECT_TRUE(revoked.retirementAttemptRequired);
  const auto retirements = coordinator.RetryPendingRetirements();
  ASSERT_EQ(retirements.size(), 1U);
  EXPECT_EQ(retirements.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_FALSE(coordinator.GetSnapshot());
}

TEST(TestWaylandImageDescriptionPreparation,
     StaleFinalCommitRetiresProvisionalAndPreservesPriorLogicalState)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto lease = Reserve(coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_TRUE(transfer.handle);
  ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);

  auto staleQualification = qualification;
  ++staleQualification.outputLifetimeGeneration;
  EXPECT_EQ(coordinator.CommitPromotion(ActiveSnapshot(qualification), staleQualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::STALE);
  EXPECT_FALSE(coordinator.GetSnapshot());
  auto abandoned = coordinator.AbortPromotion(lease);
  EXPECT_TRUE(abandoned.cancelled);
  EXPECT_TRUE(abandoned.retirementAttemptRequired);
  const auto retirements = coordinator.RetryPendingRetirements();
  ASSERT_EQ(retirements.size(), 1U);
  EXPECT_EQ(retirements.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     PreparingGuiRequestBlocksRequiredImageDescriptionPromotionCommit)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto command = HdrCommand(qualification.authorization, 31, 7);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.RequestGuiCandidate(GuiRequest(qualification.authorization)),
            KODI::VIDEO::GuiCompositeParticipantStatus::ACCEPTED);
  const auto gui = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(gui);
  EXPECT_EQ(gui->state, KODI::VIDEO::GuiCompositeParticipantState::PREPARING);
  EXPECT_FALSE(coordinator.CanBeginImagePromotionWithGui(command.authorization));

  const auto lease = Reserve(coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_EQ(coordinator.CommitPromotion(ActiveSnapshot(qualification), qualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::STALE);
  EXPECT_FALSE(coordinator.GetSnapshot());
  const auto stillPreparing = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(stillPreparing);
  EXPECT_EQ(stillPreparing->state, KODI::VIDEO::GuiCompositeParticipantState::PREPARING);
  const auto aborted = coordinator.AbortPromotion(lease);
  EXPECT_TRUE(aborted.cancelled);
  EXPECT_TRUE(aborted.retirementAttemptRequired);
  ASSERT_EQ(coordinator.RetryPendingRetirements().size(), 1U);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     ActiveHdrEncodingRequiresMatchingCommittedPhysicalPreparation)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto resourceGeneration = preparation->GetSnapshot().preparedResourceGeneration;
  const auto qualification = Qualification(resourceGeneration);
  const auto command = HdrCommand(qualification.authorization, 31, 7);
  const KODI::VIDEO::OutputImageDescriptionPreparationCommand physical{
      command.authorization, command.policy.desiredOutput,
      {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
       OutputColorRange::FULL, {}},
      command.mailboxGeneration, command.qualificationGeneration, 1,
      KODI::VIDEO::OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL,
      0, 1};
  ASSERT_TRUE(physical.IsValid());
  ASSERT_TRUE(coordinator.RecordReadyPhysicalPreparation(physical, resourceGeneration));

  const auto lease = Reserve(coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(qualification), qualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto active = coordinator.GetSnapshot();
  ASSERT_TRUE(active && active->committedEncoding);
  EXPECT_EQ(*active->committedEncoding, OutputSurfaceEncoding::PQ);
}

TEST(TestWaylandImageDescriptionPreparation,
     EquivalentActiveGuiResourceRequalificationUsesCoordinatorOwnedResource)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  // Establish a genuine ACTIVE image-description output and GUI participant resource through
  // the same coordinator APIs used by production promotion.
  auto firstPreparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto firstQualification = Qualification(firstPreparation->GetSnapshot().preparedResourceGeneration);
  auto firstCommand = HdrCommand(firstQualification.authorization, 31, 7);
  firstCommand.guiPreparation = GuiRequest(firstQualification.authorization);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(firstCommand, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto firstGui = *firstCommand.guiPreparation;
  ASSERT_EQ(coordinator.ReportGuiCandidatePreparation(
                firstGui, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY,
                KODI::VIDEO::GuiCompositeResourceIdentity{71}),
            KODI::VIDEO::GuiCompositeParticipantStatus::READY);

  const auto firstLease = Reserve(coordinator, firstQualification);
  auto firstTransfer = firstPreparation->TransferReadyForPromotion(
      firstPreparation->GetSnapshot());
  ASSERT_TRUE(firstTransfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(firstLease, *firstTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  KODI::VIDEO::GuiCompositePromotionLease firstGuiLease;
  ASSERT_EQ(coordinator.QualifyReadyGuiPromotion(firstLease, firstGuiLease),
            KODI::VIDEO::GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(coordinator.CommitPromotion(
                ActiveSnapshot(firstQualification), firstQualification,
                WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS, &firstGuiLease)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto activeBefore = coordinator.GetSnapshot();
  ASSERT_TRUE(activeBefore);
  const auto guiBefore = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(guiBefore);
  ASSERT_TRUE(guiBefore->active);
  ASSERT_TRUE(guiBefore->activePhysicalResourceAvailable);
  const auto retainedGuiResource = guiBefore->active->resource;

  // A drawable successor changes exact frame authority while preserving all physical GUI
  // preparation facts. Admission requalifies the active resource; a second request mirrors the
  // production adapter's explicit coordinator request after the output command is published.
  auto successorAuthorization = firstQualification.authorization;
  ++successorAuthorization.identity.sequence;
  ++successorAuthorization.handle.generation;
  const auto successorRequest = GuiRequest(successorAuthorization);
  auto successorCommand = HdrCommand(successorAuthorization, 32, 8);
  successorCommand.guiPreparation = successorRequest;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successorCommand, true),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.RequestGuiCandidate(successorRequest),
            KODI::VIDEO::GuiCompositeParticipantStatus::REQUALIFIED);

  const auto requalified = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(requalified);
  EXPECT_TRUE(requalified->activePhysicalResourceAvailable);
  EXPECT_EQ(requalified->active->resource, retainedGuiResource);
  ASSERT_TRUE(requalified->requalifying);
  EXPECT_TRUE(KODI::VIDEO::SameGuiCompositePreparationRequest(
      *requalified->requalifying, successorRequest));
  EXPECT_TRUE(KODI::VIDEO::IsExactReusableActiveGuiCompositeRequalification(
      *requalified, successorRequest));

  // This is the observed A16 failure: no PREPARING resource exists, so READY reporting is
  // correctly stale. The caller must recognize the exact reusable ACTIVE resource instead.
  EXPECT_EQ(coordinator.ReportGuiCandidatePreparation(
                successorRequest, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY,
                KODI::VIDEO::GuiCompositeResourceIdentity{72}),
            KODI::VIDEO::GuiCompositeParticipantStatus::STALE);
  auto staleLogicalRequest = successorRequest;
  ++staleLogicalRequest.authorization.identity.sequence;
  EXPECT_FALSE(KODI::VIDEO::IsExactReusableActiveGuiCompositeRequalification(
      *requalified, staleLogicalRequest));
  auto changedEnvironment = successorRequest;
  ++changedEnvironment.environment.settingsGeneration;
  EXPECT_FALSE(KODI::VIDEO::IsExactReusableActiveGuiCompositeRequalification(
      *requalified, changedEnvironment));
  EXPECT_TRUE(KODI::VIDEO::IsExactReusableActiveGuiCompositeRequalification(
      *requalified, successorRequest));

  // Physical output authority remains at the predecessor until the independently qualified
  // successor is committed. That commit consumes the exact GUI requalification and leaves the
  // single equivalent GUI resource active; no replacement resource is fabricated.
  auto secondPreparation = Create(factory, *executor, Request(21, 22, 23, 24));
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto secondQualification = Qualification(secondPreparation->GetSnapshot().preparedResourceGeneration);
  secondQualification.authorization = successorAuthorization;
  const auto secondLease = Reserve(coordinator, secondQualification);
  auto secondTransfer = secondPreparation->TransferReadyForPromotion(
      secondPreparation->GetSnapshot());
  ASSERT_TRUE(secondTransfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(secondLease, *secondTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      coordinator.GetSnapshot()->identity, activeBefore->identity));
  const auto committed = coordinator.CommitPromotion(
      ActiveSnapshot(secondQualification), secondQualification,
      WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(committed.status, WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_TRUE(committed.retirementAttemptRequired);

  const auto activeAfter = coordinator.GetSnapshot();
  ASSERT_TRUE(activeAfter);
  EXPECT_TRUE(SameActivationAuthorization(activeAfter->identity.authorization,
                                         successorAuthorization));
  const auto guiAfter = coordinator.GetGuiParticipantSnapshot();
  ASSERT_TRUE(guiAfter);
  ASSERT_TRUE(guiAfter->active);
  EXPECT_EQ(guiAfter->active->resource, retainedGuiResource);
  EXPECT_TRUE(KODI::VIDEO::SameGuiCompositePreparationRequest(
      guiAfter->active->request, successorRequest));
  EXPECT_FALSE(guiAfter->requalifying);

  static_cast<void>(coordinator.RetryPendingRetirements());
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation,
     AuthoritativeCommitInstallsPhysicalAndLogicalStateBeforeRetiringPreviousLkg)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  auto first = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto firstQualification = Qualification(first->GetSnapshot().preparedResourceGeneration);
  const auto firstLease = Reserve(coordinator, firstQualification);
  auto firstTransfer = first->TransferReadyForPromotion(first->GetSnapshot());
  ASSERT_TRUE(firstTransfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(firstLease, *firstTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_EQ(coordinator.CommitPromotion(ActiveSnapshot(firstQualification), firstQualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto second = Create(factory, *executor, Request());
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto secondQualification = Qualification(second->GetSnapshot().preparedResourceGeneration);
  const auto secondLease = Reserve(coordinator, secondQualification);
  auto secondTransfer = second->TransferReadyForPromotion(second->GetSnapshot());
  ASSERT_TRUE(secondTransfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(secondLease, *secondTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  auto committed = coordinator.CommitPromotion(
      ActiveSnapshot(secondQualification), secondQualification,
      WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(committed.status, WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_TRUE(committed.retirementAttemptRequired);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
            secondQualification.preparedResourceGeneration);
  // Synthetic promotions without a recorded physical description must not
  // manufacture the output encoding from the active HDR state alone.
  EXPECT_FALSE(coordinator.GetSnapshot()->committedEncoding.has_value());
  const auto oldLkgCleanup = coordinator.GetCleanupObservation(0);
  ASSERT_TRUE(oldLkgCleanup);
  EXPECT_EQ(oldLkgCleanup->preparedResourceGeneration,
            firstQualification.preparedResourceGeneration);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(oldLkgCleanup->identity,
                                                            ActiveSnapshot(firstQualification).identity));
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  const auto retirements = coordinator.RetryPendingRetirements();
  ASSERT_EQ(retirements.size(), 1U);
  EXPECT_EQ(retirements.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     NonAuthoritativePhysicalCompletionRecordsObligationAndClosesCandidateAdmission)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto activeQualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto lease = Reserve(coordinator, activeQualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(activeQualification), activeQualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto candidate = ActiveSnapshot(activeQualification).identity;
  ASSERT_TRUE(candidate.imageDescription);
  ++candidate.imageDescription->imageDescriptionMailboxRequestGeneration;
  ++candidate.imageDescription->preparedResourceGeneration;
  EXPECT_TRUE(coordinator.RecordNonAuthoritativePhysicalCompletion(
      candidate, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  EXPECT_TRUE(coordinator.GetRestorationObligation());
  EXPECT_FALSE(coordinator.CanStartPhysicalCandidate());
  auto work = coordinator.CloseAndExtract();
  EXPECT_TRUE(work.retirementAttemptRequired);
  const auto retirements = coordinator.RetryPendingRetirements();
  ASSERT_EQ(retirements.size(), 1U);
  EXPECT_EQ(retirements.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation,
     PreNativeRestorationLeaseAndOwnerTaskAreExactAndTeardownSafe)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto activeQualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, activeQualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(activeQualification), activeQualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto sdr = SdrQualification();
  ASSERT_TRUE(coordinator->QualifySdrUnsetCandidate(sdr));
  EXPECT_EQ(coordinator->CommitSdrUnsetLogicalModel(
                {MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr),
                 WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE},
                sdr, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::PHYSICAL_TRANSITION_REQUIRED);
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsImageDescription());

  auto candidate = ActiveSnapshot(activeQualification).identity;
  ASSERT_TRUE(candidate.imageDescription);
  ++candidate.imageDescription->imageDescriptionMailboxRequestGeneration;
  ++candidate.imageDescription->preparedResourceGeneration;
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      candidate, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());

  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
      ActiveSnapshot(activeQualification).identity};
  WaylandActiveOutputRestorationLease restorationLease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, restorationLease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  WaylandActiveOutputRestorationLease duplicateLease;
  EXPECT_EQ(coordinator->ClaimRestoration(restoreQualification, duplicateLease),
            WaylandActiveOutputRestorationClaimStatus::DUPLICATE);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t wouldMutate{0};
  ASSERT_EQ(barrier.Enqueue(executor, coordinator, restorationLease,
                            [restoreQualification] { return restoreQualification; },
                            [&wouldMutate] { ++wouldMutate; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  EXPECT_EQ(barrier.OutstandingTaskCount(), 1U);
  executor->Drain();
  EXPECT_EQ(wouldMutate, 1U);
  EXPECT_EQ(barrier.OutstandingTaskCount(), 0U);

  WaylandActiveOutputRestorationLease rejectedLease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, rejectedLease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(barrier.Enqueue(executor, coordinator, rejectedLease,
                            [restoreQualification] { return restoreQualification; },
                            [&wouldMutate] { ++wouldMutate; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED);
  EXPECT_TRUE(coordinator->GetRestorationObligation());
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());
  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);

  EXPECT_TRUE(barrier.CloseAndDrain(std::chrono::milliseconds{0}));
  EXPECT_TRUE(coordinator->GetRestorationObligation());
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());
  const auto shutdown = coordinator->CloseAndExtract();
  EXPECT_TRUE(shutdown.retirementAttemptRequired);
  static_cast<void>(coordinator->RetryPendingRetirements());
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation,
     PreNativeRestorationTaskRevocationAndStalenessPreventWouldMutate)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(qualification), qualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);
  auto candidate = ActiveSnapshot(qualification).identity;
  ASSERT_TRUE(candidate.imageDescription);
  ++candidate.imageDescription->preparedResourceGeneration;
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      candidate, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));

  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
      ActiveSnapshot(qualification).identity};
  WaylandActiveOutputRestorationLease lease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t wouldMutate{0};
  auto staleQualification = restoreQualification;
  ++staleQualification.activeIdentity.outputLifetimeGeneration;
  ASSERT_EQ(barrier.Enqueue(executor, coordinator, lease,
                            [staleQualification] { return staleQualification; },
                            [&wouldMutate] { ++wouldMutate; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(wouldMutate, 0U);

  WaylandActiveOutputRestorationLease revokedLease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, revokedLease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  ASSERT_EQ(barrier.Enqueue(executor, coordinator, revokedLease,
                            [restoreQualification] { return restoreQualification; },
                            [&wouldMutate] { ++wouldMutate; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  static_cast<void>(coordinator->RevokeTransaction());
  EXPECT_FALSE(barrier.CloseAndDrain(std::chrono::milliseconds{0}));
  executor->Drain();
  EXPECT_EQ(wouldMutate, 0U);
  EXPECT_TRUE(barrier.CloseAndDrain(std::chrono::milliseconds{0}));
  static_cast<void>(coordinator->RetryPendingRetirements());
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation,
     SdrTransitionPreflightRetainsExactHdrPredecessorAndNeverMutatesNatively)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, hdr);
  auto transferred = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transferred.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transferred.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 31, 7);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification =
      SdrTransitionQualification(command, desired, ActiveSnapshot(hdr).identity);
  ASSERT_TRUE(qualification.IsValid());
  EXPECT_NE(qualification.desired.authorization.identity.sequence, 0U);
  EXPECT_FALSE(MakeWaylandAuthoritativeSdrUnsetOutputIdentity(qualification.desired).imageDescription);

  auto wrongPhysical = qualification;
  ASSERT_TRUE(wrongPhysical.predecessor.activeIdentity->imageDescription);
  ++wrongPhysical.predecessor.activeIdentity->imageDescription->preparedResourceGeneration;
  WaylandSdrTransitionLease wrongPhysicalLease;
  EXPECT_EQ(coordinator->ReserveSdrTransition(wrongPhysical, wrongPhysicalLease),
            WaylandSdrTransitionReservationStatus::STALE);

  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());
  WaylandSdrTransitionLease duplicate;
  EXPECT_EQ(coordinator->ReserveSdrTransition(qualification, duplicate),
            WaylandSdrTransitionReservationStatus::DUPLICATE);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t wouldMutate{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueSdrTransitionPreflight(
                executor, coordinator, tickets, lease, [qualification] { return qualification; },
                [&wouldMutate] { ++wouldMutate; },
                [&terminal](WaylandActivationMutationOutcome outcome) { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(wouldMutate, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(coordinator->GetSdrTransitionLease());
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
  EXPECT_EQ(backend.facts[0]->restoreCount, 0U);

  auto newer = command;
  ++newer.mailboxGeneration;
  ++newer.qualificationGeneration;
  newer.authorization.identity.sequence = 3;
  newer.authorization.handle.generation = 5;
  newer.policy.rendererGeneration = newer.authorization.rendererGeneration;
  newer.policy.displayGeneration = newer.authorization.displayGeneration;
  newer.policy.settingsGeneration = newer.authorization.settingsGeneration;

  WaylandSdrTransitionLease staleDuringBeginLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, staleDuringBeginLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  uint32_t staleWouldMutate{0};
  WaylandActivationMutationOutcome staleTerminal{WaylandActivationMutationOutcome::INVALID};
  WaylandPendingOutputSuccessorStatus successorStatus{WaylandPendingOutputSuccessorStatus::INVALID};
  ASSERT_EQ(
      barrier.EnqueueSdrTransitionPreflight(
          executor, coordinator, tickets, staleDuringBeginLease,
          [qualification] { return qualification; }, [&staleWouldMutate] { ++staleWouldMutate; },
          [&staleTerminal](WaylandActivationMutationOutcome outcome) { staleTerminal = outcome; },
          [&coordinator, &newer, &successorStatus] {
            successorStatus = coordinator->SubmitPendingOutputSuccessor(newer);
          }),
      WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(successorStatus, WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(staleWouldMutate, 0U);
  EXPECT_EQ(staleTerminal, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(coordinator->GetSdrTransitionLease());

  WaylandSdrTransitionLease staleLease;
  EXPECT_EQ(coordinator->ReserveSdrTransition(qualification, staleLease),
            WaylandSdrTransitionReservationStatus::STALE);
  EXPECT_EQ(wouldMutate, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     SdrTransitionSupersessionRetainsOneImmutableHdrDivergenceAndLatestSuccessor)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, hdr);
  auto transferred = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transferred.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transferred.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto attempted = SdrCommand(desired.authorization, 41, 8);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(attempted),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification =
      SdrTransitionQualification(attempted, desired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator->BindSdrTransitionTicket(lease, 91));

  auto successor = SdrCommand({KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION,
                               {1, 3, 3}, {1, 5}, 5, 6, 7, std::nullopt},
                              42, 8);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(successor),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_TRUE(coordinator->RecordSdrTransitionSupersession(
      lease, {91, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE}));
  EXPECT_TRUE(coordinator->RecordSdrTransitionSupersession(
      lease, {91, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE}));
  EXPECT_FALSE(coordinator->RecordSdrTransitionSupersession(
      lease, {92, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE}));
  const auto divergence = coordinator->GetSupersessionDivergence();
  ASSERT_TRUE(divergence);
  ASSERT_TRUE(divergence->attemptedSdrTransition);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(divergence->priorActive,
                                                            ActiveSnapshot(hdr).identity));
  EXPECT_TRUE(SameActivationAuthorization(divergence->priorActive.authorization, hdr.authorization));
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());

  auto latest = successor;
  latest.mailboxGeneration = 43;
  latest.qualificationGeneration = 9;
  latest.authorization.identity.sequence = 4;
  latest.authorization.handle.generation = 6;
  latest.policy.rendererGeneration = latest.authorization.rendererGeneration;
  latest.policy.displayGeneration = latest.authorization.displayGeneration;
  latest.policy.settingsGeneration = latest.authorization.settingsGeneration;
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(latest),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto convergence = coordinator->GetConvergenceSuccessor();
  ASSERT_TRUE(convergence);
  EXPECT_EQ(convergence->command.mailboxGeneration, latest.mailboxGeneration);
  EXPECT_EQ(coordinator->SubmitPendingOutputSuccessor(successor),
            WaylandPendingOutputSuccessorStatus::STALE);
  EXPECT_TRUE(coordinator->GetSupersessionDivergence());

  static_cast<void>(coordinator->RevokeTransaction());
  EXPECT_FALSE(coordinator->GetSdrTransitionLease());
  EXPECT_FALSE(coordinator->GetSupersessionDivergence());
  EXPECT_FALSE(coordinator->GetPendingOutputSuccessor());
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeSdrTransitionCommitsOnlyAfterPhysicalSuccessAndRetiresHdrAfterward)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, hdr);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 61, 10);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification =
      SdrTransitionQualification(command, desired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t unsetCount{0};
  bool hdrStillActiveAtBegin{false};
  bool hdrStillActiveAtNative{false};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  WaylandSdrTransitionCommitResult commit;
  ASSERT_EQ(
      barrier.EnqueueNativeSdrTransition(
          executor, coordinator, tickets, lease, [qualification] { return qualification; },
          [&]
          {
            ++unsetCount;
            const auto active = coordinator->GetSnapshot();
            hdrStillActiveAtNative = active && active->identity.IsImageDescription();
            return true;
          },
          [&](uint64_t, WaylandActivationMutationOutcome outcome,
              WaylandSdrTransitionCommitResult result)
          {
            terminal = outcome;
            commit = result;
          },
          [&]
          {
            const auto active = coordinator->GetSnapshot();
            hdrStillActiveAtBegin = active && active->identity.IsImageDescription();
          }),
      WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();

  EXPECT_TRUE(hdrStillActiveAtBegin);
  EXPECT_TRUE(hdrStillActiveAtNative);
  EXPECT_EQ(unsetCount, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
  EXPECT_EQ(commit.status, WaylandSdrTransitionCommitStatus::COMMITTED);
  EXPECT_TRUE(commit.retirementAttemptRequired);
  const auto active = coordinator->GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE);
  EXPECT_TRUE(active->identity.IsSdrUnset());
  EXPECT_FALSE(active->identity.imageDescription);
  EXPECT_TRUE(coordinator->GetCleanupObservation(0));
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  const auto rejectedRetirement = coordinator->RetryPendingRetirements();
  ASSERT_EQ(rejectedRetirement.size(), 1U);
  EXPECT_EQ(rejectedRetirement.front(), WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED);
  ASSERT_TRUE(coordinator->GetCleanupObservation(0));
  EXPECT_FALSE(coordinator->GetCleanupObservation(0)->completion->GetSnapshot().complete);
  EXPECT_FALSE(coordinator->IsPreparedResourceTerminal(
      hdr.preparedResourceGeneration));
  EXPECT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsSdrUnset());

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
  static_cast<void>(coordinator->RetryPendingRetirements());
  executor->Drain();
  ASSERT_TRUE(coordinator->GetCleanupObservation(0));
  EXPECT_TRUE(coordinator->GetCleanupObservation(0)->completion->GetSnapshot().complete);
  EXPECT_TRUE(coordinator->IsPreparedResourceTerminal(
      hdr.preparedResourceGeneration));

  const WaylandSdrTransitionQualification sdrDuplicate{
      qualification.command, qualification.desired,
      {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, active->identity}};
  WaylandSdrTransitionLease duplicate;
  EXPECT_EQ(coordinator->ReserveSdrTransition(sdrDuplicate, duplicate),
            WaylandSdrTransitionReservationStatus::DUPLICATE);
}

TEST(TestWaylandImageDescriptionPreparation,
     VulkanOwnedSdrTransitionRequiresExactPresentedSubmissionWitness)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(coordinator, hdr);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(hdr), hdr,
                                       WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 151, 19);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification =
      SdrTransitionQualification(command, desired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(lease, 901));

  const KODI::VIDEO::PresentationTargetIdentity targetIdentity{
      desired.surfaceIdentity,
      desired.drawable,
      {KODI::VIDEO::OutputSurfaceEncoding::SDR,
       KODI::VIDEO::OutputColorPrimaries::BT709,
       KODI::VIDEO::OutputColorTransfer::SDR,
       KODI::VIDEO::OutputColorRange::FULL,
       KODI::VIDEO::OutputEncoding::SDR_BT709},
      {KODI::VIDEO::PresentationTargetComponentModel::RGB,
       KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
       KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN}};
  const WaylandSdrPresentationBinding binding{902, desired.surfaceIdentity, {903}, 904, {905},
                                              targetIdentity, 907, 908};
  ASSERT_TRUE(binding.IsValid());
  ASSERT_TRUE(coordinator.BindSdrTransitionPresentation(lease, qualification, binding));

  const WaylandSdrTransitionPhysicalCompletionEvidence evidence{
      901, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS};
  ASSERT_TRUE(coordinator.ClearSdrTransitionPresentationBinding(lease, binding));
  EXPECT_FALSE(coordinator.GetSdrTransitionPresentationBinding());
  EXPECT_EQ(coordinator.CommitSdrTransition(lease, qualification, evidence, &binding).status,
            WaylandSdrTransitionCommitStatus::STALE)
      << "a discarded attempt clears only its witness and cannot settle the reservation";
  ASSERT_TRUE(coordinator.BindSdrTransitionPresentation(lease, qualification, binding));
  EXPECT_EQ(coordinator.CommitSdrTransition(lease, qualification, evidence).status,
            WaylandSdrTransitionCommitStatus::STALE)
      << "mutation completion alone is not the exact PRESENTED witness";

  auto wrongFeedback = binding;
  ++wrongFeedback.feedbackId;
  EXPECT_EQ(coordinator.CommitSdrTransition(lease, qualification, evidence, &wrongFeedback).status,
            WaylandSdrTransitionCommitStatus::STALE);
  auto wrongSurface = binding;
  ++wrongSurface.surface.generation;
  EXPECT_EQ(coordinator.CommitSdrTransition(lease, qualification, evidence, &wrongSurface).status,
            WaylandSdrTransitionCommitStatus::STALE);

  EXPECT_EQ(coordinator.CommitSdrTransition(lease, qualification, evidence, &binding).status,
            WaylandSdrTransitionCommitStatus::COMMITTED);
  const auto active = coordinator.GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_TRUE(active->identity.IsSdrUnset());
  EXPECT_EQ(active->identity.surfaceMailboxRequestGeneration,
            desired.surfaceMailboxRequestGeneration);
  ASSERT_TRUE(active->sdrPhysicalCompletion);
  EXPECT_TRUE(active->sdrPhysicalCompletion->IsValid());
  EXPECT_EQ(active->sdrPhysicalCompletion->ticketId, evidence.ticketId);
  EXPECT_EQ(active->sdrPhysicalCompletion->surface, desired.surfaceIdentity);
  EXPECT_EQ(active->sdrPhysicalCompletion->drawable, desired.drawable);
  ASSERT_TRUE(active->sdrPhysicalCompletion->presentedTarget);
  EXPECT_EQ(active->sdrPhysicalCompletion->presentedTarget->targetGeneration,
            binding.targetGeneration);
  ASSERT_TRUE(active->committedEncoding);
  EXPECT_EQ(*active->committedEncoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
}

TEST(TestWaylandImageDescriptionPreparation, O3B5LogicalOnlySdrNeverHasPhysicalProof)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto desired = SdrQualification();
  const WaylandAuthoritativeActiveOutputSnapshot logical{
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(desired),
      WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE};
  ASSERT_TRUE(coordinator.QualifySdrUnsetCandidate(desired));
  ASSERT_EQ(coordinator.CommitSdrUnsetLogicalModel(
                logical, desired, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  const auto active = coordinator.GetSnapshot();
  ASSERT_TRUE(active && active->IsValid());
  EXPECT_FALSE(active->sdrPhysicalCompletion);
  EXPECT_FALSE(active->committedEncoding);
}

TEST(TestWaylandImageDescriptionPreparation,
     UnissuedSdrReservationCanBeSupersededWithoutMutatingPhysicalAuthority)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto desired = SdrQualification();
  auto first = SdrCommand(desired.authorization, 161, 20);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(first),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification firstQualification{
      first, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease firstLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(firstQualification, firstLease),
            WaylandSdrTransitionReservationStatus::RESERVED);

  auto successor = first;
  ++successor.mailboxGeneration;
  ++successor.qualificationGeneration;
  ++successor.authorization.identity.sequence;
  ++successor.authorization.handle.generation;
  desired.authorization = successor.authorization;
  successor.policy.rendererGeneration = successor.authorization.rendererGeneration;
  successor.policy.displayGeneration = successor.authorization.displayGeneration;
  successor.policy.settingsGeneration = successor.authorization.settingsGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(successor),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);

  // No native unset has been issued yet. The exact old reservation can be retired and a
  // reservation for the newly-authoritative command can take its place.
  ASSERT_TRUE(coordinator.ReleaseSdrTransitionLease(firstLease));
  const WaylandSdrTransitionQualification successorQualification{
      successor, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease successorLease;
  EXPECT_EQ(coordinator.ReserveSdrTransition(successorQualification, successorLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  const auto pending = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, successor.mailboxGeneration);
  EXPECT_FALSE(coordinator.GetSnapshot());
}

TEST(TestWaylandImageDescriptionPreparation,
     SystemNeutralIdleSdrTransitionUsesNoVideoFrameAndCommitsOnlyAfterNativeUnset)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, hdr);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto desired = SdrQualification();
  desired.authorization = {KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL, {},
                           RenderFrameHandle::ReservedPresentation(), 5, 6, 7, std::nullopt};
  const auto command = SdrCommand(desired.authorization, 64, 13);
  ASSERT_FALSE(command.authorization.identity.IsValid());
  ASSERT_TRUE(command.authorization.handle.IsReservedPresentation());
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification qualification{
      command, desired,
      {WaylandSdrTransitionPredecessorKind::HDR_ACTIVE, ActiveSnapshot(hdr).identity}};
  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t unsetCount{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  WaylandSdrTransitionCommitResult commit;
  ASSERT_EQ(
      barrier.EnqueueNativeSdrTransition(
          executor, coordinator, tickets, lease, [qualification] { return qualification; },
          [&]
          {
            ++unsetCount;
            return true;
          },
          [&](uint64_t, WaylandActivationMutationOutcome outcome,
              WaylandSdrTransitionCommitResult result)
          {
            terminal = outcome;
            commit = result;
          }),
      WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();

  EXPECT_EQ(unsetCount, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
  EXPECT_EQ(commit.status, WaylandSdrTransitionCommitStatus::COMMITTED);
  const auto active = coordinator->GetSnapshot();
  ASSERT_TRUE(active);
  EXPECT_EQ(active->state, WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE);
  EXPECT_TRUE(active->identity.IsSdrUnset());
  EXPECT_EQ(active->identity.authorization.owner,
            KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_FALSE(active->identity.authorization.identity.IsValid());
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeSdrTransitionNativeFailureAndStaleEdgePreserveHdrWithoutDivergence)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(*coordinator, hdr);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto command = SdrCommand(desired.authorization, 62, 11);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(command),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification =
      SdrTransitionQualification(command, desired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease failedLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, failedLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t unsetCount{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueNativeSdrTransition(
                executor, coordinator, tickets, failedLease,
                [qualification] { return qualification; },
                [&] { ++unsetCount; return false; },
                [&](uint64_t, WaylandActivationMutationOutcome outcome,
                    WaylandSdrTransitionCommitResult) { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(unsetCount, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::MUTATION_FAILED);
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsImageDescription());
  EXPECT_FALSE(coordinator->GetSupersessionDivergence());

  WaylandSdrTransitionLease staleLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(qualification, staleLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  auto newer = command;
  ++newer.mailboxGeneration;
  ++newer.qualificationGeneration;
  ++newer.authorization.identity.sequence;
  ++newer.authorization.handle.generation;
  newer.policy.rendererGeneration = newer.authorization.rendererGeneration;
  newer.policy.displayGeneration = newer.authorization.displayGeneration;
  newer.policy.settingsGeneration = newer.authorization.settingsGeneration;
  uint32_t staleUnsetCount{0};
  ASSERT_EQ(barrier.EnqueueNativeSdrTransition(
                executor, coordinator, tickets, staleLease,
                [qualification] { return qualification; },
                [&] { ++staleUnsetCount; return true; },
                [](uint64_t, WaylandActivationMutationOutcome,
                   WaylandSdrTransitionCommitResult) {},
                [&] { ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(newer),
                                 WaylandPendingOutputSuccessorStatus::ACCEPTED); }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(staleUnsetCount, 0U);
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsImageDescription());
  EXPECT_FALSE(coordinator->GetSupersessionDivergence());
}

TEST(TestWaylandImageDescriptionPreparation,
     SdrTransitionTicketSuccessThenNewerCommandRecordsDivergenceInsteadOfCommittingStaleB)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto promotionLease = Reserve(coordinator, hdr);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(hdr), hdr,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto desired = SdrQualification();
  const auto b = SdrCommand(desired.authorization, 63, 12);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto qualification = SdrTransitionQualification(b, desired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease lease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(qualification, lease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(lease, 77));
  EXPECT_EQ(coordinator.CommitSdrTransition(
                lease, qualification,
                {78, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::STALE);
  auto c = b;
  ++c.mailboxGeneration;
  ++c.qualificationGeneration;
  ++c.authorization.identity.sequence;
  ++c.authorization.handle.generation;
  c.policy.rendererGeneration = c.authorization.rendererGeneration;
  c.policy.displayGeneration = c.authorization.displayGeneration;
  c.policy.settingsGeneration = c.authorization.settingsGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);

  const auto result = coordinator.CommitSdrTransition(
      lease, qualification,
      {77, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS});
  EXPECT_EQ(result.status, WaylandSdrTransitionCommitStatus::DIVERGED);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_TRUE(coordinator.GetSnapshot()->identity.IsImageDescription());
  const auto divergence = coordinator.GetSupersessionDivergence();
  ASSERT_TRUE(divergence);
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(divergence->priorActive,
                                                            ActiveSnapshot(hdr).identity));
  const auto successor = coordinator.GetConvergenceSuccessor();
  ASSERT_TRUE(successor);
  EXPECT_EQ(successor->command.mailboxGeneration, c.mailboxGeneration);
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedHdrToSdrSuccessorFreshlyUnsetsThenAtomicallyResolvesOriginalEvidence)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto hdr = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  const auto activeLease = Reserve(*coordinator, hdr);
  auto activeHandle = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(activeHandle.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(activeLease, *activeHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(hdr), hdr,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto bDesired = SdrQualification();
  const auto b = SdrCommand(bDesired.authorization, 101, 21);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(b),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto bQualification =
      SdrTransitionQualification(b, bDesired, ActiveSnapshot(hdr).identity);
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator->BindSdrTransitionTicket(bLease, 401));

  auto cDesired = bDesired;
  ++cDesired.surfaceMailboxRequestGeneration;
  ++cDesired.authorization.identity.sequence;
  ++cDesired.authorization.handle.generation;
  const auto c = SdrCommand(cDesired.authorization, 102, 22);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(c),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator->CommitSdrTransition(
                bLease, bQualification,
                {401, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto original = coordinator->GetSupersessionDivergence();
  ASSERT_TRUE(original && original->attemptedSdrTransition && original->physicalCompletion);
  EXPECT_EQ(original->attemptedSdrTransition->command.mailboxGeneration, b.mailboxGeneration);
  EXPECT_EQ(original->physicalCompletion->ticketId, 401U);

  const WaylandSdrTransitionQualification cQualification{
      c, cDesired, {WaylandSdrTransitionPredecessorKind::HDR_ACTIVE, ActiveSnapshot(hdr).identity}};
  WaylandSdrTransitionLease cLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(cQualification, cLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t freshUnsetCount{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  WaylandSdrTransitionCommitResult commit;
  ASSERT_EQ(barrier.EnqueueNativeSdrTransition(
                executor, coordinator, tickets, cLease, [cQualification] { return cQualification; },
                [&] { ++freshUnsetCount; return true; },
                [&](uint64_t, WaylandActivationMutationOutcome outcome,
                    WaylandSdrTransitionCommitResult result)
                {
                  terminal = outcome;
                  commit = result;
                }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();

  EXPECT_EQ(freshUnsetCount, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS);
  EXPECT_EQ(commit.status, WaylandSdrTransitionCommitStatus::COMMITTED);
  EXPECT_TRUE(commit.retirementAttemptRequired);
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsSdrUnset());
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      coordinator->GetSnapshot()->identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(cDesired)));
  EXPECT_FALSE(coordinator->GetSupersessionDivergence());
  EXPECT_FALSE(coordinator->GetPendingOutputSuccessor());
  EXPECT_TRUE(coordinator->GetCleanupObservation(0));
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedSdrSuccessorPhysicalCThenDLeavesOriginalDivergenceBoundedAndDCurrent)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto desired = SdrQualification();
  const auto b = SdrCommand(desired.authorization, 111, 31);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification bQualification{
      b, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 501));

  auto cDesired = desired;
  ++cDesired.surfaceMailboxRequestGeneration;
  ++cDesired.authorization.identity.sequence;
  ++cDesired.authorization.handle.generation;
  const auto c = SdrCommand(cDesired.authorization, 112, 32);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {501, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);

  const WaylandSdrTransitionQualification cQualification{
      c, cDesired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease cLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(cQualification, cLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(cLease, 502));
  auto d = c;
  ++d.mailboxGeneration;
  ++d.qualificationGeneration;
  ++d.authorization.identity.sequence;
  ++d.authorization.handle.generation;
  d.policy.rendererGeneration = d.authorization.rendererGeneration;
  d.policy.displayGeneration = d.authorization.displayGeneration;
  d.policy.settingsGeneration = d.authorization.settingsGeneration;
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(d), WaylandPendingOutputSuccessorStatus::ACCEPTED);

  EXPECT_EQ(coordinator.CommitSdrTransition(
                cLease, cQualification,
                {502, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::STALE);
  const auto divergence = coordinator.GetSupersessionDivergence();
  ASSERT_TRUE(divergence && divergence->attemptedSdrTransition && divergence->physicalCompletion);
  EXPECT_EQ(divergence->attemptedSdrTransition->command.mailboxGeneration, b.mailboxGeneration);
  EXPECT_EQ(divergence->physicalCompletion->ticketId, 501U);
  const auto pending = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, d.mailboxGeneration);
  EXPECT_FALSE(coordinator.GetSnapshot());
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedHdrSuccessorUsesOrdinaryPromotionThenResolvesAndRetiresOnlyOriginalHdrA)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  auto aPreparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto a = Qualification(aPreparation->GetSnapshot().preparedResourceGeneration);
  const auto aLease = Reserve(coordinator, a);
  auto aHandle = aPreparation->TransferReadyForPromotion(aPreparation->GetSnapshot());
  ASSERT_TRUE(aHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(aLease, *aHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(a), a,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto bDesired = SdrQualification();
  const auto b = SdrCommand(bDesired.authorization, 121, 41);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto bQualification = SdrTransitionQualification(b, bDesired, ActiveSnapshot(a).identity);
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 601));

  const KODI::VIDEO::OutputPresentationAuthorization cAuthorization{
      KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION, {1, 9, 3}, {1, 9}, 5, 6, 7,
      std::nullopt};
  const auto c = HdrCommand(cAuthorization, 122, 42);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {601, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  EXPECT_FALSE(coordinator.CanStartPhysicalCandidate());

  auto cPreparation = Create(factory, *executor, Request(21, 22, 23, 24));
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto cQualification = Qualification(cPreparation->GetSnapshot().preparedResourceGeneration);
  cQualification.authorization = c.authorization;
  ASSERT_TRUE(coordinator.QualifyCandidate(cQualification, WaylandActivationReceiverStatus::READY,
                                           c.qualificationGeneration, c.mailboxGeneration));
  const auto cCandidate = ActiveSnapshot(cQualification);
  EXPECT_TRUE(coordinator.ValidateCandidateAdmission(cCandidate.identity));
  WaylandActiveOutputPromotionLease cLease;
  ASSERT_EQ(coordinator.ReservePromotion(cCandidate, cQualification, cLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto cHandle = cPreparation->TransferReadyForPromotion(cPreparation->GetSnapshot());
  ASSERT_TRUE(cHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(cLease, *cHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_TRUE(coordinator.GetSupersessionDivergence());
  EXPECT_TRUE(coordinator.GetSnapshot());
  EXPECT_TRUE(coordinator.GetSnapshot()->identity.IsImageDescription());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
            a.preparedResourceGeneration);

  const auto committed = coordinator.CommitPromotion(
      cCandidate, cQualification, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS);
  EXPECT_EQ(committed.status, WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_TRUE(committed.retirementAttemptRequired);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
            cQualification.preparedResourceGeneration);
  EXPECT_FALSE(coordinator.GetSupersessionDivergence());
  EXPECT_FALSE(coordinator.GetPendingOutputSuccessor());
  ASSERT_TRUE(coordinator.GetCleanupObservation(0));
  EXPECT_EQ(coordinator.GetCleanupObservation(0)->preparedResourceGeneration,
            a.preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedHdrReadyAfterSameAuthorizationReplacementCannotQualifyOldPreparation)
{
  CWaylandActiveOutputTransactionCoordinator coordinator;
  const auto desired = SdrQualification();
  const auto b = SdrCommand(desired.authorization, 123, 43);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification bQualification{
      b, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 611));
  const KODI::VIDEO::OutputPresentationAuthorization authorization{
      KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION, {1, 14, 3}, {1, 14}, 5, 6, 7,
      std::nullopt};
  const auto c = HdrCommand(authorization, 124, 44);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {611, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto cPreparation = HdrPreparationCommand(c);
  EXPECT_TRUE(coordinator.CanStartPhysicalCandidate(cPreparation));

  // Publish normally advances mailbox ordering while preserving the qualification lifetime.
  const auto d = HdrCommand(authorization, 125, c.qualificationGeneration);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(d), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_FALSE(coordinator.CanStartPhysicalCandidate(cPreparation));
  auto cQualification = Qualification(1);
  cQualification.authorization = c.authorization;
  EXPECT_FALSE(coordinator.QualifyCandidate(cQualification,
                                             WaylandActivationReceiverStatus::READY,
                                             cPreparation.transitionGeneration,
                                             cPreparation.outputCommandMailboxGeneration));
  EXPECT_FALSE(coordinator.ValidateCandidateAdmission(ActiveSnapshot(cQualification).identity));
  ASSERT_TRUE(coordinator.GetSupersessionDivergence());
  const auto pending = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, d.mailboxGeneration);
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedAbsentPredecessorAllowsHdrSuccessorWithoutFabricatingHdrRetirement)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  const auto desired = SdrQualification();
  const auto b = SdrCommand(desired.authorization, 125, 45);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification bQualification{
      b, desired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 651));
  const KODI::VIDEO::OutputPresentationAuthorization cAuthorization{
      KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION, {1, 12, 3}, {1, 12}, 5, 6, 7,
      std::nullopt};
  const auto c = HdrCommand(cAuthorization, 126, 46);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {651, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto divergence = coordinator.GetSupersessionDivergence();
  ASSERT_TRUE(divergence && divergence->transitionPredecessor);
  EXPECT_EQ(divergence->transitionPredecessor->kind, WaylandSdrTransitionPredecessorKind::ABSENT);
  EXPECT_FALSE(divergence->priorActive.IsValid());

  auto cPreparation = Create(factory, *executor, Request(41, 42, 43, 44));
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto cQualification = Qualification(cPreparation->GetSnapshot().preparedResourceGeneration);
  cQualification.authorization = c.authorization;
  ASSERT_TRUE(coordinator.QualifyCandidate(cQualification, WaylandActivationReceiverStatus::READY,
                                           c.qualificationGeneration, c.mailboxGeneration));
  WaylandActiveOutputPromotionLease cLease;
  ASSERT_EQ(coordinator.ReservePromotion(ActiveSnapshot(cQualification), cQualification, cLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto cHandle = cPreparation->TransferReadyForPromotion(cPreparation->GetSnapshot());
  ASSERT_TRUE(cHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(cLease, *cHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_EQ(coordinator.CommitPromotion(ActiveSnapshot(cQualification), cQualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_FALSE(coordinator.GetSupersessionDivergence());
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_TRUE(coordinator.GetSnapshot()->identity.IsImageDescription());
  EXPECT_FALSE(coordinator.GetCleanupObservation(0));
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedSdrPredecessorAllowsHdrSuccessorWithoutFabricatingHdrRetirement)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  const auto initialDesired = SdrQualification();
  const auto initial = SdrCommand(initialDesired.authorization, 135, 55);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(initial),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification initialQualification{
      initial, initialDesired, {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease initialLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(initialQualification, initialLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(initialLease, 661));
  ASSERT_EQ(coordinator.CommitSdrTransition(
                initialLease, initialQualification,
                {661, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::COMMITTED);
  const auto activeSdr = coordinator.GetSnapshot();
  ASSERT_TRUE(activeSdr && activeSdr->identity.IsSdrUnset());

  auto bDesired = initialDesired;
  ++bDesired.surfaceMailboxRequestGeneration;
  ++bDesired.authorization.identity.sequence;
  ++bDesired.authorization.handle.generation;
  const auto b = SdrCommand(bDesired.authorization, 136, 56);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification bQualification{
      b, bDesired, {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, activeSdr->identity}};
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 662));
  const KODI::VIDEO::OutputPresentationAuthorization cAuthorization{
      KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION, {1, 13, 3}, {1, 13}, 5, 6, 7,
      std::nullopt};
  const auto c = HdrCommand(cAuthorization, 137, 57);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {662, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto divergence = coordinator.GetSupersessionDivergence();
  ASSERT_TRUE(divergence && divergence->transitionPredecessor);
  EXPECT_EQ(divergence->transitionPredecessor->kind,
            WaylandSdrTransitionPredecessorKind::SDR_ACTIVE);
  EXPECT_FALSE(divergence->priorActive.IsImageDescription());

  auto cPreparation = Create(factory, *executor, Request(51, 52, 53, 54));
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto cQualification = Qualification(cPreparation->GetSnapshot().preparedResourceGeneration);
  cQualification.authorization = c.authorization;
  ASSERT_TRUE(coordinator.QualifyCandidate(cQualification, WaylandActivationReceiverStatus::READY,
                                           c.qualificationGeneration, c.mailboxGeneration));
  WaylandActiveOutputPromotionLease cLease;
  ASSERT_EQ(coordinator.ReservePromotion(ActiveSnapshot(cQualification), cQualification, cLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto cHandle = cPreparation->TransferReadyForPromotion(cPreparation->GetSnapshot());
  ASSERT_TRUE(cHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(cLease, *cHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  EXPECT_EQ(coordinator.CommitPromotion(ActiveSnapshot(cQualification), cQualification,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);
  EXPECT_FALSE(coordinator.GetSupersessionDivergence());
  EXPECT_FALSE(coordinator.GetCleanupObservation(0));
}

TEST(TestWaylandImageDescriptionPreparation,
     DivergedHdrSuccessorCThenDRejectsStalePromotionAndRetiresOnlyCProvisional)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  CWaylandActiveOutputTransactionCoordinator coordinator;

  auto aPreparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto a = Qualification(aPreparation->GetSnapshot().preparedResourceGeneration);
  const auto aLease = Reserve(coordinator, a);
  auto aHandle = aPreparation->TransferReadyForPromotion(aPreparation->GetSnapshot());
  ASSERT_TRUE(aHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(aLease, *aHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(a), a,
                                        WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  const auto bDesired = SdrQualification();
  const auto b = SdrCommand(bDesired.authorization, 131, 51);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(b), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const auto bQualification = SdrTransitionQualification(b, bDesired, ActiveSnapshot(a).identity);
  WaylandSdrTransitionLease bLease;
  ASSERT_EQ(coordinator.ReserveSdrTransition(bQualification, bLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(coordinator.BindSdrTransitionTicket(bLease, 701));
  const KODI::VIDEO::OutputPresentationAuthorization cAuthorization{
      KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION, {1, 10, 3}, {1, 10}, 5, 6, 7,
      std::nullopt};
  const auto c = HdrCommand(cAuthorization, 132, 52);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(c), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  ASSERT_EQ(coordinator.CommitSdrTransition(
                bLease, bQualification,
                {701, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);

  auto cPreparation = Create(factory, *executor, Request(31, 32, 33, 34));
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  auto cQualification = Qualification(cPreparation->GetSnapshot().preparedResourceGeneration);
  cQualification.authorization = c.authorization;
  ASSERT_TRUE(coordinator.QualifyCandidate(cQualification, WaylandActivationReceiverStatus::READY,
                                           c.qualificationGeneration, c.mailboxGeneration));
  const auto cCandidate = ActiveSnapshot(cQualification);
  WaylandActiveOutputPromotionLease cLease;
  ASSERT_EQ(coordinator.ReservePromotion(cCandidate, cQualification, cLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  auto cHandle = cPreparation->TransferReadyForPromotion(cPreparation->GetSnapshot());
  ASSERT_TRUE(cHandle.IsTransferred());
  ASSERT_EQ(coordinator.PublishProvisional(cLease, *cHandle.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);

  // D retains C's presentation authorization but advances only the existing command ordering.
  // This proves replacement is not inferred from authorization equality.
  const auto d = HdrCommand(cAuthorization, 133, 53);
  ASSERT_EQ(coordinator.SubmitPendingOutputSuccessor(d), WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_FALSE(coordinator.ValidateCandidateAdmission(cCandidate.identity));
  EXPECT_EQ(coordinator.CommitPromotion(
                cCandidate, cQualification, WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::STALE);
  const auto aborted = coordinator.AbortPromotion(cLease);
  EXPECT_TRUE(aborted.cancelled);
  EXPECT_TRUE(aborted.retirementAttemptRequired);
  ASSERT_TRUE(coordinator.GetSnapshot());
  EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
            a.preparedResourceGeneration);
  EXPECT_TRUE(coordinator.GetSupersessionDivergence());
  const auto pending = coordinator.GetPendingOutputSuccessor();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->command.mailboxGeneration, d.mailboxGeneration);
  ASSERT_TRUE(coordinator.GetCleanupObservation(0));
  EXPECT_EQ(coordinator.GetCleanupObservation(0)->preparedResourceGeneration,
            cQualification.preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeSdrTransitionSupportsAbsentAndChangedSdrPredecessorsWithoutHdrOwnership)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;

  auto firstDesired = SdrQualification();
  const auto firstCommand = SdrCommand(firstDesired.authorization, 71, 13);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(firstCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification absent{firstCommand, firstDesired,
                                                  {WaylandSdrTransitionPredecessorKind::ABSENT,
                                                   std::nullopt}};
  WaylandSdrTransitionLease firstLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(absent, firstLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  uint32_t unsetCount{0};
  WaylandSdrTransitionCommitResult firstCommit;
  ASSERT_EQ(barrier.EnqueueNativeSdrTransition(
                executor, coordinator, tickets, firstLease, [absent] { return absent; },
                [&] { ++unsetCount; return true; },
                [&](uint64_t, WaylandActivationMutationOutcome,
                    WaylandSdrTransitionCommitResult commit) { firstCommit = commit; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(unsetCount, 1U);
  EXPECT_EQ(firstCommit.status, WaylandSdrTransitionCommitStatus::COMMITTED);
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsSdrUnset());
  EXPECT_FALSE(coordinator->GetCleanupObservation(0));

  auto secondDesired = firstDesired;
  ++secondDesired.surfaceMailboxRequestGeneration;
  secondDesired.authorization.identity.sequence = 3;
  secondDesired.authorization.handle.generation = 5;
  const auto secondCommand = SdrCommand(secondDesired.authorization, 72, 14);
  ASSERT_EQ(coordinator->SubmitPendingOutputSuccessor(secondCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification changed{
      secondCommand, secondDesired,
      {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, coordinator->GetSnapshot()->identity}};
  WaylandSdrTransitionLease secondLease;
  ASSERT_EQ(coordinator->ReserveSdrTransition(changed, secondLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  WaylandSdrTransitionCommitResult secondCommit;
  ASSERT_EQ(barrier.EnqueueNativeSdrTransition(
                executor, coordinator, tickets, secondLease, [changed] { return changed; },
                [&] { ++unsetCount; return true; },
                [&](uint64_t, WaylandActivationMutationOutcome,
                    WaylandSdrTransitionCommitResult commit) { secondCommit = commit; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(unsetCount, 2U);
  EXPECT_EQ(secondCommit.status, WaylandSdrTransitionCommitStatus::COMMITTED);
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      coordinator->GetSnapshot()->identity, MakeWaylandAuthoritativeSdrUnsetOutputIdentity(secondDesired)));
  EXPECT_FALSE(coordinator->GetCleanupObservation(0));
}

TEST(TestWaylandImageDescriptionPreparation,
     SdrTransitionSupersessionPreservesTypedAbsentAndSdrPredecessorsWithoutHdrFabrication)
{
  CWaylandActiveOutputTransactionCoordinator absentCoordinator;
  const auto absentDesired = SdrQualification();
  const auto absentCommand = SdrCommand(absentDesired.authorization, 81, 16);
  ASSERT_EQ(absentCoordinator.SubmitPendingOutputSuccessor(absentCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification absentQualification{
      absentCommand, absentDesired,
      {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease absentLease;
  ASSERT_EQ(absentCoordinator.ReserveSdrTransition(absentQualification, absentLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(absentCoordinator.BindSdrTransitionTicket(absentLease, 301));

  auto absentSuccessor = absentCommand;
  ++absentSuccessor.mailboxGeneration;
  ++absentSuccessor.qualificationGeneration;
  ++absentSuccessor.authorization.identity.sequence;
  ++absentSuccessor.authorization.handle.generation;
  absentSuccessor.policy.rendererGeneration = absentSuccessor.authorization.rendererGeneration;
  absentSuccessor.policy.displayGeneration = absentSuccessor.authorization.displayGeneration;
  absentSuccessor.policy.settingsGeneration = absentSuccessor.authorization.settingsGeneration;
  ASSERT_EQ(absentCoordinator.SubmitPendingOutputSuccessor(absentSuccessor),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(absentCoordinator.CommitSdrTransition(
                absentLease, absentQualification,
                {301, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto absentDivergence = absentCoordinator.GetSupersessionDivergence();
  ASSERT_TRUE(absentDivergence);
  ASSERT_TRUE(absentDivergence->transitionPredecessor);
  EXPECT_EQ(absentDivergence->transitionPredecessor->kind,
            WaylandSdrTransitionPredecessorKind::ABSENT);
  EXPECT_FALSE(absentDivergence->priorActive.IsValid());
  const auto absentConvergence = absentCoordinator.GetConvergenceSuccessor();
  ASSERT_TRUE(absentConvergence);
  EXPECT_EQ(absentConvergence->command.mailboxGeneration, absentSuccessor.mailboxGeneration);

  CWaylandActiveOutputTransactionCoordinator sdrCoordinator;
  const auto initialDesired = SdrQualification();
  const auto initialCommand = SdrCommand(initialDesired.authorization, 91, 17);
  ASSERT_EQ(sdrCoordinator.SubmitPendingOutputSuccessor(initialCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification initialQualification{
      initialCommand, initialDesired,
      {WaylandSdrTransitionPredecessorKind::ABSENT, std::nullopt}};
  WaylandSdrTransitionLease initialLease;
  ASSERT_EQ(sdrCoordinator.ReserveSdrTransition(initialQualification, initialLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(sdrCoordinator.BindSdrTransitionTicket(initialLease, 302));
  ASSERT_EQ(sdrCoordinator.CommitSdrTransition(
                initialLease, initialQualification,
                {302, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::COMMITTED);
  const auto activeSdr = sdrCoordinator.GetSnapshot();
  ASSERT_TRUE(activeSdr);
  ASSERT_TRUE(activeSdr->identity.IsSdrUnset());

  auto changedDesired = initialDesired;
  ++changedDesired.surfaceMailboxRequestGeneration;
  ++changedDesired.authorization.identity.sequence;
  ++changedDesired.authorization.handle.generation;
  const auto changedCommand = SdrCommand(changedDesired.authorization, 92, 18);
  ASSERT_EQ(sdrCoordinator.SubmitPendingOutputSuccessor(changedCommand),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  const WaylandSdrTransitionQualification changedQualification{
      changedCommand, changedDesired,
      {WaylandSdrTransitionPredecessorKind::SDR_ACTIVE, activeSdr->identity}};
  WaylandSdrTransitionLease changedLease;
  ASSERT_EQ(sdrCoordinator.ReserveSdrTransition(changedQualification, changedLease),
            WaylandSdrTransitionReservationStatus::RESERVED);
  ASSERT_TRUE(sdrCoordinator.BindSdrTransitionTicket(changedLease, 303));

  auto sdrSuccessor = changedCommand;
  ++sdrSuccessor.mailboxGeneration;
  ++sdrSuccessor.qualificationGeneration;
  ++sdrSuccessor.authorization.identity.sequence;
  ++sdrSuccessor.authorization.handle.generation;
  sdrSuccessor.policy.rendererGeneration = sdrSuccessor.authorization.rendererGeneration;
  sdrSuccessor.policy.displayGeneration = sdrSuccessor.authorization.displayGeneration;
  sdrSuccessor.policy.settingsGeneration = sdrSuccessor.authorization.settingsGeneration;
  ASSERT_EQ(sdrCoordinator.SubmitPendingOutputSuccessor(sdrSuccessor),
            WaylandPendingOutputSuccessorStatus::ACCEPTED);
  EXPECT_EQ(sdrCoordinator.CommitSdrTransition(
                changedLease, changedQualification,
                {303, WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS})
                .status,
            WaylandSdrTransitionCommitStatus::DIVERGED);
  const auto sdrDivergence = sdrCoordinator.GetSupersessionDivergence();
  ASSERT_TRUE(sdrDivergence);
  ASSERT_TRUE(sdrDivergence->transitionPredecessor);
  EXPECT_EQ(sdrDivergence->transitionPredecessor->kind,
            WaylandSdrTransitionPredecessorKind::SDR_ACTIVE);
  EXPECT_TRUE(sdrDivergence->priorActive.IsSdrUnset());
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(sdrDivergence->priorActive,
                                                            activeSdr->identity));
  EXPECT_FALSE(sdrCoordinator.GetCleanupObservation(0));
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeHdrRestorationReattachesTheSamePromotedLifetimeWithoutCandidateReattachment)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();

  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  ASSERT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->attachCount, 1U);
  EXPECT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::DUPLICATE);

  const auto promotionLease = Reserve(*coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(qualification), qualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto rejected = ActiveSnapshot(qualification).identity;
  ASSERT_TRUE(rejected.imageDescription);
  ++rejected.imageDescription->imageDescriptionMailboxRequestGeneration;
  ++rejected.imageDescription->preparedResourceGeneration;
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      rejected, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
      ActiveSnapshot(qualification).identity};
  WaylandActiveOutputRestorationLease lease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  const auto reference = coordinator->AcquireHdrRestorationReference(lease, restoreQualification);
  ASSERT_TRUE(reference);
  EXPECT_EQ(reference->GetPreparedResourceGeneration(), qualification.preparedResourceGeneration);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueNative(
                executor, coordinator, tickets, lease,
                [restoreQualification] { return restoreQualification; },
                [reference] { return reference->RestoreOnOwnerThread(); },
                [&terminal](WaylandActivationMutationOutcome outcome) { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();

  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED);
  EXPECT_EQ(backend.facts[0]->attachCount, 1U);
  EXPECT_EQ(backend.facts[0]->restoreCount, 1U);
  EXPECT_FALSE(backend.facts[0]->attachedOffOwnerThread);
  EXPECT_FALSE(coordinator->GetRestorationObligation());
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(SameWaylandAuthoritativeActiveOutputIdentity(
      coordinator->GetSnapshot()->identity, ActiveSnapshot(qualification).identity));
  // A queued restoration reference never revives a lifetime once coordinator retirement wins.
  static_cast<void>(coordinator->RevokeTransaction());
  static_cast<void>(coordinator->RetryPendingRetirements());
  EXPECT_FALSE(reference->RestoreOnOwnerThread());
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeRestorationFailureAndStaleQualificationLeaveTheExactObligationRetryable)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
  ASSERT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  const auto promotionLease = Reserve(*coordinator, qualification);
  auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
  ASSERT_TRUE(transfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(promotionLease, *transfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(qualification), qualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto rejected = ActiveSnapshot(qualification).identity;
  ASSERT_TRUE(rejected.imageDescription);
  ++rejected.imageDescription->preparedResourceGeneration;
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      rejected, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::HDR_LKG_RESTORATION,
      ActiveSnapshot(qualification).identity};
  WaylandActiveOutputRestorationLease lease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  const auto reference = coordinator->AcquireHdrRestorationReference(lease, restoreQualification);
  ASSERT_TRUE(reference);
  backend.facts[0]->attachSucceeds = false;
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueNative(
                executor, coordinator, tickets, lease,
                [restoreQualification] { return restoreQualification; },
                [reference] { return reference->RestoreOnOwnerThread(); },
                [&terminal](WaylandActivationMutationOutcome outcome) { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::MUTATION_FAILED);
  EXPECT_TRUE(coordinator->GetRestorationObligation());

  WaylandActiveOutputRestorationLease admissionRejected;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, admissionRejected),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(barrier.EnqueueNative(executor, coordinator, tickets, admissionRejected,
                                  [restoreQualification] { return restoreQualification; },
                                  [] { return true; },
                                  [&terminal](WaylandActivationMutationOutcome outcome)
                                  { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::ADMISSION_CLOSED);
  EXPECT_TRUE(coordinator->GetRestorationObligation());
  EXPECT_FALSE(coordinator->CanStartPhysicalCandidate());
  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);

  WaylandActiveOutputRestorationLease retry;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, retry),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  auto stale = restoreQualification;
  ++stale.activeIdentity.surfaceLifetimeToken;
  ASSERT_EQ(barrier.EnqueueNative(executor, coordinator, tickets, retry,
                                  [stale] { return stale; }, [] { return true; },
                                  [&terminal](WaylandActivationMutationOutcome outcome)
                                  { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_TRUE(coordinator->GetRestorationObligation());

  WaylandActiveOutputRestorationLease revokedLease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, revokedLease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  const auto revokedReference =
      coordinator->AcquireHdrRestorationReference(revokedLease, restoreQualification);
  ASSERT_TRUE(revokedReference);
  backend.facts[0]->attachSucceeds = true;
  ASSERT_EQ(barrier.EnqueueNative(
                executor, coordinator, tickets, revokedLease,
                [restoreQualification] { return restoreQualification; },
                [revokedReference, coordinator]
                {
                  const bool restored = revokedReference->RestoreOnOwnerThread();
                  static_cast<void>(coordinator->RevokeTransaction());
                  return restored;
                },
                [&terminal](WaylandActivationMutationOutcome outcome) { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE);
  EXPECT_FALSE(coordinator->GetSnapshot());
}

TEST(TestWaylandImageDescriptionPreparation,
     NativeSdrRestorationUsesTaggedQualificationAndDoesNotFabricateHdrState)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();
  const auto sdr = SdrQualification();
  const WaylandAuthoritativeActiveOutputSnapshot sdrSnapshot{
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr),
      WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE};
  ASSERT_TRUE(coordinator->QualifySdrUnsetCandidate(sdr));
  ASSERT_EQ(coordinator->CommitSdrUnsetLogicalModel(sdrSnapshot, sdr,
                                                     WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  const auto rejected = MakeWaylandAuthoritativeActiveOutputIdentity(Qualification(1));
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      rejected, WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::SDR_UNSET_RESTORATION,
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr)};
  WaylandActiveOutputRestorationLease lease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);
  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t unsetCount{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueNative(executor, coordinator, tickets, lease,
                                  [restoreQualification] { return restoreQualification; },
                                  [&unsetCount] { ++unsetCount; return true; },
                                  [&terminal](WaylandActivationMutationOutcome outcome)
                                  { terminal = outcome; }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(unsetCount, 1U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED);
  EXPECT_FALSE(coordinator->GetRestorationObligation());
  ASSERT_TRUE(coordinator->GetSnapshot());
  EXPECT_TRUE(coordinator->GetSnapshot()->identity.IsSdrUnset());
}

TEST(TestWaylandImageDescriptionPreparation,
     RevocationAfterTicketBeginBeforeNativeRestoreAbortsWithoutMutation)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  auto tickets = std::make_shared<CWaylandActivationMutationTicketTracker>();
  const auto sdr = SdrQualification();
  const WaylandAuthoritativeActiveOutputSnapshot sdrSnapshot{
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr),
      WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE};
  ASSERT_TRUE(coordinator->QualifySdrUnsetCandidate(sdr));
  ASSERT_EQ(coordinator->CommitSdrUnsetLogicalModel(sdrSnapshot, sdr,
                                                     WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS),
            WaylandActiveOutputCommitStatus::INSTALLED);
  ASSERT_TRUE(coordinator->RecordNonAuthoritativePhysicalCompletion(
      MakeWaylandAuthoritativeActiveOutputIdentity(Qualification(1)),
      WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE));
  const WaylandOutputMutationQualification restoreQualification{
      WaylandActivationMutationOperation::SDR_UNSET_RESTORATION,
      MakeWaylandAuthoritativeSdrUnsetOutputIdentity(sdr)};
  WaylandActiveOutputRestorationLease lease;
  ASSERT_EQ(coordinator->ClaimRestoration(restoreQualification, lease),
            WaylandActiveOutputRestorationClaimStatus::CLAIMED);

  CWaylandActiveOutputPreNativeRestorationTaskBarrier barrier;
  uint32_t nativeCalls{0};
  WaylandActivationMutationOutcome terminal{WaylandActivationMutationOutcome::INVALID};
  ASSERT_EQ(barrier.EnqueueNative(
                executor, coordinator, tickets, lease,
                [restoreQualification] { return restoreQualification; },
                [&nativeCalls] { ++nativeCalls; return true; },
                [&terminal](WaylandActivationMutationOutcome outcome) { terminal = outcome; },
                [coordinator] { static_cast<void>(coordinator->RevokeTransaction()); }),
            WaylandActiveOutputPreNativeRestorationTaskStatus::QUEUED);
  executor->Drain();
  EXPECT_EQ(nativeCalls, 0U);
  EXPECT_EQ(terminal, WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION);
  EXPECT_FALSE(coordinator->GetSnapshot());
}

TEST(TestWaylandImageDescriptionPreparation,
     RejectedOldLkgRetirementRemainsActionableUntilExactCompletion)
{
  const std::vector<WaylandImageDescriptionOwnerTaskEnqueueResult> rejectedSubmissions{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED,
      WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE,
      WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK};

  for (const auto rejected : rejectedSubmissions)
  {
    SCOPED_TRACE(static_cast<int>(rejected));
    auto executor = std::make_shared<CFakeOwnerExecutor>();
    CScopedExecutorDrain executorDrain(executor);
    CFakePreparationBackend backend(*executor);
    CWaylandImageDescriptionPreparationFactory factory(backend, executor);
    CWaylandActiveOutputTransactionCoordinator coordinator;

    auto first = Create(factory, *executor);
    ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
    const auto firstQualification = Qualification(first->GetSnapshot().preparedResourceGeneration);
    const auto firstLease = Reserve(coordinator, firstQualification);
    auto firstTransfer = first->TransferReadyForPromotion(first->GetSnapshot());
    ASSERT_TRUE(firstTransfer.IsTransferred());
    ASSERT_EQ(coordinator.PublishProvisional(firstLease, *firstTransfer.handle),
              WaylandActiveOutputPromotionStatus::PUBLISHED);
    ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(firstQualification), firstQualification,
                                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                  .status,
              WaylandActiveOutputPromotionStatus::COMMITTED);

    auto second = Create(factory, *executor, Request(21));
    ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
    const auto secondQualification = Qualification(second->GetSnapshot().preparedResourceGeneration);
    const auto secondLease = Reserve(coordinator, secondQualification);
    auto secondTransfer = second->TransferReadyForPromotion(second->GetSnapshot());
    ASSERT_TRUE(secondTransfer.IsTransferred());
    ASSERT_EQ(coordinator.PublishProvisional(secondLease, *secondTransfer.handle),
              WaylandActiveOutputPromotionStatus::PUBLISHED);
    ASSERT_EQ(coordinator.CommitPromotion(ActiveSnapshot(secondQualification), secondQualification,
                                          WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                  .status,
              WaylandActiveOutputPromotionStatus::COMMITTED);
    ASSERT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
              secondQualification.preparedResourceGeneration);

    executor->SetForcedResult(rejected);
    const auto rejectedAttempts = coordinator.RetryPendingRetirements();
    ASSERT_EQ(rejectedAttempts.size(), 1U);
    EXPECT_EQ(rejectedAttempts.front(),
              rejected == WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED
                  ? WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED
                  : rejected == WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE
                        ? WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE
                        : WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK);
    const auto pending = coordinator.GetCleanupObservation(0);
    ASSERT_TRUE(pending && pending->completion);
    EXPECT_FALSE(pending->completion->GetSnapshot().complete);
    EXPECT_FALSE(coordinator.CanStartPhysicalCandidate());
    EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
    EXPECT_EQ(executor->Pending(), 0U);
    const auto repeatedRejectedAttempts = coordinator.RetryPendingRetirements();
    ASSERT_EQ(repeatedRejectedAttempts.size(), 1U);
    EXPECT_EQ(repeatedRejectedAttempts.front(), rejectedAttempts.front());
    EXPECT_EQ(executor->Pending(), 0U);

    executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
    const auto retried = coordinator.RetryPendingRetirements();
    ASSERT_EQ(retried.size(), 1U);
    EXPECT_EQ(retried.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    EXPECT_EQ(executor->Pending(), 1U);
    executor->Drain();
    EXPECT_TRUE(pending->completion->GetSnapshot().complete);
    EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
    EXPECT_EQ(coordinator.GetSnapshot()->identity.GetPreparedResourceGeneration(),
              secondQualification.preparedResourceGeneration);
    EXPECT_TRUE(coordinator.CanStartPhysicalCandidate());

    const auto shutdown = coordinator.CloseAndExtract();
    EXPECT_TRUE(shutdown.retirementAttemptRequired);
    const auto shutdownRetirements = coordinator.RetryPendingRetirements();
    ASSERT_EQ(shutdownRetirements.size(), 1U);
    EXPECT_EQ(shutdownRetirements.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    executor->Drain();
    EXPECT_EQ(backend.facts[1]->destroyCount, 1U);
  }
}

TEST(TestWaylandImageDescriptionPreparation,
     RejectedProvisionalRetirementRemainsActionableThroughRevocationAndShutdown)
{
  const std::vector<WaylandImageDescriptionOwnerTaskEnqueueResult> rejectedSubmissions{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED,
      WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE,
      WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK};

  for (const auto rejected : rejectedSubmissions)
  {
    SCOPED_TRACE(static_cast<int>(rejected));
    auto executor = std::make_shared<CFakeOwnerExecutor>();
    CScopedExecutorDrain executorDrain(executor);
    CFakePreparationBackend backend(*executor);
    CWaylandImageDescriptionPreparationFactory factory(backend, executor);
    CWaylandActiveOutputTransactionCoordinator coordinator;

    auto preparation = Create(factory, *executor);
    ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
    const auto qualification = Qualification(preparation->GetSnapshot().preparedResourceGeneration);
    const auto lease = Reserve(coordinator, qualification);
    auto transfer = preparation->TransferReadyForPromotion(preparation->GetSnapshot());
    ASSERT_TRUE(transfer.IsTransferred());
    ASSERT_EQ(coordinator.PublishProvisional(lease, *transfer.handle),
              WaylandActiveOutputPromotionStatus::PUBLISHED);

    executor->SetForcedResult(rejected);
    const auto revoked = coordinator.RevokeTransaction();
    EXPECT_TRUE(revoked.retirementAttemptRequired);
    const auto rejectedAttempts = coordinator.RetryPendingRetirements();
    ASSERT_EQ(rejectedAttempts.size(), 1U);
    const auto pending = coordinator.GetCleanupObservation(0);
    ASSERT_TRUE(pending && pending->completion);
    EXPECT_FALSE(pending->completion->GetSnapshot().complete);
    EXPECT_FALSE(coordinator.CanStartPhysicalCandidate());
    EXPECT_EQ(executor->Pending(), 0U);
    EXPECT_FALSE(coordinator.RevokeTransaction().retirementAttemptRequired);
    EXPECT_EQ(coordinator.GetCleanupObservation(0)->preparedResourceGeneration,
              qualification.preparedResourceGeneration);

    executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
    static_cast<void>(coordinator.CloseAndExtract());
    const auto retried = coordinator.RetryPendingRetirements();
    ASSERT_EQ(retried.size(), 1U);
    EXPECT_EQ(retried.front(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    EXPECT_FALSE(coordinator.WaitForPendingRetirements(std::chrono::milliseconds{0}));
    executor->Drain();
    EXPECT_TRUE(pending->completion->GetSnapshot().complete);
    EXPECT_TRUE(coordinator.WaitForPendingRetirements(std::chrono::milliseconds{0}));
    EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
    EXPECT_EQ(coordinator.RetryPendingRetirements().size(), 0U);
  }
}

TEST(TestWaylandImageDescriptionPreparation,
     CleanupReporterIsProductionBoundAndObservesNoAbsentCleanup)
{
  using KODI::VIDEO::VideoAuthorityDeferredBindingKind;
  using KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus;
  using KODI::VIDEO::VideoAuthorityDeferredTargetRegistry;
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;

  const auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  CWaylandActiveOutputAuthorityTarget active(coordinator);
  auto reporter = std::make_shared<CWaylandActiveOutputCleanupObligationReporter>(coordinator);
  EXPECT_EQ(reporter->GetTarget(), VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER);
  EXPECT_EQ(reporter->GetBindingKind(), VideoAuthorityDeferredBindingKind::PRODUCTION);
  EXPECT_EQ(active.Revoke(RevocationRequest(active.GetTarget())).outcome,
            VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_EQ(reporter->Revoke(RevocationRequest(reporter->GetTarget())).outcome,
            VideoAuthorityTargetOutcome::NO_OBLIGATION);

  VideoAuthorityDeferredTargetRegistry registry;
  const auto registration = registry.Register(reporter->GetTarget(), reporter);
  ASSERT_EQ(registration.status, VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(registration.registration);
  EXPECT_EQ(registry.Unregister(*registration.registration).status,
            KODI::VIDEO::VideoAuthorityDeferredUnregistrationStatus::UNREGISTERED);
}

TEST(TestWaylandImageDescriptionPreparation,
     CleanupReporterProjectsStablePrimaryAndSecondaryRecordsWithoutRetiringThem)
{
  using KODI::VIDEO::VideoAuthorityCleanupState;
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;

  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  coordinator->SetCleanupOwnerIdentity(41);
  CWaylandActiveOutputAuthorityTarget active(coordinator);
  CWaylandActiveOutputCleanupObligationReporter reporter(coordinator);

  auto first = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto firstQualification = Qualification(first->GetSnapshot().preparedResourceGeneration);
  const auto firstLease = Reserve(*coordinator, firstQualification);
  auto firstTransfer = first->TransferReadyForPromotion(first->GetSnapshot());
  ASSERT_TRUE(firstTransfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(firstLease, *firstTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(firstQualification), firstQualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto second = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto secondQualification = Qualification(second->GetSnapshot().preparedResourceGeneration);
  const auto secondLease = Reserve(*coordinator, secondQualification);
  auto secondTransfer = second->TransferReadyForPromotion(second->GetSnapshot());
  ASSERT_TRUE(secondTransfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(secondLease, *secondTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);

  const auto activeRequest = RevocationRequest(VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);
  const auto reporterRequest =
      RevocationRequest(VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER);
  const auto primary = active.Revoke(activeRequest);
  ASSERT_EQ(primary.outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  ASSERT_TRUE(primary.cleanup && primary.cleanup->identity);
  EXPECT_EQ(primary.cleanup->state, VideoAuthorityCleanupState::PENDING);
  EXPECT_EQ(primary.cleanup->identity->resourceGeneration,
            firstQualification.preparedResourceGeneration);
  ASSERT_EQ(executor->Pending(), 2U);

  const auto secondary = reporter.Revoke(reporterRequest);
  ASSERT_EQ(secondary.outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  ASSERT_TRUE(secondary.cleanup && secondary.cleanup->identity);
  EXPECT_EQ(secondary.cleanup->state, VideoAuthorityCleanupState::PENDING);
  EXPECT_EQ(secondary.cleanup->identity->resourceGeneration,
            secondQualification.preparedResourceGeneration);
  EXPECT_EQ(executor->Pending(), 2U);

  const auto repeatedPrimary = active.Revoke(activeRequest);
  const auto repeatedSecondary = reporter.Revoke(reporterRequest);
  ASSERT_TRUE(repeatedPrimary.cleanup && repeatedPrimary.cleanup->identity);
  ASSERT_TRUE(repeatedSecondary.cleanup && repeatedSecondary.cleanup->identity);
  EXPECT_EQ(repeatedPrimary.cleanup->identity->ownerIdentity,
            primary.cleanup->identity->ownerIdentity);
  EXPECT_EQ(repeatedPrimary.cleanup->identity->resourceGeneration,
            primary.cleanup->identity->resourceGeneration);
  EXPECT_EQ(repeatedSecondary.cleanup->identity->ownerIdentity,
            secondary.cleanup->identity->ownerIdentity);
  EXPECT_EQ(repeatedSecondary.cleanup->identity->resourceGeneration,
            secondary.cleanup->identity->resourceGeneration);
  EXPECT_EQ(executor->Pending(), 2U);

  executor->DrainOne();
  EXPECT_EQ(active.Revoke(activeRequest).outcome, VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
  EXPECT_EQ(reporter.Revoke(reporterRequest).outcome, VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  EXPECT_EQ(backend.callbacks[0].Failed(), WaylandImageDescriptionCallbackResult::STALE);
  EXPECT_FALSE(coordinator->GetCleanupObservation(1)->completion->GetSnapshot().complete);
  EXPECT_EQ(executor->Pending(), 1U);

  executor->Drain();
  EXPECT_EQ(active.Revoke(activeRequest).outcome, VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
  EXPECT_EQ(reporter.Revoke(reporterRequest).outcome, VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
}

TEST(TestWaylandImageDescriptionPreparation,
     CleanupCapacityReclaimsOnlyCompletedRecordsAndNeverObservations)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto coordinator = std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  coordinator->SetCleanupOwnerIdentity(41);
  CWaylandActiveOutputAuthorityTarget active(coordinator);
  CWaylandActiveOutputCleanupObligationReporter reporter(coordinator);

  auto first = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto firstQualification = Qualification(first->GetSnapshot().preparedResourceGeneration);
  const auto firstLease = Reserve(*coordinator, firstQualification);
  auto firstTransfer = first->TransferReadyForPromotion(first->GetSnapshot());
  ASSERT_TRUE(firstTransfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(firstLease, *firstTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);
  ASSERT_EQ(coordinator->CommitPromotion(ActiveSnapshot(firstQualification), firstQualification,
                                         WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
                .status,
            WaylandActiveOutputPromotionStatus::COMMITTED);

  auto second = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto secondQualification = Qualification(second->GetSnapshot().preparedResourceGeneration);
  const auto secondLease = Reserve(*coordinator, secondQualification);
  auto secondTransfer = second->TransferReadyForPromotion(second->GetSnapshot());
  ASSERT_TRUE(secondTransfer.IsTransferred());
  ASSERT_EQ(coordinator->PublishProvisional(secondLease, *secondTransfer.handle),
            WaylandActiveOutputPromotionStatus::PUBLISHED);

  const auto activeRequest = RevocationRequest(active.GetTarget());
  const auto reporterRequest = RevocationRequest(reporter.GetTarget());
  ASSERT_TRUE(active.Revoke(activeRequest).cleanup);
  ASSERT_TRUE(reporter.Revoke(reporterRequest).cleanup);
  ASSERT_TRUE(coordinator->GetCleanupObservation(0));
  ASSERT_TRUE(coordinator->GetCleanupObservation(1));
  executor->DrainOne();
  ASSERT_TRUE(coordinator->GetCleanupObservation(0));
  ASSERT_TRUE(coordinator->GetCleanupObservation(1));
  EXPECT_TRUE(coordinator->GetCleanupObservation(0)->completion->GetSnapshot().complete);
  EXPECT_FALSE(coordinator->GetCleanupObservation(1)->completion->GetSnapshot().complete);

  // Admission is decided before a third physical candidate is created. Do not drain the pending
  // second retirement by creating a test resource here.
  const auto thirdQualification =
      Qualification(secondQualification.preparedResourceGeneration + 1);
  EXPECT_TRUE(coordinator->QualifyCandidate(thirdQualification,
                                            WaylandActivationReceiverStatus::READY));
  WaylandActiveOutputPromotionLease thirdLease;
  EXPECT_EQ(coordinator->ReservePromotion(ActiveSnapshot(thirdQualification), thirdQualification,
                                          thirdLease),
            WaylandActiveOutputPromotionStatus::STALE);
  const auto retained = active.Revoke(activeRequest);
  ASSERT_TRUE(retained.cleanup && retained.cleanup->identity);
  EXPECT_EQ(retained.cleanup->identity->resourceGeneration,
            secondQualification.preparedResourceGeneration);
  EXPECT_EQ(reporter.Revoke(reporterRequest).outcome,
            KODI::VIDEO::VideoAuthorityTargetOutcome::NO_OBLIGATION);

  executor->Drain();
  EXPECT_TRUE(coordinator->QualifyCandidate(thirdQualification,
                                            WaylandActivationReceiverStatus::READY));
  EXPECT_EQ(coordinator->ReservePromotion(ActiveSnapshot(thirdQualification), thirdQualification,
                                          thirdLease),
            WaylandActiveOutputPromotionStatus::RESERVED);
  EXPECT_FALSE(coordinator->GetCleanupObservation(0));
  EXPECT_FALSE(coordinator->GetCleanupObservation(1));
  EXPECT_TRUE(coordinator->AbortPromotion(thirdLease).cancelled);
}

TEST(TestWaylandImageDescriptionPreparation, AttachmentBeforeReadyFailsClosed)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);

  EXPECT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::NOT_READY);
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparation, FailedAttachmentCanBeRetried)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  backend.facts[0]->attachSucceeds = false;
  ASSERT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->attachCount, 1U);

  backend.facts[0]->attachSucceeds = true;
  ASSERT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(backend.facts[0]->attachCount, 2U);
  EXPECT_FALSE(backend.facts[0]->attachedOffOwnerThread);
}

TEST(TestWaylandImageDescriptionPreparation, RetirementMakesQueuedAttachmentStale)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(preparation->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);

  executor->Drain();
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparation, RetirementQueuesOwnerThreadDestructionAndCompletesOnce)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::DUPLICATE);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::CLEANUP_ONLY);
  EXPECT_EQ(executor->Pending(), 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  EXPECT_FALSE(completion->GetSnapshot().complete);

  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_FALSE(backend.facts[0]->destroyedOffOwnerThread);
  EXPECT_EQ(preparation->GetSnapshot().state, WaylandImageDescriptionPreparationState::COMPLETE);
  EXPECT_EQ(preparation->GetSnapshot().physicalCompletionCount, 1U);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::STALE);
  executor->Drain();
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, FinalOwnerReleaseWhilePreparingRetainsPhysicalCleanup)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  std::shared_ptr<CWaylandImageDescriptionPhysicalCompletionRecord> completion;
  {
    const auto preparation = Create(factory, *executor);
    completion = preparation->GetPhysicalCompletionRecord();
  }
  EXPECT_EQ(executor->Pending(), 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  EXPECT_TRUE(completion->GetSnapshot().retirementRequested);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::OWNER_EXPIRED);

  executor->Drain();
  const auto terminal = completion->GetSnapshot();
  EXPECT_EQ(terminal.preparedResourceGeneration, 1U);
  EXPECT_TRUE(terminal.complete);
  EXPECT_EQ(terminal.completionCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_FALSE(backend.facts[0]->destroyedOffOwnerThread);
}

TEST(TestWaylandImageDescriptionPreparation, FinalOwnerReleaseWhileReadyRetainsPhysicalCleanup)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  preparation.reset();
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  executor->Drain();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, FinalOwnerReleaseWhileFailedRetainsPhysicalCleanup)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto preparation = Create(factory, *executor);
  ASSERT_EQ(backend.callbacks[0].Failed(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  preparation.reset();
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  executor->Drain();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, TerminalFailureRequiresBackendPhysicalProof)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto unproved = Create(factory, *executor);
  EXPECT_EQ(backend.callbacks[0].Failed(
                WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(unproved->GetSnapshot().state, WaylandImageDescriptionPreparationState::FAILED);
  EXPECT_FALSE(unproved->GetPhysicalCompletionRecord()->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[0]->releaseAfterTerminalFailureCount, 1U);

  const auto proved = Create(factory, *executor);
  const auto completion = proved->GetPhysicalCompletionRecord();
  backend.QueueTerminalFailure(1);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  executor->Drain();
  EXPECT_EQ(proved->GetSnapshot().state, WaylandImageDescriptionPreparationState::COMPLETE);
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(backend.facts[1]->destroyCount, 0U);
  EXPECT_EQ(backend.callbacks[1].Failed(
                WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE),
            WaylandImageDescriptionCallbackResult::STALE);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     TerminalFailureClaimWinsConcurrentRetirementWhenProofSucceeds)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  backend.facts[0]->terminalFailureHook = [preparation, &backend]
  {
    EXPECT_EQ(backend.callbacks[0].Failed(
                  WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE),
              WaylandImageDescriptionCallbackResult::DUPLICATE);
    EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::DUPLICATE);
  };

  backend.QueueTerminalFailure(0);
  executor->Drain();

  EXPECT_EQ(backend.facts[0]->releaseAfterTerminalFailureCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);
  EXPECT_EQ(executor->Pending(), 0U);
  EXPECT_EQ(preparation->GetSnapshot().state, WaylandImageDescriptionPreparationState::COMPLETE);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, RetirementDuringFailedTerminalProofQueuesExactCleanup)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  backend.facts[0]->terminalFailureHook = [preparation]
  { EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED); };

  backend.QueueTerminalFailure(0, false);
  executor->Drain();

  EXPECT_EQ(backend.facts[0]->releaseAfterTerminalFailureCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_FALSE(backend.facts[0]->destroyedOffOwnerThread);
  EXPECT_EQ(executor->Pending(), 0U);
  EXPECT_EQ(preparation->GetSnapshot().state, WaylandImageDescriptionPreparationState::COMPLETE);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, RetirementClaimPreventsTerminalBackendOperation)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();

  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(backend.callbacks[0].Failed(
                WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE),
            WaylandImageDescriptionCallbackResult::CLEANUP_ONLY);
  EXPECT_EQ(backend.facts[0]->releaseAfterTerminalFailureCount, 0U);
  EXPECT_EQ(executor->Pending(), 1U);

  executor->Drain();
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, OldCallbackCannotMutateNewLifetime)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto old = Create(factory, *executor);
  const auto oldGeneration = old->GetSnapshot().preparedResourceGeneration;
  old.reset();
  const auto newer = Create(factory, *executor, Request(21, 22, 23, 24));
  EXPECT_NE(oldGeneration, newer->GetSnapshot().preparedResourceGeneration);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::OWNER_EXPIRED);
  EXPECT_EQ(newer->GetSnapshot().state, WaylandImageDescriptionPreparationState::PREPARING);
  executor->Drain();
  EXPECT_EQ(newer->GetSnapshot().state, WaylandImageDescriptionPreparationState::PREPARING);
  EXPECT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
}

TEST(TestWaylandImageDescriptionPreparation, GenerationExhaustionIsFailureAtomic)
{
  constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor, {}, {maximum - 1});
  const auto live = Create(factory, *executor);
  ASSERT_EQ(live->GetSnapshot().preparedResourceGeneration, maximum);
  const auto exhausted = factory.Create(Request(31, 32, 33, 34));
  EXPECT_EQ(exhausted.status, WaylandImageDescriptionPreparationCreateStatus::GENERATION_EXHAUSTED);
  EXPECT_FALSE(exhausted.preparation);
  EXPECT_EQ(backend.createCount, 1U);
  EXPECT_EQ(live->GetSnapshot().state, WaylandImageDescriptionPreparationState::PREPARING);
}

TEST(TestWaylandImageDescriptionPreparation, CapturedQualificationAndSurfaceAreImmutable)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto request = Request(101, 202, 303, 404);
  const auto preparation = Create(factory, *executor, request);
  request.bindingGeneration = 501;
  request.surfaceLifetimeToken = 502;
  request.qualification = {503, 504};

  const auto snapshot = preparation->GetSnapshot();
  EXPECT_EQ(snapshot.request.bindingGeneration, 101U);
  EXPECT_EQ(snapshot.request.surfaceLifetimeToken, 202U);
  EXPECT_EQ(snapshot.request.qualification.requestGeneration, 303U);
  EXPECT_EQ(snapshot.request.qualification.qualificationGeneration, 404U);
  EXPECT_EQ(snapshot.preparedResourceGeneration, 1U);
}

TEST(TestWaylandImageDescriptionPreparation, ReadyCallbackPostsCopiedDeferredHandoffEvent)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  auto dispatcher = std::make_shared<CRecordingEventDispatcher>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor, dispatcher);
  auto preparation = Create(factory, *executor);
  const auto snapshot = preparation->GetSnapshot();

  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(dispatcher->events.size(), 1U);
  preparation.reset();
  EXPECT_EQ(dispatcher->events[0].kind, WaylandImageDescriptionPreparationEventKind::READY);
  EXPECT_EQ(dispatcher->events[0].preparedResourceGeneration, snapshot.preparedResourceGeneration);
  EXPECT_EQ(dispatcher->events[0].request.qualification.requestGeneration,
            snapshot.request.qualification.requestGeneration);
  executor->Drain();
}

TEST(TestWaylandImageDescriptionPreparation, CopiedReadyEventDoesNotOwnPhysicalCleanup)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  auto dispatcher = std::make_shared<CRecordingEventDispatcher>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor, dispatcher);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();
  ASSERT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);

  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  ASSERT_EQ(dispatcher->events.size(), 1U);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  executor->Drain();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}


TEST(TestWaylandImageDescriptionPreparation,
     OwnerAdmissionFailuresDoNotConsumePreparedResourceGeneration)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);

  const std::vector<std::pair<WaylandImageDescriptionOwnerTaskEnqueueResult,
                              WaylandImageDescriptionPreparationCreateStatus>>
      failures{
          {WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED,
           WaylandImageDescriptionPreparationCreateStatus::OWNER_ADMISSION_CLOSED},
          {WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE,
           WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE},
          {WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK,
           WaylandImageDescriptionPreparationCreateStatus::INVALID_OWNER_TASK},
      };

  for (const auto& [submission, expected] : failures)
  {
    executor->SetForcedResult(submission);
    const auto rejected = factory.Create(Request());
    EXPECT_EQ(rejected.status, expected);
    EXPECT_FALSE(rejected.IsCreated());
    ASSERT_FALSE(backend.facts.empty());
    EXPECT_EQ(backend.facts.back()->armCount, 0U);
    EXPECT_EQ(executor->Pending(), 0U);
  }

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
  const auto accepted = Create(factory, *executor);
  EXPECT_EQ(accepted->GetSnapshot().preparedResourceGeneration, 1U);
  EXPECT_EQ(backend.facts.back()->armCount, 1U);
  EXPECT_FALSE(backend.facts.back()->armedOffOwnerThread);
}

TEST(TestWaylandImageDescriptionPreparation,
     CallbackArmingExceptionReconcilesToFailedOnOwnerThread)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);

  const auto created = factory.Create(Request());
  ASSERT_TRUE(created.IsCreated());
  ASSERT_EQ(backend.facts.size(), 1U);
  backend.facts[0]->throwOnArm = true;

  executor->Drain();

  EXPECT_EQ(created.preparation->GetSnapshot().state,
            WaylandImageDescriptionPreparationState::FAILED);
  EXPECT_EQ(backend.facts[0]->armCount, 1U);
  EXPECT_FALSE(backend.facts[0]->armedOffOwnerThread);
}

TEST(TestWaylandImageDescriptionPreparation,
     RetirementAdmissionFailureIsVisibleAndRetryable)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();

  executor->SetForcedResult(
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(preparation->Retire(),
            WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED);

  const auto rejected = completion->GetSnapshot();
  EXPECT_TRUE(rejected.retirementRequested);
  EXPECT_FALSE(rejected.complete);
  EXPECT_EQ(rejected.cleanupState,
            WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED);
  EXPECT_EQ(rejected.ownerTaskSubmission,
            WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(backend.facts[0]->destroyAttemptCount, 0U);

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
  EXPECT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(executor->Pending(), 1U);
  executor->Drain();

  const auto complete = completion->GetSnapshot();
  EXPECT_TRUE(complete.complete);
  EXPECT_EQ(complete.cleanupState, WaylandImageDescriptionPhysicalCleanupState::COMPLETE);
  EXPECT_EQ(complete.completionCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparation,
     DestructionExceptionReconcilesWithoutFalseCompletionAndCanRetry)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();

  backend.facts[0]->throwOnDestroy = true;
  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();

  const auto failed = completion->GetSnapshot();
  EXPECT_FALSE(failed.complete);
  EXPECT_EQ(failed.cleanupState,
            WaylandImageDescriptionPhysicalCleanupState::EXECUTION_FAILED);
  EXPECT_EQ(failed.completionCount, 0U);
  EXPECT_EQ(backend.facts[0]->destroyAttemptCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 0U);

  backend.facts[0]->throwOnDestroy = false;
  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();

  const auto complete = completion->GetSnapshot();
  EXPECT_TRUE(complete.complete);
  EXPECT_EQ(complete.cleanupState, WaylandImageDescriptionPhysicalCleanupState::COMPLETE);
  EXPECT_EQ(complete.completionCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyAttemptCount, 2U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandCandidateImageDescriptionOwner,
     ReadyRemainsCandidateOwnedAndStalePendingIgnoresLateCallback)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto identity = CandidateIdentity();

  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = OutputSurfaceEncoding::PQ;
  parameters.primaries = OutputColorPrimaries::BT2020;
  parameters.transfer = OutputColorTransfer::PQ;
  parameters.range = OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(identity, parameters, factory);
  ASSERT_TRUE(owner);
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::PENDING);
  ASSERT_EQ(backend.createCount, 1U);
  executor->Drain();
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::PENDING);

  EXPECT_TRUE(owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                               identity.outputPolicy, identity.surface, identity.drawable,
                               CandidateAuthority(identity)));
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
  EXPECT_EQ(backend.facts[0]->restoreCount, 0U);

  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  EXPECT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::STALE);
  EXPECT_EQ(backend.callbacks[0].Ready(), WaylandImageDescriptionCallbackResult::CLEANUP_ONLY);
  EXPECT_EQ(backend.facts[0]->attachCount, 0U);
  executor->Drain();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
}

TEST(TestWaylandCandidateImageDescriptionOwner,
     AttachmentAcceptanceIsQueuedUntilExactOwnerThreadMarshalCompletes)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto identity = CandidateIdentity();

  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = OutputSurfaceEncoding::PQ;
  parameters.primaries = OutputColorPrimaries::BT2020;
  parameters.transfer = OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(identity, parameters, factory);
  ASSERT_TRUE(owner);
  executor->Drain();
  ASSERT_EQ(backend.callbacks.size(), 1U);
  ASSERT_EQ(backend.callbacks.front().Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  ASSERT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED);

  EXPECT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  EXPECT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::QUEUED);
  EXPECT_EQ(executor->Pending(), 1U);
  EXPECT_EQ(backend.facts.front()->attachCount, 0U);
  EXPECT_FALSE(backend.facts.front()->attachedOffOwnerThread);

  executor->DrainOne();
  EXPECT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
  EXPECT_EQ(backend.facts.front()->attachCount, 1U);
  EXPECT_FALSE(backend.facts.front()->attachedOffOwnerThread);
  EXPECT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::DUPLICATE);
  EXPECT_EQ(executor->Pending(), 0U);
  ASSERT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(owner->GetSnapshot().physicalCompletionCount, 1U);
  EXPECT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
}

TEST(TestWaylandCandidateImageDescriptionSurfaceGate,
     DrawableChangeDoesNotReleasePendingCandidateWriteAuthority)
{
  WaylandCandidateImageDescriptionSurfaceGate gate;
  const auto identity = CandidateIdentity();
  gate.BindSurface(identity.surface, identity.drawable);

  ASSERT_TRUE(gate.SetCandidateAuthority(identity));
  EXPECT_FALSE(gate.CanMutateUnscoped());
  EXPECT_TRUE(gate.CanMutateCandidate(identity));

  auto replacement = identity;
  ++replacement.drawable.value;
  gate.UpdatePresentationTarget(replacement.surface, replacement.drawable);

  EXPECT_FALSE(gate.CanMutateCandidate(identity));
  EXPECT_FALSE(gate.CanMutateUnscoped());
  EXPECT_FALSE(gate.SetCandidateAuthority(replacement));
  EXPECT_FALSE(gate.ClearCandidateAuthority(replacement));
  EXPECT_FALSE(gate.CanMutateUnscoped());

  EXPECT_TRUE(gate.ClearCandidateAuthority(identity));
  EXPECT_TRUE(gate.CanMutateUnscoped());
  gate.ClearSurface();
  EXPECT_TRUE(gate.CanMutateUnscoped());
}

TEST(TestWaylandCandidateImageDescriptionSurfaceGate,
     ExactPendingWriterReplacementNeverOpensUnscopedGate)
{
  WaylandCandidateImageDescriptionSurfaceGate gate;
  const auto previous = CandidateIdentity();
  gate.BindSurface(previous.surface, previous.drawable);
  ASSERT_TRUE(gate.SetCandidateAuthority(previous));
  auto successor = previous;
  ++successor.drawable.value;
  ++successor.runtimeCandidate.value;
  EXPECT_FALSE(gate.ReplaceCandidateAuthority(previous, successor));
  gate.UpdatePresentationTarget(successor.surface, successor.drawable);
  auto wrongPrevious = previous;
  ++wrongPrevious.runtimeGeneration;
  EXPECT_FALSE(gate.ReplaceCandidateAuthority(wrongPrevious, successor));
  EXPECT_FALSE(gate.CanMutateUnscoped());
  EXPECT_FALSE(gate.CanMutateCandidate(previous));
  ASSERT_TRUE(gate.ReplaceCandidateAuthority(previous, successor));
  EXPECT_FALSE(gate.CanMutateUnscoped());
  EXPECT_FALSE(gate.ClearCandidateAuthority(previous));
  EXPECT_TRUE(gate.CanMutateCandidate(successor));
  ASSERT_TRUE(gate.ClearCandidateAuthority(successor));
  EXPECT_TRUE(gate.CanMutateUnscoped());
}

TEST(TestWaylandCandidateImageDescriptionOwner,
     FailedAndReadyResourcesRetireExactlyOnceWithCandidate)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto identity = CandidateIdentity();

  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = OutputSurfaceEncoding::PQ;
  parameters.primaries = OutputColorPrimaries::BT2020;
  parameters.transfer = OutputColorTransfer::PQ;
  parameters.range = OutputColorRange::FULL;
  auto failed = CWaylandCandidateImageDescriptionOwner::Prepare(identity, parameters, factory);
  ASSERT_TRUE(failed);
  executor->Drain();
  EXPECT_EQ(backend.callbacks[0].Failed(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  EXPECT_EQ(failed->GetSnapshot().state, WaylandCandidateImageDescriptionState::FAILED);
  const auto failedCompletion = failed->GetPhysicalCompletionRecord();
  ASSERT_TRUE(failedCompletion);
  EXPECT_EQ(failed->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_TRUE(failedCompletion->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[0]->destroyCount, 1U);
  EXPECT_EQ(failedCompletion->GetSnapshot().completionCount, 1U);

  identity.capabilityGeneration++;
  auto ready = CWaylandCandidateImageDescriptionOwner::Prepare(identity, parameters, factory);
  ASSERT_TRUE(ready);
  executor->Drain();
  ASSERT_EQ(backend.callbacks[1].Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(ready->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  const auto readyCompletion = ready->GetPhysicalCompletionRecord();
  ASSERT_TRUE(readyCompletion);
  EXPECT_FALSE(ready->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                                identity.outputPolicy, identity.surface, identity.drawable,
                                CandidateAuthority(CandidateIdentity())));
  EXPECT_FALSE(ready->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                                identity.outputPolicy,
                                KODI::WINDOWING::PresentationSurfaceIdentity{identity.surface.generation + 1},
                                identity.drawable, CandidateAuthority(identity)));
  EXPECT_FALSE(ready->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                                identity.outputPolicy, identity.surface,
                                KODI::WINDOWING::PresentationDrawableGeneration{
                                    identity.drawable.value + 1},
                                CandidateAuthority(identity)));
  EXPECT_FALSE(ready->IsCurrent(
      KODI::VIDEO::OutputOwnerInstanceIdentity{identity.runtimeCandidate.value + 1},
      identity.runtimeGeneration, identity.outputPolicy, identity.surface, identity.drawable,
      CandidateAuthority(identity)));
  EXPECT_FALSE(ready->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration + 1,
                                identity.outputPolicy, identity.surface, identity.drawable,
                                CandidateAuthority(identity)));
  EXPECT_FALSE(ready->IsCurrent(
      identity.runtimeCandidate, identity.runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity{identity.outputPolicy.authorityIdentity + 1,
                                                  identity.outputPolicy.generation},
      identity.surface, identity.drawable, CandidateAuthority(identity)));
  EXPECT_EQ(ready->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_TRUE(readyCompletion->GetSnapshot().complete);
  EXPECT_EQ(backend.facts[1]->destroyCount, 1U);
  EXPECT_EQ(readyCompletion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandCandidateImageDescriptionOwner,
     RepeatedStaleProgressRetriesRejectedTaskWithoutDuplicateAcceptedRetirement)
{
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedExecutorDrain executorDrain(executor);
  CFakePreparationBackend backend(*executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = OutputSurfaceEncoding::PQ;
  parameters.primaries = OutputColorPrimaries::BT2020;
  parameters.transfer = OutputColorTransfer::PQ;
  parameters.range = OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      CandidateIdentity(), parameters, factory);
  ASSERT_TRUE(owner);
  executor->Drain();
  ASSERT_EQ(backend.callbacks.size(), 1U);
  ASSERT_EQ(backend.callbacks.front().Ready(), WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED);
  auto rejected = completion->GetSnapshot();
  EXPECT_TRUE(rejected.retirementRequested);
  EXPECT_FALSE(rejected.complete);
  EXPECT_EQ(rejected.cleanupState,
            WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED);

  executor->SetForcedResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
  EXPECT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  ASSERT_EQ(executor->Pending(), 1U);
  EXPECT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::DUPLICATE);
  EXPECT_EQ(executor->Pending(), 1U);

  executor->Drain();
  const auto terminal = completion->GetSnapshot();
  EXPECT_TRUE(terminal.complete);
  EXPECT_EQ(terminal.cleanupState, WaylandImageDescriptionPhysicalCleanupState::COMPLETE);
  EXPECT_EQ(terminal.completionCount, 1U);
  EXPECT_EQ(backend.facts.front()->destroyCount, 1U);
}


} // namespace KODI::WINDOWING::WAYLAND
