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
  // A transition correlation identifies output-coordinator work, not the physical Vulkan
  // realization. An adopted physical baseline has no transition provenance; correlating its
  // first UNCHANGED output acknowledgement must not force a replacement runtime. Once a runtime
  // owns a correlated output transition, however, its candidate-scoped output resources remain
  // bound to that exact provenance and a later transition must realize a successor.
  if (runtime.OutputTransitionProvenance() &&
      runtime.OutputTransitionProvenance() != recipe.outputTransitionCorrelation)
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

void ClearActiveExecutionWithDiagnostic(
    const std::shared_ptr<VulkanRuntimeExecutionAuthority>& authority,
    const VulkanRuntimeExecutionAuthority::RecordHandle& expected,
    const char* reason) noexcept
{
  if (!authority)
    return;

  const auto before = authority->ObserveExecution();
  authority->ClearActive(expected);
  const auto after = authority->ObserveExecution();
  if (!before.active.published || after.active.published)
    return;

  CLog::Log(LOGINFO,
            "VULKAN-RUNTIME-EXECUTION-AUTHORITY operation=CLEAR_ACTIVE reason={} "
            "owner={} runtimeGeneration={} authorityGeneration={} executionContextGeneration={} "
            "outstandingLeases={} candidatePublished={} candidateOwner={} candidateRuntimeGeneration={}",
            reason, before.active.owner.value, before.active.runtimeGeneration,
            before.active.authorityGeneration,
            expected ? expected->ExecutionContext().contextGeneration : 0,
            expected ? expected->OutstandingLeases() : 0, after.candidate.published,
            after.candidate.owner.value, after.candidate.runtimeGeneration);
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
    if (m_currentRuntime && !m_currentRuntime->IsQuiescent())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                "reason=ACTIVE_RUNTIME_NOT_QUIESCENT state={} activeRuntimeGeneration={}",
                GenerationStateName(state), m_currentRuntime->Generation());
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
  ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                     "REQUEST_SHUTDOWN");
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
    if (m_currentRuntime)
    {
      if (m_currentRuntime->IsActive() || m_currentRuntime->State() == VulkanRuntimeState::READY)
      {
        ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                           "SHUTDOWN_PROGRESS");
        if (!m_currentRuntime->BeginQuiesce())
        {
          m_state.Fail();
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
      }
      if (m_currentRuntime->State() == VulkanRuntimeState::QUIESCING)
        static_cast<void>(m_currentRuntime->ProgressQuiesce());
      if (m_stagedSuccessor && !ProgressStagedSuccessorRetirement())
        return VulkanRuntimeGenerationProgress::WAITING;
      if (!m_currentRuntime->IsQuiescent() && !m_host.HasFinalShutdownAuthority(*m_currentRuntime))
        return VulkanRuntimeGenerationProgress::WAITING;

      const auto description = m_currentRuntime->ProgressCandidateImageDescriptionRetirement();
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::PENDING ||
          description == VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED &&
          description != VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE)
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      if (!m_currentRuntime->IsQuiescent())
      {
        if (!m_host.HasFinalShutdownAuthority(*m_currentRuntime) ||
            !m_host.FinalizeRuntimeForFinalShutdown(*m_currentRuntime))
          return VulkanRuntimeGenerationProgress::WAITING;
      }
      if (!m_currentRuntime->IsFinalShutdownTerminal() &&
          !m_currentRuntime->IsCandidateImageDescriptionRetirementTerminal())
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

    if (m_currentRuntime)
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
      if (!m_currentRuntime || !m_currentRuntime->ProgressQuiesce() || !m_currentRuntime->IsQuiescent())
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

      // A staged successor reaches predecessor quiescence only after its candidate-local
      // publication is READY and its presentation prerequisites have been revalidated. Promote
      // that exact staged generation now; do not leave advancement dependent on another render
      // admission after the predecessor has closed execution authority.
      if (m_currentRuntime && m_stagedSuccessor && m_stagedSuccessor->candidate &&
          m_stagedSuccessor->candidatePublicationReady)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN_RUNTIME_STAGE state=PROMOTE_PREPARED_STAGED_SUCCESSOR "
            "drawable_generation={} recipe_revision={}",
            snapshot->drawableGeneration.value,
            m_recipeRevision);

        return PromoteStagedSuccessor(*snapshot);
      }

      return VulkanRuntimeGenerationProgress::WAITING;
    }
    case State::REALIZING:
      if (m_state.LatestRequestedGeneration() != snapshot->drawableGeneration.value)
        m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
      if (m_currentRuntime && m_stagedSuccessor)
        return PromoteStagedSuccessor(*snapshot);
      return m_currentRuntime ? BuildAndPublishReplacement() : BuildAndPublishInitial(*snapshot);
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
  snapshot.emplace_back(reinterpret_cast<uintptr_t>(m_currentRuntime.get()));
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

  addRuntime(m_currentRuntime.get());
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
    addFoundation(m_currentRuntime.get());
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
  ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                     "DEFERRED_SHUTDOWN");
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

  auto result = m_host.BuildCandidate(m_recipe, *snapshot, m_currentRuntime.get()); // One attempt/call.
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

