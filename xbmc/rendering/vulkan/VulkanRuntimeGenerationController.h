#pragma once

#include "VulkanNativeRuntimeBuilder.h"
#include "VulkanRuntimeExecutionAuthority.h"
#include "VulkanRuntimeGenerationState.h"
#include "cores/VideoPlayer/VideoOutputShadow.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanRuntimeGenerationControllerTestAccess;
}

enum class CandidatePublicationReadiness
{
  READY,
  WAITING,
  FAILED,
};

//! Result of progressing the resources retained by a superseded runtime.
//! OWNER_ADMISSION_CLOSED is permanent for that owner-executor lifetime and must not be treated
//! as a retryable wait.
enum class VulkanRuntimeRetiredResourcesProgress
{
  COMPLETE,
  PENDING,
  OWNER_UNAVAILABLE,
  OWNER_ADMISSION_CLOSED,
  FAILED,
};

enum class VulkanRuntimeShutdownWaitStatus
{
  COMPLETE,
  NO_PENDING_TASKS,
  OWNER_UNAVAILABLE,
  OWNER_ADMISSION_CLOSED,
  WOULD_DEADLOCK,
};

//! Platform and render-system effects required by the production generation transaction.
//! Implementations supply authorities; they do not own or mirror generation policy.
class VulkanRuntimeGenerationHost
{
public:
  struct HostActivationTicket
  {
    uint64_t value{};
    VulkanRuntimeBundle* candidate{};

    [[nodiscard]] bool IsValid() const noexcept { return value != 0 && candidate != nullptr; }
    friend bool operator==(const HostActivationTicket&, const HostActivationTicket&) = default;
  };

  struct OutputActivationPreparationTicket
  {
    KODI::VIDEO::OutputTransitionCorrelation correlation;
    bool deferralBegun{};
    bool destructiveAttemptBegun{};
    bool previousSurfaceDestructionPerformed{};
    bool previousSurfaceDestroyed{};
    std::optional<uint64_t> activationAttemptGeneration;
    std::optional<KODI::VIDEO::OutputResourceToken> candidateSurfaceToken;

    [[nodiscard]] bool IsValid() const noexcept { return correlation.IsValid(); }
  };

  enum class OutputActivationPreparation
  {
    NOT_REQUIRED,
    READY,
    WAITING,
    FAILED,
  };

