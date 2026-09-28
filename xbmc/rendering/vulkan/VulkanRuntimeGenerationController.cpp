#include "VulkanRuntimeGenerationController.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <limits>
#include <map>

namespace KODI::RENDERING::VULKAN
{
namespace
{
const char* GenerationStateName(VulkanRuntimeGenerationState::State state) noexcept
{
  switch (state)
  {
    case VulkanRuntimeGenerationState::State::NO_RUNTIME: return "NO_RUNTIME";
    case VulkanRuntimeGenerationState::State::ACTIVE: return "ACTIVE";
    case VulkanRuntimeGenerationState::State::QUIESCING: return "QUIESCING";
    case VulkanRuntimeGenerationState::State::REALIZING: return "REALIZING";
    case VulkanRuntimeGenerationState::State::UNAVAILABLE: return "UNAVAILABLE";
  }
  return "UNKNOWN";
}

GraphicsPhysicalDeviceIdentity RuntimePhysicalDevice(
    const VulkanRuntimeBundle& runtime) noexcept
{
  const auto* foundation = runtime.Foundation();
  return foundation ? foundation->Device().ExecutionContext().physicalDevice
                    : GraphicsPhysicalDeviceIdentity::UNKNOWN;
}

bool SnapshotMatchesRuntime(const VulkanNativeRuntimeSnapshot& snapshot,
                            const VulkanRuntimeBundle& runtime) noexcept
{
  const auto snapshotKey =
      MakeVulkanRuntimeRealizationKey(snapshot, RuntimePhysicalDevice(runtime));
  if (!snapshotKey || !runtime.RealizationKey() ||
      *snapshotKey != *runtime.RealizationKey())
    return false;

  const auto& environment = runtime.OutputEnvironment();
  if (environment && snapshot.outputEnvironmentIdentity.IsValid())
    return environment->Identity() == snapshot.outputEnvironmentIdentity;
  return !environment && !snapshot.outputEnvironmentIdentity.IsValid();
}

bool NativeSnapshotMatchesRuntime(const VulkanNativeRuntimeSnapshot& snapshot,
                                  const VulkanRuntimeBundle& runtime) noexcept
{
  const auto snapshotKey =
      MakeVulkanRuntimeRealizationKey(snapshot, RuntimePhysicalDevice(runtime));
  return snapshotKey && runtime.RealizationKey() && *snapshotKey == *runtime.RealizationKey();
}

bool RuntimeMatchesDesiredRecipe(const VulkanRuntimeBundle& runtime,
                                 const VulkanNativeRuntimeRecipe& recipe) noexcept
{
  if (runtime.OutputTransitionProvenance() != recipe.outputTransitionCorrelation)
    return false;

  const auto& environment = runtime.OutputEnvironment();
  if (environment && environment->Identity() != recipe.outputEnvironment.Identity())
    return false;
  if (!environment && recipe.outputEnvironment.Identity().IsValid())
    return false;

  // Lightweight controller fixtures have no native graph or output-policy owner.
  if (runtime.HasNativeGraph() &&
      (!runtime.OutputPolicy() || *runtime.OutputPolicy() != recipe.outputPolicy))
    return false;
  return true;
}

std::shared_ptr<VulkanRuntimeBundle> ShareCandidate(
    std::unique_ptr<VulkanRuntimeBundle> candidate) noexcept
{
  if (!candidate)
    return {};
  try
  {
    return std::shared_ptr<VulkanRuntimeBundle>{std::move(candidate)};
  }
  catch (...)
  {
    return {};
  }
}
} // namespace

VulkanRuntimeGenerationController::~VulkanRuntimeGenerationController()
{
  m_executionAuthority->ClearAll();
  // Runtime bundles are owner-thread objects. Controller shutdown must have drained every lease
  // before this destructor; a lease intentionally pins its Record (and therefore the bundle).
  assert(!m_activeExecutionRecord || m_activeExecutionRecord->OutstandingLeases() == 0);
  assert(!m_retainedExecutionRecord || m_retainedExecutionRecord->OutstandingLeases() == 0);
  assert(!m_activationTransaction || !m_activationTransaction->executionRecord ||
         m_activationTransaction->executionRecord->OutstandingLeases() == 0);
  assert(!m_stagedSuccessor || !m_stagedSuccessor->executionRecord ||
         m_stagedSuccessor->executionRecord->OutstandingLeases() == 0);
}

bool VulkanRuntimeGenerationController::SetRecipe(VulkanNativeRuntimeRecipe recipe) noexcept
{
  const auto state = m_state.CurrentState();
  if (m_state.ShutdownRequested())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
              "reason=SHUTDOWN_REQUESTED state={} activationTransactionPresent={}",
              GenerationStateName(state), m_activationTransaction.has_value());
    return false;
  }
  if (m_recipeRevision == std::numeric_limits<uint64_t>::max())
    return false;
  if (m_activationTransaction)
  {
    const auto phase = m_activationTransaction->phase;
    if (phase != ActivationTransactionPhase::PREPARING &&
        phase != ActivationTransactionPhase::RESERVED &&
        phase != ActivationTransactionPhase::COMMITTING)
      return false;
    const bool postCommit = phase == ActivationTransactionPhase::COMMITTING;
    // Keep desired state separate from the immutable transaction. Before presentation commit,
    // ContinueActivationTransaction() will reject a now-stale candidate. After commit, the
    // candidate and reservation must finish unchanged, then the active/desired mismatch queues
    // the ordinary successor lifecycle.
    ++m_recipeRevision;
    m_recipe = std::move(recipe);
    m_hasRecipe = true;
    m_stagedPreparationFailure.reset();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE phase=TRANSACTION_DESIRED_RECIPE_ACCEPTED "
        "transactionPhase={} transactionCorrelation={} desiredCorrelation={} "
        "environmentSettingsGeneration={}",
        postCommit ? "COMMITTING" : "PRECOMMIT",
        m_activationTransaction->correlation
            ? m_activationTransaction->correlation->transitionGeneration
            : 0,
        m_recipe.outputTransitionCorrelation
            ? m_recipe.outputTransitionCorrelation->transitionGeneration
            : 0,
        m_recipe.outputEnvironment.Identity().settingsGeneration);
    return true;
  }
  if (state == VulkanRuntimeGenerationState::State::UNAVAILABLE)
  {
    // A failed replacement leaves the old runtime quiescent and retained. An explicit new
    // recipe publication is the retry signal; never pretend that the predecessor resumed.
    if (m_active && !m_active->IsQuiescent())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                "reason=ACTIVE_RUNTIME_NOT_QUIESCENT state={} activeRuntimeGeneration={}",
                GenerationStateName(state), m_active->Generation());
      return false;
    }
    if (m_retainedPredecessor)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                "reason=RETAINED_PREDECESSOR_PRESENT state={}",
                GenerationStateName(state));
      return false;
    }
    m_state.BeginRealization();
  }
  const bool transitionChanged =
      m_hasRecipe && m_recipe.outputTransitionCorrelation != recipe.outputTransitionCorrelation;
  const bool environmentChanged =
      m_hasRecipe && m_recipe.outputEnvironment.Identity() != recipe.outputEnvironment.Identity();
  const bool outputPolicyChanged = m_hasRecipe && m_recipe.outputPolicy != recipe.outputPolicy;
  bool keepActiveForPreparation = false;
  if ((transitionChanged || environmentChanged || outputPolicyChanged) && m_active &&
      state == VulkanRuntimeGenerationState::State::ACTIVE)
  {
    const auto snapshot = m_host.AcquireSnapshot();
    keepActiveForPreparation = snapshot && snapshot->drawableGeneration.IsValid() &&
                               CanStageBesideActive(recipe, *snapshot);
  }
  if ((transitionChanged || environmentChanged || outputPolicyChanged) && m_active &&
      state == VulkanRuntimeGenerationState::State::ACTIVE && !keepActiveForPreparation)
  {
    if (!m_state.RequestReplacement())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                "reason=REQUEST_REPLACEMENT_REJECTED state={} transitionChanged={} "
                "environmentChanged={} outputPolicyChanged={}",
                GenerationStateName(state), transitionChanged, environmentChanged,
                outputPolicyChanged);
      return false;
    }
    m_executionAuthority->ClearActive(m_activeExecutionRecord);
    if (!m_active->BeginQuiesce())
    {
      m_state.Fail();
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                "reason=ACTIVE_RUNTIME_BEGIN_QUIESCE_FAILED state={}",
                GenerationStateName(state));
      return false;
    }
  }
  // A committed output transition may supersede the correlation while an earlier runtime
  // generation is draining. Keep the newest exact recipe; activation transactions themselves
  // are immutable and cannot be retargeted.
  ++m_recipeRevision;
  m_recipe = std::move(recipe);
  m_hasRecipe = true;
  RevokeStagedSuccessor();
  m_stagedPreparationFailure.reset();
  return true;
}