bool VulkanRuntimeGenerationController::HostCanStageBesideActive(
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  return !m_state.ShutdownRequested() &&
         m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE && m_currentRuntime &&
         m_currentRuntime->IsActive() && m_currentRuntime->CanAcceptNewWork() &&
         NativeSnapshotMatchesRuntime(snapshot, *m_currentRuntime) &&
         m_host.CanPrepareSuccessorWhileActive(*m_currentRuntime, desired, snapshot);
}

void VulkanRuntimeGenerationController::RevokeStagedSuccessor() noexcept
{
  if (!m_stagedSuccessor || m_stagedSuccessor->stale)
    return;
  auto& staged = *m_stagedSuccessor;
  if (staged.candidatePublicationAttempted && staged.candidate)
  {
    m_host.CancelCandidatePublication(*staged.candidate);
    staged.candidatePublicationAttempted = false;
    staged.candidatePublicationReady = false;
    staged.candidate->SetOutputOwnerBindingsPublished(false);
  }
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
  if (!m_currentRuntime)
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  if (m_stagedSuccessor && m_stagedSuccessor->stale)
  {
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::CURRENT;
  }

  if (SnapshotMatchesRuntime(snapshot, *m_currentRuntime) &&
      RuntimeMatchesDesiredRecipe(*m_currentRuntime, m_recipe))
  {
    m_stagedPreparationFailure.reset();
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  const auto hostCanStage = [&]() noexcept {
    return HostCanStageBesideActive(m_recipe, snapshot);
  };
  const auto canStage = [&]() noexcept {
    return !m_retainedPredecessor && hostCanStage();
  };
  const auto prepareCandidatePublication =
      [this](const std::shared_ptr<VulkanRuntimeBundle>& candidate, bool& attempted,
             bool& ready) noexcept {
        if (ready)
          return CandidatePublicationReadiness::READY;

        attempted = true;
        const auto result = m_host.PrepareCandidatePublication(*candidate);
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "R1-ACTIVATION-CANDIDATE-PUBLICATION readiness={} correlation={} candidateOwner={} "
            "beforeQuiescence=true",
            static_cast<int>(result),
            candidate->OutputTransitionProvenance().has_value(),
            candidate->OwnerInstanceIdentity().value);
        if (result == CandidatePublicationReadiness::READY)
        {
          ready = true;
          if (candidate->OutputTransitionProvenance())
            candidate->SetOutputOwnerBindingsPublished(true);
        }
        return result;
      };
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
                         HostCanStageBesideActive(m_recipe, *latest);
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

      // The existing retained predecessor still occupies the physical-retirement slot. Keep
      // both the active route and this exact staged successor intact until normal retirement
      // frees that slot; never turn temporary topology pressure into active-runtime quiescence.
      if (m_retainedPredecessor)
        return VulkanRuntimeGenerationProgress::CURRENT;

      const auto eligibility = m_host.PresentationEligibility(*staged.candidate);
      if (eligibility == VulkanRuntimePresentationEligibility::BLOCKED)
        return VulkanRuntimeGenerationProgress::CURRENT;
      if (eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE)
      {
        const auto publication = prepareCandidatePublication(
            staged.candidate, staged.candidatePublicationAttempted,
            staged.candidatePublicationReady);
        if (publication == CandidatePublicationReadiness::WAITING)
          return VulkanRuntimeGenerationProgress::WAITING;
        if (publication == CandidatePublicationReadiness::FAILED)
        {
          m_stagedPreparationFailure =
              StagedPreparationFailureKey{m_currentRuntime->RealizationKey(), m_recipeRevision};
          RevokeStagedSuccessor();
          if (!ProgressStagedSuccessorRetirement())
            return VulkanRuntimeGenerationProgress::WAITING;
          return VulkanRuntimeGenerationProgress::CURRENT;
        }

        // Close candidate renderer admission before beginning the existing presentation
        // activation transaction. Leases already issued remain pinned to this same candidate;
        // they do not change which runtime is presentation ACTIVE.
        // Keep the exact staged route published while the predecessor drains and the
        // activation transaction advances. CommitHostAndRuntime atomically promotes this
        // record to ACTIVE; clearing it here would leave neither route available.
        if (!staged.executionPublished)
        {
          m_executionAuthority->PublishCandidate(staged.executionRecord);
          staged.executionPublished = true;
        }
        ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                           "CANDIDATE_READY_FOR_ACTIVATION");
        if (!m_state.RequestReplacement() || !m_currentRuntime->BeginQuiesce())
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
            StagedPreparationFailureKey{m_currentRuntime->RealizationKey(), m_recipeRevision};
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

  // Host capability and controller topology are separate facts. If the current native
  // realization is still exact and the host can prepare the semantic/environment successor,
  // an unrelated retained predecessor only delays staging; it does not make the active route
  // stale or justify quiescing it. Progress() retries after ReapRetainedPredecessor().
  if (m_retainedPredecessor && hostCanStage())
    return VulkanRuntimeGenerationProgress::CURRENT;

  if (canStage())
  {
    const StagedPreparationFailureKey failureKey{m_currentRuntime->RealizationKey(), m_recipeRevision};
    if (m_stagedPreparationFailure && *m_stagedPreparationFailure == failureKey)
      return VulkanRuntimeGenerationProgress::CURRENT;

    const auto buildReadiness =
        m_host.EvaluateCandidateBuildReadiness(*m_currentRuntime, m_recipe, snapshot);

    if (buildReadiness == CandidateBuildReadiness::WAITING)
      return VulkanRuntimeGenerationProgress::CURRENT;

    if (buildReadiness == CandidateBuildReadiness::FAILED)
    {
      m_stagedPreparationFailure = failureKey;
      CLog::Log(LOGERROR,
                "VULKAN_RUNTIME_STAGE status=BUILD_PREREQUISITE_FAILED "
                "drawable_generation={} recipe_revision={}",
                snapshot.drawableGeneration.value, m_recipeRevision);
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    auto result = m_host.BuildCandidate(m_recipe, snapshot, m_currentRuntime.get());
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
        const auto publication = prepareCandidatePublication(
            m_stagedSuccessor->candidate,
            m_stagedSuccessor->candidatePublicationAttempted,
            m_stagedSuccessor->candidatePublicationReady);
        if (publication == CandidatePublicationReadiness::WAITING)
          return VulkanRuntimeGenerationProgress::WAITING;
        if (publication == CandidatePublicationReadiness::FAILED)
        {
          m_stagedPreparationFailure = failureKey;
          RevokeStagedSuccessor();
          if (!ProgressStagedSuccessorRetirement())
            return VulkanRuntimeGenerationProgress::WAITING;
          return VulkanRuntimeGenerationProgress::CURRENT;
        }

        if (!m_stagedSuccessor->executionPublished)
        {
          m_executionAuthority->PublishCandidate(m_stagedSuccessor->executionRecord);
          m_stagedSuccessor->executionPublished = true;
        }
        ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                           "SUCCESSOR_ELIGIBLE_FOR_ACTIVATION");
        if (!m_state.RequestReplacement() || !m_currentRuntime->BeginQuiesce())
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
  const auto observation = m_currentRuntime->RealizationKey() &&
                                   m_currentRuntime->RealizationKey()->drawable ==
                                       snapshot.drawableGeneration
                               ? (m_state.RequestReplacement()
                                      ? VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED
                                      : VulkanRuntimeGenerationState::Observation::REJECTED)
                               : m_state.Observe(snapshot.drawableGeneration.value);
  ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                     "ACTIVE_REALIZATION_MISMATCH");
  if (observation != VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED ||
      !m_currentRuntime->BeginQuiesce())
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  if (NativeSnapshotMatchesRuntime(snapshot, *m_currentRuntime))
  {
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_REPLACEMENT state=QUIESCING reason=NON_STAGEABLE_SEMANTIC_CHANGE "
              "generation={}",
              m_currentRuntime->Generation());
  }
  else
  {
    CLog::Log(LOGINFO, "VULKAN_GEOMETRY_REREALIZE state=QUIESCING from={} to={}",
              m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration());
  }
  return VulkanRuntimeGenerationProgress::WAITING;
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::PromoteStagedSuccessor(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (!m_stagedSuccessor || !m_stagedSuccessor->candidate || !m_currentRuntime ||
      m_state.CurrentState() != VulkanRuntimeGenerationState::State::REALIZING)
    return VulkanRuntimeGenerationProgress::WAITING;

  auto& staged = *m_stagedSuccessor;
  const auto latest = m_host.AcquireSnapshot();
  if (!latest || !latest->drawableGeneration.IsValid())
    return VulkanRuntimeGenerationProgress::WAITING;
  const bool recipeRevisionCurrent =
      staged.recipeRevision == m_recipeRevision;
  const bool stagedKeyPresent =
      staged.realizationKey.has_value();
  const bool candidateKeyPresent =
      staged.candidate->RealizationKey().has_value();
  const bool realizationKeyMatch =
      stagedKeyPresent && candidateKeyPresent &&
      *staged.realizationKey == *staged.candidate->RealizationKey();
  const bool suppliedSnapshotMatch =
      SnapshotMatchesRuntime(snapshot, *staged.candidate);
  const bool latestSnapshotMatch =
      SnapshotMatchesRuntime(*latest, *staged.candidate);
  const bool desiredRecipeMatch =
      RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe);
  const bool preparedWithoutPresentation =
      staged.candidate->IsPreparedWithoutPresentation();
  const bool requiresCandidateExecution =
      staged.candidate->RequiresCandidateVideoExecution();
  const bool candidateExecutionReady =
      staged.candidate->IsCandidateVideoExecutionReady();
  const bool pqOutputReady =
      staged.candidate->HasCompletedPqOutputForPresentation();
  const bool candidateExecutionSatisfied =
      !requiresCandidateExecution ||
      (candidateExecutionReady && pqOutputReady);

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-PROMOTE-CHECK "
      "recipeRevisionCurrent={} stagedKeyPresent={} candidateKeyPresent={} "
      "realizationKeyMatch={} suppliedSnapshotMatch={} latestSnapshotMatch={} "
      "desiredRecipeMatch={} preparedWithoutPresentation={} "
      "requiresCandidateExecution={} candidateExecutionReady={} pqOutputReady={} "
      "candidateExecutionSatisfied={} state={}",
      recipeRevisionCurrent,
      stagedKeyPresent,
      candidateKeyPresent,
      realizationKeyMatch,
      suppliedSnapshotMatch,
      latestSnapshotMatch,
      desiredRecipeMatch,
      preparedWithoutPresentation,
      requiresCandidateExecution,
      candidateExecutionReady,
      pqOutputReady,
      candidateExecutionSatisfied,
      static_cast<int>(m_state.CurrentState()));

  if (!recipeRevisionCurrent || !stagedKeyPresent ||
      !candidateKeyPresent || !realizationKeyMatch ||
      !suppliedSnapshotMatch || !latestSnapshotMatch ||
      !desiredRecipeMatch || !preparedWithoutPresentation ||
      !candidateExecutionSatisfied)
  {
    RevokeStagedSuccessor();
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::WAITING;
    return BuildAndPublishReplacement();
  }

  const auto promotionEligibility =
      m_host.PresentationEligibility(*staged.candidate);

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-PROMOTE-ELIGIBILITY result={}",
      static_cast<int>(promotionEligibility));

  if (promotionEligibility != VulkanRuntimePresentationEligibility::ELIGIBLE)
    return VulkanRuntimeGenerationProgress::WAITING;

  ActivationTransaction transaction;
  transaction.candidate = std::move(staged.candidate);
  transaction.executionRecord = std::move(staged.executionRecord);
  transaction.drawableGeneration = latest->drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  transaction.candidatePublicationAttempted = staged.candidatePublicationAttempted;
  transaction.candidatePublicationReady = staged.candidatePublicationReady;
  m_stagedSuccessor.reset();
  m_activationTransaction.emplace(std::move(transaction));

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-PROMOTE-TX-CREATE correlation={} state={}",
      m_activationTransaction->correlation.has_value(),
      static_cast<int>(m_state.CurrentState()));

  return ContinueActivationTransaction();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ContinueActivationTransaction()
    noexcept
{
  using Phase = ActivationTransactionPhase;
  if (!m_activationTransaction)
    return VulkanRuntimeGenerationProgress::WAITING;
  auto& transaction = *m_activationTransaction;

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-ACTIVATION-TX phase={} initial={} "
      "candidatePublicationAttempted={} candidatePublicationReady={} "
      "correlation={} reservationValid={} state={}",
      static_cast<int>(transaction.phase),
      transaction.initial,
      transaction.candidatePublicationAttempted,
      transaction.candidatePublicationReady,
      transaction.correlation.has_value(),
      transaction.outputReservation.IsValid(),
      static_cast<int>(m_state.CurrentState()));
  if (transaction.phase == Phase::CANCELLED)
  {
    if (transaction.cancelledCandidateRetirementRequired)
    {
      if (m_stagedSuccessor)
      {
        if (!m_stagedSuccessor->stale)
          RevokeStagedSuccessor();
        if (!ProgressStagedSuccessorRetirement())
          return VulkanRuntimeGenerationProgress::WAITING;
      }
      RetainCancelledCandidateForRetirement(transaction);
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

  // Candidate-local owner registration is reversible preparation. Complete it while the
  // predecessor still admits work; a WAITING result must never strand the only runtime capable
  // of producing the missing evidence after quiescence has closed its admission.
  if (!transaction.candidatePublicationReady)
  {
    transaction.candidatePublicationAttempted = true;
    const auto readiness = m_host.PrepareCandidatePublication(*transaction.candidate);

    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "R1-ACTIVATION-CANDIDATE-PUBLICATION readiness={} "
        "correlation={} candidateOwner={} beforeQuiescence=true",
        static_cast<int>(readiness),
        transaction.correlation.has_value(),
        transaction.candidate->OwnerInstanceIdentity().value);

    if (readiness == CandidatePublicationReadiness::WAITING)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (readiness == CandidatePublicationReadiness::FAILED)
    {
      // Keep a drawable predecessor authoritative when a reversible candidate preparation is
      // rejected. Cancel only the candidate and its staged owner bindings.
      CancelActivationTransaction();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    transaction.candidatePublicationReady = true;
    if (transaction.candidate->OutputTransitionProvenance())
      transaction.candidate->SetOutputOwnerBindingsPublished(true);
  }

  if (!transaction.initial && m_state.CurrentState() ==
                                  VulkanRuntimeGenerationState::State::ACTIVE)
  {
    ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                       "REPLACEMENT_TRANSACTION_QUIESCE");
    if (!m_currentRuntime || !m_state.RequestReplacement() || !m_currentRuntime->BeginQuiesce())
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
    if (!m_currentRuntime || !m_currentRuntime->ProgressQuiesce() || !m_currentRuntime->IsQuiescent())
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

  if (transaction.correlation && !transaction.outputReservation.IsValid())
  {
    const auto preparation = m_host.PrepareOutputActivation(
        *transaction.candidate, m_currentRuntime.get(), transaction.outputPreparation,
        transaction.outputReservation);

    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "R1-ACTIVATION-OUTPUT-PREP result={} reservationValid={} "
        "correlationPresent={} correlationMatch={}",
        static_cast<int>(preparation),
        transaction.outputReservation.IsValid(),
        transaction.correlation.has_value(),
        transaction.correlation &&
            transaction.outputReservation.IsValid() &&
            transaction.outputReservation.correlation ==
                *transaction.correlation);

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
    // BUSY never invokes the callback, so the WSI boundary has not been attempted. A stale
    // reservation/ticket can still be canceled safely even though the output gate had already
    // placed the transaction in COMMITTING for a prior attempt.
    if (transaction.phase == Phase::COMMITTING)
      transaction.phase = Phase::RESERVED;
    CancelActivationTransaction();
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  if (!transaction.presentationCommitted && transaction.phase != Phase::COMMITTING)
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

    // Shape B and conductor reservations are current. The output commit gate must be acquired
    // before its callback crosses the irreversible WSI boundary.
    transaction.phase = Phase::COMMITTING;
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
    // BUSY is returned before invoking the callback, so WSI has not been committed. Keep the
    // candidate and conductor ticket staged and retry only the output commit gate.
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (gate != KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED ||
      transaction.phase != Phase::COMMITTING)
  {
    if (transaction.phase == Phase::IRREVERSIBLE_FAILED)
      ConsumeDeferredShutdownRequest();
    else
    {
      // A pre-callback STALE result, or a callback rejection before its irreversible WSI edge,
      // remains cancelable. Do not misclassify it as a physical handoff failure.
      if (transaction.phase == Phase::COMMITTING)
        transaction.phase = Phase::RESERVED;
      CancelActivationTransaction();
    }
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
  VulkanRuntimeBundle* candidate = m_currentRuntime.get();
  m_host.OutputActivationCommitted(predecessor, *candidate, completed.outputReservation,
                                   *completed.hostTicket);
  if (ReapRetainedPredecessor() ==
      VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
  // The just-committed candidate is now the coherent execution runtime even if a newer desired
  // recipe arrived during its immutable transaction. Leave it ACTIVE here; the next ordinary
  // Progress() evaluates that desired state and chooses the appropriate successor path.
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
         transaction.hostTicket &&
         transaction.runtimeTicket && transaction.candidate);
  if (transaction.phase != ActivationTransactionPhase::COMMITTING ||
      !transaction.hostTicket ||
      !transaction.runtimeTicket || !transaction.candidate ||
      !transaction.candidate->IsPreparedForActivation() ||
      !controller.m_host.IsHostActivationCurrent(*transaction.hostTicket) ||
      !controller.m_state.IsPublicationTicketCurrent(*transaction.runtimeTicket) ||
      transaction.hostTicket->candidate != transaction.candidate.get() ||
      (transaction.correlation &&
       transaction.candidate->OutputTransitionProvenance() != transaction.correlation) ||
      (!transaction.initial &&
       (!controller.m_currentRuntime || !controller.m_currentRuntime->IsQuiescent() ||
        controller.m_retainedPredecessor)))
    return false;

  // Validate and stamp the candidate-local resource-set identity before the first irreversible
  // WSI operation. No ordinary rejection remains after the physical edge.
  if (transaction.correlation &&
      !transaction.candidate->SetActiveOutputOwnerIdentity(
          transaction.outputReservation.coordinator.successorOwnerIdentity))
    return false;

  if (transaction.candidate->HasNativeGraph())
  {
    transaction.presentationCommitAttempted = true;
    const auto presentation = transaction.candidate->CommitPresentation(
        transaction.initial ? nullptr : controller.m_currentRuntime.get(),
        !transaction.initial && transaction.outputPreparation.previousSurfaceDestroyed);
    transaction.presentationCommitResult = presentation;
    if (!presentation.Succeeded())
    {
      CLog::Log(LOGERROR,
                "VULKAN_RUNTIME_ROLLOVER state=FAIL_CLOSED generation={} "
                "stage=presentation_commit status={} wayland_status={} "
                "presentation_status={} irreversible={}",
                transaction.drawableGeneration, static_cast<int>(presentation.status),
                static_cast<int>(presentation.waylandTargetStatus),
                static_cast<int>(presentation.presentationGraphStatus),
                presentation.irreversiblePresentationAttemptStarted);
      if (presentation.irreversiblePresentationAttemptStarted)
      {
        transaction.phase = ActivationTransactionPhase::IRREVERSIBLE_FAILED;
        controller.ConsumeDeferredShutdownRequest();
        controller.m_state.Fail();
      }
      return false;
    }
    transaction.presentationCommitted = true;
    CLog::Log(LOGINFO,
              "VULKAN_RUNTIME_ROLLOVER state=PREPARED_TO_COMMITTED generation={} "
              "presentation_generation={} drawable_generation={} swapchain_generation={}",
              transaction.candidate->Generation(),
              transaction.realizationKey ? transaction.realizationKey->presentation.value : 0,
              transaction.realizationKey ? transaction.realizationKey->drawable.value : 0,
              transaction.candidate->SwapchainGeneration());
  }
  else
    transaction.presentationCommitted = true;

  controller.m_host.CommitHostActivation(*transaction.hostTicket);
  if (!transaction.initial)
  {
    controller.m_retainedPredecessor = std::move(controller.m_currentRuntime);
    controller.m_retainedExecutionRecord = std::move(controller.m_activeExecutionRecord);
  }
  controller.m_currentRuntime = std::move(transaction.candidate);
  controller.m_activeExecutionRecord = std::move(transaction.executionRecord);
  controller.m_state.CommitPublication(*transaction.runtimeTicket);
  controller.m_executionAuthority->PublishActiveAndClearCandidate(
      controller.m_activeExecutionRecord);
  controller.m_host.RuntimePublished(*controller.m_currentRuntime);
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
  transaction.cancelledCandidateRetirementRequired =
      (transaction.executionRecord && transaction.executionRecord->OutstandingLeases() != 0) ||
      (transaction.candidate && !transaction.candidate->IsQuiescent());
  if (transaction.cancelledCandidateRetirementRequired && m_stagedSuccessor)
  {
    // Normally the activation transaction owns the former staged candidate, so another staged
    // owner cannot coexist here. If it does, stop admission to it and let the cancelled
    // transaction retire it before taking ownership of this candidate.
    RevokeStagedSuccessor();
  }
  else if (transaction.cancelledCandidateRetirementRequired)
  {
    RetainCancelledCandidateForRetirement(transaction);
    transaction.cancelledCandidateRetirementRequired = false;
  }
  else
  {
    assert(!transaction.executionRecord || transaction.executionRecord->OutstandingLeases() == 0);
    transaction.candidate.reset();
    transaction.executionRecord.reset();
  }
  if (transaction.outputPreparation.deferralBegun)
    m_host.FinishOutputActivationCancellation(transaction.outputPreparation);
  if (!transaction.cancelledCandidateRetirementRequired)
    m_activationTransaction.reset();
}

void VulkanRuntimeGenerationController::RetainCancelledCandidateForRetirement(
    ActivationTransaction& transaction) noexcept
{
  assert(transaction.cancelledCandidateRetirementRequired);
  assert(!m_stagedSuccessor);
  if (!transaction.cancelledCandidateRetirementRequired || m_stagedSuccessor ||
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
  // Runtime publication does not promote PresentationTargetAuthority. Keep the exact predecessor
  // bundle resolvable while its native target remains ACTIVE or RETIRING, before candidate-
  // description or output-resource retirement can release any of its physical backing.
  if (m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor))
    return Progress::PENDING;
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
  if (!m_currentRuntime ||
      (!m_currentRuntime->IsQuiescent() &&
       !(m_state.ShutdownRequested() && m_currentRuntime->IsFinalShutdownTerminal())) ||
      (m_activeExecutionRecord && m_activeExecutionRecord->OutstandingLeases() != 0) ||
      !m_host.Retire(*m_currentRuntime))
    return false;
  ClearActiveExecutionWithDiagnostic(m_executionAuthority, m_activeExecutionRecord,
                                     "ACTIVE_RUNTIME_RETIREMENT");
  m_host.Detach(*m_currentRuntime);
  m_currentRuntime.reset();
  m_activeExecutionRecord.reset();
  return true;
}
} // namespace KODI::RENDERING::VULKAN