  virtual ~VulkanRuntimeGenerationHost() = default;
  [[nodiscard]] virtual std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept = 0;
  //! Progress platform-owned state before BeginRender takes its freshness snapshot.
  virtual void ProgressRuntimeStateBeforeRender() noexcept {}
  [[nodiscard]] virtual VulkanNativeRuntimeBuilderResult BuildCandidate(
      const VulkanNativeRuntimeRecipe& recipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      VulkanRuntimeBundle* predecessor) noexcept = 0;
  //! A capability query: true only when candidate-local preparation can coexist with
  //! this active runtime without changing any current presentation/resource authority.
  [[nodiscard]] virtual bool CanPrepareSuccessorWhileActive(
      const VulkanRuntimeBundle& active,
      const VulkanNativeRuntimeRecipe& desired,
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept
  {
    return false;
  }
  //! Test/platform seam for presentation capability changes. Production defaults to the
  //! immutable candidate's own preparation facts.
  [[nodiscard]] virtual VulkanRuntimePresentationEligibility PresentationEligibility(
      const VulkanRuntimeBundle& candidate) const noexcept
  {
    return candidate.PresentationEligibility();
  }
  //! Reserve candidate-owned coordinator bindings only after snapshot freshness is proven.
  [[nodiscard]] virtual CandidatePublicationReadiness PrepareCandidatePublication(
      VulkanRuntimeBundle&) noexcept
  {
    return CandidatePublicationReadiness::READY;
  }
  //! Release unpublished candidate bindings after any later host/controller failure.
  virtual void CancelCandidatePublication(VulkanRuntimeBundle&) noexcept {}
  [[nodiscard]] virtual std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle&) noexcept = 0;
  virtual void CommitHostActivation(HostActivationTicket) noexcept = 0;
  virtual void CancelHostActivation(HostActivationTicket) noexcept = 0;
  [[nodiscard]] virtual bool IsHostActivationCurrent(HostActivationTicket) const noexcept
  {
    return true;
  }
  [[nodiscard]] virtual OutputActivationPreparation PrepareOutputActivation(
      VulkanRuntimeBundle& candidate,
      VulkanRuntimeBundle* predecessor,
      OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
  {
    reservation = {};
    preparation = {};
    return candidate.OutputTransitionProvenance()
               ? OutputActivationPreparation::FAILED
               : OutputActivationPreparation::NOT_REQUIRED;
  }
  [[nodiscard]] virtual KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation&,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept
  {
    return commitHostAndRuntime && commitHostAndRuntime(commitContext)
               ? KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED
               : KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  }
  virtual void CancelOutputActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
  {
  }
  virtual void CancelOutputActivationTransaction(
      const OutputActivationPreparationTicket& preparation,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
  {
    if (preparation.IsValid())
      CancelOutputActivation(preparation.correlation, reservation);
  }
  //! Release transaction-wide mailbox deferral only after coordinator reservation and candidate
  //! owner cleanup have both completed.
  virtual void FinishOutputActivationCancellation(
      const OutputActivationPreparationTicket&) noexcept
  {
  }
  virtual void OutputActivationCommitted(
      VulkanRuntimeBundle* predecessor,
      VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
  {
  }
  [[nodiscard]] virtual bool RetiredRuntimeResourcesTerminal(
      const VulkanRuntimeBundle& runtime) const noexcept
  {
    return !runtime.OutputTransitionProvenance().has_value();
  }
  [[nodiscard]] virtual bool ProgressRetiredRuntimeResources(
      VulkanRuntimeBundle& runtime) noexcept
  {
    return true;
  }
  //! Typed companion preserves owner-task admission outcomes. Existing hosts that only implement
  //! the boolean hook retain their historical COMPLETE/PENDING behavior.
  [[nodiscard]] virtual VulkanRuntimeRetiredResourcesProgress
  ProgressRetiredRuntimeResourcesWithStatus(VulkanRuntimeBundle& runtime) noexcept
  {
    return ProgressRetiredRuntimeResources(runtime)
               ? VulkanRuntimeRetiredResourcesProgress::COMPLETE
               : VulkanRuntimeRetiredResourcesProgress::PENDING;
  }
  //! Wait only when a concrete owner task is outstanding; the default host has no such authority.
  [[nodiscard]] virtual VulkanRuntimeShutdownWaitStatus
  WaitForFinalShutdownOwnerTasks() noexcept
  {
    return VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS;
  }
  //! Used only after exact Foundation completion became unprovable. The host establishes final
  //! device authority while producers are stopped, then terminalizes a bundle without claiming
  //! ordinary runtime or Foundation quiescence.
  [[nodiscard]] virtual bool AuthorizeFinalShutdownRuntime(
      VulkanRuntimeBundle&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool HasFinalShutdownAuthority(
      const VulkanRuntimeBundle&) const noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool FinalizeRuntimeForFinalShutdown(
      VulkanRuntimeBundle&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool RetireSupersededRuntime(VulkanRuntimeBundle& runtime) noexcept
  {
    if (!Retire(runtime))
      return false;
    Detach(runtime);
    return true;
  }
  [[nodiscard]] virtual bool Attach(VulkanRuntimeBundle& runtime) noexcept = 0;
  [[nodiscard]] virtual bool Activate(VulkanRuntimeBundle& runtime) noexcept = 0;
  //! Called only after the runtime generation is the controller's successfully published active
  //! generation. This is notification, not an independent runtime activation authority.
  virtual void RuntimePublished(VulkanRuntimeBundle&) noexcept {}
  [[nodiscard]] virtual bool Retire(VulkanRuntimeBundle& runtime) noexcept = 0;
  virtual void Detach(VulkanRuntimeBundle& runtime) noexcept = 0;
  [[nodiscard]] virtual bool BeginBaseRender() noexcept = 0;
};

enum class VulkanRuntimeGenerationProgress
{
  CURRENT,
  WAITING,
  //! Required Wayland owner work cannot be admitted for this executor lifetime. Ownership remains
  //! retained; this is a shutdown-order failure, not a condition that Progress() can retry.
  OWNER_ADMISSION_CLOSED,
  UNAVAILABLE,
  SHUTDOWN,
};

//! Production-used, bounded side-effect transaction for native runtime generations.
class VulkanRuntimeGenerationController final
{
public:
  enum class ActivationTransactionPhase
  {
    PREPARING,
    RESERVED,
    COMMITTING,
    COMMITTED,
    CANCELLED,
    IRREVERSIBLE_FAILED,
  };

  explicit VulkanRuntimeGenerationController(VulkanRuntimeGenerationHost& host)
    : m_host{host}, m_executionAuthority{std::make_shared<VulkanRuntimeExecutionAuthority>()}
  {
  }
  ~VulkanRuntimeGenerationController();
  VulkanRuntimeGenerationController(const VulkanRuntimeGenerationController&) = delete;
  VulkanRuntimeGenerationController& operator=(const VulkanRuntimeGenerationController&) = delete;

  [[nodiscard]] bool SetRecipe(VulkanNativeRuntimeRecipe recipe) noexcept;
  void ResetShutdownForNewWindowSystem() noexcept
  {
    if (!m_active && m_state.CurrentState() == VulkanRuntimeGenerationState::State::NO_RUNTIME)
      m_state.ResetShutdown();
  }
  [[nodiscard]] VulkanRuntimeGenerationProgress Progress() noexcept;
  //! Final-only event-driven driver. Ordinary Progress() remains nonblocking.
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressFinalShutdown() noexcept;
  [[nodiscard]] bool BeginRender() noexcept
  {
    m_host.ProgressRuntimeStateBeforeRender();
    const auto progress = Progress();
    return progress == VulkanRuntimeGenerationProgress::CURRENT &&
           CanBeginRender(AdmittedGeneration()) && m_host.BeginBaseRender();
  }
  void RequestShutdown() noexcept;
  [[nodiscard]] bool CanBeginRender(uint64_t currentGeneration) const noexcept
  {
    return m_state.CanBeginRender(currentGeneration);
  }
  [[nodiscard]] VulkanRuntimeGenerationState::State CurrentState() const noexcept
  {
    return m_state.CurrentState();
  }
  [[nodiscard]] uint64_t AdmittedGeneration() const noexcept
  {
    return m_state.AdmittedGeneration();
  }
  [[nodiscard]] uint64_t LatestRequestedGeneration() const noexcept
  {
    return m_state.LatestRequestedGeneration();
  }
  [[nodiscard]] uint64_t RuntimeInstanceGeneration() const noexcept
  {
    return m_state.RuntimeInstanceGeneration();
  }
  [[nodiscard]] VulkanRuntimeBundle* ActiveRuntime() const noexcept
  {
    return IsActive() ? m_active.get() : nullptr;
  }
  [[nodiscard]] VulkanRuntimeBundle* StagedExecutionRuntime() const noexcept
  {
    return m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
                   m_stagedSuccessor && !m_stagedSuccessor->stale
               ? m_stagedSuccessor->candidate.get()
               : nullptr;
  }
  [[nodiscard]] bool IsActive() const noexcept
  {
    return m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
           m_active != nullptr;
  }
  [[nodiscard]] std::optional<ActivationTransactionPhase> ActivationPhase() const noexcept
  {
    return m_activationTransaction
               ? std::optional<ActivationTransactionPhase>{m_activationTransaction->phase}
               : std::nullopt;
  }

private:
  friend class TEST::VulkanRuntimeGenerationControllerTestAccess;

  struct ActivationTransaction;

  [[nodiscard]] VulkanRuntimeGenerationProgress BuildAndPublishInitial(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress BuildAndPublishReplacement() noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressActiveRuntime(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress PromoteStagedSuccessor(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] bool CanStageBesideActive(const VulkanNativeRuntimeRecipe& desired,
                                         const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] bool RetireActive() noexcept;
  void RevokeStagedSuccessor() noexcept;
  [[nodiscard]] bool ProgressStagedSuccessorRetirement() noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress ContinueActivationTransaction() noexcept;
  void ConsumeDeferredShutdownRequest() noexcept;
  void CancelActivationTransaction() noexcept;
  void RetainCancelledCandidateForLeaseRetirement(ActivationTransaction& transaction) noexcept;
  [[nodiscard]] VulkanRuntimeRetiredResourcesProgress ReapRetainedPredecessor() noexcept;
  [[nodiscard]] std::vector<uint64_t> ShutdownProgressSnapshot() const;
  static bool CommitHostAndRuntime(void* context) noexcept;

  struct ActivationTransaction
  {
    ActivationTransactionPhase phase{ActivationTransactionPhase::PREPARING};
    std::shared_ptr<VulkanRuntimeBundle> candidate;
    VulkanRuntimeExecutionAuthority::RecordHandle executionRecord;
    bool initial{};
    uint64_t drawableGeneration{};
    std::optional<VulkanRuntimeRealizationKey> realizationKey;
    bool presentationCommitAttempted{};
    bool presentationCommitted{};
    std::optional<KODI::VIDEO::OutputTransitionCorrelation> correlation;
    VulkanRuntimeGenerationHost::OutputActivationPreparationTicket outputPreparation;
    std::optional<VulkanRuntimeGenerationHost::HostActivationTicket> hostTicket;
    std::optional<VulkanRuntimeGenerationState::PublicationTicket> runtimeTicket;
    KODI::VIDEO::OutputCoordinatorActivationReservation outputReservation;
    bool candidatePublicationAttempted{};
    bool candidatePublicationReady{};
    bool cancelledLeaseRetirementRequired{};
  };

  struct CommitContext
  {
    VulkanRuntimeGenerationController* controller{};
    ActivationTransaction* transaction{};
  };

  struct StagedSuccessor
  {
    std::shared_ptr<VulkanRuntimeBundle> candidate;
    VulkanRuntimeExecutionAuthority::RecordHandle executionRecord;
    std::optional<VulkanRuntimeRealizationKey> realizationKey;
    uint64_t recipeRevision{};
    bool stale{};
    bool executionPublished{};
    bool executionClosed{};
  };

  struct StagedPreparationFailureKey
  {
    std::optional<VulkanRuntimeRealizationKey> activeKey;
    uint64_t recipeRevision{};
    friend bool operator==(const StagedPreparationFailureKey&,
                           const StagedPreparationFailureKey&) = default;
  };

  VulkanRuntimeGenerationHost& m_host;
  std::shared_ptr<VulkanRuntimeExecutionAuthority> m_executionAuthority;
  VulkanRuntimeGenerationState m_state;
  VulkanNativeRuntimeRecipe m_recipe;
  std::shared_ptr<VulkanRuntimeBundle> m_active;
  VulkanRuntimeExecutionAuthority::RecordHandle m_activeExecutionRecord;
  std::shared_ptr<VulkanRuntimeBundle> m_retainedPredecessor;
  VulkanRuntimeExecutionAuthority::RecordHandle m_retainedExecutionRecord;
  std::optional<ActivationTransaction> m_activationTransaction;
  std::optional<StagedSuccessor> m_stagedSuccessor;
  std::optional<StagedPreparationFailureKey> m_stagedPreparationFailure;
  uint64_t m_recipeRevision{};
  bool m_hasRecipe{};
  bool m_shutdownAfterCommit{};
};
} // namespace KODI::RENDERING::VULKAN