void VulkanRuntimeGenerationController::RequestShutdown() noexcept
{
  if (m_activationTransaction &&
      m_activationTransaction->phase == ActivationTransactionPhase::COMMITTING)
  {
    m_shutdownAfterCommit = true;
    return;
  }
  if (m_activationTransaction &&
      m_activationTransaction->phase == ActivationTransactionPhase::IRREVERSIBLE_FAILED)
  {
    m_state.RequestShutdown();
    return;
  }
  RevokeStagedSuccessor();
  m_stagedPreparationFailure.reset();
  m_executionAuthority->ClearActive(m_activeExecutionRecord);
  CancelActivationTransaction();
  m_state.RequestShutdown();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::Progress() noexcept
{
  using State = VulkanRuntimeGenerationState::State;
  if (m_activationTransaction)
    return ContinueActivationTransaction();

  // A shutdown requested from inside the no-fail publication callback takes effect only after
  // that complete host/runtime publication has returned to its caller.
  ConsumeDeferredShutdownRequest();

  if (m_state.ShutdownRequested())
  {
    // Stop and drain the current producer before finalizing a retained predecessor. The two
    // bundles share a Foundation, so final device authority must not close queue admission while
    // the active generation can still submit or reconcile work.
    if (m_active)
    {
      if (m_active->IsActive() || m_active->State() == VulkanRuntimeState::READY)
      {
        m_executionAuthority->ClearActive(m_activeExecutionRecord);
        if (!m_active->BeginQuiesce())
        {
          m_state.Fail();
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
      }
      if (m_active->State() == VulkanRuntimeState::QUIESCING)
        static_cast<void>(m_active->ProgressQuiesce());
      if (m_stagedSuccessor && !ProgressStagedSuccessorRetirement())
        return VulkanRuntimeGenerationProgress::WAITING;
      if (!m_active->IsQuiescent() && !m_host.HasFinalShutdownAuthority(*m_active))
        return VulkanRuntimeGenerationProgress::WAITING;

      const auto description = m_active->ProgressCandidateImageDescriptionRetirement();
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::PENDING ||
          description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED &&
          description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE)
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      if (!m_active->IsQuiescent())
      {
        if (!m_host.HasFinalShutdownAuthority(*m_active) ||
            !m_host.FinalizeRuntimeForFinalShutdown(*m_active))
          return VulkanRuntimeGenerationProgress::WAITING;
      }
      if (!m_active->IsFinalShutdownTerminal() &&
          !m_active->IsCandidateImageDescriptionRetirementTerminal())
        return VulkanRuntimeGenerationProgress::WAITING;
    }

    if (m_retainedPredecessor)
    {
      const auto retirement = ReapRetainedPredecessor();
      if (retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (retirement != VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        return VulkanRuntimeGenerationProgress::WAITING;
    }

    if (m_active)
    {
      if (!RetireActive())
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      if (m_state.CurrentState() == State::QUIESCING)
        static_cast<void>(m_state.MarkQuiescent());
    }
    if (m_retainedPredecessor)
      return VulkanRuntimeGenerationProgress::WAITING;
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }

  // A pre-commit cancellation can retain an execution candidate until its exact renderer leases
  // drain. Keep that owner progressing even if rejecting the candidate moved the controller to
  // UNAVAILABLE; a renderer-thread lease release must never become the last bundle owner.
  if (m_state.CurrentState() == State::UNAVAILABLE && m_stagedSuccessor &&
      m_stagedSuccessor->stale && !ProgressStagedSuccessorRetirement())
    return VulkanRuntimeGenerationProgress::WAITING;

  if (ReapRetainedPredecessor() ==
      VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;

  if (!m_hasRecipe)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  const auto snapshot = m_host.AcquireSnapshot();
  if (!snapshot || !snapshot->drawableGeneration.IsValid())
    return VulkanRuntimeGenerationProgress::WAITING;

  switch (m_state.CurrentState())
  {
    case State::NO_RUNTIME:
      return BuildAndPublishInitial(*snapshot);
    case State::ACTIVE:
      return ProgressActiveRuntime(*snapshot);
    case State::QUIESCING:
    {
      static_cast<void>(m_state.Observe(snapshot->drawableGeneration.value));
      if (!m_active || !m_active->ProgressQuiesce() || !m_active->IsQuiescent())
        return VulkanRuntimeGenerationProgress::WAITING;
      if (!m_state.MarkQuiescent())
      {
        CLog::Log(LOGERROR,
                  "VULKAN_GEOMETRY_REREALIZE state=STATE_TRANSITION_FAILED admitted={} requested={}",
                  m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration());
        m_state.Fail();
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      CLog::Log(LOGINFO, "VULKAN_GEOMETRY_REREALIZE state=REALIZING from={} to={}",
                m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration());
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    case State::REALIZING:
      if (m_state.LatestRequestedGeneration() != snapshot->drawableGeneration.value)
        m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
      if (m_active && m_stagedSuccessor)
        return PromoteStagedSuccessor(*snapshot);
      return m_active ? BuildAndPublishReplacement() : BuildAndPublishInitial(*snapshot);
    case State::UNAVAILABLE:
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  return VulkanRuntimeGenerationProgress::UNAVAILABLE;
}

std::vector<uint64_t> VulkanRuntimeGenerationController::ShutdownProgressSnapshot() const
{
  std::vector<uint64_t> snapshot;
  const auto addRuntime = [&snapshot](const VulkanRuntimeBundle* runtime)
  {
    snapshot.emplace_back(reinterpret_cast<uintptr_t>(runtime));
    if (!runtime)
      return;
    auto runtimeSnapshot = runtime->ShutdownProgressSnapshot();
    snapshot.insert(snapshot.end(), runtimeSnapshot.begin(), runtimeSnapshot.end());
    snapshot.emplace_back(UINT64_MAX);
  };

  snapshot.emplace_back(static_cast<uint64_t>(m_state.CurrentState()));
  snapshot.emplace_back(m_state.ShutdownRequested());
  snapshot.emplace_back(m_shutdownAfterCommit);
  snapshot.emplace_back(m_recipeRevision);
  snapshot.emplace_back(reinterpret_cast<uintptr_t>(m_active.get()));
  snapshot.emplace_back(reinterpret_cast<uintptr_t>(m_retainedPredecessor.get()));
  if (m_activationTransaction)
  {
    snapshot.emplace_back(static_cast<uint64_t>(m_activationTransaction->phase));
    snapshot.emplace_back(reinterpret_cast<uintptr_t>(m_activationTransaction->candidate.get()));
  }
  else
    snapshot.emplace_back(UINT64_MAX);
  if (m_stagedSuccessor)
  {
    snapshot.emplace_back(reinterpret_cast<uintptr_t>(m_stagedSuccessor->candidate.get()));
    snapshot.emplace_back(m_stagedSuccessor->stale);
    snapshot.emplace_back(m_stagedSuccessor->executionRecord
                              ? m_stagedSuccessor->executionRecord->OutstandingLeases()
                              : 0);
  }
  else
    snapshot.emplace_back(0);
  const auto addLeaseCount = [&snapshot](const auto& record)
  {
    snapshot.emplace_back(record ? record->OutstandingLeases() : 0);
  };
  addLeaseCount(m_activeExecutionRecord);
  addLeaseCount(m_retainedExecutionRecord);
  if (m_activationTransaction)
    addLeaseCount(m_activationTransaction->executionRecord);
  else
    snapshot.emplace_back(0);

  addRuntime(m_active.get());
  addRuntime(m_retainedPredecessor.get());
  if (m_activationTransaction)
    addRuntime(m_activationTransaction->candidate.get());
  if (m_stagedSuccessor)
    addRuntime(m_stagedSuccessor->candidate.get());
  return snapshot;
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ProgressFinalShutdown() noexcept
{
  RequestShutdown();
  for (;;)
  {
    const auto before = ShutdownProgressSnapshot();
    const auto result = Progress();
    if (result != VulkanRuntimeGenerationProgress::WAITING)
      return result;
    if (ShutdownProgressSnapshot() != before)
      continue;

    std::map<VulkanRuntimeFoundation*, VulkanRuntimeBundle*> foundations;
    const auto addFoundation = [&foundations](VulkanRuntimeBundle* runtime)
    {
      if (runtime && runtime->Foundation())
        foundations.emplace(runtime->Foundation(), runtime);
    };
    addFoundation(m_active.get());
    addFoundation(m_retainedPredecessor.get());
    if (m_activationTransaction)
      addFoundation(m_activationTransaction->candidate.get());
    if (m_stagedSuccessor)
      addFoundation(m_stagedSuccessor->candidate.get());

    bool madeVulkanProgress = false;
    for (const auto& [foundation, runtime] : foundations)
    {
      switch (foundation->ProgressShutdownCommands())
      {
        case VulkanRuntimeFoundationShutdownProgress::QUIESCENT:
          break;
        case VulkanRuntimeFoundationShutdownProgress::PROGRESSED:
          madeVulkanProgress = true;
          break;
        case VulkanRuntimeFoundationShutdownProgress::TERMINAL_AUTHORITY_REQUIRED:
          if (!m_host.HasFinalShutdownAuthority(*runtime))
          {
            if (!m_host.AuthorizeFinalShutdownRuntime(*runtime))
              return VulkanRuntimeGenerationProgress::UNAVAILABLE;
            madeVulkanProgress = true;
          }
          break;
        case VulkanRuntimeFoundationShutdownProgress::PENDING:
        case VulkanRuntimeFoundationShutdownProgress::FAILED:
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      if (madeVulkanProgress)
        break;
    }
    if (madeVulkanProgress)
      continue;

    switch (m_host.WaitForFinalShutdownOwnerTasks())
    {
      case VulkanRuntimeShutdownWaitStatus::COMPLETE:
        continue;
      case VulkanRuntimeShutdownWaitStatus::OWNER_UNAVAILABLE:
      case VulkanRuntimeShutdownWaitStatus::WOULD_DEADLOCK:
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      case VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS:
      {
        // No exact completion or owner-task event can advance the unchanged final snapshot.
        // This is the final-use-only point where device-idle authority may replace missing
        // completion evidence; normal IsQuiescent() remains untouched.
        bool authorized = false;
        for (const auto& [foundation, runtime] : foundations)
        {
          static_cast<void>(foundation);
          if (runtime->IsQuiescent() || m_host.HasFinalShutdownAuthority(*runtime))
            continue;
          if (!m_host.AuthorizeFinalShutdownRuntime(*runtime))
            return VulkanRuntimeGenerationProgress::UNAVAILABLE;
          authorized = true;
          break;
        }
        if (authorized)
          continue;
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      case VulkanRuntimeShutdownWaitStatus::OWNER_ADMISSION_CLOSED:
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
    }
  }
}

void VulkanRuntimeGenerationController::ConsumeDeferredShutdownRequest() noexcept
{
  if (!m_shutdownAfterCommit)
    return;

  m_shutdownAfterCommit = false;
  m_executionAuthority->ClearActive(m_activeExecutionRecord);
  m_state.RequestShutdown();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::BuildAndPublishInitial(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (m_state.CurrentState() == VulkanRuntimeGenerationState::State::NO_RUNTIME &&
      !m_state.BeginInitialRealization())
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  if (m_state.CurrentState() != VulkanRuntimeGenerationState::State::REALIZING)
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  auto result = m_host.BuildCandidate(m_recipe, snapshot, nullptr);
  if (!result.Succeeded() || !result.bundle)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  auto candidate = ShareCandidate(std::move(result.bundle));
  if (!candidate)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  candidate->SetExecutionAuthority(m_executionAuthority);
  auto executionRecord = m_executionAuthority->CreateRecord(candidate);
  if (!executionRecord)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  const auto latest = m_host.AcquireSnapshot();
  if (m_state.ShutdownRequested())
  {
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }
  if (!latest || !latest->drawableGeneration.IsValid() ||
      !SnapshotMatchesRuntime(*latest, *candidate))
  {
    if (latest && latest->drawableGeneration.IsValid())
      m_state.CandidateBecameStale(latest->drawableGeneration.value);
    else
      m_state.Fail();
    return latest ? VulkanRuntimeGenerationProgress::WAITING
                  : VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  ActivationTransaction transaction;
  transaction.candidate = std::move(candidate);
  transaction.executionRecord = std::move(executionRecord);
  transaction.initial = true;
  transaction.drawableGeneration = snapshot.drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  m_activationTransaction.emplace(std::move(transaction));
  return ContinueActivationTransaction();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::BuildAndPublishReplacement()
    noexcept
{
  if (m_state.ShutdownRequested())
  {
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }
  const auto snapshot = m_host.AcquireSnapshot();
  if (!snapshot || !snapshot->drawableGeneration.IsValid())
    return VulkanRuntimeGenerationProgress::WAITING;
  if (snapshot->drawableGeneration.value != m_state.LatestRequestedGeneration())
  {
    m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (ReapRetainedPredecessor() ==
      VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
  if (m_retainedPredecessor)
    return VulkanRuntimeGenerationProgress::WAITING;

  auto result = m_host.BuildCandidate(m_recipe, *snapshot, m_active.get()); // One attempt/call.
  if (!result.Succeeded() || !result.bundle)
  {
    CLog::Log(LOGERROR,
              "VULKAN_GEOMETRY_REREALIZE state=BUILD_FAILED generation={} status={}",
              snapshot->drawableGeneration.value, static_cast<int>(result.status));
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  auto candidate = ShareCandidate(std::move(result.bundle));
  if (!candidate)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  candidate->SetExecutionAuthority(m_executionAuthority);
  auto executionRecord = m_executionAuthority->CreateRecord(candidate);
  if (!executionRecord)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  const auto latest = m_host.AcquireSnapshot();
  if (m_state.ShutdownRequested())
  {
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }
  if (!latest || !latest->drawableGeneration.IsValid() ||
      !SnapshotMatchesRuntime(*latest, *candidate))
  {
    if (latest && latest->drawableGeneration.IsValid())
      m_state.CandidateBecameStale(latest->drawableGeneration.value);
    else
      m_state.Fail();
    return latest ? VulkanRuntimeGenerationProgress::WAITING
                  : VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  ActivationTransaction transaction;
  transaction.candidate = std::move(candidate);
  transaction.executionRecord = std::move(executionRecord);
  transaction.drawableGeneration = snapshot->drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  m_activationTransaction.emplace(std::move(transaction));
  return ContinueActivationTransaction();
}

bool VulkanRuntimeGenerationController::CanStageBesideActive(
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  return !m_state.ShutdownRequested() &&
         m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE && m_active &&
         m_active->IsActive() && m_active->CanAcceptNewWork() && !m_retainedPredecessor &&
         NativeSnapshotMatchesRuntime(snapshot, *m_active) &&
         m_host.CanPrepareSuccessorWhileActive(*m_active, desired, snapshot);
}

void VulkanRuntimeGenerationController::RevokeStagedSuccessor() noexcept
{
  if (!m_stagedSuccessor || m_stagedSuccessor->stale)
    return;
  auto& staged = *m_stagedSuccessor;
  m_executionAuthority->ClearCandidate(staged.executionRecord);
  staged.executionPublished = false;
  staged.stale = true;
  if (staged.candidate && staged.candidate->State() != VulkanRuntimeState::QUIESCING &&
      staged.candidate->State() != VulkanRuntimeState::QUIESCENT)
    static_cast<void>(staged.candidate->BeginQuiesce());
}

bool VulkanRuntimeGenerationController::ProgressStagedSuccessorRetirement() noexcept
{
  if (!m_stagedSuccessor)
    return true;
  auto& staged = *m_stagedSuccessor;
  if (!staged.stale || !staged.candidate)
    return false;

  m_executionAuthority->ClearCandidate(staged.executionRecord);
  if (staged.executionRecord && staged.executionRecord->OutstandingLeases() != 0)
    return false;

  auto& candidate = *staged.candidate;
  if (candidate.State() != VulkanRuntimeState::QUIESCING &&
      candidate.State() != VulkanRuntimeState::QUIESCENT && !candidate.BeginQuiesce())
    return false;
  if (candidate.State() == VulkanRuntimeState::QUIESCING)
    static_cast<void>(candidate.ProgressQuiesce());
  if (!candidate.IsQuiescent())
    return false;

  const auto retirement = m_host.ProgressRetiredRuntimeResourcesWithStatus(candidate);
  if (retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED ||
      retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_UNAVAILABLE ||
      retirement == VulkanRuntimeRetiredResourcesProgress::PENDING)
    return false;
  if (retirement != VulkanRuntimeRetiredResourcesProgress::COMPLETE ||
      !m_host.RetiredRuntimeResourcesTerminal(candidate) ||
      !m_host.RetireSupersededRuntime(candidate))
    return false;

  m_stagedSuccessor.reset();
  return true;
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ProgressActiveRuntime(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (!m_active)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  if (m_stagedSuccessor && m_stagedSuccessor->stale)
  {
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::CURRENT;
  }

  if (SnapshotMatchesRuntime(snapshot, *m_active) &&
      RuntimeMatchesDesiredRecipe(*m_active, m_recipe))
  {
    m_stagedPreparationFailure.reset();
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  const auto canStage = [&]() noexcept { return CanStageBesideActive(m_recipe, snapshot); };
  if (m_stagedSuccessor)
  {
    auto& staged = *m_stagedSuccessor;
    const auto latest = m_host.AcquireSnapshot();
    const bool current = latest && latest->drawableGeneration.IsValid() && staged.candidate &&
                         !staged.stale &&
                         staged.recipeRevision == m_recipeRevision &&
                         staged.realizationKey && staged.candidate->RealizationKey() &&
                         *staged.realizationKey == *staged.candidate->RealizationKey() &&
                         SnapshotMatchesRuntime(*latest, *staged.candidate) &&
                         RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe) &&
                         staged.candidate->IsPreparedWithoutPresentation() &&
                         CanStageBesideActive(m_recipe, *latest);
    if (current)
    {
      const bool needsCandidateExecution = staged.candidate->RequiresCandidateVideoExecution();
      if (needsCandidateExecution)
      {
        staged.candidate->ProgressCandidateVideoExecution();
        if (staged.candidate->IsCandidateVideoExecutionReady() &&
            !staged.executionPublished && !staged.executionClosed)
        {
          m_executionAuthority->PublishCandidate(staged.executionRecord);
          staged.executionPublished = true;
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGINFO,
              "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} authority=AVAILABLE "
              "presentation=UNCHANGED",
              staged.candidate->OwnerInstanceIdentity().value, staged.candidate->Generation());
        }
        if (!staged.candidate->IsCandidateVideoExecutionReady())
          return VulkanRuntimeGenerationProgress::CURRENT;
      }

      const auto eligibility = m_host.PresentationEligibility(*staged.candidate);
      if (eligibility == VulkanRuntimePresentationEligibility::BLOCKED)
        return VulkanRuntimeGenerationProgress::CURRENT;
      if (eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE)
      {
        // Close candidate renderer admission before beginning the existing presentation
        // activation transaction. Leases already issued remain pinned to this same candidate;
        // they do not change which runtime is presentation ACTIVE.
        if (needsCandidateExecution)
        {
          m_executionAuthority->ClearCandidate(staged.executionRecord);
          staged.executionPublished = false;
          staged.executionClosed = true;
        }
        m_executionAuthority->ClearActive(m_activeExecutionRecord);
        if (!m_state.RequestReplacement() || !m_active->BeginQuiesce())
        {
          m_state.Fail();
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
        return VulkanRuntimeGenerationProgress::WAITING;
      }
      if (eligibility == VulkanRuntimePresentationEligibility::NOT_PREPARED)
      {
        RevokeStagedSuccessor();
        static_cast<void>(ProgressStagedSuccessorRetirement());
        m_stagedPreparationFailure =
            StagedPreparationFailureKey{m_active->RealizationKey(), m_recipeRevision};
        return VulkanRuntimeGenerationProgress::CURRENT;
      }
    }
    else
    {
      RevokeStagedSuccessor();
      if (!ProgressStagedSuccessorRetirement())
        return VulkanRuntimeGenerationProgress::CURRENT;
    }
  }

  if (canStage())
  {
    const StagedPreparationFailureKey failureKey{m_active->RealizationKey(), m_recipeRevision};
    if (m_stagedPreparationFailure && *m_stagedPreparationFailure == failureKey)
      return VulkanRuntimeGenerationProgress::CURRENT;

    auto result = m_host.BuildCandidate(m_recipe, snapshot, m_active.get());
    if (m_state.ShutdownRequested())
      return VulkanRuntimeGenerationProgress::WAITING;
    if (!result.Succeeded() || !result.bundle ||
        !result.bundle->IsPreparedWithoutPresentation())
    {
      m_stagedPreparationFailure = failureKey;
      CLog::Log(LOGERROR,
                "VULKAN_RUNTIME_STAGE status=PREPARATION_FAILED drawable_generation={} "
                "recipe_revision={} builder_status={}",
                snapshot.drawableGeneration.value, m_recipeRevision,
                static_cast<int>(result.status));
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    auto candidate = ShareCandidate(std::move(result.bundle));
    if (!candidate)
    {
      m_stagedPreparationFailure = failureKey;
      return VulkanRuntimeGenerationProgress::CURRENT;
    }
    candidate->SetExecutionAuthority(m_executionAuthority);
    auto executionRecord = m_executionAuthority->CreateRecord(candidate);
    if (!executionRecord)
    {
      m_stagedPreparationFailure = failureKey;
      return VulkanRuntimeGenerationProgress::CURRENT;
    }
    const auto latest = m_host.AcquireSnapshot();
    if (!latest || !latest->drawableGeneration.IsValid() ||
        !SnapshotMatchesRuntime(*latest, *candidate) ||
        !RuntimeMatchesDesiredRecipe(*candidate, m_recipe) ||
        !canStage())
      return VulkanRuntimeGenerationProgress::WAITING;

    StagedSuccessor staged;
    staged.realizationKey = candidate->RealizationKey();
    staged.recipeRevision = m_recipeRevision;
    staged.candidate = std::move(candidate);
    staged.executionRecord = std::move(executionRecord);
    m_stagedSuccessor.emplace(std::move(staged));
    m_stagedPreparationFailure.reset();

    // Preserve the existing same-call activation progression for candidates that need no
    // candidate-side video execution. A PQ video successor is different: its presentation
    // eligibility is intentionally deferred until this exact candidate has completed PQ output.
    if (!m_stagedSuccessor->candidate->RequiresCandidateVideoExecution())
    {
      const auto eligibility = m_host.PresentationEligibility(*m_stagedSuccessor->candidate);
      if (eligibility == VulkanRuntimePresentationEligibility::BLOCKED)
        return VulkanRuntimeGenerationProgress::CURRENT;
      if (eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE)
      {
        m_executionAuthority->ClearActive(m_activeExecutionRecord);
        if (!m_state.RequestReplacement() || !m_active->BeginQuiesce())
        {
          RevokeStagedSuccessor();
          m_state.Fail();
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
        return VulkanRuntimeGenerationProgress::WAITING;
      }

      RevokeStagedSuccessor();
      static_cast<void>(ProgressStagedSuccessorRetirement());
      m_stagedPreparationFailure = failureKey;
    }
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  m_stagedPreparationFailure.reset();
  if (m_stagedSuccessor)
  {
    RevokeStagedSuccessor();
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::CURRENT;
  }
  const auto observation = m_active->RealizationKey() &&
                                   m_active->RealizationKey()->drawable ==
                                       snapshot.drawableGeneration
                               ? (m_state.RequestReplacement()
                                      ? VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED
                                      : VulkanRuntimeGenerationState::Observation::REJECTED)
                               : m_state.Observe(snapshot.drawableGeneration.value);
  m_executionAuthority->ClearActive(m_activeExecutionRecord);
  if (observation != VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED ||
      !m_active->BeginQuiesce())
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  CLog::Log(LOGINFO, "VULKAN_GEOMETRY_REREALIZE state=QUIESCING from={} to={}",
            m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration());
  return VulkanRuntimeGenerationProgress::WAITING;
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::PromoteStagedSuccessor(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (!m_stagedSuccessor || !m_stagedSuccessor->candidate || !m_active ||
      m_state.CurrentState() != VulkanRuntimeGenerationState::State::REALIZING)
    return VulkanRuntimeGenerationProgress::WAITING;

  auto& staged = *m_stagedSuccessor;
  const auto latest = m_host.AcquireSnapshot();
  if (!latest || !latest->drawableGeneration.IsValid())
    return VulkanRuntimeGenerationProgress::WAITING;
  if (staged.recipeRevision != m_recipeRevision || !staged.realizationKey ||
      !staged.candidate->RealizationKey() ||
      *staged.realizationKey != *staged.candidate->RealizationKey() ||
      !SnapshotMatchesRuntime(snapshot, *staged.candidate) ||
      !SnapshotMatchesRuntime(*latest, *staged.candidate) ||
      !RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe) ||
      !staged.candidate->IsPreparedWithoutPresentation() ||
      (staged.candidate->RequiresCandidateVideoExecution() &&
       (!staged.candidate->IsCandidateVideoExecutionReady() ||
        !staged.candidate->HasCompletedPqOutputForPresentation())))
  {
    RevokeStagedSuccessor();
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::WAITING;
    return BuildAndPublishReplacement();
  }

  if (m_host.PresentationEligibility(*staged.candidate) !=
      VulkanRuntimePresentationEligibility::ELIGIBLE)
    return VulkanRuntimeGenerationProgress::WAITING;

  ActivationTransaction transaction;
  transaction.candidate = std::move(staged.candidate);
  transaction.executionRecord = std::move(staged.executionRecord);
  transaction.drawableGeneration = latest->drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  m_stagedSuccessor.reset();
  m_activationTransaction.emplace(std::move(transaction));
  return ContinueActivationTransaction();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ContinueActivationTransaction()
    noexcept
{
  using Phase = ActivationTransactionPhase;
  if (!m_activationTransaction)
    return VulkanRuntimeGenerationProgress::WAITING;
  auto& transaction = *m_activationTransaction;
  if (transaction.phase == Phase::CANCELLED)
  {
    if (transaction.cancelledLeaseRetirementRequired)
    {
      if (m_stagedSuccessor)
      {
        if (!m_stagedSuccessor->stale)
          RevokeStagedSuccessor();
        if (!ProgressStagedSuccessorRetirement())
          return VulkanRuntimeGenerationProgress::WAITING;
      }
      RetainCancelledCandidateForLeaseRetirement(transaction);
      m_activationTransaction.reset();
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    m_activationTransaction.reset();
    return m_state.ShutdownRequested() ? VulkanRuntimeGenerationProgress::WAITING
                                       : VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  if (transaction.phase == Phase::IRREVERSIBLE_FAILED)
  {
    if (!m_state.ShutdownRequested())
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    if (transaction.hostTicket)
    {
      m_host.CancelHostActivation(*transaction.hostTicket);
      transaction.hostTicket.reset();
    }
    if (transaction.runtimeTicket)
    {
      m_state.CancelPublication(*transaction.runtimeTicket);
      transaction.runtimeTicket.reset();
    }
    if (transaction.correlation && transaction.outputReservation.IsValid())
    {
      m_host.CancelOutputActivationTransaction(transaction.outputPreparation,
                                                transaction.outputReservation);
      transaction.outputReservation = {};
    }
    if (transaction.candidate)
    {
      if (!transaction.candidate->IsQuiescent())
      {
        if (transaction.candidate->State() != VulkanRuntimeState::QUIESCING &&
            !transaction.candidate->BeginQuiesce())
          return VulkanRuntimeGenerationProgress::WAITING;
        if (transaction.candidate->State() == VulkanRuntimeState::QUIESCING)
          static_cast<void>(transaction.candidate->ProgressQuiesce());
        if (!transaction.candidate->IsQuiescent() &&
            !m_host.HasFinalShutdownAuthority(*transaction.candidate))
          return VulkanRuntimeGenerationProgress::WAITING;
      }

      const auto description = transaction.candidate->ProgressCandidateImageDescriptionRetirement();
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::PENDING ||
          description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED &&
          description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE)
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      if (!transaction.candidate->IsQuiescent())
      {
        if (!m_host.HasFinalShutdownAuthority(*transaction.candidate) ||
            !m_host.FinalizeRuntimeForFinalShutdown(*transaction.candidate))
          return VulkanRuntimeGenerationProgress::WAITING;
      }
    }
    if (transaction.candidatePublicationAttempted && transaction.candidate)
    {
      m_host.CancelCandidatePublication(*transaction.candidate);
      transaction.candidatePublicationAttempted = false;
    }
    if (transaction.candidate)
    {
      const auto retirement = transaction.candidate->ProgressFailedCandidateRetirement();
      if (retirement == VulkanRuntimeCandidateImageDescriptionRetirementStatus::PENDING ||
          retirement == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE ||
          retirement == VulkanRuntimeCandidateImageDescriptionRetirementStatus::RETIREMENT_FAILED)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (retirement ==
          VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (retirement == VulkanRuntimeCandidateImageDescriptionRetirementStatus::IDENTITY_MISMATCH ||
          retirement != VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE ||
          !transaction.candidate->IsFailedCandidateTerminal())
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    transaction.candidate.reset();
    if (transaction.outputPreparation.deferralBegun)
      m_host.FinishOutputActivationCancellation(transaction.outputPreparation);
    m_activationTransaction.reset();
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (m_state.ShutdownRequested() && transaction.phase != Phase::COMMITTING)
  {
    CancelActivationTransaction();
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }

  const auto snapshot = m_host.AcquireSnapshot();
  if (!snapshot || !snapshot->drawableGeneration.IsValid())
    return VulkanRuntimeGenerationProgress::WAITING;
  const auto snapshotKey = transaction.candidate
                               ? MakeVulkanRuntimeRealizationKey(
                                     *snapshot, RuntimePhysicalDevice(*transaction.candidate))
                               : std::nullopt;
  if (transaction.phase != Phase::COMMITTING &&
      (snapshot->drawableGeneration.value != transaction.drawableGeneration ||
       !transaction.realizationKey || !snapshotKey || *snapshotKey != *transaction.realizationKey))
  {
    const auto generation = snapshot->drawableGeneration.value;
    CancelActivationTransaction();
    m_state.CandidateBecameStale(generation);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (transaction.phase != Phase::COMMITTING &&
      (!SnapshotMatchesRuntime(*snapshot, *transaction.candidate) ||
       !RuntimeMatchesDesiredRecipe(*transaction.candidate, m_recipe)))
  {
    const auto generation = snapshot->drawableGeneration.value;
    CancelActivationTransaction();
    m_state.CandidateBecameStale(generation);
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  const auto presentationEligibility = m_host.PresentationEligibility(*transaction.candidate);
  if (presentationEligibility != VulkanRuntimePresentationEligibility::ELIGIBLE)
    return VulkanRuntimeGenerationProgress::WAITING;

  if (!transaction.initial && m_state.CurrentState() ==
                                  VulkanRuntimeGenerationState::State::ACTIVE)
  {
    m_executionAuthority->ClearActive(m_activeExecutionRecord);
    if (!m_active || !m_state.RequestReplacement() || !m_active->BeginQuiesce())
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (!transaction.initial && m_state.CurrentState() ==
                                  VulkanRuntimeGenerationState::State::QUIESCING)
  {
    if (!m_active || !m_active->ProgressQuiesce() || !m_active->IsQuiescent())
      return VulkanRuntimeGenerationProgress::WAITING;
    if (!m_state.MarkQuiescent())
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (!transaction.initial && m_state.CurrentState() !=
                                  VulkanRuntimeGenerationState::State::REALIZING)
    return VulkanRuntimeGenerationProgress::WAITING;

  if (!transaction.candidatePublicationReady)
  {
    transaction.candidatePublicationAttempted = true;
    const auto readiness = m_host.PrepareCandidatePublication(*transaction.candidate);
    if (readiness == CandidatePublicationReadiness::WAITING)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (readiness == CandidatePublicationReadiness::FAILED)
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    transaction.candidatePublicationReady = true;
    if (transaction.candidate->OutputTransitionProvenance())
      transaction.candidate->SetOutputOwnerBindingsPublished(true);
  }

  if (transaction.correlation && !transaction.outputReservation.IsValid())
  {
    const auto preparation = m_host.PrepareOutputActivation(
        *transaction.candidate, m_active.get(), transaction.outputPreparation,
        transaction.outputReservation);
    if (preparation == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (preparation != VulkanRuntimeGenerationHost::OutputActivationPreparation::READY ||
        !transaction.outputReservation.IsValid() ||
        transaction.outputReservation.correlation != *transaction.correlation)
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
  }
  else if (transaction.correlation)
  {
    // The output reservation is immutable for the remainder of this transaction.
    if (transaction.outputReservation.correlation != *transaction.correlation)
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
  }

  if (!transaction.hostTicket)
  {
    transaction.hostTicket = m_host.PrepareHostActivation(*transaction.candidate);
    if (!transaction.hostTicket)
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
  }
  if (!transaction.runtimeTicket)
  {
    transaction.runtimeTicket = transaction.initial
                                    ? m_state.PrepareInitialPublication(
                                          transaction.drawableGeneration)
                                    : m_state.PrepareReplacementPublication(
                                          transaction.drawableGeneration);
    if (!transaction.runtimeTicket)
    {
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
  }

  const auto participantsCurrent = [&]() noexcept {
    return transaction.hostTicket && transaction.runtimeTicket &&
           m_host.IsHostActivationCurrent(*transaction.hostTicket) &&
           m_state.IsPublicationTicketCurrent(*transaction.runtimeTicket);
  };
  if (!participantsCurrent())
  {
    if (transaction.phase == Phase::COMMITTING)
    {
      // A BUSY gate may return here on retry after presentation has already crossed its
      // irreversible boundary. It is no longer legal to cancel or resume the predecessor.
      transaction.phase = Phase::IRREVERSIBLE_FAILED;
      ConsumeDeferredShutdownRequest();
    }
    else
      CancelActivationTransaction();
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  if (!transaction.presentationCommitted)
  {
    const auto finalSnapshot = m_host.AcquireSnapshot();
    const auto finalKey = finalSnapshot && transaction.candidate
                              ? MakeVulkanRuntimeRealizationKey(
                                    *finalSnapshot,
                                    RuntimePhysicalDevice(*transaction.candidate))
                              : std::nullopt;
    if (!finalSnapshot || !finalKey || !transaction.realizationKey ||
        *finalKey != *transaction.realizationKey ||
        !SnapshotMatchesRuntime(*finalSnapshot, *transaction.candidate) ||
        !RuntimeMatchesDesiredRecipe(*transaction.candidate, m_recipe) ||
        !finalSnapshot->drawableGeneration.IsValid() ||
        finalSnapshot->drawableGeneration.value != transaction.drawableGeneration)
    {
      const auto generation = finalSnapshot && finalSnapshot->drawableGeneration.IsValid()
                                  ? finalSnapshot->drawableGeneration.value
                                  : 0;
      CancelActivationTransaction();
      if (generation != 0)
        m_state.CandidateBecameStale(generation);
      else
        m_state.Fail();
      return generation != 0 ? VulkanRuntimeGenerationProgress::WAITING
                             : VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }

    // Shape B tickets and candidate owners are now reserved and freshness has been
    // revalidated. From this point the transaction may only commit or fail closed.
    transaction.phase = Phase::COMMITTING;
    if (transaction.candidate->HasNativeGraph())
    {
      transaction.presentationCommitAttempted = true;
      const auto presentation = transaction.candidate->CommitPresentation(
          transaction.initial ? nullptr : m_active.get());
      if (!presentation.Succeeded())
      {
        if (presentation.irreversiblePresentationAttemptStarted)
        {
          transaction.phase = Phase::IRREVERSIBLE_FAILED;
          ConsumeDeferredShutdownRequest();
          m_state.Fail();
          CLog::Log(LOGERROR,
                    "VULKAN_RUNTIME_ROLLOVER state=FAIL_CLOSED generation={} "
                    "stage=presentation_commit status={} wayland_status={} "
                    "presentation_status={}",
                    transaction.drawableGeneration, static_cast<int>(presentation.status),
                    static_cast<int>(presentation.waylandTargetStatus),
                    static_cast<int>(presentation.presentationGraphStatus));
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
        CLog::Log(LOGERROR,
                  "VULKAN_RUNTIME_ROLLOVER state=FAIL_CLOSED generation={} "
                  "stage=presentation_commit status={} wayland_status={} "
                  "presentation_status={} irreversible=no",
                  transaction.drawableGeneration, static_cast<int>(presentation.status),
                  static_cast<int>(presentation.waylandTargetStatus),
                  static_cast<int>(presentation.presentationGraphStatus));
        transaction.phase = Phase::RESERVED;
        CancelActivationTransaction();
        m_state.Fail();
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      CLog::Log(LOGINFO,
                "VULKAN_RUNTIME_ROLLOVER state=PREPARED_TO_COMMITTED generation={} "
                "presentation_generation={} drawable_generation={} swapchain_generation={}",
                transaction.candidate->Generation(),
                transaction.realizationKey->presentation.value,
                transaction.realizationKey->drawable.value,
                transaction.candidate->SwapchainGeneration());
    }
    transaction.presentationCommitted = true;
  }

  CommitContext context{this, &transaction};
  KODI::VIDEO::OutputActivationCommitGateResult gate =
      KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED;
  if (transaction.correlation)
    gate = m_host.CommitOutputActivation(transaction.outputReservation,
                                          &VulkanRuntimeGenerationController::CommitHostAndRuntime,
                                          &context);
  else
  {
    if (!CommitHostAndRuntime(&context))
      gate = KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  }

  if (gate == KODI::VIDEO::OutputActivationCommitGateResult::BUSY)
  {
    // Presentation rollover may already be irreversible, but the output activation gate has not
    // invoked CommitHostAndRuntime. Keep the candidate and host/runtime publication staged, retry
    // only the output commit gate, and never resume or rebuild the predecessor.
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (gate != KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED ||
      transaction.phase != Phase::COMMITTING)
  {
    transaction.phase = Phase::IRREVERSIBLE_FAILED;
    ConsumeDeferredShutdownRequest();
    m_state.Fail();
    CLog::Log(LOGERROR,
              "VULKAN_RUNTIME_ROLLOVER state=FAIL_CLOSED generation={} "
              "stage=shape_b_publication gate={}",
              transaction.drawableGeneration, static_cast<int>(gate));
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  transaction.phase = Phase::COMMITTED;

  ActivationTransaction completed = std::move(transaction);
  m_activationTransaction.reset();
  VulkanRuntimeBundle* predecessor = m_retainedPredecessor.get();
  VulkanRuntimeBundle* candidate = m_active.get();
  m_host.OutputActivationCommitted(predecessor, *candidate, completed.outputReservation);
  if (ReapRetainedPredecessor() ==
      VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
  if (!RuntimeMatchesDesiredRecipe(*candidate, m_recipe))
  {
    m_executionAuthority->ClearActive(m_activeExecutionRecord);
    if (!m_active || !m_state.RequestReplacement() || !m_active->BeginQuiesce())
    {
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  return VulkanRuntimeGenerationProgress::CURRENT;
}

bool VulkanRuntimeGenerationController::CommitHostAndRuntime(void* context) noexcept
{
  auto* commit = static_cast<CommitContext*>(context);
  assert(commit && commit->controller && commit->transaction);
  if (!commit || !commit->controller || !commit->transaction)
    return false;
  auto& controller = *commit->controller;
  auto& transaction = *commit->transaction;
  assert(transaction.phase == ActivationTransactionPhase::COMMITTING &&
         transaction.presentationCommitted && transaction.hostTicket &&
         transaction.runtimeTicket && transaction.candidate);
  if (transaction.phase != ActivationTransactionPhase::COMMITTING ||
      !transaction.presentationCommitted || !transaction.hostTicket ||
      !transaction.runtimeTicket || !transaction.candidate ||
      !transaction.candidate->IsReady() ||
      !controller.m_host.IsHostActivationCurrent(*transaction.hostTicket) ||
      !controller.m_state.IsPublicationTicketCurrent(*transaction.runtimeTicket) ||
      transaction.hostTicket->candidate != transaction.candidate.get() ||
      (transaction.correlation &&
       transaction.candidate->OutputTransitionProvenance() != transaction.correlation) ||
      (!transaction.initial &&
       (!controller.m_active || !controller.m_active->IsQuiescent() ||
        controller.m_retainedPredecessor)))
    return false;

  controller.m_host.CommitHostActivation(*transaction.hostTicket);
  if (!transaction.initial)
  {
    controller.m_retainedPredecessor = std::move(controller.m_active);
    controller.m_retainedExecutionRecord = std::move(controller.m_activeExecutionRecord);
  }
  controller.m_active = std::move(transaction.candidate);
  controller.m_activeExecutionRecord = std::move(transaction.executionRecord);
  controller.m_state.CommitPublication(*transaction.runtimeTicket);
  controller.m_executionAuthority->PublishActiveAndClearCandidate(
      controller.m_activeExecutionRecord);
  controller.m_host.RuntimePublished(*controller.m_active);
  return true;
}

void VulkanRuntimeGenerationController::CancelActivationTransaction() noexcept
{
  if (!m_activationTransaction)
    return;
  auto& transaction = *m_activationTransaction;
  if (transaction.phase == ActivationTransactionPhase::COMMITTING ||
      transaction.phase == ActivationTransactionPhase::COMMITTED ||
      transaction.phase == ActivationTransactionPhase::IRREVERSIBLE_FAILED)
    return;

  transaction.phase = ActivationTransactionPhase::CANCELLED;
  if (transaction.runtimeTicket)
    m_state.CancelPublication(*transaction.runtimeTicket);
  if (transaction.hostTicket)
    m_host.CancelHostActivation(*transaction.hostTicket);
  if (transaction.correlation)
    m_host.CancelOutputActivationTransaction(transaction.outputPreparation,
                                             transaction.outputReservation);
  if (transaction.candidatePublicationAttempted && transaction.candidate)
    m_host.CancelCandidatePublication(*transaction.candidate);
  m_executionAuthority->ClearCandidate(transaction.executionRecord);
  transaction.cancelledLeaseRetirementRequired =
      transaction.executionRecord && transaction.executionRecord->OutstandingLeases() != 0;
  if (transaction.cancelledLeaseRetirementRequired && m_stagedSuccessor)
  {
    // Normally the activation transaction owns the former staged candidate, so another staged
    // owner cannot coexist here. If it does, stop admission to it and let the cancelled
    // transaction retire it before taking ownership of this candidate.
    RevokeStagedSuccessor();
  }
  else if (transaction.cancelledLeaseRetirementRequired)
  {
    RetainCancelledCandidateForLeaseRetirement(transaction);
    transaction.cancelledLeaseRetirementRequired = false;
  }
  else
  {
    assert(!transaction.executionRecord || transaction.executionRecord->OutstandingLeases() == 0);
    transaction.candidate.reset();
    transaction.executionRecord.reset();
  }
  if (transaction.outputPreparation.deferralBegun)
    m_host.FinishOutputActivationCancellation(transaction.outputPreparation);
  if (!transaction.cancelledLeaseRetirementRequired)
    m_activationTransaction.reset();
}

void VulkanRuntimeGenerationController::RetainCancelledCandidateForLeaseRetirement(
    ActivationTransaction& transaction) noexcept
{
  assert(transaction.cancelledLeaseRetirementRequired);
  assert(!m_stagedSuccessor);
  if (!transaction.cancelledLeaseRetirementRequired || m_stagedSuccessor ||
      !transaction.candidate || !transaction.executionRecord)
    return;

  StagedSuccessor retirement;
  retirement.candidate = std::move(transaction.candidate);
  retirement.executionRecord = std::move(transaction.executionRecord);
  retirement.realizationKey = retirement.candidate->RealizationKey();
  retirement.recipeRevision = m_recipeRevision;
  retirement.stale = true;
  retirement.executionClosed = true;
  m_stagedSuccessor.emplace(std::move(retirement));
}

VulkanRuntimeRetiredResourcesProgress
VulkanRuntimeGenerationController::ReapRetainedPredecessor() noexcept
{
  using Progress = VulkanRuntimeRetiredResourcesProgress;
  if (!m_retainedPredecessor)
    return Progress::COMPLETE;
  if (m_retainedExecutionRecord && m_retainedExecutionRecord->OutstandingLeases() != 0)
    return Progress::PENDING;

  const auto progress =
      m_host.ProgressRetiredRuntimeResourcesWithStatus(*m_retainedPredecessor);
  if (progress != Progress::COMPLETE)
    return progress;
  if (!m_host.RetiredRuntimeResourcesTerminal(*m_retainedPredecessor))
    return Progress::PENDING;
  if (!m_host.RetireSupersededRuntime(*m_retainedPredecessor))
    return Progress::PENDING;

  m_retainedExecutionRecord.reset();
  m_retainedPredecessor.reset();
  return Progress::COMPLETE;
}

bool VulkanRuntimeGenerationController::RetireActive() noexcept
{
  if (!m_active ||
      (!m_active->IsQuiescent() &&
       !(m_state.ShutdownRequested() && m_active->IsFinalShutdownTerminal())) ||
      (m_activeExecutionRecord && m_activeExecutionRecord->OutstandingLeases() != 0) ||
      !m_host.Retire(*m_active))
    return false;
  m_executionAuthority->ClearActive(m_activeExecutionRecord);
  m_host.Detach(*m_active);
  m_active.reset();
  m_activeExecutionRecord.reset();
  return true;
}
} // namespace KODI::RENDERING::VULKAN
