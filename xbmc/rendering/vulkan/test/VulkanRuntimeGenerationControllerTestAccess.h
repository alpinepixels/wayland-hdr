#pragma once

#include "../VulkanRuntimeGenerationController.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanRuntimeGenerationControllerTestAccess final
{
public:
  struct RecipeIdentity
  {
    bool requestPresent{};
    uint64_t requestGeneration{};
    int requestDomain{-1};
    int requestParticipants{-1};
    int outputEncoding{-1};
    uint64_t outputPolicyGeneration{};
    bool correlationPresent{};
    uint64_t correlationLifetime{};
    uint64_t correlationGeneration{};
    bool preparationPresent{};
    uint32_t sourceEpoch{};
    uint64_t sourceSequence{};
    uint64_t sourceTimeline{};
    uint64_t intentGeneration{};
    uint64_t preparationTargetGeneration{};
    bool preparationTargetTerminalized{};
    int desiredEncoding{-1};
    uint64_t activeRuntimeGeneration{};
    int activeOutputEncoding{-1};
    uint64_t outputEnvironmentDisplayGeneration{};
    uint64_t outputEnvironmentSettingsGeneration{};
    bool activeCorrelationPresent{};
    uint64_t activeCorrelationLifetime{};
    uint64_t activeCorrelationGeneration{};
  };

  static RecipeIdentity CurrentRecipeIdentity(
      const VulkanRuntimeGenerationController& controller)
  {
    RecipeIdentity identity;
    const auto& recipe = controller.m_recipe;
    if (recipe.runtimeOutputRequest)
    {
      identity.requestPresent = true;
      identity.requestGeneration = recipe.runtimeOutputRequest->generation;
      identity.requestDomain = static_cast<int>(recipe.runtimeOutputRequest->domain);
      identity.requestParticipants =
          static_cast<int>(recipe.runtimeOutputRequest->participants);
    }
    identity.outputEncoding = static_cast<int>(recipe.outputPolicy.encoding);
    identity.outputPolicyGeneration = recipe.outputPolicy.generation;
    identity.outputEnvironmentDisplayGeneration =
        recipe.outputEnvironment.Identity().displayGeneration;
    identity.outputEnvironmentSettingsGeneration =
        recipe.outputEnvironment.Identity().settingsGeneration;
    if (recipe.outputTransitionCorrelation)
    {
      identity.correlationPresent = true;
      identity.correlationLifetime =
          recipe.outputTransitionCorrelation->coordinatorLifetimeIdentity.value;
      identity.correlationGeneration = recipe.outputTransitionCorrelation->transitionGeneration;
    }
    if (recipe.videoOutputPreparationIntent)
    {
      const auto& intent = *recipe.videoOutputPreparationIntent;
      identity.preparationPresent = true;
      identity.sourceEpoch = intent.sourceIdentity.epoch;
      identity.sourceSequence = intent.sourceIdentity.sequence;
      identity.sourceTimeline = intent.sourceIdentity.timelineGeneration;
      identity.intentGeneration = intent.intentGeneration;
      identity.preparationTargetGeneration = intent.presentationTargetGeneration.value;
      identity.preparationTargetTerminalized = controller.DesiredPreparationTargetWasTerminalized();
      identity.desiredEncoding = static_cast<int>(intent.desiredEncoding);
    }
    if (controller.m_currentRuntime)
    {
      identity.activeRuntimeGeneration = controller.m_currentRuntime->Generation();
      if (controller.m_currentRuntime->OutputPolicy())
        identity.activeOutputEncoding =
            static_cast<int>(controller.m_currentRuntime->OutputPolicy()->encoding);
      const auto correlation = controller.m_currentRuntime->OutputTransitionProvenance();
      if (correlation)
      {
        identity.activeCorrelationPresent = true;
        identity.activeCorrelationLifetime = correlation->coordinatorLifetimeIdentity.value;
        identity.activeCorrelationGeneration = correlation->transitionGeneration;
      }
    }
    return identity;
  }

  struct ActivationTransactionDiagnostics
  {
    bool present{};
    int phase{-1};
    bool initial{};
    bool candidatePublicationAttempted{};
    bool candidatePublicationReady{};
    bool outputReservationValid{};
    bool physicalActivationPlanValid{};
    int physicalPlanPreflightResult{-1};
    int physicalPlanPreflightRejection{-1};
    bool destructiveActivationRequired{};
    bool hostTicketPresent{};
    bool runtimeTicketPresent{};
    bool presentationCommitted{};
    bool outputDeferralBegun{};
    bool predecessorSurfaceDestructionPerformed{};
    bool predecessorSurfaceDestroyed{};
  };

  static ActivationTransactionDiagnostics ActivationTransactionState(
      const VulkanRuntimeGenerationController& controller)
  {
    if (!controller.m_activationTransaction)
      return {};
    const auto& transaction = *controller.m_activationTransaction;
    return {true,
            static_cast<int>(transaction.phase),
            transaction.initial,
            transaction.candidatePublicationAttempted,
            transaction.candidatePublicationReady,
            transaction.outputReservation.IsValid(),
            transaction.outputPreparation.physicalActivationPlan.IsValid(),
            transaction.outputPreparation.physicalPlanPreflightResult,
            transaction.outputPreparation.physicalPlanPreflightRejection,
            transaction.outputPreparation.physicalActivationPlan.destructiveActivationRequired,
            transaction.hostTicket.has_value(),
            transaction.runtimeTicket.has_value(),
            transaction.presentationCommitted,
            transaction.outputPreparation.deferralBegun,
            transaction.outputPreparation.previousSurfaceDestructionPerformed,
            transaction.outputPreparation.previousSurfaceDestroyed};
  }

  static const char* LastProgressFailureReason(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_lastProgressFailureReason;
  }

  //! Lets a test attribute the next pass's reason to that pass rather than an earlier one.
  static void ClearLastProgressFailureReason(VulkanRuntimeGenerationController& controller)
  {
    controller.m_lastProgressFailureReason = nullptr;
  }

  static std::vector<uint64_t> LastBeginRenderDiagnostic(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_lastBeginRenderDiagnostic;
  }

  static bool CanBeginUncorrelatedPqGeometryVideoFrame(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.CanBeginUncorrelatedPqGeometryVideoFrame();
  }

  static bool CanStageBesideActive(VulkanRuntimeGenerationController& controller)
  {
    const auto snapshot = controller.m_host.AcquireSnapshot();
    return snapshot && controller.HostCanStageBesideActive(controller.m_recipe, *snapshot);
  }

  static uint64_t RuntimeOutputRequestGeneration(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_recipe.runtimeOutputRequest
               ? controller.m_recipe.runtimeOutputRequest->generation
               : 0;
  }

  static int LastProgressFailureCode(const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_lastProgressFailureCode;
  }

  static VulkanRuntimeBundle* ControllerCurrentRuntime(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_currentRuntime.get();
  }

  static std::optional<VulkanNativeRuntimeSnapshot> NativeSnapshot(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_host.AcquireSnapshot();
  }

  static VulkanRuntimeOutstandingOwnership CurrentRuntimeOutstandingOwnership(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_currentRuntime
               ? controller.m_currentRuntime->ObserveOutstandingOwnership()
               : VulkanRuntimeOutstandingOwnership{};
  }

  static VulkanRuntimeCommandObservation CurrentRuntimeCommandObservation(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_currentRuntime
               ? controller.m_currentRuntime->ObserveRuntimeCommands()
               : VulkanRuntimeCommandObservation{};
  }

  static uint64_t RetainedExecutionOutstandingLeases(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_retainedExecutionRecord
               ? controller.m_retainedExecutionRecord->OutstandingLeases()
               : 0;
  }

  static uint64_t ActiveExecutionOutstandingLeases(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_activeExecutionRecord
               ? controller.m_activeExecutionRecord->OutstandingLeases()
               : 0;
  }

  static uint64_t DiscardedGeometryRetirementOutstandingLeases(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_discardedGeometrySuccessorRetirement &&
                   controller.m_discardedGeometrySuccessorRetirement->executionRecord
               ? controller.m_discardedGeometrySuccessorRetirement->executionRecord
                     ->OutstandingLeases()
               : 0;
  }

  static bool HasDiscardedGeometryRetirement(const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_discardedGeometrySuccessorRetirement.has_value();
  }

  static bool HasActivationTransaction(const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_activationTransaction.has_value();
  }

  static VulkanRuntimeBundle* StagedSuccessorCandidateIncludingStale(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_stagedSuccessor ? controller.m_stagedSuccessor->candidate.get() : nullptr;
  }

  static uint64_t StagedExecutionOutstandingLeases(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_stagedSuccessor && controller.m_stagedSuccessor->executionRecord
               ? controller.m_stagedSuccessor->executionRecord->OutstandingLeases()
               : 0;
  }

  struct StagedOutputProgressionState
  {
    bool staged{};
    bool stale{};
    bool request{};
    bool scope{};
    bool correlation{};
    bool guiOnly{};
    bool armed{};
    bool preparationIntent{};
    bool executionHandedOff{};
    bool blockedOutputPlan{};
  };

  static StagedOutputProgressionState OutputProgressionState(
      const VulkanRuntimeGenerationController& controller)
  {
    if (!controller.m_stagedSuccessor)
      return {};
    const auto& staged = *controller.m_stagedSuccessor;
    return {true,
            staged.stale,
            staged.outputRequest.has_value(),
            staged.outputCandidateScope.has_value(),
            staged.presentationCorrelation.has_value(),
            staged.outputRequest &&
                staged.outputRequest->participants ==
                    KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY,
            staged.presentationArm == VulkanRuntimePresentationArmState::ARMED,
            staged.preparationIntent.has_value(),
            staged.executionHandedOff,
            staged.blockedOutputPlanState.has_value()};
  }

  static std::shared_ptr<VulkanRuntimeExecutionAuthority> ExecutionAuthority(
      VulkanRuntimeGenerationController& controller)
  {
    return controller.m_executionAuthority;
  }

  static VulkanRuntimeExecutionAuthority::RecordHandle StagedExecutionRecord(
      VulkanRuntimeGenerationController& controller)
  {
    return controller.m_stagedSuccessor ? controller.m_stagedSuccessor->executionRecord
                                        : VulkanRuntimeExecutionAuthority::RecordHandle{};
  }

  static std::weak_ptr<VulkanRuntimeBundle> StagedCandidate(
      VulkanRuntimeGenerationController& controller)
  {
    return controller.m_stagedSuccessor ? controller.m_stagedSuccessor->candidate
                                        : std::weak_ptr<VulkanRuntimeBundle>{};
  }

  static bool UnpresentedCandidateRetirementAuthorized(const VulkanRuntimeBundle& runtime)
  {
    return runtime.m_unpresentedCandidateRetirementAuthorized;
  }

  static VulkanRuntimeBundle* RetainedPredecessorRuntime(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_retainedPredecessor.get();
  }

  static std::array<uint64_t, 13> RetainedPredecessorOwnership(
      const VulkanRuntimeGenerationController& controller)
  {
    const auto* const runtime = controller.m_retainedPredecessor.get();
    if (!runtime)
      return {};
    const auto ownership = runtime->ObserveOutstandingOwnership();
    return {runtime->OwnerInstanceIdentity().value,
            runtime->Generation(),
            static_cast<uint64_t>(runtime->State()),
            runtime->OutputPresentationTargetGeneration(),
            static_cast<uint64_t>(controller.m_host.RuntimeRequiredByPresentationAuthority(*runtime)),
            static_cast<uint64_t>(controller.m_host.RetiredRuntimeResourcesTerminal(*runtime)),
            ownership.gui,
            ownership.composition,
            ownership.output,
            ownership.presentation,
            ownership.video,
            static_cast<uint64_t>(runtime->IsLocallyQuiescent()),
            static_cast<uint64_t>(runtime->IsSharedFoundationQuiescent())};
  }

  static VulkanRuntimeRetiredResourcesProgress ReapRetainedPredecessor(
      VulkanRuntimeGenerationController& controller)
  {
    return controller.ReapRetainedPredecessor();
  }

  static std::optional<VulkanRuntimeOutputRealizationResult> PresentationCommitResult(
      const VulkanRuntimeGenerationController& controller)
  {
    return controller.m_activationTransaction
               ? controller.m_activationTransaction->presentationCommitResult
               : std::nullopt;
  }

  static bool AttachCandidateImageDescription(
      VulkanRuntimeBundle& runtime,
      std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner> owner)
  {
    if (!owner || runtime.m_candidateImageDescription)
      return false;
    runtime.m_candidateImageDescription = std::move(owner);
    return true;
  }

  static bool SetPresentationOwnerFactsForTesting(
      VulkanRuntimeBundle& runtime,
      uint64_t presentationTargetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& identity,
      const VulkanRuntimeRealizationKey& realizationKey)
  {
    if (!identity.IsValid() || !realizationKey.IsValid())
      return false;
    runtime.m_pendingPresentationGeneration = presentationTargetGeneration;
    runtime.m_presentationTargetIdentity = identity;
    runtime.m_realizationKey = realizationKey;
    return true;
  }

  static bool InstallStaleStagedSuccessor(
      VulkanRuntimeGenerationController& controller,
      std::shared_ptr<VulkanRuntimeBundle> candidate)
  {
    if (!candidate || controller.m_stagedSuccessor ||
        candidate->State() != VulkanRuntimeState::QUIESCENT ||
        !candidate->IsLocallyQuiescent())
      return false;

    auto executionRecord = controller.m_executionAuthority->CreateRecord(candidate);
    if (!executionRecord)
      return false;

    VulkanRuntimeGenerationController::StagedSuccessor staged;
    staged.candidate = std::move(candidate);
    staged.executionRecord = std::move(executionRecord);
    staged.realizationKey = staged.candidate->RealizationKey();
    staged.recipeRevision = controller.m_recipeRevision;
    staged.stale = true;
    controller.m_stagedSuccessor.emplace(std::move(staged));
    return true;
  }

  static bool PrepareCurrentRuntimeReplacement(
      VulkanRuntimeGenerationController& controller)
  {
    if (!controller.m_currentRuntime || !controller.m_state.RequestReplacement() ||
        !controller.m_currentRuntime->BeginQuiesce())
      return false;
    if (controller.m_currentRuntime->State() == VulkanRuntimeState::QUIESCING)
      static_cast<void>(controller.m_currentRuntime->ProgressQuiesce());
    return controller.m_currentRuntime->IsLocallyQuiescent() &&
           controller.m_state.MarkQuiescent();
  }

  static bool InstallActivationTransaction(
      VulkanRuntimeGenerationController& controller,
      std::unique_ptr<VulkanRuntimeBundle> candidate,
      uint64_t drawableGeneration)
  {
    if (!candidate || controller.m_activationTransaction || !controller.m_currentRuntime ||
        !controller.m_currentRuntime->IsLocallyQuiescent() ||
        controller.m_state.CurrentState() != VulkanRuntimeGenerationState::State::REALIZING ||
        !candidate->RealizationKey() || !candidate->RealizationKey()->IsValid())
      return false;

    auto sharedCandidate = std::shared_ptr<VulkanRuntimeBundle>{std::move(candidate)};
    auto executionRecord = controller.m_executionAuthority->CreateRecord(sharedCandidate);
    if (!executionRecord)
      return false;

    VulkanRuntimeGenerationController::ActivationTransaction transaction;
    transaction.candidate = std::move(sharedCandidate);
    transaction.executionRecord = executionRecord;
    transaction.drawableGeneration = drawableGeneration;
    transaction.realizationKey = transaction.candidate->RealizationKey();
    transaction.correlation = transaction.candidate->OutputTransitionProvenance();
    transaction.runtimeOutputRequest = controller.m_recipe.runtimeOutputRequest;
    transaction.videoOutputPreparationIntent = controller.m_recipe.videoOutputPreparationIntent;
    controller.m_executionAuthority->PublishCandidate(executionRecord,
                                                       "TEST_STALE_SUCCESSOR_RETIREMENT_GATE");
    controller.m_activationTransaction.emplace(std::move(transaction));
    return true;
  }

  //! Installs an already activated fixture bundle as the controller's committed current runtime.
  static bool InstallCommittedRuntime(VulkanRuntimeGenerationController& controller,
                                      std::unique_ptr<VulkanRuntimeBundle> runtime)
  {
    if (!runtime || !runtime->IsActive() || controller.m_currentRuntime)
      return false;
    auto sharedRuntime = std::shared_ptr<VulkanRuntimeBundle>{std::move(runtime)};
    auto executionRecord = controller.m_executionAuthority->CreateRecord(sharedRuntime);
    if (!executionRecord || !controller.m_state.PublishInitial(sharedRuntime->Generation()))
      return false;
    controller.m_currentRuntime = std::move(sharedRuntime);
    controller.m_activeExecutionRecord = std::move(executionRecord);
    controller.m_executionAuthority->PublishActive(controller.m_activeExecutionRecord);
    return true;
  }

  static std::shared_ptr<VulkanRuntimeBundle> TakeCommittedRuntime(
      VulkanRuntimeGenerationController& controller)
  {
    controller.m_executionAuthority->ClearActive(controller.m_activeExecutionRecord);
    controller.m_activeExecutionRecord.reset();
    controller.m_state.FinishShutdown();
    return std::move(controller.m_currentRuntime);
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST
