
#include "VulkanRuntimeGenerationController.h"

#include "VulkanColorOperations.h"

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"

#include <limits>
#include <map>

// Output-transition diagnostic probes (added during the Nov 2026 HDR<->SDR live-switch
// investigation, review item 5e). Each logs the first failing predicate on a path that
// otherwise fails silently, so one flight identifies the blocker. Compiled out by default;
// configure with -DKODI_OUTPUT_TRANSITION_DIAGNOSTICS to enable them for a diagnostic flight.
// Probes in this file:
//   TRANSITION-ACTIVATION-EXACT-PLAN-PROBE first failing check in
//     stagedPhysicalReplacementPlanCurrent():
//                                  preflight not complete / host plan not current, or which plan
//                                  identity (predecessor/candidate runtime or target use) differs
//                                  from the live runtimes. Found PREDECESSOR_TARGET_USE_ABSENT
//                                  behind the SDR->HDR ACTIVATION_PHYSICAL_PLAN_STALE stall.
#if defined(KODI_OUTPUT_TRANSITION_DIAGNOSTICS)
#define KODI_OUTPUT_TRANSITION_DIAG_LOG(...) CLog::Log(__VA_ARGS__)
#else
// Disabled form still type-checks the arguments (so the probes cannot rot) but never
// evaluates them.
#define KODI_OUTPUT_TRANSITION_DIAG_LOG(...) \
  do \
  { \
    if (false) \
      CLog::Log(__VA_ARGS__); \
  } while (false)
#endif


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

const char* RuntimeBundleStateName(VulkanRuntimeState state) noexcept
{
  switch (state)
  {
    case VulkanRuntimeState::UNINITIALIZED:
      return "UNINITIALIZED";
    case VulkanRuntimeState::PREPARING:
      return "PREPARING";
    case VulkanRuntimeState::READY:
      return "READY";
    case VulkanRuntimeState::ACTIVE:
      return "ACTIVE";
    case VulkanRuntimeState::QUIESCING:
      return "QUIESCING";
    case VulkanRuntimeState::QUIESCENT:
      return "QUIESCENT";
    case VulkanRuntimeState::RETIRING:
      return "RETIRING";
    case VulkanRuntimeState::TERMINAL:
      return "TERMINAL";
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
                                 const VulkanNativeRuntimeRecipe& recipe,
                                 std::optional<KODI::VIDEO::OutputTransitionCorrelation>
                                     candidateCorrelation = std::nullopt) noexcept
{
  // A transition correlation identifies output-coordinator work, not the physical Vulkan
  // realization. An adopted physical baseline has no transition provenance; correlating its
  // first UNCHANGED output acknowledgement must not force a replacement runtime. Once a runtime
  // owns a correlated output transition, however, its candidate-scoped output resources remain
  // bound to that exact provenance and a later transition must realize a successor.
  if (candidateCorrelation && recipe.outputTransitionCorrelation &&
      candidateCorrelation != recipe.outputTransitionCorrelation)
    return false;
  if (runtime.OutputTransitionProvenance())
  {
    const auto expectedCorrelation =
        recipe.outputTransitionCorrelation ? recipe.outputTransitionCorrelation
                                           : candidateCorrelation;
    if (runtime.OutputTransitionProvenance() != expectedCorrelation)
      return false;
  }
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

std::optional<VulkanRuntimeStagedOutputRequestObservation::SigtQualification>
QualifyGuiOnlyOutputCandidate(
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const VulkanRuntimeBundle& candidate) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using Qualification = VulkanRuntimeStagedOutputRequestObservation::SigtQualification;

  if (!request.IsValid() || request.participants != RuntimeOutputParticipants::GUI_ONLY ||
      !candidate.OwnerInstanceIdentity().IsValid() || candidate.Generation() == 0 ||
      !candidate.RealizationKey() || !candidate.OutputPolicy() ||
      !candidate.OutputEnvironment() ||
      !candidate.OutputEnvironment()->HasAuthoritativeGuiFacts() ||
      !candidate.OutputEnvironment()->range || !candidate.OutputEnvironment()->guiReferenceWhiteNits)
    return std::nullopt;

  const auto* const wayland = candidate.WaylandTarget();
  const auto& imageDescriptionOwner = candidate.CandidateImageDescription();
  const auto* const composition = candidate.CompositionGraph();
  const auto preparation = composition ? composition->ObserveLogicalPreparation() : std::nullopt;
  const auto& targetIdentity = candidate.OutputPresentationTargetIdentity();
  const auto targetGeneration = candidate.OutputPresentationTargetGeneration();
  if (!wayland || !composition || !preparation || !preparation->IsValid() ||
      !targetIdentity.IsValid() || targetGeneration == 0 ||
      targetIdentity.output.range != *candidate.OutputEnvironment()->range)
    return std::nullopt;

  const auto& realization = wayland->Realization();
  const OutputPolicyGenerationIdentity policyIdentity{candidate.OutputPolicy()->authorityIdentity,
                                                       candidate.OutputPolicy()->generation};
  bool surfaceQualified = false;
  bool imageDescriptionQualified = false;
  uint64_t imageDescriptionResourceGeneration = 0;
  std::optional<VideoOutputPreparationCandidateScope::NativeLinearSdrWitness> nativeLinearSdr;
  bool nativeLinearHdr{false};
  VulkanCompositionWorkingMode expectedWorkingMode{};
  if (request.domain == RuntimeOutputDomain::HDR)
  {
    const auto& pqContract = candidate.PqOutputContract();
    const auto& preparedRepresentation = wayland->PreparedPqPresentationRepresentation();
    if (candidate.OutputPolicy()->encoding != OutputSurfaceEncoding::PQ ||
        candidate.OutputPolicy()->outputPrimaries != OutputColorPrimaries::BT2020 ||
        targetIdentity.output.surfaceEncoding != OutputSurfaceEncoding::PQ ||
        targetIdentity.output.primaries != OutputColorPrimaries::BT2020 ||
        targetIdentity.output.transfer != OutputColorTransfer::PQ ||
        targetIdentity.output.targetEncoding != OutputEncoding::PQ_BT2020 || !pqContract ||
        !pqContract->IsValid() || pqContract->candidate != candidate.OwnerInstanceIdentity() ||
        !imageDescriptionOwner)
      return std::nullopt;

    surfaceQualified = preparedRepresentation && preparedRepresentation->IsValid() &&
                       realization.surfaceEncoding == OutputSurfaceEncoding::PQ &&
                       realization.primaries == OutputColorPrimaries::BT2020 &&
                       realization.transfer == OutputColorTransfer::PQ &&
                       realization.range == targetIdentity.output.range &&
                       realization.hdrPixelTransfer == pqContract->hdrPixelTransfer &&
                       realization.channelDepth ==
                           VulkanHdrOutputChannelDepth(pqContract->hdrPixelTransfer) &&
                       realization.format == VulkanHdrOutputFormat(pqContract->hdrPixelTransfer);
    const auto description = imageDescriptionOwner->GetSnapshot();
    imageDescriptionQualified =
        description.state ==
            KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState::READY &&
        description.preparedResourceGeneration != 0 && description.parameters &&
        description.identity.runtimeCandidate == candidate.OwnerInstanceIdentity() &&
        description.identity.runtimeGeneration == candidate.Generation() &&
        description.identity.outputPolicy == policyIdentity &&
        description.identity.surface == targetIdentity.surface &&
        description.identity.drawable == targetIdentity.drawable &&
        description.parameters->encoding == OutputSurfaceEncoding::PQ &&
        description.parameters->primaries == OutputColorPrimaries::BT2020 &&
        description.parameters->transfer == OutputColorTransfer::PQ &&
        description.parameters->range == targetIdentity.output.range &&
        description.parameters->staticMetadata.IsStructurallyValid() &&
        !description.parameters->linearSdrReferenceWhiteNits &&
        // The physical description must describe the candidate's own storage: native linear
        // FP16 attaches ext_linear BT.2020, packed storage attaches ST 2084.
        description.parameters->linearHdrBt2020 ==
            (pqContract->hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR) &&
        (!description.parameters->linearHdrBt2020 ||
         description.parameters->IsLinearHdrDescription());
    imageDescriptionResourceGeneration = description.preparedResourceGeneration;
    nativeLinearHdr = pqContract->hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR;
    expectedWorkingMode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  }
  else if (request.domain == RuntimeOutputDomain::SDR)
  {
    // SDR keeps its canonical I semantic. Linear SDR additionally owns a physical
    // description; correlate that resource separately from the semantic metadata binding.
    if (candidate.OutputPolicy()->encoding != OutputSurfaceEncoding::SDR ||
        candidate.OutputPolicy()->outputPrimaries != OutputColorPrimaries::BT709 ||
        targetIdentity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
        targetIdentity.output.primaries != OutputColorPrimaries::BT709 ||
        targetIdentity.output.transfer != OutputColorTransfer::SDR ||
        targetIdentity.output.targetEncoding != OutputEncoding::SDR_BT709 ||
        candidate.PqOutputContract())
      return std::nullopt;

    surfaceQualified = realization.surfaceEncoding == OutputSurfaceEncoding::SDR &&
                       realization.primaries == OutputColorPrimaries::BT709 &&
                       realization.transfer == OutputColorTransfer::SDR &&
                       realization.range == targetIdentity.output.range &&
                       realization.channelDepth != 0 && realization.format != VK_FORMAT_UNDEFINED;
    if (realization.IsLinearSdrStorage())
    {
      if (!imageDescriptionOwner ||
          !candidate.OutputTransform().MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT))
        return std::nullopt;
      const auto description = imageDescriptionOwner->GetSnapshot();
      using namespace KODI::WINDOWING::WAYLAND;
      imageDescriptionQualified =
          description.state == WaylandCandidateImageDescriptionState::READY &&
          description.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
          description.physicalCompletionCount == 0 &&
          description.preparedResourceGeneration != 0 && description.parameters &&
          description.parameters->IsLinearSdrDescription() &&
          description.identity.runtimeCandidate == candidate.OwnerInstanceIdentity() &&
          description.identity.runtimeGeneration == candidate.Generation() &&
          description.identity.outputPolicy == policyIdentity &&
          description.identity.surface == targetIdentity.surface &&
          description.identity.drawable == targetIdentity.drawable &&
          description.parameters->MatchesLinearSdrReferenceWhite(
              candidate.OutputTransform().sdrReferenceWhiteNits) &&
          candidate.OutputTransform().sdrReferenceWhiteNits ==
              *candidate.OutputEnvironment()->guiReferenceWhiteNits;
      if (imageDescriptionQualified)
        nativeLinearSdr = VideoOutputPreparationCandidateScope::NativeLinearSdrWitness{
            description.preparedResourceGeneration,
            *description.parameters->linearSdrReferenceWhiteNits,
            candidate.OutputTransform().sdrReferenceWhiteNits};
    }
    else
      imageDescriptionQualified = !imageDescriptionOwner &&
          candidate.OutputTransform().sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886;
    expectedWorkingMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  }
  else
    return std::nullopt;

  if (!surfaceQualified || !imageDescriptionQualified)
    return std::nullopt;

  const bool guiQualified =
      preparation->workingDomain.mode == expectedWorkingMode &&
      preparation->generation != 0 &&
      preparation->executionContext == composition->ExecutionContext() &&
      composition->WorkingDomain().IsValid() &&
      composition->WorkingDomain().mode == expectedWorkingMode &&
      composition->WorkingDomain().policy == policyIdentity &&
      candidate.OutputEnvironment()->range == targetIdentity.output.range;
  if (!guiQualified)
    return std::nullopt;

  Qualification result;
  result.requestGeneration = request.generation;
  result.presentationGeneration = PresentationTargetGeneration{targetGeneration};
  result.presentationIdentity = targetIdentity;
  result.imageDescriptionResourceGeneration = imageDescriptionResourceGeneration;
  result.nativeLinearSdr = nativeLinearSdr;
  result.nativeLinearHdr = nativeLinearHdr;
  const auto* gui = candidate.GuiGraph();
  result.guiTargetPoolGeneration = gui ? gui->Targets().PoolGeneration() : 0;
  result.executionContextGeneration =
      preparation->executionContext.contextGeneration;
  result.surfaceQualified = surfaceQualified;
  result.imageDescriptionQualified = imageDescriptionQualified;
  result.guiQualified = guiQualified;
  result.videoRenderTarget = Qualification::VideoRenderTargetRequirement::NOT_REQUIRED;
  return result.IsValidFor(request) ? std::optional{result} : std::nullopt;
}

bool IsExactArmedGuiOnlyOutputCandidate(
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    const VulkanRuntimeBundle& candidate) noexcept
{
  using namespace KODI::VIDEO;
  if (!scope.IsValid() || scope.request != request || !correlation.IsValid() ||
      candidate.OutputTransitionProvenance() != correlation ||
      candidate.OwnerInstanceIdentity() != scope.runtimeCandidateOwner ||
      candidate.Generation() != scope.runtimeGeneration ||
      candidate.OutputPresentationTargetGeneration() != scope.presentationGeneration.value ||
      candidate.OutputPresentationTargetIdentity() != scope.presentationIdentity ||
      !candidate.OutputPolicy() ||
      OutputPolicyGenerationIdentity{candidate.OutputPolicy()->authorityIdentity,
                                     candidate.OutputPolicy()->generation} != scope.outputPolicy ||
      !candidate.OutputEnvironment() ||
      candidate.OutputEnvironment()->Identity() != scope.outputEnvironment)
    return false;

  const auto qualification = QualifyGuiOnlyOutputCandidate(request, candidate);
  const auto* wayland = candidate.WaylandTarget();
  const auto* surfaceOwner = wayland ? wayland->SurfaceOwner() : nullptr;
  const auto* composition = candidate.CompositionGraph();
  const auto preparation = composition ? composition->ObserveLogicalPreparation() : std::nullopt;
  return qualification && qualification->IsValidFor(request) &&
         qualification->presentationGeneration == scope.presentationGeneration &&
         qualification->presentationIdentity == scope.presentationIdentity &&
         qualification->imageDescriptionResourceGeneration ==
             scope.imageDescriptionResourceGeneration &&
         qualification->nativeLinearSdr == scope.nativeLinearSdr &&
         qualification->nativeLinearHdr == scope.nativeLinearHdr &&
         qualification->guiTargetPoolGeneration == scope.guiResourceGeneration &&
         qualification->executionContextGeneration == scope.executionContextGeneration &&
         surfaceOwner && surfaceOwner->SurfaceGeneration() == scope.surfaceResourceGeneration &&
         preparation && preparation->extent.width == scope.outputWidth &&
         preparation->extent.height == scope.outputHeight;
}

void ClearActiveExecutionWithDiagnostic(
    VulkanRuntimeGenerationHost& host,
    const std::shared_ptr<VulkanRuntimeExecutionAuthority>& authority,
    const VulkanRuntimeExecutionAuthority::RecordHandle& expected,
    const char* reason) noexcept
{
  if (!authority)
    return;

  const auto before = authority->ObserveExecution();
  authority->ClearActive(expected, reason);
  const auto after = authority->ObserveExecution();
  if (!before.active.published || after.active.published || !expected ||
      before.active.owner != expected->OwnerIdentity() ||
      before.active.runtimeGeneration != expected->RuntimeGeneration())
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
  host.RuntimeExecutionWithdrawn(expected);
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

template<typename Function>
class ScopeExit
{
public:
  explicit ScopeExit(Function function) noexcept : m_function{std::move(function)} {}
  ~ScopeExit() { m_function(); }

private:
  Function m_function;
};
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
  assert(!m_stagedSuccessor || !m_stagedSuccessor->executionPredecessorRecord ||
         m_stagedSuccessor->executionPredecessorRecord->OutstandingLeases() == 0);
}

void VulkanRuntimeGenerationController::RefreshPendingEnvironmentTransitionObservation() noexcept
{
  const auto* const active = m_currentRuntime.get();
  const auto activeEnvironment = active ? active->OutputEnvironment() : std::nullopt;
  const auto activePolicy = active ? active->OutputPolicy() : std::nullopt;
  const auto activeRuntimeOutputRequest =
      active ? active->OutputTransform().runtimeOutputRequest : std::nullopt;
  const auto staged = m_stagedSuccessor && m_stagedSuccessor->candidate
                          ? m_stagedSuccessor->candidate.get()
                          : nullptr;
  uint64_t flags{};
  flags |= static_cast<uint64_t>(m_state.ShutdownRequested()) << 0U;
  flags |= static_cast<uint64_t>(m_activationTransaction.has_value()) << 1U;
  flags |= static_cast<uint64_t>(m_pendingFirstPresentationAuthority.has_value()) << 2U;
  flags |= static_cast<uint64_t>(m_stagedPreparationFailure.has_value()) << 3U;
  flags |= static_cast<uint64_t>(m_deferredSuccessorAdmission.has_value()) << 4U;
  flags |= static_cast<uint64_t>(m_stagedSuccessor.has_value()) << 5U;
  flags |= static_cast<uint64_t>(m_stagedSuccessor && m_stagedSuccessor->stale) << 6U;
  flags |= static_cast<uint64_t>(m_hasRecipe) << 7U;
  const std::array<uint64_t, 18> key{
      m_recipeRevision,
      static_cast<uint64_t>(m_state.CurrentState()),
      static_cast<uint64_t>(m_state.ShutdownRequested()),
      active ? active->OwnerInstanceIdentity().value : 0,
      active ? active->Generation() : 0,
      activeEnvironment ? activeEnvironment->Identity().displayGeneration : 0,
      activeEnvironment ? activeEnvironment->Identity().settingsGeneration : 0,
      active ? active->OutputPresentationTargetGeneration() : 0,
      active ? active->OutputPresentationTargetIdentity().surface.generation : 0,
      active ? active->OutputPresentationTargetIdentity().drawable.value : 0,
      activePolicy ? activePolicy->authorityIdentity : 0,
      activePolicy ? activePolicy->generation : 0,
      staged ? staged->OwnerInstanceIdentity().value : 0,
      staged ? staged->Generation() : 0,
      m_stagedSuccessor ? m_stagedSuccessor->recipeRevision : 0,
      static_cast<uint64_t>(m_stagedSuccessor && m_stagedSuccessor->stale),
      flags,
      m_recipe.runtimeOutputRequest ? m_recipe.runtimeOutputRequest->generation : 0};
  if (m_pendingEnvironmentTransitionStateKeyValid &&
      key == m_pendingEnvironmentTransitionStateKey)
    return;
  m_pendingEnvironmentTransitionStateKey = key;
  m_pendingEnvironmentTransitionStateKeyValid = true;

  std::optional<VulkanRuntimePendingEnvironmentTransitionObservation> observation;
  const auto& desiredRuntimeOutputRequest = m_recipe.runtimeOutputRequest;
  const bool sameRuntimeOutputRequest = desiredRuntimeOutputRequest &&
                                        activeRuntimeOutputRequest &&
                                        *desiredRuntimeOutputRequest ==
                                            *activeRuntimeOutputRequest;
  const bool exactSdrGuiToVideoGuiRequestSuccessor =
      desiredRuntimeOutputRequest && desiredRuntimeOutputRequest->IsValid() &&
      desiredRuntimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      desiredRuntimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      activeRuntimeOutputRequest && activeRuntimeOutputRequest->IsValid() &&
      activeRuntimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      activeRuntimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      activeRuntimeOutputRequest->generation < desiredRuntimeOutputRequest->generation &&
      m_recipe.videoRequest.has_value() && active && active->VideoGraph();
  const bool outputRequestStillNamesActiveRuntime =
      sameRuntimeOutputRequest || exactSdrGuiToVideoGuiRequestSuccessor;
  if (m_hasRecipe && active && active->IsActive() && activeEnvironment && activePolicy &&
      m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
      !m_state.ShutdownRequested() && !m_activationTransaction &&
      !m_pendingFirstPresentationAuthority && !m_stagedPreparationFailure &&
      !m_deferredSuccessorAdmission && !m_recipe.outputTransitionCorrelation &&
      (!m_recipe.videoOutputPreparationIntent || exactSdrGuiToVideoGuiRequestSuccessor) &&
      outputRequestStillNamesActiveRuntime &&
      activeEnvironment->Identity().IsValid() &&
      m_recipe.outputEnvironment.Identity().IsValid() &&
      activeEnvironment->Identity() != m_recipe.outputEnvironment.Identity() &&
      *activePolicy == m_recipe.outputPolicy &&
      activeRuntimeOutputRequest.has_value())
  {
    auto activeRecipe = m_recipe;
    activeRecipe.outputEnvironment = *activeEnvironment;
    const auto committedCorrelation =
        active->OutputTransitionProvenance() &&
                m_host.RuntimeRequiredByPresentationAuthority(*active)
            ? active->OutputTransitionProvenance()
            : std::nullopt;
    bool activeMatchesAcceptedRecipe =
        RuntimeMatchesDesiredRecipe(*active, activeRecipe, committedCorrelation);
    if (m_stagedSuccessor)
    {
      // A stale staged candidate has already lost execution/presentation eligibility and is
      // draining under its own retirement path. It must not prevent retaining a picture for the
      // newly accepted environment recipe while that owner cleanup completes. A non-stale staged
      // candidate, by contrast, must be the exact current recipe before this observation can be
      // used to defer admission.
      activeMatchesAcceptedRecipe = activeMatchesAcceptedRecipe && staged &&
          (m_stagedSuccessor->stale ||
           (m_stagedSuccessor->recipeRevision == m_recipeRevision &&
            RuntimeMatchesDesiredRecipe(*staged, m_recipe)));
    }
    const auto execution = m_executionAuthority->ObserveExecution();
    const bool activeExecutionCurrent =
        m_activeExecutionRecord && execution.active.published &&
        execution.active.owner == active->OwnerInstanceIdentity() &&
        execution.active.runtimeGeneration == active->Generation() &&
        m_activeExecutionRecord->OwnerIdentity() == active->OwnerInstanceIdentity() &&
        m_activeExecutionRecord->RuntimeGeneration() == active->Generation();
    if (activeMatchesAcceptedRecipe && activeExecutionCurrent)
    {
      observation = VulkanRuntimePendingEnvironmentTransitionObservation{
          m_recipe.outputEnvironment,
          m_recipe.outputPolicy,
          *m_recipe.runtimeOutputRequest,
          *activeRuntimeOutputRequest,
          active->OwnerInstanceIdentity(),
          active->Generation(),
          activeEnvironment->Identity(),
          KODI::VIDEO::PresentationTargetGeneration{
              active->OutputPresentationTargetGeneration()},
          active->OutputPresentationTargetIdentity(),
          m_recipeRevision};

      if (exactSdrGuiToVideoGuiRequestSuccessor)
      {
        const std::array<uint64_t, 11> diagnosticKey{
            active->OwnerInstanceIdentity().value,
            active->Generation(),
            activeEnvironment->Identity().displayGeneration,
            activeEnvironment->Identity().settingsGeneration,
            m_recipe.outputEnvironment.Identity().displayGeneration,
            m_recipe.outputEnvironment.Identity().settingsGeneration,
            activeRuntimeOutputRequest->generation,
            desiredRuntimeOutputRequest->generation,
            activePolicy->authorityIdentity,
            activePolicy->generation,
            active->OutputPresentationTargetGeneration()};
        if (!m_lastSdrVideoSuccessorDiagnosticKeyValid ||
            diagnosticKey != m_lastSdrVideoSuccessorDiagnosticKey)
        {
          m_lastSdrVideoSuccessorDiagnosticKey = diagnosticKey;
          m_lastSdrVideoSuccessorDiagnosticKeyValid = true;
          KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
              KODI::UTILS::VideoDiagnosticCategory::RUNTIME, LOGINFO,
              "VULKAN-RUNTIME-STAGING phase=SDR_GUI_TO_VIDEO_GUI_SUCCESSOR status=QUALIFIED "
              "activeOwner={} activeRuntime={} activeRequestGeneration={} activeDomain={} "
              "activeParticipants={} desiredRequestGeneration={} desiredDomain={} "
              "desiredParticipants={} activeEnvironment={}:{} desiredEnvironment={}:{} "
              "policy={}:{} targetGeneration={} stagedOwner={} stagedRuntime={} stagedStale={}",
              active->OwnerInstanceIdentity().value, active->Generation(),
              activeRuntimeOutputRequest->generation,
              static_cast<int>(activeRuntimeOutputRequest->domain),
              static_cast<int>(activeRuntimeOutputRequest->participants),
              desiredRuntimeOutputRequest->generation,
              static_cast<int>(desiredRuntimeOutputRequest->domain),
              static_cast<int>(desiredRuntimeOutputRequest->participants),
              activeEnvironment->Identity().displayGeneration,
              activeEnvironment->Identity().settingsGeneration,
              m_recipe.outputEnvironment.Identity().displayGeneration,
              m_recipe.outputEnvironment.Identity().settingsGeneration,
              activePolicy->authorityIdentity, activePolicy->generation,
              active->OutputPresentationTargetGeneration(),
              staged ? staged->OwnerInstanceIdentity().value : 0, staged ? staged->Generation() : 0,
              m_stagedSuccessor && m_stagedSuccessor->stale);
        }
      }
    }
  }

  std::scoped_lock lock{m_pendingEnvironmentTransitionMutex};
  m_pendingEnvironmentTransition = std::move(observation);
}

bool VulkanRuntimeGenerationController::SetRecipe(VulkanNativeRuntimeRecipe recipe) noexcept
{
  const auto closeWait = [this](KODI::UTILS::FlightEvent event) noexcept
  {
    if (!m_recipeWaitDiagnostic)
      return;
    auto facts = m_recipeWaitDiagnostic->facts;
    facts[11] = m_recipeWaitDiagnostic->repetitions;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT, event,
        m_recipeWaitDiagnostic->reason, 5, facts);
    m_recipeWaitDiagnostic.reset();
  };
  const auto recordWait = [this, &recipe, &closeWait](uint16_t reason) noexcept
  {
    const auto state = m_state.CurrentState();
    const auto* const staged = m_stagedSuccessor && m_stagedSuccessor->candidate
                                   ? m_stagedSuccessor->candidate.get()
                                   : nullptr;
    std::array<uint64_t, 12> facts{
        m_recipeRevision,
        recipe.runtimeOutputRequest ? recipe.runtimeOutputRequest->generation : 0,
        recipe.outputEnvironment.Identity().displayGeneration,
        recipe.outputEnvironment.Identity().settingsGeneration,
        static_cast<uint64_t>(state), m_currentRuntime ? m_currentRuntime->Generation() : 0,
        m_stagedSuccessor ? m_stagedSuccessor->recipeRevision : 0,
        staged ? staged->OwnerInstanceIdentity().value : 0,
        staged ? staged->Generation() : 0,
        staged ? static_cast<uint64_t>(staged->State()) : 0,
        staged ? static_cast<uint64_t>(staged->IsLocallyQuiescent()) : 0,
        1};
    if (m_recipeWaitDiagnostic && m_recipeWaitDiagnostic->reason == reason &&
        std::equal(facts.begin(), facts.begin() + 11,
                   m_recipeWaitDiagnostic->facts.begin()))
    {
      ++m_recipeWaitDiagnostic->repetitions;
      // Keep a bounded lower-bound checkpoint for a wait that is still open when
      // a flight ends abruptly. The start and close/checkpoint timestamps come
      // from the recorder's shared monotonic clock.
      constexpr uint64_t CHECKPOINT_INTERVAL = 1024;
      if (m_recipeWaitDiagnostic->repetitions % CHECKPOINT_INTERVAL != 0)
        return;
      closeWait(KODI::UTILS::FlightEvent::STATE);
      m_recipeWaitDiagnostic = RecipeWaitDiagnostic{reason, facts, CHECKPOINT_INTERVAL};
      return;
    }

    closeWait(KODI::UTILS::FlightEvent::COMPLETE);
    m_recipeWaitDiagnostic = RecipeWaitDiagnostic{reason, facts, 1};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
        KODI::UTILS::FlightEvent::DEFER, reason, 4, facts);
  };
  if (recipe.runtimeOutputRequest &&
      (!recipe.runtimeOutputRequest->IsValid() ||
       (recipe.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
        (recipe.outputPolicy.encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         recipe.outputPolicy.outputPrimaries != KODI::VIDEO::OutputColorPrimaries::BT2020)) ||
       (recipe.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
       (recipe.outputPolicy.encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
         recipe.outputPolicy.outputPrimaries != KODI::VIDEO::OutputColorPrimaries::BT709))))
  {
    recordWait(1);
    return false;
  }
  const auto preparationDomain =
      recipe.videoOutputPreparationIntent
          ? KODI::VIDEO::ExpectedVideoGuiDomainContract(
                recipe.videoOutputPreparationIntent->desiredEncoding,
                recipe.videoOutputPreparationIntent->desiredMode)
          : std::nullopt;
  if (recipe.videoOutputPreparationIntent &&
      (!recipe.videoOutputPreparationIntent->IsValid() || !recipe.videoRequest ||
       recipe.outputTransitionCorrelation ||
       !recipe.outputPolicy.IsValid() || !preparationDomain ||
       recipe.outputPolicy.encoding != preparationDomain->surfaceEncoding ||
       recipe.outputPolicy.outputPrimaries != preparationDomain->primaries ||
       recipe.videoOutputPreparationIntent->outputPolicyAuthorityIdentity !=
           recipe.outputPolicy.authorityIdentity ||
       recipe.videoOutputPreparationIntent->outputPolicyGeneration !=
           recipe.outputPolicy.generation))
  {
    recordWait(2);
    return false;
  }
  if (m_hasRecipe && m_recipe.videoOutputPreparationIntent &&
      recipe.videoOutputPreparationIntent)
  {
    const auto& previous = *m_recipe.videoOutputPreparationIntent;
    const auto& next = *recipe.videoOutputPreparationIntent;
    const bool sameStream = next.sourceIdentity.epoch == previous.sourceIdentity.epoch &&
                            next.sourceIdentity.timelineGeneration ==
                                previous.sourceIdentity.timelineGeneration;
    if (next.intentGeneration < previous.intentGeneration ||
        (next.intentGeneration == previous.intentGeneration &&
         (!sameStream || next.sourceIdentity.sequence < previous.sourceIdentity.sequence)) ||
        (sameStream && next.sourceIdentity.sequence < previous.sourceIdentity.sequence))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
          "reason=STALE_PREPARATION_INTENT previousIntent={} previousSource={}:{}:{} "
          "nextIntent={} nextSource={}:{}:{}",
          previous.intentGeneration, previous.sourceIdentity.epoch,
          previous.sourceIdentity.sequence, previous.sourceIdentity.timelineGeneration,
          next.intentGeneration, next.sourceIdentity.epoch, next.sourceIdentity.sequence,
          next.sourceIdentity.timelineGeneration);
      recordWait(3);
      return false;
    }
  }
  const auto state = m_state.CurrentState();
  if (m_state.ShutdownRequested())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                              "reason=SHUTDOWN_REQUESTED state={} activationTransactionPresent={}",
                              GenerationStateName(state), m_activationTransaction.has_value());
    recordWait(4);
    return false;
  }
  if (m_recipeRevision == std::numeric_limits<uint64_t>::max())
  {
    recordWait(5);
    return false;
  }
  if (m_activationTransaction)
  {
    const auto phase = m_activationTransaction->phase;
    if (phase != ActivationTransactionPhase::PREPARING &&
        phase != ActivationTransactionPhase::RESERVED &&
        phase != ActivationTransactionPhase::COMMITTING)
    {
      recordWait(6);
      return false;
    }
    const bool postCommit = phase == ActivationTransactionPhase::COMMITTING;
    bool refreshedUncorrelatedPqVideoGuiIntent{false};
    if (!postCommit && m_activationTransaction->candidate &&
        m_activationTransaction->videoOutputPreparationIntent &&
        recipe.videoOutputPreparationIntent)
    {
      auto& transaction = *m_activationTransaction;
      auto& candidate = *transaction.candidate;
      const auto& previous = *transaction.videoOutputPreparationIntent;
      const auto& next = *recipe.videoOutputPreparationIntent;
      const auto sameDescription = [&]() noexcept {
        return previous.outputImageDescription && next.outputImageDescription &&
               previous.outputImageDescription->encoding == next.outputImageDescription->encoding &&
               previous.outputImageDescription->primaries == next.outputImageDescription->primaries &&
               previous.outputImageDescription->transfer == next.outputImageDescription->transfer &&
               previous.outputImageDescription->range == next.outputImageDescription->range &&
               KODI::VIDEO::HasSameStaticHdrMetadata(
                   previous.outputImageDescription->staticMetadata,
                   next.outputImageDescription->staticMetadata);
      };
      const auto sameOutputState = [&]() noexcept {
        const auto& left = previous.desiredOutputState;
        const auto& right = next.desiredOutputState;
        return left.encoding == right.encoding && left.mode == right.mode &&
               left.renderTarget.mode == right.renderTarget.mode &&
               left.renderTarget.minimumLuminanceNits == right.renderTarget.minimumLuminanceNits &&
               left.renderTarget.peakLuminanceNits == right.renderTarget.peakLuminanceNits &&
               left.renderTarget.luminanceSource == right.renderTarget.luminanceSource &&
               left.outputSignal.decision == right.outputSignal.decision &&
               left.outputSignal.equivalence == right.outputSignal.equivalence &&
               KODI::VIDEO::HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                                     right.outputSignal.staticMetadata);
      };
      const auto sameProcessingContract = [&]() noexcept {
        if (previous.outputProcessingIntent.has_value() != next.outputProcessingIntent.has_value())
          return false;
        if (!previous.outputProcessingIntent)
          return true;
        const auto& left = *previous.outputProcessingIntent;
        const auto& right = *next.outputProcessingIntent;
        const auto& leftSource = left.sourceRequirement;
        const auto& rightSource = right.sourceRequirement;
        return left.applicationRequest == right.applicationRequest &&
               left.outputEnvironment == right.outputEnvironment &&
               left.outputRange == right.outputRange &&
               left.guiReferenceWhiteNits == right.guiReferenceWhiteNits &&
               left.guiReferenceWhiteProvenance == right.guiReferenceWhiteProvenance &&
               left.preparationIntentGeneration == previous.intentGeneration &&
               right.preparationIntentGeneration == next.intentGeneration &&
               leftSource.requirement == rightSource.requirement &&
               leftSource.rendererLifecycleGeneration == rightSource.rendererLifecycleGeneration &&
               leftSource.rendererExecutionGeneration == rightSource.rendererExecutionGeneration &&
               leftSource.rendererPolicyGeneration == rightSource.rendererPolicyGeneration &&
               leftSource.displayPolicyGeneration == rightSource.displayPolicyGeneration &&
               leftSource.settingsPolicyGeneration == rightSource.settingsPolicyGeneration &&
               rightSource.sourceEpoch == next.sourceIdentity.epoch &&
               rightSource.sourceSequence == next.sourceIdentity.sequence &&
               rightSource.timelineGeneration == next.sourceIdentity.timelineGeneration;
      };

      const auto targets = m_host.ObservePresentationTargets();
      const auto latest = m_host.AcquireSnapshot();

      // Candidate input may already be retained when its source-specific
      // preparation intent arrives. This is not completed output or
      // physical presentation. Permit only an exact match to that input.
      const bool retainedInputMatchesIncomingIntent = [&]() noexcept
      {
        const auto source = candidate.PresentedVideoSourceIdentity();
        const auto* retention = candidate.CandidateFirstVideoInputRetentionLease();
        const auto* ticket =
            retention && retention->IsValid() ? retention->WorkTicket() : nullptr;

        if (!source || !ticket || !ticket->IsValid() ||
            !candidate.PqPresentationGraph() ||
            candidate.PqPresentationGraph()->RetainedFirstCandidateVideoOutput())
          return false;

        return source->epoch == next.sourceIdentity.epoch &&
               source->sequence == next.sourceIdentity.sequence &&
               source->timelineGeneration == next.sourceIdentity.timelineGeneration &&
               ticket->source.epoch == next.sourceIdentity.epoch &&
               ticket->source.sequence == next.sourceIdentity.sequence &&
               ticket->source.timelineGeneration ==
                   next.sourceIdentity.timelineGeneration &&
               ticket->timelineGeneration == next.sourceIdentity.timelineGeneration &&
               ticket->runtimeOwnerIdentity == candidate.OwnerInstanceIdentity().value &&
               ticket->runtimeGeneration == candidate.Generation() &&
               ticket->rendererLifecycleGeneration == next.rendererLifecycleGeneration &&
               ticket->rendererExecutionGeneration == next.rendererExecutionGeneration &&
               ticket->presentationTargetGeneration ==
                   next.presentationTargetGeneration.value &&
               ticket->presentationTargetIdentity == next.presentationTargetIdentity &&
               ticket->outputPolicyAuthorityIdentity == next.outputPolicyAuthorityIdentity &&
               ticket->outputPolicyGeneration == next.outputPolicyGeneration;
      }();

      const bool exactPqGuiTransaction =
          transaction.phase == ActivationTransactionPhase::PREPARING && !transaction.initial &&
          !transaction.correlation && !transaction.outputReservation.IsValid() &&
          !transaction.outputPreparation.physicalActivationPlan.IsValid() &&
          !transaction.outputPreparation.videoOutputPreparation &&
          !m_recipe.outputTransitionCorrelation && !recipe.outputTransitionCorrelation &&
          transaction.runtimeOutputRequest && transaction.runtimeOutputRequest->IsValid() &&
          transaction.runtimeOutputRequest->domain ==
              KODI::WINDOWING::RuntimeOutputDomain::HDR &&
          transaction.runtimeOutputRequest->participants ==
              KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
          m_recipe.runtimeOutputRequest == transaction.runtimeOutputRequest &&
          recipe.runtimeOutputRequest == transaction.runtimeOutputRequest &&
          candidate.RuntimeOutputRequestProvenance() == transaction.runtimeOutputRequest &&
          candidate.RequiresCandidateVideoExecution() && candidate.PqOutputGraph() &&
          candidate.PqPresentationGraph() &&
          (!candidate.HasPresentedVideoFrame() || retainedInputMatchesIncomingIntent) &&
          !candidate.HasCompletedVideoPqOutputForPresentation() &&
          candidate.IsPreparedWithoutPresentation() &&
          !candidate.OutputTransitionProvenance() &&
          previous.desiredEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
          previous.desiredMode == KODI::VIDEO::VideoOutputMode::HDR_PQ &&
          next.desiredEncoding == previous.desiredEncoding &&
          next.desiredMode == previous.desiredMode && previous.IsValid() && next.IsValid() &&
          next.intentGeneration >= previous.intentGeneration &&
          next.sourceIdentity.epoch == previous.sourceIdentity.epoch &&
          next.sourceIdentity.timelineGeneration == previous.sourceIdentity.timelineGeneration &&
          next.sourceIdentity.sequence >= previous.sourceIdentity.sequence &&
          previous.rendererLifecycleGeneration == next.rendererLifecycleGeneration &&
          previous.rendererExecutionGeneration == next.rendererExecutionGeneration &&
          previous.rendererPolicyGeneration == next.rendererPolicyGeneration &&
          previous.displayPolicyGeneration == next.displayPolicyGeneration &&
          previous.settingsPolicyGeneration == next.settingsPolicyGeneration &&
          previous.outputPolicyAuthorityIdentity == next.outputPolicyAuthorityIdentity &&
          previous.outputPolicyGeneration == next.outputPolicyGeneration &&
          previous.presentationTargetGeneration == next.presentationTargetGeneration &&
          previous.presentationTargetIdentity == next.presentationTargetIdentity &&
          sameDescription() && sameOutputState() && sameProcessingContract() &&
          recipe.outputPolicy == m_recipe.outputPolicy && candidate.OutputPolicy() &&
          *candidate.OutputPolicy() == recipe.outputPolicy &&
          recipe.outputEnvironment.Identity() == m_recipe.outputEnvironment.Identity() &&
          candidate.OutputEnvironment() &&
          candidate.OutputEnvironment()->Identity() == recipe.outputEnvironment.Identity() &&
          candidate.OutputPresentationTargetGeneration() ==
              next.presentationTargetGeneration.value &&
          candidate.OutputPresentationTargetIdentity() == next.presentationTargetIdentity &&
          RuntimeMatchesDesiredRecipe(candidate, recipe) && latest &&
          SnapshotMatchesRuntime(*latest, candidate) && targets.active && targets.preparing &&
          !targets.retiring &&
          targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
          targets.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
          targets.preparing->generation == next.presentationTargetGeneration &&
          targets.preparing->identity == next.presentationTargetIdentity &&
          targets.active->identity.surface == targets.preparing->identity.surface &&
          (targets.active->identity.drawable != targets.preparing->identity.drawable ||
           HasExactClosedSameDrawableRecovery(targets)) &&
          targets.active->identity.output == targets.preparing->identity.output &&
          targets.active->identity.formatAlpha == targets.preparing->identity.formatAlpha &&
          latest->drawableGeneration == targets.preparing->identity.drawable &&
          ((m_currentRuntime &&
            m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime)) ||
           (m_retainedPredecessor &&
            m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor)));
      if (exactPqGuiTransaction)
      {
        transaction.videoOutputPreparationIntent = recipe.videoOutputPreparationIntent;
        refreshedUncorrelatedPqVideoGuiIntent = true;
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=ACTIVATION_INTENT_REFRESH result=ACCEPTED "
            "reason=EXACT_UNCORRELATED_PQ_GEOMETRY_FRAME_ADVANCE owner={} runtimeGeneration={} "
            "previousSource={}:{}:{} nextSource={}:{}:{} targetGeneration={} drawable={} "
            "correlation=ABSENT",
            candidate.OwnerInstanceIdentity().value, candidate.Generation(),
            previous.sourceIdentity.epoch, previous.sourceIdentity.sequence,
            previous.sourceIdentity.timelineGeneration, next.sourceIdentity.epoch,
            next.sourceIdentity.sequence, next.sourceIdentity.timelineGeneration,
            next.presentationTargetGeneration.value,
            next.presentationTargetIdentity.drawable.value);
      }
    }
    // Keep desired state separate from the immutable transaction. Before presentation commit,
    // ContinueActivationTransaction() rejects a stale candidate except for the exact uncorrelated
    // PQ geometry frame advance above. After commit, the candidate and reservation finish
    // unchanged, then the active/desired mismatch queues the ordinary successor lifecycle.
    ++m_recipeRevision;
    m_recipe = std::move(recipe);
    m_hasRecipe = true;
    m_deferredSuccessorAdmission.reset();
    m_stagedPreparationFailure.reset();
    RefreshPendingEnvironmentTransitionObservation();
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-PREPARE phase=TRANSACTION_DESIRED_RECIPE_ACCEPTED "
                              "transactionPhase={} transactionCorrelation={} desiredCorrelation={} "
                              "environmentSettingsGeneration={} frameIntentRefreshed={}",
                              postCommit ? "COMMITTING" : "PRECOMMIT",
                              m_activationTransaction->correlation
                                  ? m_activationTransaction->correlation->transitionGeneration
                                  : 0,
                              m_recipe.outputTransitionCorrelation
                                  ? m_recipe.outputTransitionCorrelation->transitionGeneration
                                  : 0,
                              m_recipe.outputEnvironment.Identity().settingsGeneration,
                              refreshedUncorrelatedPqVideoGuiIntent);
    closeWait(KODI::UTILS::FlightEvent::COMPLETE);
    return true;
  }
  if (state == VulkanRuntimeGenerationState::State::UNAVAILABLE)
  {
    // A failed replacement leaves the old runtime quiescent and retained. An explicit new
    // recipe publication is the retry signal; never pretend that the predecessor resumed.
    if (m_currentRuntime && !m_currentRuntime->IsLocallyQuiescent())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
          "reason=ACTIVE_RUNTIME_NOT_QUIESCENT state={} activeRuntimeGeneration={}",
          GenerationStateName(state), m_currentRuntime->Generation());
      recordWait(7);
      return false;
    }
    if (m_retainedPredecessor)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                "VULKAN-VIDEO-PREPARE phase=CONTROLLER_RECIPE_REJECTED "
                                "reason=RETAINED_PREDECESSOR_PRESENT state={}",
                                GenerationStateName(state));
      recordWait(8);
      return false;
    }
    m_state.BeginRealization();
  }
  // A committed output transition may supersede the correlation while an earlier runtime
  // generation is draining. Keep the newest exact recipe; activation transactions themselves
  // are immutable and cannot be retargeted.
  bool retainVideoExecutionCandidate{false};
  const bool hasStagedCandidate = m_stagedSuccessor && m_stagedSuccessor->candidate;
  const bool candidateRequiresVideoExecution =
      hasStagedCandidate && m_stagedSuccessor->candidate->RequiresCandidateVideoExecution();
  // A HELD successor is retained before presentation activation. In particular, an SDR
  // candidate's Vulkan presentation graph is created only by CommitPresentation(), after its
  // exact correlation has been authorised. Do not use the execution-readiness predicate as a
  // prerequisite for retaining a still-valid preparation while source pictures advance.
  const bool candidateHasRetainableVideoPreparation = [&]() noexcept {
    if (!hasStagedCandidate)
      return false;
    const auto& candidate = *m_stagedSuccessor->candidate;
    const auto& policy = candidate.OutputPolicy();
    if (!candidate.HasNativeGraph() || !candidate.VideoGraph() || !policy)
      return false;
    switch (policy->encoding)
    {
      case KODI::VIDEO::OutputSurfaceEncoding::SDR:
        return candidate.OutputGraph() != nullptr;
      case KODI::VIDEO::OutputSurfaceEncoding::PQ:
        return candidate.PqOutputGraph() != nullptr;
      default:
        return false;
    }
  }();
  const bool outerRecipeCandidateEligible =
      candidateHasRetainableVideoPreparation && !m_stagedSuccessor->stale &&
      m_stagedSuccessor->preparationIntent && recipe.videoOutputPreparationIntent &&
      m_stagedSuccessor->presentationArm ==
          VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
      m_stagedSuccessor->candidate->State() == VulkanRuntimeState::PREPARING &&
      m_stagedSuccessor->recipeRevision == m_recipeRevision && m_recipe.videoRequest &&
      recipe.videoRequest && m_recipe.runtimeOutputRequest == recipe.runtimeOutputRequest &&
      !m_recipe.outputTransitionCorrelation && !recipe.outputTransitionCorrelation &&
      m_recipe.outputPolicy == recipe.outputPolicy &&
      m_recipe.outputEnvironment.Identity() == recipe.outputEnvironment.Identity();
  // The collector SDR VIDEO_GUI route learns its exact transition correlation through the
  // recipe: frame T, rendered by this staged candidate, opens the coordinator transition and
  // the output authority publishes that correlation. The correlation identifies coordinator work,
  // not the physical realization (RuntimeMatchesDesiredRecipe), so the candidate that rendered
  // and still leases T adopts it exactly as the preparation-intent and GUI_ONLY arming paths
  // do. Revoking it instead would strand T's execution lease on a superseded owner whenever no
  // other runtime can render the next frame.
  const bool adoptCollectorSdrVideoGuiCorrelation = [&]() noexcept {
    using namespace KODI::WINDOWING;
    if (!hasStagedCandidate || !candidateHasRetainableVideoPreparation)
      return false;
    const auto& staged = *m_stagedSuccessor;
    const auto& candidate = *staged.candidate;
    if (staged.stale || !staged.outputRequest || staged.preparationIntent ||
        staged.outputCandidateScope || staged.presentationCorrelation ||
        staged.presentationArm != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION ||
        staged.outputRequest->domain != RuntimeOutputDomain::SDR ||
        staged.outputRequest->participants != RuntimeOutputParticipants::VIDEO_GUI ||
        staged.recipeRevision != m_recipeRevision ||
        candidate.State() != VulkanRuntimeState::PREPARING ||
        candidate.OutputTransitionProvenance() || candidate.PresentationCommitEntered() ||
        candidate.RuntimeOutputRequestProvenance() != staged.outputRequest ||
        m_recipe.runtimeOutputRequest != staged.outputRequest ||
        recipe.runtimeOutputRequest != staged.outputRequest ||
        m_recipe.videoOutputPreparationIntent || recipe.videoOutputPreparationIntent ||
        !m_recipe.videoRequest || !recipe.videoRequest || m_recipe.outputTransitionCorrelation ||
        !recipe.outputTransitionCorrelation || !recipe.outputTransitionCorrelation->IsValid() ||
        m_recipe.outputPolicy != recipe.outputPolicy ||
        m_recipe.outputEnvironment.Identity() != recipe.outputEnvironment.Identity())
      return false;
    const auto latest = m_host.AcquireSnapshot();
    return latest && SnapshotMatchesRuntime(*latest, candidate) &&
           RuntimeMatchesDesiredRecipe(candidate, recipe);
  }();
  if (hasStagedCandidate && !outerRecipeCandidateEligible &&
      !adoptCollectorSdrVideoGuiCorrelation)
  {
    const auto previousRequest = m_recipe.runtimeOutputRequest;
    const auto incomingRequest = recipe.runtimeOutputRequest;
    const auto previousCorrelation = m_recipe.outputTransitionCorrelation;
    const auto incomingCorrelation = recipe.outputTransitionCorrelation;
    const auto previousEnvironment = m_recipe.outputEnvironment.Identity();
    const auto incomingEnvironment = recipe.outputEnvironment.Identity();
    const auto& previousPolicy = m_recipe.outputPolicy;
    const auto& incomingPolicy = recipe.outputPolicy;
    const auto& candidate = *m_stagedSuccessor->candidate;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-CANDIDATE-RECIPE-COMPATIBILITY result=REVOKE_OUTER "
        "reason=RECIPE_REPLACEMENT_NOT_EXECUTION_COMPATIBLE candidateOwner={} "
        "runtimeGeneration={} candidateState={} candidateRequiresVideoExecution={} "
        "candidateHasRetainableVideoPreparation={} stale={} "
        "arm={} stagedRecipeRevision={} "
        "currentRecipeRevision={} candidateRevisionCurrent={} videoRequestPreviousPresent={} "
        "videoRequestIncomingPresent={} outputRequestPreviousPresent={} "
        "outputRequestPrevious={}/{}/{} outputRequestIncomingPresent={} "
        "outputRequestIncoming={}/{}/{} "
        "outputRequestEqual={} correlationPrevious={}/{}/{} correlationIncoming={}/{}/{} "
        "correlationBothAbsent={} policyPrevious={}/{}/{}/{} policyIncoming={}/{}/{}/{} "
        "policyEqual={} environmentPrevious={}/{} environmentIncoming={}/{} "
        "environmentEqual={}",
        candidate.OwnerInstanceIdentity().value, candidate.Generation(),
        RuntimeBundleStateName(candidate.State()), candidateRequiresVideoExecution,
        candidateHasRetainableVideoPreparation, m_stagedSuccessor->stale,
        static_cast<int>(m_stagedSuccessor->presentationArm), m_stagedSuccessor->recipeRevision,
        m_recipeRevision, m_stagedSuccessor->recipeRevision == m_recipeRevision,
        m_recipe.videoRequest.has_value(), recipe.videoRequest.has_value(),
        previousRequest.has_value(), previousRequest ? previousRequest->generation : 0,
        previousRequest ? static_cast<int>(previousRequest->domain) : -1,
        previousRequest ? static_cast<int>(previousRequest->participants) : -1,
        incomingRequest.has_value(), incomingRequest ? incomingRequest->generation : 0,
        incomingRequest ? static_cast<int>(incomingRequest->domain) : -1,
        incomingRequest ? static_cast<int>(incomingRequest->participants) : -1,
        previousRequest == incomingRequest,
        previousCorrelation ? previousCorrelation->coordinatorLifetimeIdentity.value : 0,
        previousCorrelation ? previousCorrelation->transitionGeneration : 0,
        previousCorrelation ? 1 : 0,
        incomingCorrelation ? incomingCorrelation->coordinatorLifetimeIdentity.value : 0,
        incomingCorrelation ? incomingCorrelation->transitionGeneration : 0,
        incomingCorrelation ? 1 : 0, !previousCorrelation && !incomingCorrelation,
        previousPolicy.authorityIdentity, previousPolicy.generation,
        static_cast<int>(previousPolicy.encoding), static_cast<int>(previousPolicy.outputPrimaries),
        incomingPolicy.authorityIdentity, incomingPolicy.generation,
        static_cast<int>(incomingPolicy.encoding), static_cast<int>(incomingPolicy.outputPrimaries),
        previousPolicy == incomingPolicy, previousEnvironment.displayGeneration,
        previousEnvironment.settingsGeneration, incomingEnvironment.displayGeneration,
        incomingEnvironment.settingsGeneration, previousEnvironment == incomingEnvironment);
  }
  if (outerRecipeCandidateEligible && m_stagedSuccessor->candidate &&
      m_stagedSuccessor->preparationIntent && recipe.videoOutputPreparationIntent &&
      m_stagedSuccessor->presentationArm ==
          VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
  {
    const auto& previous = *m_stagedSuccessor->preparationIntent;
    const auto& next = *recipe.videoOutputPreparationIntent;
    const auto sameOutputDescription = [&]()
    {
      if (!previous.outputImageDescription || !next.outputImageDescription)
        return false;
      const auto& left = *previous.outputImageDescription;
      const auto& right = *next.outputImageDescription;
      return left.encoding == right.encoding && left.primaries == right.primaries &&
             left.transfer == right.transfer && left.range == right.range &&
             KODI::VIDEO::HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata);
    };
    const auto sameTargetContract = [&]()
    {
      const auto& left = previous.desiredOutputState;
      const auto& right = next.desiredOutputState;
      const auto& leftTarget = left.renderTarget;
      const auto& rightTarget = right.renderTarget;
      return left.encoding == right.encoding && left.mode == right.mode &&
             leftTarget.mode == rightTarget.mode &&
             leftTarget.minimumLuminanceNits == rightTarget.minimumLuminanceNits &&
             leftTarget.peakLuminanceNits == rightTarget.peakLuminanceNits &&
             leftTarget.luminanceSource == rightTarget.luminanceSource &&
             left.outputSignal.decision == right.outputSignal.decision &&
             left.outputSignal.equivalence == right.outputSignal.equivalence &&
             KODI::VIDEO::HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                                   right.outputSignal.staticMetadata);
    };
    const bool sameProcessingEnvironment =
        previous.outputProcessingIntent.has_value() == next.outputProcessingIntent.has_value() &&
        (!previous.outputProcessingIntent ||
         (previous.outputProcessingIntent->applicationRequest ==
              next.outputProcessingIntent->applicationRequest &&
          previous.outputProcessingIntent->outputEnvironment ==
              next.outputProcessingIntent->outputEnvironment &&
          previous.outputProcessingIntent->outputRange ==
              next.outputProcessingIntent->outputRange &&
          previous.outputProcessingIntent->guiReferenceWhiteNits ==
              next.outputProcessingIntent->guiReferenceWhiteNits &&
          previous.outputProcessingIntent->guiReferenceWhiteProvenance ==
              next.outputProcessingIntent->guiReferenceWhiteProvenance));
    const auto& candidate = *m_stagedSuccessor->candidate;
    const auto latest = m_host.AcquireSnapshot();
    const bool previousAndNextValid = previous.IsValid() && next.IsValid();
    const bool intentGenerationNondecreasing = next.intentGeneration >= previous.intentGeneration;
    const char* const intentProgression =
        next.intentGeneration > previous.intentGeneration
            ? "NEWER_INTENT"
            : (next.sourceIdentity == previous.sourceIdentity ? "SAME_STILL_VALID_INTENT"
                                                               : "SAME_GENERATION_FRAME_REFRESH");
    const bool sameEpochAndTimeline =
        next.sourceIdentity.epoch == previous.sourceIdentity.epoch &&
        next.sourceIdentity.timelineGeneration == previous.sourceIdentity.timelineGeneration;
    const bool sourceSequenceNondecreasing = next.sourceIdentity.sequence >= previous.sourceIdentity.sequence;
    const bool sameRendererGenerations =
        next.rendererLifecycleGeneration == previous.rendererLifecycleGeneration &&
        next.rendererExecutionGeneration == previous.rendererExecutionGeneration &&
        next.rendererPolicyGeneration == previous.rendererPolicyGeneration;
    const bool sameDisplaySettingsGenerations =
        next.displayPolicyGeneration == previous.displayPolicyGeneration &&
        next.settingsPolicyGeneration == previous.settingsPolicyGeneration;
    const bool sameOutputPolicyIdentity =
        next.outputPolicyAuthorityIdentity == previous.outputPolicyAuthorityIdentity &&
        next.outputPolicyGeneration == previous.outputPolicyGeneration;
    const bool samePresentationTarget =
        next.presentationTargetGeneration == previous.presentationTargetGeneration &&
        next.presentationTargetIdentity == previous.presentationTargetIdentity;
    const bool outputDescriptionMatches = sameOutputDescription();
    const bool targetContractMatches = sameTargetContract();
    const bool candidatePolicyMatches = candidate.OutputPolicy() &&
                                        *candidate.OutputPolicy() == recipe.outputPolicy;
    const bool candidateTargetMatches =
        candidate.OutputPresentationTargetGeneration() == next.presentationTargetGeneration.value &&
        candidate.OutputPresentationTargetIdentity() == next.presentationTargetIdentity;
    const bool candidateHasRealization = candidate.RealizationKey().has_value();
    const bool snapshotMatches = latest && SnapshotMatchesRuntime(*latest, candidate);
    const bool desiredRecipeMatches = RuntimeMatchesDesiredRecipe(candidate, recipe);
    const bool noTransitionCorrelation =
        !m_recipe.outputTransitionCorrelation && !recipe.outputTransitionCorrelation;
    const bool sameRuntimeOutputRequest = m_recipe.runtimeOutputRequest == recipe.runtimeOutputRequest;
    const bool sameRecipePolicyAndEnvironment = m_recipe.outputPolicy == recipe.outputPolicy &&
                                               m_recipe.outputEnvironment.Identity() ==
                                                   recipe.outputEnvironment.Identity();
    const bool candidateEligibleForRetention =
        m_stagedSuccessor->presentationArm ==
            VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
        candidateHasRetainableVideoPreparation &&
        candidate.State() == VulkanRuntimeState::PREPARING &&
        m_stagedSuccessor->recipeRevision == m_recipeRevision;
    retainVideoExecutionCandidate =
        candidateEligibleForRetention && m_recipe.videoRequest && recipe.videoRequest &&
        noTransitionCorrelation && sameRuntimeOutputRequest && sameRecipePolicyAndEnvironment &&
        previousAndNextValid && intentGenerationNondecreasing && sameEpochAndTimeline &&
        sourceSequenceNondecreasing && sameRendererGenerations && sameDisplaySettingsGenerations &&
        sameOutputPolicyIdentity && samePresentationTarget && outputDescriptionMatches &&
        targetContractMatches && sameProcessingEnvironment && candidatePolicyMatches &&
        candidateTargetMatches && candidateHasRealization && snapshotMatches &&
        desiredRecipeMatches;
    if (!retainVideoExecutionCandidate)
    {
      const auto describeRational = [](const KODI::VIDEO::VideoColorRational& value)
      { return fmt::format("{}/{}", value.numerator, value.denominator); };
      const auto describeStaticMetadata = [&](const KODI::VIDEO::VideoStaticHdrMetadata& metadata)
      {
        std::string mastering{"absent"};
        if (metadata.masteringDisplay)
        {
          const auto& display = *metadata.masteringDisplay;
          std::string primaries{"absent"};
          if (display.primaries)
          {
            const auto& p = *display.primaries;
            primaries = fmt::format(
                "r({},{})g({},{})b({},{})w({},{})", describeRational(p.red.x),
                describeRational(p.red.y), describeRational(p.green.x),
                describeRational(p.green.y), describeRational(p.blue.x),
                describeRational(p.blue.y), describeRational(p.whitePoint.x),
                describeRational(p.whitePoint.y));
          }
          std::string luminance{"absent"};
          if (display.luminance)
            luminance = fmt::format("min={}max={}",
                                    describeRational(display.luminance->minimum),
                                    describeRational(display.luminance->maximum));
          mastering = fmt::format("present(primaries={},luminance={})", primaries, luminance);
        }
        const auto contentLight = metadata.contentLight
                                      ? fmt::format("present(maxCLL={},maxFALL={})",
                                                    metadata.contentLight->maxCll,
                                                    metadata.contentLight->maxFall)
                                      : std::string{"absent"};
        return fmt::format("mastering={},contentLight={}", mastering, contentLight);
      };
      const auto describeDescription = [&](const auto& description)
      {
        if (!description)
          return std::string{"absent"};
        return fmt::format(
            "present(enc={},prim={},transfer={},range={},staticMetadata={})",
            static_cast<int>(description->encoding), static_cast<int>(description->primaries),
            static_cast<int>(description->transfer), static_cast<int>(description->range),
            describeStaticMetadata(description->staticMetadata));
      };
      const auto describeOutputState = [&](const KODI::VIDEO::VideoOutputColorState& output)
      {
        return fmt::format(
            "encoding={},mode={},targetMode={},minimumNits={},peakNits={},luminanceSource={},"
            "signalDecision={},signalEquivalence={},staticMetadata={}",
            static_cast<int>(output.encoding), static_cast<int>(output.mode),
            static_cast<int>(output.renderTarget.mode),
            output.renderTarget.minimumLuminanceNits.value_or(-1.0F),
            output.renderTarget.peakLuminanceNits.value_or(-1.0F),
            static_cast<int>(output.renderTarget.luminanceSource),
            static_cast<int>(output.outputSignal.decision),
            static_cast<int>(output.outputSignal.equivalence),
            describeStaticMetadata(output.outputSignal.staticMetadata));
      };
      const auto describeProcessing = [](const auto& processing)
      {
        if (!processing)
          return std::string{"absent"};
        return fmt::format(
            "present(request={}/{}/{},source={}:{}:{}/{},environment={}/{},range={},"
            "guiWhiteNits={},guiWhiteProvenance={},intent={})",
            processing->applicationRequest.generation,
            static_cast<int>(processing->applicationRequest.domain),
            static_cast<int>(processing->applicationRequest.participants),
            processing->sourceRequirement.sourceEpoch,
            processing->sourceRequirement.sourceSequence,
            processing->sourceRequirement.timelineGeneration,
            processing->sourceRequirement.publicationGeneration,
            processing->outputEnvironment.displayGeneration,
            processing->outputEnvironment.settingsGeneration,
            static_cast<int>(processing->outputRange), processing->guiReferenceWhiteNits,
            static_cast<int>(processing->guiReferenceWhiteProvenance),
            processing->preparationIntentGeneration);
      };
      const auto& next = *recipe.videoOutputPreparationIntent;
      const auto candidateKey = candidate.RealizationKey();
      const auto previousRuntimeEnvironment = candidate.OutputEnvironment();
      const auto candidatePolicy = candidate.OutputPolicy();
      const auto& candidateDescriptionOwner = candidate.CandidateImageDescription();
      const auto candidateDescription =
          candidateDescriptionOwner ? std::optional{candidateDescriptionOwner->GetSnapshot()}
                                   : std::nullopt;
      const auto incomingTarget = next.presentationTargetIdentity;
      const auto snapshot = latest;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-CANDIDATE-RECIPE-COMPATIBILITY result=REVOKE "
          "reason=RECIPE_REPLACEMENT_NOT_EXECUTION_COMPATIBLE candidateOwner={} "
          "runtimeGeneration={} candidateState={} presentationArm={} candidateEligible={} "
          "recipeRevisionCurrent={} videoRequestPresent={} noTransitionCorrelation={} "
          "sameRuntimeOutputRequest={} sameRecipePolicyAndEnvironment={} intentsValid={} "
          "intentProgression={} intentGenerationNondecreasing={} sameEpochAndTimeline={} "
          "sourceSequenceNondecreasing={} "
          "sameRendererGenerations={} sameDisplaySettingsGenerations={} "
          "sameOutputPolicyIdentity={} samePresentationTarget={} outputDescriptionMatches={} "
          "targetContractMatches={} sameProcessingEnvironment={} candidatePolicyMatches={} "
          "candidateTargetMatches={} candidateHasRealization={} snapshotMatches={} "
          "desiredRecipeMatches={} sourcePrevious={}:{}:{} sourceIncoming={}:{}:{} "
          "intentPrevious={} intentIncoming={} rendererPrevious={}/{}/{} rendererIncoming={}/{}/{} "
          "displaySettingsPrevious={}/{} displaySettingsIncoming={}/{} "
          "policyAuthorityPrevious={}/{} policyAuthorityIncoming={}/{} "
          "targetPrevious={}/{}/{} targetIncoming={}/{}/{} "
          "descriptionPrevious={} descriptionIncoming={} outputStatePrevious={} "
          "outputStateIncoming={} "
          "targetOutputPrevious={}/{}/{}/{}/{} targetOutputIncoming={}/{}/{}/{}/{} "
          "processingPrevious={} processingIncoming={} candidateRealization={} "
          "candidateDescriptionOwnerPresent={} candidateDescriptionState={} "
          "candidateDescriptionResourceGeneration={} candidateDescriptionParameters={} "
          "candidateRuntimeEnvironment={}/{} incomingEnvironment={}/{} "
          "candidatePolicy={}/{}/{}/{} incomingPolicy={}/{}/{}/{} "
          "snapshot={}/{}/{}/{}/{}/{}/{} desiredRecipeRequestPresent={} "
          "desiredRecipeRequest={}/{}/{} desiredRecipeCorrelation={}/{}/{} "
          "desiredRecipeEnvironment={}/{} desiredRecipeSurface={} desiredRecipeGuiTarget={}",
          candidate.OwnerInstanceIdentity().value, candidate.Generation(),
          RuntimeBundleStateName(candidate.State()),
          static_cast<int>(m_stagedSuccessor->presentationArm), candidateEligibleForRetention,
          m_stagedSuccessor->recipeRevision == m_recipeRevision,
          m_recipe.videoRequest.has_value() && recipe.videoRequest.has_value(),
          noTransitionCorrelation, sameRuntimeOutputRequest, sameRecipePolicyAndEnvironment,
          previousAndNextValid, intentProgression, intentGenerationNondecreasing,
          sameEpochAndTimeline, sourceSequenceNondecreasing, sameRendererGenerations,
          sameDisplaySettingsGenerations, sameOutputPolicyIdentity, samePresentationTarget,
          outputDescriptionMatches, targetContractMatches, sameProcessingEnvironment,
          candidatePolicyMatches, candidateTargetMatches, candidateHasRealization, snapshotMatches,
          desiredRecipeMatches, previous.sourceIdentity.epoch, previous.sourceIdentity.sequence,
          previous.sourceIdentity.timelineGeneration, next.sourceIdentity.epoch,
          next.sourceIdentity.sequence, next.sourceIdentity.timelineGeneration,
          previous.intentGeneration, next.intentGeneration, previous.rendererLifecycleGeneration,
          previous.rendererExecutionGeneration, previous.rendererPolicyGeneration,
          next.rendererLifecycleGeneration, next.rendererExecutionGeneration,
          next.rendererPolicyGeneration, previous.displayPolicyGeneration,
          previous.settingsPolicyGeneration, next.displayPolicyGeneration,
          next.settingsPolicyGeneration, previous.outputPolicyAuthorityIdentity,
          previous.outputPolicyGeneration, next.outputPolicyAuthorityIdentity,
          next.outputPolicyGeneration, previous.presentationTargetGeneration.value,
          previous.presentationTargetIdentity.surface.generation,
          previous.presentationTargetIdentity.drawable.value,
          next.presentationTargetGeneration.value, incomingTarget.surface.generation,
          incomingTarget.drawable.value, describeDescription(previous.outputImageDescription),
          describeDescription(next.outputImageDescription),
          describeOutputState(previous.desiredOutputState),
          describeOutputState(next.desiredOutputState),
          static_cast<int>(previous.presentationTargetIdentity.output.surfaceEncoding),
          static_cast<int>(previous.presentationTargetIdentity.output.primaries),
          static_cast<int>(previous.presentationTargetIdentity.output.transfer),
          static_cast<int>(previous.presentationTargetIdentity.output.targetEncoding),
          static_cast<int>(previous.presentationTargetIdentity.output.range),
          static_cast<int>(next.presentationTargetIdentity.output.surfaceEncoding),
          static_cast<int>(next.presentationTargetIdentity.output.primaries),
          static_cast<int>(next.presentationTargetIdentity.output.transfer),
          static_cast<int>(next.presentationTargetIdentity.output.targetEncoding),
          static_cast<int>(next.presentationTargetIdentity.output.range),
          describeProcessing(previous.outputProcessingIntent),
          describeProcessing(next.outputProcessingIntent),
          candidateKey
              ? fmt::format("present(surface={},presentation={},drawable={},device={})",
                            candidateKey->surface.generation, candidateKey->presentation.value,
                            candidateKey->drawable.value, candidateKey->physicalDevice.value)
              : std::string{"absent"},
          static_cast<bool>(candidateDescriptionOwner),
          candidateDescription ? static_cast<int>(candidateDescription->state) : -1,
          candidateDescription ? candidateDescription->preparedResourceGeneration : 0,
          candidateDescription ? describeDescription(candidateDescription->parameters)
                               : std::string{"absent"},
          previousRuntimeEnvironment ? previousRuntimeEnvironment->Identity().displayGeneration : 0,
          previousRuntimeEnvironment ? previousRuntimeEnvironment->Identity().settingsGeneration
                                     : 0,
          recipe.outputEnvironment.Identity().displayGeneration,
          recipe.outputEnvironment.Identity().settingsGeneration,
          candidatePolicy ? candidatePolicy->authorityIdentity : 0,
          candidatePolicy ? candidatePolicy->generation : 0,
          candidatePolicy ? static_cast<int>(candidatePolicy->encoding) : -1,
          candidatePolicy ? static_cast<int>(candidatePolicy->outputPrimaries) : -1,
          recipe.outputPolicy.authorityIdentity, recipe.outputPolicy.generation,
          static_cast<int>(recipe.outputPolicy.encoding),
          static_cast<int>(recipe.outputPolicy.outputPrimaries),
          snapshot ? snapshot->surfaceIdentity.generation : 0,
          snapshot ? snapshot->drawableGeneration.value : 0,
          snapshot && snapshot->physicalDeviceIdentity ? snapshot->physicalDeviceIdentity->value
                                                       : 0,
          snapshot ? snapshot->outputEnvironmentIdentity.displayGeneration : 0,
          snapshot ? snapshot->outputEnvironmentIdentity.settingsGeneration : 0,
          snapshot ? snapshot->guiExtent.width : 0, snapshot ? snapshot->guiExtent.height : 0,
          recipe.runtimeOutputRequest.has_value(),
          recipe.runtimeOutputRequest ? recipe.runtimeOutputRequest->generation : 0,
          recipe.runtimeOutputRequest ? static_cast<int>(recipe.runtimeOutputRequest->domain) : -1,
          recipe.runtimeOutputRequest ? static_cast<int>(recipe.runtimeOutputRequest->participants)
                                      : -1,
          recipe.outputTransitionCorrelation
              ? recipe.outputTransitionCorrelation->coordinatorLifetimeIdentity.value
              : 0,
          recipe.outputTransitionCorrelation
              ? recipe.outputTransitionCorrelation->transitionGeneration
              : 0,
          recipe.outputTransitionCorrelation.has_value(),
          recipe.outputEnvironment.Identity().displayGeneration,
          recipe.outputEnvironment.Identity().settingsGeneration, recipe.surfaceIdentity.generation,
          recipe.guiTargetGeneration);
    }
  }

  // A native SDR VIDEO_GUI source may advance while candidate construction is failing. Its
  // source sequence does not change the candidate-owned SDR output graph requirements. Keep the
  // exact failure latch for that same preparation contract so a new decoded frame cannot turn a
  // missing route into one full candidate build per frame. A changed application request,
  // target, policy, environment, or preparation contract remains the explicit retry event.
  const auto sameNativeSdrPreparationFailureContract = [&]() noexcept {
    if (!m_stagedPreparationFailure ||
        m_stagedPreparationFailure->recipeRevision != m_recipeRevision || !m_hasRecipe ||
        !m_recipe.videoOutputPreparationIntent || !recipe.videoOutputPreparationIntent ||
        !m_recipe.runtimeOutputRequest ||
        m_recipe.runtimeOutputRequest->domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
        m_recipe.runtimeOutputRequest->participants !=
            KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI ||
        m_recipe.runtimeOutputRequest != recipe.runtimeOutputRequest ||
        m_recipe.outputPolicy != recipe.outputPolicy ||
        m_recipe.outputEnvironment.Identity() != recipe.outputEnvironment.Identity() ||
        m_recipe.surfaceIdentity != recipe.surfaceIdentity ||
        m_recipe.videoRequest.has_value() != recipe.videoRequest.has_value())
      return false;

    const auto& previous = *m_recipe.videoOutputPreparationIntent;
    const auto& next = *recipe.videoOutputPreparationIntent;
    const auto nativeSdr = [](const VulkanVideoOutputPreparationIntent& intent) {
      const auto domain = KODI::VIDEO::ExpectedVideoGuiDomainContract(intent.desiredEncoding,
                                                                       intent.desiredMode);
      return intent.IsValid() && domain && !domain->imageDescriptionResourceRequired &&
             intent.desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
             intent.desiredMode == KODI::VIDEO::VideoOutputMode::SDR &&
             !intent.outputProcessingIntent;
    };
    const auto sameOutputState = [](const KODI::VIDEO::VideoOutputColorState& left,
                                    const KODI::VIDEO::VideoOutputColorState& right) {
      return left.encoding == right.encoding && left.mode == right.mode &&
             left.renderTarget.minimumLuminanceNits == right.renderTarget.minimumLuminanceNits &&
             left.renderTarget.peakLuminanceNits == right.renderTarget.peakLuminanceNits &&
             left.renderTarget.luminanceSource == right.renderTarget.luminanceSource &&
             left.outputSignal.decision == right.outputSignal.decision &&
             left.outputSignal.equivalence == right.outputSignal.equivalence &&
             KODI::VIDEO::HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                                   right.outputSignal.staticMetadata);
    };
    const auto sameDescription = [](const auto& left, const auto& right) {
      return left.has_value() == right.has_value() &&
             (!left || (left->encoding == right->encoding && left->primaries == right->primaries &&
                        left->transfer == right->transfer && left->range == right->range &&
                        KODI::VIDEO::HasSameStaticHdrMetadata(left->staticMetadata,
                                                             right->staticMetadata)));
    };
    return nativeSdr(previous) && nativeSdr(next) &&
           previous.sourceIdentity.epoch == next.sourceIdentity.epoch &&
           previous.sourceIdentity.timelineGeneration == next.sourceIdentity.timelineGeneration &&
           next.sourceIdentity.sequence >= previous.sourceIdentity.sequence &&
           previous.intentGeneration == next.intentGeneration &&
           previous.rendererLifecycleGeneration == next.rendererLifecycleGeneration &&
           previous.rendererExecutionGeneration == next.rendererExecutionGeneration &&
           previous.rendererPolicyGeneration == next.rendererPolicyGeneration &&
           previous.displayPolicyGeneration == next.displayPolicyGeneration &&
           previous.settingsPolicyGeneration == next.settingsPolicyGeneration &&
           previous.outputPolicyAuthorityIdentity == next.outputPolicyAuthorityIdentity &&
           previous.outputPolicyGeneration == next.outputPolicyGeneration &&
           previous.presentationTargetGeneration == next.presentationTargetGeneration &&
           previous.presentationTargetIdentity == next.presentationTargetIdentity &&
           previous.desiredEncoding == next.desiredEncoding &&
           previous.desiredMode == next.desiredMode &&
           sameOutputState(previous.desiredOutputState, next.desiredOutputState) &&
           sameDescription(previous.outputImageDescription, next.outputImageDescription);
  };
  const bool retainNativeSdrPreparationFailure = sameNativeSdrPreparationFailureContract();

  ++m_recipeRevision;
  m_recipe = std::move(recipe);
  m_hasRecipe = true;
  m_deferredSuccessorAdmission.reset();
  if (retainVideoExecutionCandidate)
  {
    m_stagedSuccessor->recipeRevision = m_recipeRevision;
    m_stagedSuccessor->preparationIntent = m_recipe.videoOutputPreparationIntent;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-CANDIDATE state=RETAINED reason=FRAME_INTENT_REFRESH "
        "candidateOwner={} runtimeGeneration={} sourceEpoch={} sourceSequence={} "
        "timelineGeneration={} intentGeneration={} targetGeneration={} drawableGeneration={} "
        "recipeRevision={} executionPublished={} presentationArm=HELD_FOR_CORRELATION",
        m_stagedSuccessor->candidate->OwnerInstanceIdentity().value,
        m_stagedSuccessor->candidate->Generation(),
        m_stagedSuccessor->preparationIntent->sourceIdentity.epoch,
        m_stagedSuccessor->preparationIntent->sourceIdentity.sequence,
        m_stagedSuccessor->preparationIntent->sourceIdentity.timelineGeneration,
        m_stagedSuccessor->preparationIntent->intentGeneration,
        m_stagedSuccessor->preparationIntent->presentationTargetGeneration.value,
        m_stagedSuccessor->preparationIntent->presentationTargetIdentity.drawable.value,
        m_recipeRevision, m_stagedSuccessor->executionPublished);
  }
  else if (adoptCollectorSdrVideoGuiCorrelation)
  {
    // Recipe retention only. Progress() arms the candidate through
    // ArmStagedSdrVideoGuiCandidate(), which adopts the correlation as output provenance after
    // the host confirms it is current; presentation authority is unchanged.
    m_stagedSuccessor->recipeRevision = m_recipeRevision;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-CANDIDATE state=RETAINED reason=SDR_VIDEO_GUI_CORRELATION_ADOPTION "
        "candidateOwner={} runtimeGeneration={} correlation={}:{} recipeRevision={} "
        "executionPublished={} presentationArm=HELD_FOR_CORRELATION",
        m_stagedSuccessor->candidate->OwnerInstanceIdentity().value,
        m_stagedSuccessor->candidate->Generation(),
        m_recipe.outputTransitionCorrelation->coordinatorLifetimeIdentity.value,
        m_recipe.outputTransitionCorrelation->transitionGeneration, m_recipeRevision,
        m_stagedSuccessor->executionPublished);
  }
  else
    RevokeStagedSuccessor("RECIPE_REPLACEMENT_NOT_EXECUTION_COMPATIBLE");
  if (retainNativeSdrPreparationFailure)
    m_stagedPreparationFailure->recipeRevision = m_recipeRevision;
  else
    m_stagedPreparationFailure.reset();
  RefreshPendingEnvironmentTransitionObservation();
  closeWait(KODI::UTILS::FlightEvent::COMPLETE);
  return true;
}

bool VulkanRuntimeGenerationController::CanCancelPreparingPresentationTarget(
    KODI::VIDEO::PresentationTargetGeneration generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept
{
  if (!generation.IsValid() || !identity.IsValid())
    return false;
  if (!m_activationTransaction || !m_activationTransaction->candidate)
    return true;

  const auto& candidate = *m_activationTransaction->candidate;
  if (candidate.OutputPresentationTargetGeneration() != generation.value ||
      candidate.OutputPresentationTargetIdentity() != identity)
    return true;

  // Once presentation commit has been entered, that transaction must finish or use its
  // established irreversible-failure path. Removing its conductor target would invalidate
  // the transaction underneath the owner that is completing it.
  return m_activationTransaction->phase != ActivationTransactionPhase::COMMITTING &&
         m_activationTransaction->phase != ActivationTransactionPhase::IRREVERSIBLE_FAILED;
}

bool VulkanRuntimeGenerationController::IsUnpresentedTargetRetiring(
    KODI::VIDEO::PresentationTargetGeneration generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept
{
  if (!generation.IsValid() || !identity.IsValid() || !m_stagedSuccessor ||
      !m_stagedSuccessor->stale || !m_stagedSuccessor->candidate)
    return false;

  const auto& candidate = *m_stagedSuccessor->candidate;
  return candidate.UnpresentedCandidateRetirementAuthorized() &&
         !candidate.PresentationCommitEntered() &&
         candidate.OutputPresentationTargetGeneration() == generation.value &&
         candidate.OutputPresentationTargetIdentity() == identity;
}

bool VulkanRuntimeGenerationController::DesiredPreparationTargetWasTerminalized()
    const noexcept
{
  if (!m_recipe.videoOutputPreparationIntent)
    return false;

  const auto& intent = *m_recipe.videoOutputPreparationIntent;
  const auto targets = m_host.ObservePresentationTargets();
  return intent.IsValid() && targets.terminal &&
         targets.terminal->generation == intent.presentationTargetGeneration &&
         targets.terminal->identity == intent.presentationTargetIdentity;
}

std::optional<VulkanRuntimeStagedPreparationObservation>
VulkanRuntimeGenerationController::StagedPreparationObservation() const noexcept
{
  if (m_stagedSuccessor && !m_stagedSuccessor->stale && m_stagedSuccessor->candidate &&
      m_stagedSuccessor->preparationIntent)
  {
    return VulkanRuntimeStagedPreparationObservation{
        *m_stagedSuccessor->preparationIntent,
        m_stagedSuccessor->candidate->OwnerInstanceIdentity(),
        m_stagedSuccessor->candidate->Generation(),
        m_stagedSuccessor->realizationKey,
        m_stagedSuccessor->presentationArm};
  }
  if (!m_activationTransaction || !m_activationTransaction->candidate ||
      !m_activationTransaction->videoOutputPreparationIntent ||
      m_activationTransaction->phase == ActivationTransactionPhase::CANCELLED ||
      m_activationTransaction->phase == ActivationTransactionPhase::IRREVERSIBLE_FAILED)
    return std::nullopt;
  return VulkanRuntimeStagedPreparationObservation{
      *m_activationTransaction->videoOutputPreparationIntent,
      m_activationTransaction->candidate->OwnerInstanceIdentity(),
      m_activationTransaction->candidate->Generation(),
      m_activationTransaction->realizationKey,
      m_activationTransaction->correlation ? VulkanRuntimePresentationArmState::ARMED
                                           : VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION};
}

std::optional<VulkanRuntimeStagedOutputRequestObservation>
VulkanRuntimeGenerationController::StagedOutputRequestObservation() const noexcept
{
  if (m_stagedSuccessor && !m_stagedSuccessor->stale && m_stagedSuccessor->candidate &&
      m_stagedSuccessor->outputRequest)
  {
    return VulkanRuntimeStagedOutputRequestObservation{
        *m_stagedSuccessor->outputRequest,
        m_stagedSuccessor->candidate->OwnerInstanceIdentity(),
        m_stagedSuccessor->candidate->Generation(),
        m_stagedSuccessor->realizationKey,
        m_stagedSuccessor->presentationArm,
        m_stagedSuccessor->presentationCorrelation,
        m_stagedSuccessor->outputCandidateScope,
        QualifyGuiOnlyOutputCandidate(*m_stagedSuccessor->outputRequest,
                                  *m_stagedSuccessor->candidate)};
  }
  if (!m_activationTransaction || !m_activationTransaction->candidate ||
      !m_activationTransaction->runtimeOutputRequest ||
      m_activationTransaction->phase == ActivationTransactionPhase::CANCELLED ||
      m_activationTransaction->phase == ActivationTransactionPhase::IRREVERSIBLE_FAILED)
    return std::nullopt;
  return VulkanRuntimeStagedOutputRequestObservation{
      *m_activationTransaction->runtimeOutputRequest,
      m_activationTransaction->candidate->OwnerInstanceIdentity(),
      m_activationTransaction->candidate->Generation(),
      m_activationTransaction->realizationKey,
      m_activationTransaction->correlation
          ? VulkanRuntimePresentationArmState::ARMED
          : (m_activationTransaction->videoOutputPreparationIntent
                 ? VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION
                 : VulkanRuntimePresentationArmState::NOT_REQUIRED),
      m_activationTransaction->correlation,
      m_activationTransaction->runtimeOutputCandidateScope,
      std::nullopt};
}

std::optional<VulkanRuntimeStagedOutputRequestObservation>
VulkanRuntimeGenerationController::CandidateOutputRequestObservation() const noexcept
{
  if (m_stagedSuccessor)
    return StagedOutputRequestObservation();
  if (!m_activationTransaction || !m_activationTransaction->candidate ||
      !m_activationTransaction->runtimeOutputRequest)
    return std::nullopt;

  const auto& transaction = *m_activationTransaction;
  return VulkanRuntimeStagedOutputRequestObservation{
      *transaction.runtimeOutputRequest,
      transaction.candidate->OwnerInstanceIdentity(),
      transaction.candidate->Generation(),
      transaction.realizationKey,
      transaction.correlation
          ? VulkanRuntimePresentationArmState::ARMED
          : (transaction.videoOutputPreparationIntent
                 ? VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION
                 : VulkanRuntimePresentationArmState::NOT_REQUIRED),
      transaction.correlation,
      transaction.runtimeOutputCandidateScope,
      std::nullopt};
}

bool VulkanRuntimeGenerationController::HasExactClosedSameDrawableRecovery(
    const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& targets) const noexcept
{
  return HasExactClosedSameDrawableRecoveryTargets(targets) && m_currentRuntime &&
         m_currentRuntime->IsLocallyQuiescent() &&
         m_currentRuntime->OutputPresentationTargetGeneration() == targets.active->generation.value &&
         m_currentRuntime->OutputPresentationTargetIdentity() == targets.active->identity &&
         m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime);
}

bool VulkanRuntimeGenerationController::ArmStagedCandidateForPresentation(
    const VulkanVideoOutputPresentationBinding& binding) noexcept
{
  const auto& authorization = binding.authorization;
  const auto correlation = binding.Correlation();
  if (!binding.IsValid() || !correlation.IsValid())
    return false;

  // A drawable replacement built after exact pre-submit retirement temporarily lives in the
  // existing activation transaction rather than m_stagedSuccessor. It may execute a candidate
  // VIDEO_GUI frame solely to let that frame open the normal coordinator request. Bind the
  // resulting fresh correlation to that exact transaction; the transaction still cannot cross
  // output activation or native presentation until its ordinary physical plan and PRESENTED path
  // are satisfied.
  if (!m_stagedSuccessor && m_activationTransaction &&
      m_activationTransaction->videoOutputPreparationIntent)
  {
    auto& transaction = *m_activationTransaction;
    auto* const candidate = transaction.candidate.get();
    const auto& intent = *transaction.videoOutputPreparationIntent;
    const auto& request = transaction.runtimeOutputRequest;
    const auto targets = m_host.ObservePresentationTargets();
    const auto latest = m_host.AcquireSnapshot();
    const bool exactPqRequest = request && request->IsValid() &&
        request->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
        request->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
        m_recipe.runtimeOutputRequest == request;
    const bool exactAuthorization = authorization.owner ==
                                        KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION &&
        authorization.identity.IsPresentationAdmissible() &&
        authorization.identity.epoch == intent.sourceIdentity.epoch &&
        authorization.identity.timelineGeneration == intent.sourceIdentity.timelineGeneration &&
        authorization.rendererGeneration == intent.rendererPolicyGeneration &&
        authorization.displayGeneration == intent.displayPolicyGeneration &&
        authorization.settingsGeneration == intent.settingsPolicyGeneration &&
        authorization.targetUse &&
        authorization.targetUse->targetGeneration == intent.presentationTargetGeneration &&
        authorization.targetUse->targetIdentity == intent.presentationTargetIdentity;
    const bool exactPhysicalSuccessor = targets.active && targets.preparing && !targets.retiring &&
        targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
        targets.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
        targets.preparing->generation == intent.presentationTargetGeneration &&
        targets.preparing->identity == intent.presentationTargetIdentity &&
        targets.active->identity.surface == targets.preparing->identity.surface &&
        (targets.active->identity.drawable != targets.preparing->identity.drawable ||
         HasExactClosedSameDrawableRecovery(targets)) &&
        targets.active->identity.output == targets.preparing->identity.output &&
        targets.active->identity.formatAlpha == targets.preparing->identity.formatAlpha &&
        targets.active->generation.value < targets.preparing->generation.value && latest &&
        latest->drawableGeneration == targets.preparing->identity.drawable;
    const bool physicalPredecessorRetained =
        (m_currentRuntime && m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime)) ||
        (m_retainedPredecessor &&
         m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor));
    if (transaction.phase != ActivationTransactionPhase::PREPARING || transaction.initial ||
        transaction.correlation || transaction.outputReservation.IsValid() || !candidate ||
        !exactPqRequest || !exactAuthorization || !exactPhysicalSuccessor ||
        !physicalPredecessorRetained || !candidate->IsPreparedWithoutPresentation() ||
        !candidate->RequiresCandidateVideoExecution() ||
        !transaction.candidateVideoExecutionPublished ||
        !candidate->IsCandidateVideoExecutionReady() ||
        !candidate->HasCompletedVideoPqOutputForPresentation() ||
        candidate->OwnerInstanceIdentity() != binding.candidateOwner ||
        candidate->Generation() != binding.candidateRuntimeGeneration ||
        transaction.realizationKey != binding.realizationKey || !candidate->RealizationKey() ||
        transaction.realizationKey != candidate->RealizationKey() ||
        transaction.videoOutputPreparationIntent != binding.intent ||
        m_recipe.videoOutputPreparationIntent != transaction.videoOutputPreparationIntent ||
        m_recipe.outputTransitionCorrelation || candidate->OutputTransitionProvenance() ||
        candidate->RuntimeOutputRequestProvenance() != request ||
        candidate->OutputPresentationTargetGeneration() != intent.presentationTargetGeneration.value ||
        candidate->OutputPresentationTargetIdentity() != intent.presentationTargetIdentity ||
        !candidate->OutputPolicy() || !candidate->OutputPolicy()->IsValid() ||
        candidate->OutputPolicy()->authorityIdentity != intent.outputPolicyAuthorityIdentity ||
        candidate->OutputPolicy()->generation != intent.outputPolicyGeneration ||
        !candidate->OutputEnvironment() ||
        candidate->OutputEnvironment()->Identity().displayGeneration !=
            intent.displayPolicyGeneration ||
        candidate->OutputEnvironment()->Identity() != m_recipe.outputEnvironment.Identity() ||
        (intent.outputProcessingIntent &&
         intent.outputProcessingIntent->outputEnvironment !=
             candidate->OutputEnvironment()->Identity()) ||
        !RuntimeMatchesDesiredRecipe(*candidate, m_recipe) ||
        m_recipeRevision == std::numeric_limits<uint64_t>::max())
      return false;

    if (!candidate->SetOutputTransitionProvenance(correlation))
      return false;
    transaction.correlation = correlation;
    m_recipe.outputTransitionCorrelation = correlation;
    ++m_recipeRevision;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} presentationArm=ARMED "
        "route=PQ_VIDEO_GUI_ACTIVATION_TRANSACTION correlation={}:{} targetGeneration={} "
        "drawable={} executionOnlyBeforePhysicalPlan=true",
        binding.candidateOwner.value, binding.candidateRuntimeGeneration,
        correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
        intent.presentationTargetGeneration.value,
        intent.presentationTargetIdentity.drawable.value);
    return true;
  }

  if (!m_stagedSuccessor || m_stagedSuccessor->stale ||
      !m_stagedSuccessor->candidate || !m_stagedSuccessor->preparationIntent ||
      m_stagedSuccessor->presentationArm !=
          VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION ||
      *m_stagedSuccessor->preparationIntent != binding.intent ||
      m_stagedSuccessor->candidate->OwnerInstanceIdentity() != binding.candidateOwner ||
      m_stagedSuccessor->candidate->Generation() != binding.candidateRuntimeGeneration ||
      !m_recipe.videoOutputPreparationIntent ||
      *m_recipe.videoOutputPreparationIntent != binding.intent ||
      m_recipe.outputTransitionCorrelation ||
      authorization.identity.epoch != binding.intent.sourceIdentity.epoch ||
      authorization.identity.timelineGeneration != binding.intent.sourceIdentity.timelineGeneration ||
      authorization.rendererGeneration != binding.intent.rendererPolicyGeneration ||
      authorization.displayGeneration != binding.intent.displayPolicyGeneration ||
      authorization.settingsGeneration != binding.intent.settingsPolicyGeneration ||
      binding.intent.outputPolicyAuthorityIdentity != m_recipe.outputPolicy.authorityIdentity ||
      binding.intent.outputPolicyGeneration != m_recipe.outputPolicy.generation ||
      !binding.realizationKey ||
      m_recipeRevision == std::numeric_limits<uint64_t>::max())
    return false;

  const auto latest = m_host.AcquireSnapshot();
  if (!latest || !m_stagedSuccessor->realizationKey ||
      *m_stagedSuccessor->realizationKey != *binding.realizationKey ||
      !m_stagedSuccessor->candidate->RealizationKey() ||
      *m_stagedSuccessor->realizationKey != *m_stagedSuccessor->candidate->RealizationKey() ||
      !SnapshotMatchesRuntime(*latest, *m_stagedSuccessor->candidate) ||
      !m_stagedSuccessor->candidate->CanSealFirstCandidateCompositionSource(
          authorization.identity) ||
      !m_stagedSuccessor->candidate->SetOutputTransitionProvenance(correlation))
    return false;
  // Both operations execute on the runtime owner thread. The prior pure readiness check
  // guarantees sealing the same admitted source cannot fail after provenance is recorded.
  if (!m_stagedSuccessor->candidate->SealFirstCandidateCompositionSource(
          authorization.identity))
    return false;

  // Correlation publication is part of this exact candidate binding, not a desired-recipe
  // replacement. Keep the staged candidate and execution record intact while advancing the
  // recipe's output provenance to the correlation produced for this frame authorization.
  m_recipe.outputTransitionCorrelation = correlation;
  ++m_recipeRevision;
  m_stagedSuccessor->recipeRevision = m_recipeRevision;
  m_stagedSuccessor->presentationCorrelation = correlation;

  // This changes only the staged candidate's authorization to approach the existing physical
  // activation transaction. It does not mutate PTA or the active presentation target.
  m_stagedSuccessor->presentationArm = VulkanRuntimePresentationArmState::ARMED;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} presentationArm=ARMED "
      "correlation={}:{}",
      binding.candidateOwner.value, binding.candidateRuntimeGeneration,
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration);
  return true;
}

bool VulkanRuntimeGenerationController::ArmStagedRuntimeOutputCandidate(
    const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  if (!scope.IsValid() || !correlation.IsValid() ||
      scope.request.participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
      !m_stagedSuccessor || m_stagedSuccessor->stale ||
      !m_stagedSuccessor->candidate || !m_stagedSuccessor->outputRequest ||
      m_stagedSuccessor->preparationIntent ||
      *m_stagedSuccessor->outputRequest != scope.request)
    return false;

  auto& staged = *m_stagedSuccessor;
  if (staged.presentationArm == VulkanRuntimePresentationArmState::ARMED)
  {
    return staged.outputCandidateScope && *staged.outputCandidateScope == scope &&
           staged.presentationCorrelation == correlation &&
           m_host.IsRuntimeOutputCandidateArmCurrent(scope, correlation);
  }
  if (staged.presentationArm != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION ||
      staged.presentationCorrelation || staged.outputCandidateScope ||
      staged.candidate->OwnerInstanceIdentity() != scope.runtimeCandidateOwner ||
      staged.candidate->Generation() != scope.runtimeGeneration ||
      !staged.realizationKey || !staged.candidate->RealizationKey() ||
      *staged.realizationKey != *staged.candidate->RealizationKey() ||
      staged.recipeRevision != m_recipeRevision ||
      !RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe))
    return false;

  const auto& policy = staged.candidate->OutputPolicy();
  const auto& environment = staged.candidate->OutputEnvironment();
  const auto qualification = QualifyGuiOnlyOutputCandidate(scope.request, *staged.candidate);
  const auto latest = m_host.AcquireSnapshot();
  if (!policy || !environment || !qualification ||
      !qualification->IsValidFor(scope.request) ||
      qualification->presentationGeneration != scope.presentationGeneration ||
      qualification->presentationIdentity != scope.presentationIdentity ||
      qualification->imageDescriptionResourceGeneration !=
          scope.imageDescriptionResourceGeneration ||
      qualification->nativeLinearSdr != scope.nativeLinearSdr ||
      qualification->nativeLinearHdr != scope.nativeLinearHdr ||
      qualification->guiTargetPoolGeneration != scope.guiResourceGeneration ||
      qualification->executionContextGeneration != scope.executionContextGeneration ||
      OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} !=
          scope.outputPolicy ||
      environment->Identity() != scope.outputEnvironment ||
      staged.candidate->OutputPresentationTargetGeneration() !=
          scope.presentationGeneration.value ||
      staged.candidate->OutputPresentationTargetIdentity() != scope.presentationIdentity ||
      !latest || !SnapshotMatchesRuntime(*latest, *staged.candidate) ||
      !m_host.IsRuntimeOutputCandidateArmCurrent(scope, correlation) ||
      !staged.candidate->SetOutputTransitionProvenance(correlation))
    return false;

  staged.outputCandidateScope = scope;
  staged.presentationCorrelation = correlation;
  staged.presentationArm = VulkanRuntimePresentationArmState::ARMED;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} presentationArm=ARMED "
      "participant=GUI_ONLY request={} correlation={}:{} targetGeneration={} surfaceGeneration={} "
      "imageDescriptionGeneration={} guiGeneration={} targetRequirement=NOT_REQUIRED",
      scope.runtimeCandidateOwner.value, scope.runtimeGeneration, scope.request.generation,
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
      scope.presentationGeneration.value, scope.surfaceResourceGeneration,
      scope.imageDescriptionResourceGeneration, scope.guiResourceGeneration);
  return true;
}

bool VulkanRuntimeGenerationController::ArmStagedSdrVideoGuiCandidate(
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  // TEMPORARY DIAGNOSTIC: name the first condition that rejects collector SDR VIDEO_GUI arming.
  static const char* lastRejection = nullptr;
  const auto reject = [this, correlation](const char* reason) noexcept {
    if (reason != lastRejection)
    {
      lastRejection = reason;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-EXECUTION route=COLLECTOR_SDR_VIDEO_GUI arm=REJECTED stage=CONTROLLER "
          "candidate={} correlation={}:{} reason={}",
          m_stagedSuccessor && m_stagedSuccessor->candidate
              ? m_stagedSuccessor->candidate->OwnerInstanceIdentity().value
              : 0,
          correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration, reason);
    }
    return false;
  };
  if (!correlation.IsValid())
    return reject("CONTROLLER: !correlation.IsValid()");
  if (m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE)
    return reject("CONTROLLER: m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE");
  if (!m_currentRuntime)
    return reject("CONTROLLER: !m_currentRuntime");
  if (!m_stagedSuccessor)
    return reject("CONTROLLER: !m_stagedSuccessor");
  if (m_stagedSuccessor->stale)
    return reject("CONTROLLER: m_stagedSuccessor->stale");
  if (!m_stagedSuccessor->candidate)
    return reject("CONTROLLER: !m_stagedSuccessor->candidate");
  if (!m_stagedSuccessor->outputRequest)
    return reject("CONTROLLER: !m_stagedSuccessor->outputRequest");
  if (m_stagedSuccessor->preparationIntent)
    return reject("CONTROLLER: m_stagedSuccessor->preparationIntent");
  if (m_stagedSuccessor->outputCandidateScope)
    return reject("CONTROLLER: m_stagedSuccessor->outputCandidateScope");
  if (m_recipe.videoOutputPreparationIntent)
    return reject("CONTROLLER: m_recipe.videoOutputPreparationIntent");
  if ((m_stagedSuccessor->presentationArm !=
           VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
       m_stagedSuccessor->presentationArm != VulkanRuntimePresentationArmState::ARMED))
    return reject("CONTROLLER: (m_stagedSuccessor->presentationArm != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION && m_stagedSuccessor->presentationArm != VulkanRuntimePresentationArmState:");

  auto& staged = *m_stagedSuccessor;
  auto& candidate = *staged.candidate;
  const auto& request = *staged.outputRequest;
  if (!request.IsValid())
    return reject("CONTROLLER: !request.IsValid()");
  if (request.domain != RuntimeOutputDomain::SDR)
    return reject("CONTROLLER: request.domain != RuntimeOutputDomain::SDR");
  if (request.participants != RuntimeOutputParticipants::VIDEO_GUI)
    return reject("CONTROLLER: request.participants != RuntimeOutputParticipants::VIDEO_GUI");
  if (m_recipe.runtimeOutputRequest != request)
    return reject("CONTROLLER: m_recipe.runtimeOutputRequest != request");
  if (m_recipe.outputTransitionCorrelation != correlation)
    return reject("CONTROLLER: m_recipe.outputTransitionCorrelation != correlation");
  if ((staged.presentationCorrelation && staged.presentationCorrelation != correlation))
    return reject("CONTROLLER: (staged.presentationCorrelation && staged.presentationCorrelation != correlation)");
  if (staged.recipeRevision != m_recipeRevision)
    return reject("CONTROLLER: staged.recipeRevision != m_recipeRevision");
  if (!staged.realizationKey)
    return reject("CONTROLLER: !staged.realizationKey");
  if (!candidate.RealizationKey())
    return reject("CONTROLLER: !candidate.RealizationKey()");
  if (*staged.realizationKey != *candidate.RealizationKey())
    return reject("CONTROLLER: *staged.realizationKey != *candidate.RealizationKey()");
  if (!candidate.OwnerInstanceIdentity().IsValid())
    return reject("CONTROLLER: !candidate.OwnerInstanceIdentity().IsValid()");
  if (candidate.Generation() == 0)
    return reject("CONTROLLER: candidate.Generation() == 0");
  if (candidate.RuntimeOutputRequestProvenance() != request)
    return reject("CONTROLLER: candidate.RuntimeOutputRequestProvenance() != request");
  if ((candidate.OutputTransitionProvenance() &&
       candidate.OutputTransitionProvenance() != correlation))
    return reject("CONTROLLER: (candidate.OutputTransitionProvenance() && candidate.OutputTransitionProvenance() != correlation)");
  if (!candidate.OutputPolicy())
    return reject("CONTROLLER: !candidate.OutputPolicy()");
  if (!candidate.OutputPolicy()->IsValid())
    return reject("CONTROLLER: !candidate.OutputPolicy()->IsValid()");
  if (candidate.OutputPolicy()->encoding != OutputSurfaceEncoding::SDR)
    return reject("CONTROLLER: candidate.OutputPolicy()->encoding != OutputSurfaceEncoding::SDR");
  if (candidate.OutputPolicy()->outputPrimaries != OutputColorPrimaries::BT709)
    return reject("CONTROLLER: candidate.OutputPolicy()->outputPrimaries != OutputColorPrimaries::BT709");
  if (*candidate.OutputPolicy() != m_recipe.outputPolicy)
    return reject("CONTROLLER: *candidate.OutputPolicy() != m_recipe.outputPolicy");
  if (!candidate.OutputEnvironment())
    return reject("CONTROLLER: !candidate.OutputEnvironment()");
  if (candidate.OutputEnvironment()->Identity() != m_recipe.outputEnvironment.Identity())
    return reject("CONTROLLER: candidate.OutputEnvironment()->Identity() != m_recipe.outputEnvironment.Identity()");
  if (!candidate.IsPreparedWithoutPresentation())
    return reject("CONTROLLER: !candidate.IsPreparedWithoutPresentation()");
  if (!candidate.WaylandTarget())
    return reject("CONTROLLER: !candidate.WaylandTarget()");
  if (candidate.WaylandTarget()->Target().IsReady())
    return reject("CONTROLLER: candidate.WaylandTarget()->Target().IsReady()");
  if (candidate.PresentationGraph())
    return reject("CONTROLLER: candidate.PresentationGraph()");
  if (candidate.PresentationCommitEntered())
    return reject("CONTROLLER: candidate.PresentationCommitEntered()");
  if (!candidate.HasQualifiedPrePresentationSdrVideoOutput())
    return reject("CONTROLLER: !candidate.HasQualifiedPrePresentationSdrVideoOutput()");
  if (!candidate.RequiresCandidateVideoExecution())
    return reject("CONTROLLER: !candidate.RequiresCandidateVideoExecution()");
  if (!candidate.IsCandidateVideoExecutionReady())
    return reject("CONTROLLER: !candidate.IsCandidateVideoExecutionReady()");
  if (!candidate.HasCompletedVideoSdrOutputForPresentation())
    return reject("CONTROLLER: !candidate.HasCompletedVideoSdrOutputForPresentation()");
  if (!staged.executionPublished)
    return reject("CONTROLLER: !staged.executionPublished");

  const auto latest = m_host.AcquireSnapshot();
  if (!latest)
    return reject("CONTROLLER: !latest");
  if (!latest->drawableGeneration.IsValid())
    return reject("CONTROLLER: !latest->drawableGeneration.IsValid()");
  if (!SnapshotMatchesRuntime(*latest, candidate))
    return reject("CONTROLLER: !SnapshotMatchesRuntime(*latest, candidate)");
  if (!RuntimeMatchesDesiredRecipe(candidate, m_recipe, correlation))
    return reject("CONTROLLER: !RuntimeMatchesDesiredRecipe(candidate, m_recipe, correlation)");
  if (!m_host.IsSdrVideoGuiCandidateCorrelationCurrent(candidate, request, correlation))
    return reject("CONTROLLER: !m_host.IsSdrVideoGuiCandidateCorrelationCurrent(candidate, request, correlation)");

  if (staged.presentationArm == VulkanRuntimePresentationArmState::ARMED)
    return staged.presentationCorrelation == correlation &&
           candidate.OutputTransitionProvenance() == correlation;



  if (!candidate.OutputTransitionProvenance() &&
      !candidate.SetOutputTransitionProvenance(correlation))
    return reject("CONTROLLER: !candidate.OutputTransitionProvenance() && !candidate.SetOutputTransitionProvenance(correlation)");




  staged.presentationCorrelation = correlation;
  staged.presentationArm = VulkanRuntimePresentationArmState::ARMED;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} presentationArm=ARMED "
      "route=COLLECTOR_SDR_VIDEO_GUI correlation={}:{} recipeRevision={} "
      "environment={}:{} targetGeneration={} surfaceGeneration={} drawable={} "
      "candidateOutputComplete=true presentationAuthority=UNCHANGED",
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
      staged.recipeRevision, candidate.OutputEnvironment()->Identity().displayGeneration,
      candidate.OutputEnvironment()->Identity().settingsGeneration,
      candidate.OutputPresentationTargetGeneration(),
      candidate.OutputPresentationTargetIdentity().surface.generation,
      candidate.OutputPresentationTargetIdentity().drawable.value);
  lastRejection = nullptr;
  return true;
}

VulkanRuntimeExecutionHandoffResult
VulkanRuntimeGenerationController::HandoffArmedRuntimeOutputCandidate(
    const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  if (m_host.NativeDisplayMutationInProgress())
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CONTROLLER_STATE;
  if (!scope.IsValid() || !correlation.IsValid() || !m_stagedSuccessor ||
      m_stagedSuccessor->stale || !m_stagedSuccessor->candidate ||
      !m_stagedSuccessor->executionRecord || !m_currentRuntime ||
      m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
      m_state.ShutdownRequested() || m_retainedPredecessor)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION-HANDOFF result=REJECTED reason=CONTROLLER_STATE "
        "scopeValid={} correlationValid={} stagedPresent={} candidatePresent={} "
        "recordPresent={} currentPresent={} state={} shutdown={} retainedPredecessor={}",
        scope.IsValid(), correlation.IsValid(), m_stagedSuccessor.has_value(),
        m_stagedSuccessor && static_cast<bool>(m_stagedSuccessor->candidate),
        m_stagedSuccessor && static_cast<bool>(m_stagedSuccessor->executionRecord),
        m_currentRuntime != nullptr, static_cast<int>(m_state.CurrentState()),
        m_state.ShutdownRequested(), m_retainedPredecessor != nullptr);
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CONTROLLER_STATE;
  }

  auto& staged = *m_stagedSuccessor;
  auto& candidate = *staged.candidate;
  const auto qualification = staged.outputRequest
                                 ? QualifyGuiOnlyOutputCandidate(*staged.outputRequest, candidate)
                                 : std::nullopt;
  const auto policy = candidate.OutputPolicy();
  const auto environment = candidate.OutputEnvironment();
  const bool requestMatches = staged.outputRequest && *staged.outputRequest == scope.request &&
                              scope.request.IsValid() &&
                              scope.request.participants == RuntimeOutputParticipants::GUI_ONLY;
  if (!requestMatches)
  {
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CANDIDATE_REQUEST;
  }
  if (staged.preparationIntent || staged.outputCandidateScope != scope)
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CANDIDATE_SCOPE;
  if (staged.presentationCorrelation != correlation ||
      staged.presentationArm != VulkanRuntimePresentationArmState::ARMED)
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CANDIDATE_ARM;
  if (staged.recipeRevision != m_recipeRevision)
    return VulkanRuntimeExecutionHandoffResult::REJECTED_RECIPE_REVISION;
  if (m_recipe.runtimeOutputRequest != staged.outputRequest)
    return VulkanRuntimeExecutionHandoffResult::REJECTED_RECIPE_REQUEST;

  const bool resourcesMatch =
      candidate.OwnerInstanceIdentity() == scope.runtimeCandidateOwner &&
      candidate.Generation() == scope.runtimeGeneration && staged.realizationKey &&
      candidate.RealizationKey() && *staged.realizationKey == *candidate.RealizationKey() &&
      candidate.OutputTransitionProvenance() == correlation &&
      candidate.OutputPresentationTargetGeneration() == scope.presentationGeneration.value &&
      candidate.OutputPresentationTargetIdentity() == scope.presentationIdentity && policy &&
      OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} ==
          scope.outputPolicy && environment && environment->Identity() == scope.outputEnvironment &&
      qualification && qualification->IsValidFor(scope.request) &&
      qualification->presentationGeneration == scope.presentationGeneration &&
      qualification->presentationIdentity == scope.presentationIdentity &&
      qualification->imageDescriptionResourceGeneration ==
          scope.imageDescriptionResourceGeneration &&
      qualification->nativeLinearSdr == scope.nativeLinearSdr &&
      qualification->nativeLinearHdr == scope.nativeLinearHdr &&
      qualification->guiTargetPoolGeneration == scope.guiResourceGeneration &&
      qualification->executionContextGeneration == scope.executionContextGeneration;
  if (!resourcesMatch)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION-HANDOFF result=REJECTED reason=CANDIDATE_RESOURCES "
        "ownerMatch={} runtimeMatch={} realizationMatch={} ptaGenerationMatch={} "
        "ptaIdentityMatch={} policyMatch={} environmentMatch={} qualificationValid={} "
        "qualificationPtaMatch={} imageDescriptionGenerationMatch={} "
        "guiGenerationMatch={} executionGenerationMatch={}",
        candidate.OwnerInstanceIdentity() == scope.runtimeCandidateOwner,
        candidate.Generation() == scope.runtimeGeneration,
        staged.realizationKey && candidate.RealizationKey() &&
            *staged.realizationKey == *candidate.RealizationKey(),
        candidate.OutputPresentationTargetGeneration() == scope.presentationGeneration.value,
        candidate.OutputPresentationTargetIdentity() == scope.presentationIdentity,
        policy && OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} ==
                      scope.outputPolicy,
        environment && environment->Identity() == scope.outputEnvironment,
        qualification && qualification->IsValidFor(scope.request),
        qualification && qualification->presentationGeneration == scope.presentationGeneration &&
            qualification->presentationIdentity == scope.presentationIdentity,
        qualification && qualification->imageDescriptionResourceGeneration ==
                             scope.imageDescriptionResourceGeneration,
        qualification && qualification->guiTargetPoolGeneration == scope.guiResourceGeneration,
        qualification &&
            qualification->executionContextGeneration == scope.executionContextGeneration);
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CANDIDATE_RESOURCES;
  }

  const bool preparationMatches = candidate.IsPreparedWithoutPresentation() &&
                                  candidate.WaylandTarget() &&
                                  !candidate.WaylandTarget()->Target().IsReady() &&
                                  !candidate.IsActive();
  if (!preparationMatches)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION-HANDOFF result=REJECTED reason=CANDIDATE_PREPARATION "
        "preparedWithoutPresentation={} targetPresent={} targetReady={} candidateActive={}",
        candidate.IsPreparedWithoutPresentation(), candidate.WaylandTarget() != nullptr,
        candidate.WaylandTarget() && candidate.WaylandTarget()->Target().IsReady(),
        candidate.IsActive());
    return VulkanRuntimeExecutionHandoffResult::REJECTED_CANDIDATE_PREPARATION;
  }

  const auto latest = m_host.AcquireSnapshot();
  const bool requestRecipeCurrent = m_recipe.runtimeOutputRequest == staged.outputRequest &&
                                    (!m_recipe.outputTransitionCorrelation ||
                                     m_recipe.outputTransitionCorrelation == correlation) &&
                                    candidate.OutputPolicy() &&
                                    *candidate.OutputPolicy() == m_recipe.outputPolicy &&
                                    candidate.OutputEnvironment() &&
                                    candidate.OutputEnvironment()->Identity() ==
                                        m_recipe.outputEnvironment.Identity();
  // The generic GUI request is published before the coordinator creates its transaction
  // correlation. ArmStagedRuntimeOutputCandidate binds that later exact correlation to this
  // candidate. The runtime recipe therefore remains request-scoped, while the staged candidate
  // and PTA/coordinator authorities carry the transaction correlation.
  if (!latest || !SnapshotMatchesRuntime(*latest, candidate) || !requestRecipeCurrent ||
      !m_host.IsRuntimeOutputCandidateArmCurrent(scope, correlation))
    return VulkanRuntimeExecutionHandoffResult::STALE;

  if (staged.executionHandedOff)
  {
    const auto execution = m_executionAuthority->ObserveExecution();
    return execution.active.published &&
                   execution.active.owner == candidate.OwnerInstanceIdentity() &&
                   execution.active.runtimeGeneration == candidate.Generation() &&
                   m_activeExecutionRecord == staged.executionRecord
               ? VulkanRuntimeExecutionHandoffResult::ALREADY_CURRENT
               : VulkanRuntimeExecutionHandoffResult::STALE;
  }

  if (!m_activeExecutionRecord || m_activeExecutionRecord->Runtime() != m_currentRuntime.get() ||
      !m_activeExecutionRecord->OwnerIdentity().IsValid())
    return VulkanRuntimeExecutionHandoffResult::REJECTED_PREDECESSOR_ROUTE;

  const auto execution = m_executionAuthority->ObserveExecution();
  if (!execution.active.published ||
      execution.active.owner != m_currentRuntime->OwnerInstanceIdentity() ||
      execution.active.runtimeGeneration != m_currentRuntime->Generation())
    return VulkanRuntimeExecutionHandoffResult::STALE;

  // Slice 2B changes only executable-route selection. The exact physical predecessor remains
  // m_currentRuntime and PTA::active; no host activation ticket, WSI operation, coordinator
  // promotion, owner-binding promotion, or presentation commit is performed here.
  staged.executionPredecessorRecord = m_activeExecutionRecord;
  if (!m_executionAuthority->HandoffActiveToCandidate(
          staged.executionPredecessorRecord, staged.executionRecord,
          "STAGED_CANDIDATE_EXECUTION_HANDOFF"))
  {
    staged.executionPredecessorRecord.reset();
    return VulkanRuntimeExecutionHandoffResult::STALE;
  }
  m_activeExecutionRecord = staged.executionRecord;
  staged.executionHandedOff = true;
  staged.executionPublished = true;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-EXECUTION-HANDOFF result=EXECUTION_CURRENT request={} "
      "correlation={}:{} predecessorOwner={} predecessorRuntimeGeneration={} "
      "candidateOwner={} candidateRuntimeGeneration={} candidatePtaGeneration={} "
      "physical=PTA_PREPARING predecessorPhysical=PTA_ACTIVE coordinator=PENDING "
      "presentationSubmitted=false",
      scope.request.generation, correlation.coordinatorLifetimeIdentity.value,
      correlation.transitionGeneration, staged.executionPredecessorRecord->OwnerIdentity().value,
      staged.executionPredecessorRecord->RuntimeGeneration(),
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      scope.presentationGeneration.value);
  return VulkanRuntimeExecutionHandoffResult::HANDED_OFF;
}

bool VulkanRuntimeGenerationController::RequiresTerminalDirectWriteTeardown() const noexcept
{
  return (m_currentRuntime && m_currentRuntime->RequiresTerminalDirectWriteTeardown()) ||
         (m_retainedPredecessor && m_retainedPredecessor->RequiresTerminalDirectWriteTeardown()) ||
         (m_stagedSuccessor && m_stagedSuccessor->candidate &&
          m_stagedSuccessor->candidate->RequiresTerminalDirectWriteTeardown());
}

void VulkanRuntimeGenerationController::RequestShutdown() noexcept
{
  m_executionAuthority->ClearProspectiveColorCapabilities();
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
  if (m_pendingFirstPresentationAuthority)
  {
    // Do not revoke execution or forget the sealed physical transaction before its exact native
    // feedback race has been resolved. Progress() consumes PRESENTED first, or commits the
    // prepared post-execution abandonment transaction.
    m_state.RequestShutdown();
    return;
  }
  RevokeStagedSuccessor();
  m_stagedPreparationFailure.reset();
  m_deferredSuccessorAdmission.reset();
  ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                     "REQUEST_SHUTDOWN");
  CancelActivationTransaction();
  m_state.RequestShutdown();
}

bool VulkanRuntimeGenerationController::CanBeginUncorrelatedPqGeometryVideoFrame() const noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  m_lastPqGeometryBootstrapGate.clear();
  if (!m_activationTransaction)
  {
    m_lastPqGeometryBootstrapGate = {0}; // no activation transaction
    static bool loggedNoTransaction{};
    if (!loggedNoTransaction)
    {
      loggedNoTransaction = true;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO, "VULKAN-PQ-GEOMETRY-BOOTSTRAP result=REJECTED reason=NO_ACTIVATION_TRANSACTION");
    }
    return false;
  }
  if (!m_activationTransaction->candidate ||
      !m_activationTransaction->videoOutputPreparationIntent)
  {
    m_lastPqGeometryBootstrapGate = {
        1, static_cast<uint64_t>(m_activationTransaction->candidate != nullptr),
        static_cast<uint64_t>(m_activationTransaction->videoOutputPreparationIntent.has_value())};
    static const char* lastMissing = nullptr;
    const char* reason = !m_activationTransaction->candidate ? "CANDIDATE_ABSENT"
                                                             : "PREPARATION_INTENT_ABSENT";
    if (reason != lastMissing)
    {
      lastMissing = reason;
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-PQ-GEOMETRY-BOOTSTRAP result=REJECTED reason={}",
                                reason);
    }
    return false;
  }

  const auto& transaction = *m_activationTransaction;
  const auto& candidate = *transaction.candidate;
  const auto& intent = *transaction.videoOutputPreparationIntent;
  const auto request = transaction.runtimeOutputRequest;
  const auto targets = m_host.ObservePresentationTargets();
  const auto latest = m_host.AcquireSnapshot();
  const auto candidatePolicy = candidate.OutputPolicy();
  const auto candidateEnvironment = candidate.OutputEnvironment();
  const bool exactAdmittedFrame =
      m_host.IsExactPqGeometryCandidateFrameCurrent(candidate, intent);
  const bool transactionShape = transaction.phase == ActivationTransactionPhase::PREPARING &&
      !transaction.initial && !transaction.correlation &&
      !transaction.outputReservation.IsValid() &&
      !transaction.outputPreparation.physicalActivationPlan.IsValid() &&
      !transaction.outputPreparation.videoOutputPreparation && !m_recipe.outputTransitionCorrelation &&
      m_recipe.videoOutputPreparationIntent == transaction.videoOutputPreparationIntent;
  const bool requestMatches =
      request && request->IsValid() && request->domain == RuntimeOutputDomain::HDR &&
      request->participants == RuntimeOutputParticipants::VIDEO_GUI &&
      m_recipe.runtimeOutputRequest == request && candidate.RuntimeOutputRequestProvenance() == request;
  const bool intentMatches = intent.IsValid() && intent.desiredEncoding == OutputEncoding::PQ_BT2020 &&
      intent.desiredMode == VideoOutputMode::HDR_PQ;
  const bool candidateExecutionReady =
      candidate.RequiresCandidateVideoExecution() && transaction.candidateVideoExecutionPublished &&
      candidate.IsCandidateVideoExecutionReady() && candidate.IsPreparedWithoutPresentation() &&
      candidate.PqOutputGraph() && candidate.PqPresentationGraph() &&
      !candidate.HasCompletedVideoPqOutputForPresentation() &&
      !candidate.OutputTransitionProvenance();
  const bool outputContractMatches = candidatePolicy && candidatePolicy->IsValid() &&
      candidatePolicy->authorityIdentity == intent.outputPolicyAuthorityIdentity &&
      candidatePolicy->generation == intent.outputPolicyGeneration &&
      candidatePolicy->encoding == OutputSurfaceEncoding::PQ &&
      candidatePolicy->outputPrimaries == OutputColorPrimaries::BT2020 &&
      candidateEnvironment && candidateEnvironment->Identity().displayGeneration ==
                                  intent.displayPolicyGeneration &&
      candidateEnvironment->Identity() == m_recipe.outputEnvironment.Identity() &&
      (!intent.outputProcessingIntent ||
       intent.outputProcessingIntent->outputEnvironment == candidateEnvironment->Identity()) &&
      candidate.OutputPresentationTargetGeneration() == intent.presentationTargetGeneration.value &&
      candidate.OutputPresentationTargetIdentity() == intent.presentationTargetIdentity;
  const bool recipeAndSnapshotCurrent = RuntimeMatchesDesiredRecipe(candidate, m_recipe) && latest &&
      SnapshotMatchesRuntime(*latest, candidate);
  const bool exactPreparingTarget = targets.active &&
      targets.preparing && !targets.retiring &&
      targets.active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
      targets.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
      targets.preparing->generation == intent.presentationTargetGeneration &&
      targets.preparing->identity == intent.presentationTargetIdentity &&
      targets.active->identity.surface == targets.preparing->identity.surface &&
      (targets.active->identity.drawable != targets.preparing->identity.drawable ||
       HasExactClosedSameDrawableRecovery(targets)) &&
      targets.active->identity.output == targets.preparing->identity.output &&
      targets.active->identity.formatAlpha == targets.preparing->identity.formatAlpha &&
      latest && latest->drawableGeneration == targets.preparing->identity.drawable;
  // The generation controller is legitimately REALIZING while this exact candidate is being
  // prepared. The independent physical predecessor must remain active and own the ACTIVE PTA
  // target, but requiring the controller's global state to be ACTIVE deadlocks the one source
  // render that creates the candidate's ordinary output correlation.
  const bool predecessorPresent = m_currentRuntime != nullptr;
  const bool predecessorMatchesActiveTarget = predecessorPresent && targets.active &&
      m_currentRuntime->OutputPresentationTargetGeneration() == targets.active->generation.value &&
      m_currentRuntime->OutputPresentationTargetIdentity() == targets.active->identity;
  const bool predecessorRequiredByPresentation = predecessorPresent &&
      m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime);
  // The execution bundle may already be quiescing after the old drawable's work drained. It
  // remains safe to admit this narrowly qualified candidate frame while the bundle is retained
  // as the exact ACTIVE PTA target owner. Candidate frame/ticket checks above authorize only the
  // successor render; this predicate grants no new predecessor work or presentation authority.
  const bool retainedPhysicalPredecessor = !m_state.ShutdownRequested() &&
      predecessorMatchesActiveTarget && predecessorRequiredByPresentation;
  m_lastPqGeometryBootstrapGate = {
      1, static_cast<uint64_t>(transactionShape), static_cast<uint64_t>(requestMatches),
      static_cast<uint64_t>(intentMatches), static_cast<uint64_t>(candidateExecutionReady),
      static_cast<uint64_t>(outputContractMatches),
      static_cast<uint64_t>(recipeAndSnapshotCurrent),
      static_cast<uint64_t>(exactPreparingTarget), static_cast<uint64_t>(exactAdmittedFrame),
      static_cast<uint64_t>(retainedPhysicalPredecessor),
      static_cast<uint64_t>(m_state.ShutdownRequested()), static_cast<uint64_t>(predecessorPresent),
      static_cast<uint64_t>(predecessorMatchesActiveTarget),
      static_cast<uint64_t>(predecessorRequiredByPresentation)};
  const bool exactCandidate = transactionShape && requestMatches && intentMatches &&
      candidateExecutionReady && outputContractMatches && recipeAndSnapshotCurrent &&
      exactPreparingTarget && exactAdmittedFrame && retainedPhysicalPredecessor;
  if (!exactCandidate)
  {
    const std::array<uint64_t, 11> failureKey{
        candidate.OwnerInstanceIdentity().value, candidate.Generation(),
        static_cast<uint64_t>(transactionShape), static_cast<uint64_t>(requestMatches),
        static_cast<uint64_t>(intentMatches), static_cast<uint64_t>(candidateExecutionReady),
        static_cast<uint64_t>(outputContractMatches),
        static_cast<uint64_t>(recipeAndSnapshotCurrent),
        static_cast<uint64_t>(exactPreparingTarget),
        static_cast<uint64_t>(exactAdmittedFrame),
        static_cast<uint64_t>(retainedPhysicalPredecessor)};
    static std::array<uint64_t, 11> lastFailureKey{};
    if (failureKey != lastFailureKey)
    {
      lastFailureKey = failureKey;
      CLog::Log(LOGINFO,
                "VULKAN-PQ-GEOMETRY-BOOTSTRAP result=WAITING gate=EXACT_FRAME groups="
                "transaction:{} request:{} intent:{} candidate:{} output:{} recipeSnapshot:{} "
                "PTA:{} admittedFrame:{} physicalPredecessor:{} owner={} runtimeGeneration={} "
                "intentSource={}:{}:{} latest={} admitted={}",
                transactionShape, requestMatches, intentMatches, candidateExecutionReady,
                outputContractMatches, recipeAndSnapshotCurrent, exactPreparingTarget,
                exactAdmittedFrame, retainedPhysicalPredecessor,
                candidate.OwnerInstanceIdentity().value, candidate.Generation(),
                intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
                intent.sourceIdentity.timelineGeneration, LatestRequestedGeneration(),
                AdmittedGeneration());
    }
  }
  return exactCandidate;
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ProgressBeforeRender() noexcept
{
  m_host.ProgressRuntimeStateBeforeRender();
  return Progress();
}

bool VulkanRuntimeGenerationController::BeginRender() noexcept
{
  return BeginRenderAfterProgress(ProgressBeforeRender());
}

bool VulkanRuntimeGenerationController::BeginRenderAfterProgress(
    VulkanRuntimeGenerationProgress progress) noexcept
{
  const bool generationAdmitted = CanBeginRender(AdmittedGeneration());
  // A PREPARING same-domain PQ geometry successor needs one exact source render to create its
  // normal coordinator correlation. Progress() deliberately remains WAITING until that frame
  // appears, so admit only this candidate-owned render opportunity while the physical
  // predecessor is still current. This opens no output reservation or native presentation path.
  const bool uncorrelatedPqFrame =
      progress == VulkanRuntimeGenerationProgress::WAITING &&
      CanBeginUncorrelatedPqGeometryVideoFrame();
  const bool baseRenderEntered = uncorrelatedPqFrame ||
      (progress == VulkanRuntimeGenerationProgress::CURRENT && generationAdmitted);
  const bool baseRenderReady = baseRenderEntered && m_host.BeginBaseRender();

  auto* gui = m_currentRuntime ? m_currentRuntime->GuiGraph() : nullptr;
  const auto guiState = gui ? static_cast<uint64_t>(gui->Frame().State()) : UINT64_MAX;
  const bool guiDefined = gui && gui->Frame().HasDefinedContent();
  std::vector<uint64_t> key{
      static_cast<uint64_t>(progress), static_cast<uint64_t>(m_state.CurrentState()),
      AdmittedGeneration(), LatestRequestedGeneration(),
      m_currentRuntime ? m_currentRuntime->OwnerInstanceIdentity().value : 0,
      m_currentRuntime ? m_currentRuntime->Generation() : 0,
      m_currentRuntime ? static_cast<uint64_t>(m_currentRuntime->State()) : UINT64_MAX,
      gui != nullptr, guiState, guiDefined, m_pendingFirstPresentationAuthority.has_value(),
      static_cast<uint64_t>(m_firstPresentationAttemptState), generationAdmitted,
      baseRenderEntered, baseRenderReady,
      uncorrelatedPqFrame,
      reinterpret_cast<uint64_t>(LastProgressFailureReason())};
  key.insert(key.end(), m_lastPqGeometryBootstrapGate.begin(),
             m_lastPqGeometryBootstrapGate.end());
  // A refusal ends a pass with nothing rendered; record it, and the admission that ends it, in
  // ordinary flights. Steady admissions are not logged: their key follows the GUI executor
  // state, which changes every frame.
  const bool logBeginRender =
      key != m_lastBeginRenderDiagnostic && (!baseRenderReady || m_lastBeginRenderRefused);
  m_lastBeginRenderRefused = !baseRenderReady;
  if (logBeginRender)
  {
    const char* reason = progress != VulkanRuntimeGenerationProgress::CURRENT
                             ? (uncorrelatedPqFrame ? "EXACT_PQ_GEOMETRY_VIDEO_BOOTSTRAP"
                                                    : "CONTROLLER_PROGRESS_NOT_CURRENT")
                         : !generationAdmitted && !uncorrelatedPqFrame
                             ? "GENERATION_ADMISSION_REJECTED"
                         : !baseRenderReady ? "BASE_RENDER_REJECTED"
                                            : "ADMITTED";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-BEGIN-RENDER result={} reason={} progressReason={} controllerProgress={} "
        "generationState={} admittedDrawable={} latestDrawable={} runtimeOwner={} "
        "runtimeGeneration={} runtimeState={} guiPresent={} guiExecutorState={} "
        "guiContentDefined={} firstPresentationAuthority={} firstAttemptState={} "
        "generationAdmitted={} baseRenderEntered={} baseRenderReady={} "
        "uncorrelatedPqVideoBootstrap={}",
        baseRenderReady, reason, LastProgressFailureReason(), static_cast<int>(progress),
        GenerationStateName(m_state.CurrentState()), AdmittedGeneration(),
        LatestRequestedGeneration(),
        m_currentRuntime ? m_currentRuntime->OwnerInstanceIdentity().value : 0,
        m_currentRuntime ? m_currentRuntime->Generation() : 0,
        m_currentRuntime ? static_cast<int>(m_currentRuntime->State()) : -1, gui != nullptr,
        gui ? static_cast<int>(gui->Frame().State()) : -1, guiDefined,
        m_pendingFirstPresentationAuthority.has_value(),
        static_cast<int>(m_firstPresentationAttemptState), generationAdmitted, baseRenderEntered,
        baseRenderReady, uncorrelatedPqFrame);
  }
  // Keep the test-visible snapshot current even when an unchanged refusal is correctly
  // suppressed from the flight log.
  m_lastBeginRenderDiagnostic = std::move(key);
  return baseRenderReady;
}

bool VulkanRuntimeGenerationController::HasPresentationTransitionInFlight() const noexcept
{
  using State = VulkanRuntimeGenerationState::State;
  return m_activationTransaction || m_pendingFirstPresentationAuthority ||
         m_discardedGeometrySuccessorRetirement ||
         m_state.CurrentState() == State::QUIESCING || m_state.CurrentState() == State::REALIZING ||
         (m_stagedSuccessor && (m_stagedSuccessor->executionHandedOff ||
                                m_stagedSuccessor->outputPreparation.deferralBegun ||
                                m_stagedSuccessor->outputPreparation.destructiveAttemptBegun ||
                                m_stagedSuccessor->outputReservation.IsValid()));
}

bool VulkanRuntimeGenerationController::HasUnreleasedVideoActivation() const noexcept
{
  if (m_discardedGeometrySuccessorRetirement &&
      m_discardedGeometrySuccessorRetirement->releaseForFreshPreparation &&
      m_discardedGeometrySuccessorRetirement->activationTicket)
    return true;
  const auto& pending = m_pendingFirstPresentationAuthority;
  if (!pending || !pending->videoOutputActivationAuthority ||
      !pending->reservation.IsValid())
    return false;

  const auto& intent = pending->videoOutputActivationAuthority->intent;
  const bool preservedPq =
      intent.desiredMode == KODI::VIDEO::VideoOutputMode::HDR_PQ &&
      pending->preservedPredecessorBacking.has_value();
  const bool destructiveNativeSdr =
      intent.desiredMode == KODI::VIDEO::VideoOutputMode::SDR &&
      intent.desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      pending->predecessorBacking ==
          PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED &&
      pending->predecessorTarget && pending->plan.predecessorRuntimeIdentity;
  return preservedPq || destructiveNativeSdr;
}

bool VulkanRuntimeGenerationController::NeedsTerminalVideoActivationProgress() noexcept
{
  return m_pendingFirstPresentationAuthority && HasUnreleasedVideoActivation() &&
         m_host.IsTerminalVideoActivationWithdrawal(
             m_pendingFirstPresentationAuthority->reservation.correlation);
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::Progress() noexcept
{
  const ScopeExit refreshPendingEnvironmentTransition{[this] {
    RefreshPendingEnvironmentTransitionObservation();
    if (m_state.ShutdownRequested() ||
        m_state.CurrentState() == VulkanRuntimeGenerationState::State::UNAVAILABLE)
      m_executionAuthority->ClearProspectiveColorCapabilities();
  }};
  using State = VulkanRuntimeGenerationState::State;
  // Keep the entry observation used by diagnostics as the same immutable snapshot consumed by
  // this progression pass. Acquiring a second host snapshot here was observable to test hosts and
  // could describe a later native state than the diagnostic immediately above it.
  const auto snapshot = m_host.AcquireSnapshot();
  // Only the non-steady-state owner path validates recovery planning evidence.
  if (m_state.CurrentState() != State::ACTIVE || m_discardedGeometrySuccessorRetirement)
    m_executionAuthority->ValidateProspectiveColorCapabilities(
        snapshot ? snapshot->physicalDeviceIdentity : std::nullopt);

  // J6E5FB: observe the exact progression entry even when an early activation guard bypasses
  // normal progression. The captured snapshot is also reused below if this pass proceeds.
  {
    const uint64_t nativeDrawable =
        snapshot && snapshot->drawableGeneration.IsValid()
            ? snapshot->drawableGeneration.value : 0;
    const uint64_t nativeWidth = snapshot ? snapshot->guiExtent.width : 0;
    const uint64_t nativeHeight = snapshot ? snapshot->guiExtent.height : 0;
    const uint64_t realizedDrawable =
        m_currentRuntime && m_currentRuntime->RealizationKey()
            ? m_currentRuntime->RealizationKey()->drawable.value : 0;

    const std::vector<uint64_t> key{
        reinterpret_cast<uint64_t>(this),
        static_cast<uint64_t>(m_state.CurrentState()),
        m_state.AdmittedGeneration(),
        m_state.LatestRequestedGeneration(),
        nativeDrawable,
        nativeWidth,
        nativeHeight,
        realizedDrawable,
        static_cast<uint64_t>(m_activationTransaction.has_value()),
        static_cast<uint64_t>(m_pendingFirstPresentationAuthority.has_value()),
        static_cast<uint64_t>(m_pendingFirstPresentationOutcome.has_value()),
        static_cast<uint64_t>(m_state.ShutdownRequested()),
        static_cast<uint64_t>(m_hasRecipe)};

    static std::vector<uint64_t> previousKey;
    if (key != previousKey)
    {
      previousKey = key;
      const char* guard =
          m_activationTransaction
              ? "ACTIVATION_TRANSACTION"
              : m_pendingFirstPresentationAuthority
                    ? "FIRST_PRESENTATION_AUTHORITY"
                    : m_state.ShutdownRequested()
                          ? "SHUTDOWN"
                          : !m_hasRecipe
                                ? "NO_RECIPE"
                                : !nativeDrawable
                                      ? "NATIVE_SNAPSHOT_UNAVAILABLE"
                                      : "NORMAL_PROGRESSION";

      CLog::Log(
          LOGINFO,
          "J6E5FB-PROGRESS guard={} state={} admitted={} latest={} "
          "nativeDrawable={} nativeExtent={}x{} realizedDrawable={} "
          "activation={} firstAuthority={} firstOutcome={} shutdown={} recipe={}",
          guard, static_cast<int>(m_state.CurrentState()),
          m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration(),
          nativeDrawable, nativeWidth, nativeHeight, realizedDrawable,
          m_activationTransaction.has_value(),
          m_pendingFirstPresentationAuthority.has_value(),
          m_pendingFirstPresentationOutcome.has_value(),
          m_state.ShutdownRequested(), m_hasRecipe);
    }
  }

  if (m_activationTransaction)
    return ContinueActivationTransaction();

  // A shutdown requested from inside the no-fail publication callback takes effect only after
  // that complete host/runtime publication has returned to its caller.
  ConsumeDeferredShutdownRequest();

  // The candidate is already execution-current, but its exact physical activation remains
  // unresolved until compositor evidence or an exact cancellation wins. This must run before the
  // ordinary shutdown drain so a won PRESENTED result is never rewritten as cancellation.
  if (m_pendingFirstPresentationAuthority)
  {
    if (m_pendingFirstPresentationOutcome == FirstPresentationOutcome::PRESENTED)
      return CommitPresentedFirstPresentation();

    const bool consumingDiscardedOutcome =
        m_pendingFirstPresentationOutcome == FirstPresentationOutcome::DISCARDED;
    if (consumingDiscardedOutcome)
    {
      const uint64_t discardedFeedbackId = m_firstPresentationFeedbackId;
      m_firstPresentationFeedbackId = 0;
      m_pendingFirstPresentationOutcome.reset();
      m_firstPresentationAttemptState = FirstPresentationAttemptState::DISCARDED;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "PRESENTATION_ATTEMPT state=DISCARDED_CONSUMED feedbackId={} retry=REVALIDATE "
          "activationAuthority=RETAINED",
          discardedFeedbackId);
    }

    // The drawable is not the whole realization identity. A published environment can
    // invalidate an admitted PQ video activation without changing its drawable. The exact
    // cancelled activation must then retire before any fresh output request is admitted.
    // The host snapshot carries published environment authority; recipe admission can
    // legitimately be deferred by the very activation being retired.
    const auto activeEnvironment = m_currentRuntime ? m_currentRuntime->OutputEnvironment()
                                                   : std::nullopt;
    const bool sameDrawablePqActivation =
        snapshot && m_pendingFirstPresentationAuthority->videoOutputActivationAuthority &&
        m_pendingFirstPresentationAuthority->videoOutputActivationAuthority->intent.desiredMode ==
            KODI::VIDEO::VideoOutputMode::HDR_PQ &&
        m_pendingFirstPresentationAuthority->preservedPredecessorBacking &&
        m_pendingFirstPresentationAuthority->candidateTarget.identity.surface ==
            snapshot->surfaceIdentity &&
        m_pendingFirstPresentationAuthority->candidateTarget.identity.drawable ==
            snapshot->drawableGeneration && activeEnvironment &&
        snapshot->outputEnvironmentIdentity.IsValid();
    const bool sameDrawableEnvironmentRecovery =
        sameDrawablePqActivation && activeEnvironment->Identity() != snapshot->outputEnvironmentIdentity;
    // A discarded VIDEO_GUI attempt can finish GPU/WSI ownership before physical promotion.
    // Once its transaction-retained output has been released, retrying the same immutable seal
    // cannot produce another frame. Recover through the existing exact cancellation/retirement
    // path, even when the drawable and environment have not changed. The retirement receipt,
    // not absence of the output alone, must establish that the discarded attempt is terminal.
    const auto* const activation = m_pendingFirstPresentationAuthority->videoOutputActivationAuthority
                                      ? &*m_pendingFirstPresentationAuthority->videoOutputActivationAuthority
                                      : nullptr;
    const auto* const graph = m_currentRuntime ? m_currentRuntime->PqPresentationGraph() : nullptr;
    // Consume compositor feedback as its own owner transition. Automatic lost-output
    // recovery is selected on the next owner progression, after exact output/retirement
    // state and any queued replacement request can be observed again. Explicit environment,
    // geometry and terminal-withdrawal recovery retain their existing immediate precedence.
    const bool sameDrawableDiscardedOutputRecovery =
        !consumingDiscardedOutcome && sameDrawablePqActivation &&
        m_firstPresentationAttemptState == FirstPresentationAttemptState::DISCARDED &&
        activation && activation->candidatePreparation.outputIdentity.retentionLeaseIdentity &&
        graph && !graph->RetainedFirstCandidateVideoOutput();
    // Stop can revoke the entire colour-policy publication before the terminal
    // RenderManager handoff. The sealed activation and exact withdrawal evidence,
    // not a prospective native realization, authorize its cancellation.
    const bool terminalVideoWithdrawal = NeedsTerminalVideoActivationProgress();
    const bool releaseForFreshPreparation =
        terminalVideoWithdrawal || sameDrawableEnvironmentRecovery ||
        sameDrawableDiscardedOutputRecovery;
    if (!m_state.ShutdownRequested() &&
        (terminalVideoWithdrawal ||
         (snapshot && snapshot->drawableGeneration.IsValid() &&
          (sameDrawableEnvironmentRecovery || sameDrawableDiscardedOutputRecovery ||
           m_pendingFirstPresentationAuthority->candidateTarget.identity.drawable !=
               snapshot->drawableGeneration))))
    {
      const auto targets = m_host.ObservePresentationTargets();
      if (!targets.active)
      {
        m_lastProgressFailureReason = "FIRST_PRESENTATION_GEOMETRY_ACTIVE_TARGET_UNAVAILABLE";
        return VulkanRuntimeGenerationProgress::WAITING;
      }
      if (!terminalVideoWithdrawal &&
          (targets.active->identity.surface != snapshot->surfaceIdentity ||
           (!sameDrawableEnvironmentRecovery && !sameDrawableDiscardedOutputRecovery &&
            targets.active->identity.drawable == snapshot->drawableGeneration)))
      {
        m_lastProgressFailureReason = "FIRST_PRESENTATION_GEOMETRY_TARGET_IDENTITY_MISMATCH";
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }

      // A terminal withdrawal does not nominate a successor. The exact physical
      // predecessor identity is only the retained retirement record's anchor.
      auto successorIdentity = targets.active->identity;
      if (!terminalVideoWithdrawal)
        successorIdentity.drawable = snapshot->drawableGeneration;
      if (!successorIdentity.IsValid())
      {
        m_lastProgressFailureReason = "FIRST_PRESENTATION_GEOMETRY_SUCCESSOR_IDENTITY_INVALID";
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      if (!m_pendingFirstPresentationAuthority->hostTicket.presentation)
      {
        m_lastProgressFailureReason = "FIRST_PRESENTATION_GEOMETRY_TICKET_ABSENT";
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }

      if (m_firstPresentationFeedbackId == 0 && !m_pendingFirstPresentationOutcome &&
          m_firstPresentationAttemptState == FirstPresentationAttemptState::READY)
      {
        static_cast<void>(BeginUnsubmittedPqVideoGuiGeometrySupersession(
            *m_pendingFirstPresentationAuthority->hostTicket.presentation, successorIdentity,
            false, releaseForFreshPreparation));
        // Cancellation may wait on ordinary RenderManager/GPU retirement. The detached
        // retirement record and its owner notifications provide the next progression edges.
        return VulkanRuntimeGenerationProgress::WAITING;
      }

      if (m_firstPresentationFeedbackId == 0 && !m_pendingFirstPresentationOutcome &&
          m_firstPresentationAttemptState == FirstPresentationAttemptState::DISCARDED)
      {
        const auto& pending = *m_pendingFirstPresentationAuthority;
        // A GUI-only geometry replacement has no video activation or PQ output seal.
        // A discard can arrive after the final configure; the owner must reconcile
        // the candidate and retry exact target supersession without another configure.
        if (pending.provenance == FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
        {
          if (!snapshot || !IsPendingFirstPresentationAuthorityCurrent(pending) ||
              pending.candidateTarget.identity.surface != snapshot->surfaceIdentity ||
              !m_currentRuntime ||
              !m_currentRuntime->ProgressDiscardedGuiGeometryPresentationRetirement(
                  pending.candidateTarget.generation, pending.candidateTarget.identity))
          {
            m_lastProgressFailureReason = "DISCARDED_GUI_GEOMETRY_RETIREMENT_PENDING";
            return VulkanRuntimeGenerationProgress::WAITING;
          }
          // The host uses the same revocation and PTA transaction as a configure.
          // It may consume pending, so do not access that reference after the call.
          if (!m_host.RetryDiscardedGuiGeometrySupersession(*snapshot))
            m_lastProgressFailureReason = "DISCARDED_GUI_GEOMETRY_NOMINATION_PENDING";
          return VulkanRuntimeGenerationProgress::WAITING;
        }
        const auto* const activation = pending.videoOutputActivationAuthority
                                          ? &*pending.videoOutputActivationAuthority
                                          : nullptr;
        const auto output = activation
                                ? activation->candidatePreparation.outputIdentity
                                      .AsPresentationOutputIdentity()
                                : std::nullopt;
        const auto* const outputIdentity = activation
                                               ? &activation->candidatePreparation.outputIdentity
                                               : nullptr;
        const bool terminalNativeSdr =
            terminalVideoWithdrawal && activation && activation->IsValid() &&
            activation->intent.desiredMode == KODI::VIDEO::VideoOutputMode::SDR &&
            activation->intent.desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
            pending.predecessorBacking ==
                PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED;

        if (terminalNativeSdr)
        {
          if (!m_currentRuntime || !pending.hostTicket.presentation ||
              !m_currentRuntime->ProgressTerminalSdrVideoPresentationRetirement(
                  pending.candidateTarget.generation,
                  pending.candidateTarget.identity,
                  activation->candidatePreparation.outputIdentity.target))
          {
            m_lastProgressFailureReason = "TERMINAL_SDR_NATIVE_RETIREMENT_PENDING";
            return VulkanRuntimeGenerationProgress::WAITING;
          }

          static_cast<void>(BeginUnsubmittedPqVideoGuiGeometrySupersession(
              *pending.hostTicket.presentation, successorIdentity, true, true));
          return VulkanRuntimeGenerationProgress::WAITING;
        }

        if (!activation || !activation->IsValid() || !output || !outputIdentity ||
            !outputIdentity->retentionLeaseIdentity ||
            !outputIdentity->retentionLeaseIdentity->IsValid() ||
            !pending.hostTicket.presentation)
        {
          m_lastProgressFailureReason = "DISCARDED_GEOMETRY_EXACT_OUTPUT_SEAL_ABSENT";
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }

        const auto terminal = m_currentRuntime
                                  ? m_currentRuntime
                                        ->ProgressDiscardedPqPresentationForGeometrySupersession(
                                            pending.candidateTarget.generation,
                                            pending.candidateTarget.identity, *output,
                                            outputIdentity->workTicket,
                                            *outputIdentity->retentionLeaseIdentity)
                                  : VulkanPqDiscardedPresentationRetirementStatus::STALE_IDENTITY;
        switch (terminal)
        {
          case VulkanPqDiscardedPresentationRetirementStatus::WAITING_FOR_GPU:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_GPU_COMPLETION_PENDING";
            return VulkanRuntimeGenerationProgress::WAITING;
          case VulkanPqDiscardedPresentationRetirementStatus::WAITING_FOR_PRESENT_RELEASE:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_WSI_RELEASE_PENDING";
            return VulkanRuntimeGenerationProgress::WAITING;
          case VulkanPqDiscardedPresentationRetirementStatus::UNRESOLVED_NATIVE_ISSUE:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_NATIVE_ISSUE_UNRESOLVED";
            return VulkanRuntimeGenerationProgress::WAITING;
          case VulkanPqDiscardedPresentationRetirementStatus::UNSUPPORTED_RELEASE:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_WSI_RELEASE_UNSUPPORTED";
            return VulkanRuntimeGenerationProgress::UNAVAILABLE;
          case VulkanPqDiscardedPresentationRetirementStatus::STALE_IDENTITY:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_EXACT_IDENTITY_STALE";
            return VulkanRuntimeGenerationProgress::UNAVAILABLE;
          case VulkanPqDiscardedPresentationRetirementStatus::FAILED:
            m_lastProgressFailureReason = "DISCARDED_GEOMETRY_RESOURCE_TERMINALITY_FAILED";
            return VulkanRuntimeGenerationProgress::UNAVAILABLE;
          case VulkanPqDiscardedPresentationRetirementStatus::TERMINAL:
            static_cast<void>(BeginUnsubmittedPqVideoGuiGeometrySupersession(
                *pending.hostTicket.presentation, successorIdentity, true,
                releaseForFreshPreparation));
            return VulkanRuntimeGenerationProgress::WAITING;
        }
      }

      if ((m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMITTED ||
           m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMISSION_UNCERTAIN) &&
          m_firstPresentationFeedbackId != 0 && !m_pendingFirstPresentationOutcome)
      {
        m_lastProgressFailureReason = "GEOMETRY_SUPERSESSION_AWAITING_EXACT_FEEDBACK";
        return VulkanRuntimeGenerationProgress::WAITING;
      }

      m_lastProgressFailureReason = "FIRST_PRESENTATION_HAS_NO_GEOMETRY_PROGRESS_ROUTE";
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }

    if (!m_state.ShutdownRequested())
      return VulkanRuntimeGenerationProgress::CURRENT;

    if (m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMITTED ||
        m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMISSION_UNCERTAIN)
    {
      const auto resolution = m_host.CancelFirstPresentationFeedback(
          m_firstPresentationFeedbackId,
          m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity);
      if (resolution == VulkanRuntimeGenerationHost::FirstPresentationCancellationResult::UNRESOLVED)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (resolution == VulkanRuntimeGenerationHost::FirstPresentationCancellationResult::PRESENTED_WON)
      {
        if (!m_pendingFirstPresentationOutcome &&
            !RecordFirstPresentationFeedback(
                m_firstPresentationFeedbackId,
                m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity,
                FirstPresentationOutcome::PRESENTED))
          return VulkanRuntimeGenerationProgress::WAITING;
        return CommitPresentedFirstPresentation();
      }
      if (resolution == VulkanRuntimeGenerationHost::FirstPresentationCancellationResult::DISCARDED_WON)
      {
        if (!m_pendingFirstPresentationOutcome &&
            !RecordFirstPresentationFeedback(
                m_firstPresentationFeedbackId,
                m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity,
                FirstPresentationOutcome::DISCARDED))
          return VulkanRuntimeGenerationProgress::WAITING;
        m_pendingFirstPresentationOutcome.reset();
        m_firstPresentationFeedbackId = 0;
        m_firstPresentationAttemptState = FirstPresentationAttemptState::DISCARDED;
      }
      else
      {
        m_firstPresentationFeedbackId = 0;
        m_firstPresentationAttemptState = FirstPresentationAttemptState::CANCELLED;
      }
    }

    if (!m_currentRuntime || !m_pendingFirstPresentationAuthority ||
        !IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;

    const auto abandonment = m_host.AbandonPostExecutionPhysicalActivation(
        *m_currentRuntime, m_pendingFirstPresentationAuthority->reservation,
        m_pendingFirstPresentationAuthority->hostTicket,
        m_pendingFirstPresentationAuthority->runtimeOutputCandidateScope);
    if (abandonment == KODI::VIDEO::OutputActivationCommitGateResult::BUSY)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (abandonment != KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGFATAL,
                                "PHYSICAL_ACTIVATION_ABANDON phase=COMMIT result=REJECTED "
                                "reason=EXACT_AUTHORITY_NO_LONGER_CURRENT");
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }

    const auto provenance = m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity;
    m_firstPresentationAttemptState = FirstPresentationAttemptState::ABANDONED;
    m_firstPresentationFeedbackId = 0;
    m_pendingFirstPresentationOutcome.reset();
    m_pendingFirstPresentationAuthority.reset();
    ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                       "POST_EXECUTION_ACTIVATION_ABANDONED");
    RevokeStagedSuccessor();
    m_stagedPreparationFailure.reset();
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "PHYSICAL_ACTIVATION_ABANDON phase=COMMIT result=COMPLETE "
                              "feedbackProvenance={} candidateExecutionHistory=PRESERVED "
                              "predecessorPhysicalTruth=PRESERVED",
                              provenance);
  }

  // Retirement of an invalidated activation is independent of the latest native snapshot,
  // display mutation, and replacement recipe. The exact retirement record holds all authority.
  if (m_discardedGeometrySuccessorRetirement &&
      m_discardedGeometrySuccessorRetirement->releaseForFreshPreparation)
  {
    auto& retirement = *m_discardedGeometrySuccessorRetirement;
    if (!retirement.executionRuntimeRetired)
      return ProgressDiscardedGeometrySuccessorRetirement(
          snapshot.value_or(VulkanNativeRuntimeSnapshot{}));

    if (retirement.activationTicket)
    {
      if (!m_host.ReleaseRetiredPqVideoGuiActivation(*retirement.activationTicket,
                                                     retirement.cancelledCorrelation,
                                                     m_state.ShutdownRequested()))
      {
        m_lastProgressFailureReason = "RETIRED_ACTIVATION_RELEASE_PENDING";
        return VulkanRuntimeGenerationProgress::WAITING;
      }
      // Release is committed exactly once. Do not nominate or render a replacement here.
      retirement.activationTicket.reset();
      const auto foundation = retirement.freshPlanningFoundation.lock();
      if (!m_state.ShutdownRequested() && m_currentRuntime && foundation &&
          m_currentRuntime->FoundationDomain() == foundation &&
          retirement.freshPlanningCapabilities)
      {
        m_executionAuthority->PublishProspectiveColorCapabilities(
            foundation, *retirement.freshPlanningCapabilities,
            snapshot ? snapshot->physicalDeviceIdentity : std::nullopt);
      }
      retirement.freshPlanningCapabilities.reset();
      retirement.freshPlanningFoundation.reset();
      m_lastProgressFailureReason = "RETIRED_ACTIVATION_RELEASED";
      return VulkanRuntimeGenerationProgress::WAITING;
    }

    if (m_state.ShutdownRequested())
      m_discardedGeometrySuccessorRetirement.reset();
    else
    {
      const auto targets = m_host.ObservePresentationTargets();
      const auto& intent = m_recipe.videoOutputPreparationIntent;
      const auto& request = m_recipe.runtimeOutputRequest;
      const bool freshTarget = snapshot && targets.active && targets.preparing &&
          !targets.retiring &&
          targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
          targets.active->useAdmission == KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
          targets.preparing->useAdmission == KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.active->generation == retirement.physicalPredecessorTarget.generation &&
          targets.active->identity == retirement.physicalPredecessorTarget.identity &&
          targets.preparing->generation.value > retirement.executionTargetGeneration.value &&
          targets.preparing->identity.surface == snapshot->surfaceIdentity &&
          targets.preparing->identity.drawable == snapshot->drawableGeneration &&
          m_recipe.outputEnvironment.Identity().IsValid() &&
          snapshot->outputEnvironmentIdentity == m_recipe.outputEnvironment.Identity();
      const bool freshVideo = freshTarget && request && request->IsValid() &&
          request->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
          m_recipe.videoRequest && intent && intent->IsValid() &&
          intent->presentationTargetGeneration == targets.preparing->generation &&
          intent->presentationTargetIdentity == targets.preparing->identity &&
          intent->displayPolicyGeneration == snapshot->outputEnvironmentIdentity.displayGeneration &&
          (!intent->outputProcessingIntent ||
           intent->outputProcessingIntent->outputEnvironment ==
               snapshot->outputEnvironmentIdentity);
      const bool freshGui = freshTarget && request && request->IsValid() &&
          request->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
          !m_recipe.videoRequest && !intent;
      if ((!freshVideo && !freshGui) || m_recipe.outputTransitionCorrelation ||
          m_host.NativeDisplayMutationInProgress())
      {
        m_lastProgressFailureReason = "RETIRED_ACTIVATION_AWAITING_FRESH_PREPARATION";
        return VulkanRuntimeGenerationProgress::WAITING;
      }
      m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
      m_discardedGeometrySuccessorRetirement.reset();
      return BuildAndPublishReplacement();
    }
  }

  if (m_state.ShutdownRequested())
  {
    if (!m_lastProgressFailureReason)
      m_lastProgressFailureReason = "RUNTIME_SHUTDOWN_DRAIN_IN_PROGRESS";
    // Stop and drain the current producer before finalizing a retained predecessor. The two
    // bundles share a Foundation, so final device authority must not close queue admission while
    // the active generation can still submit or reconcile work.
    if (m_currentRuntime)
    {
      // Final shutdown has no physical successor entitled to retain current GUI content.
      // This grants only exact, dependency-free GUI lease retirement in ProgressQuiesce;
      // it does not authorize releasing submitted GPU commands or native presentation.
      m_currentRuntime->AuthorizeFinalShutdownGuiRetirement();
      if (m_currentRuntime->IsActive() || m_currentRuntime->State() == VulkanRuntimeState::READY)
      {
        ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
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
      CLog::Log(LOGINFO,
                "F10-SHUTDOWN stage=DESCRIPTION owner={} runtime={} result={} terminal={} "
                "localQuiescent={} foundationQuiescent={} finalTerminal={} presentOutstanding={}",
                m_currentRuntime->OwnerInstanceIdentity().value, m_currentRuntime->Generation(),
                static_cast<int>(description),
                m_currentRuntime->IsCandidateImageDescriptionRetirementTerminal(),
                m_currentRuntime->IsLocallyQuiescent(),
                m_currentRuntime->IsSharedFoundationQuiescent(),
                m_currentRuntime->IsFinalShutdownTerminal(),
                m_currentRuntime->HasOutstandingPresentationOwnership());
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

      // Final shutdown must service the current runtime's exact external output-owner records
      // before RetireActive() detaches the only runtime capable of proving their backend
      // completion. This is distinct from the runtime-local quiescence certificate above.
      const auto currentResources =
          m_host.ProgressRetiredRuntimeResourcesWithStatus(*m_currentRuntime);
      CLog::Log(LOGINFO, "F10-SHUTDOWN stage=OWNER_RESOURCES owner={} result={} terminal={}",
                m_currentRuntime->OwnerInstanceIdentity().value,
                static_cast<int>(currentResources),
                m_host.RetiredRuntimeResourcesTerminal(*m_currentRuntime));
      if (currentResources == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      if (currentResources != VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        return currentResources == VulkanRuntimeRetiredResourcesProgress::FAILED
                   ? VulkanRuntimeGenerationProgress::UNAVAILABLE
                   : VulkanRuntimeGenerationProgress::WAITING;
      if (!m_host.RetiredRuntimeResourcesTerminal(*m_currentRuntime))
        return VulkanRuntimeGenerationProgress::WAITING;
    }

    if (m_retainedPredecessor)
    {
      const auto retirement = ReapRetainedPredecessor();
      if (retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
        return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
      // A failed retirement cannot complete by waiting; report it as the current runtime's does.
      if (retirement == VulkanRuntimeRetiredResourcesProgress::FAILED)
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      if (retirement != VulkanRuntimeRetiredResourcesProgress::COMPLETE)
        return VulkanRuntimeGenerationProgress::WAITING;
    }

    if (m_currentRuntime)
    {
      // The exact execution record can outlive runtime-local quiescence. Keep the current bundle
      // attached and report a retryable shutdown wait until every caller that acquired this exact
      // execution authority has released its lease.
      if (m_activeExecutionRecord && m_activeExecutionRecord->OutstandingLeases() != 0)
        return VulkanRuntimeGenerationProgress::WAITING;
      if (!RetireActive())
      {
        CLog::Log(LOGERROR, "F10-SHUTDOWN stage=RETIRE_ACTIVE result=REJECTED");
        return VulkanRuntimeGenerationProgress::UNAVAILABLE;
      }
      CLog::Log(LOGINFO, "F10-SHUTDOWN stage=RETIRE_ACTIVE result=COMPLETE");
      if (m_state.CurrentState() == State::QUIESCING)
        static_cast<void>(m_state.MarkQuiescent());
    }
    if (m_retainedPredecessor)
      return VulkanRuntimeGenerationProgress::WAITING;
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }

  // The candidate is already execution-current, but its exact physical activation remains
  // unresolved until the one-shot first-present lane produces compositor evidence.
  if (m_pendingFirstPresentationAuthority)
  {
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  if (m_discardedGeometrySuccessorRetirement &&
      m_discardedGeometrySuccessorRetirement->videoGui &&
      m_discardedGeometrySuccessorRetirement->executionRuntimeRetired)
  {
    const auto& retirement = *m_discardedGeometrySuccessorRetirement;
    if (m_state.CurrentState() != State::REALIZING || !retirement.activationTicket ||
        !m_currentRuntime || !m_activeExecutionRecord ||
        KODI::VIDEO::PhysicalActivationRuntimeIdentity{m_currentRuntime->OwnerInstanceIdentity(),
                                                       m_currentRuntime->Generation()} !=
            retirement.physicalPredecessorRuntime ||
        !m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime))
    {
      m_lastProgressFailureReason = "PQ_GEOMETRY_REPLACEMENT_FINALIZATION_STATE_MISMATCH";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    const auto targets = m_host.ObservePresentationTargets();
    if (!targets.active || !targets.preparing || targets.retiring ||
        targets.active->generation != retirement.physicalPredecessorTarget.generation ||
        targets.active->identity != retirement.physicalPredecessorTarget.identity ||
        targets.preparing->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::PREPARING)
    {
      m_lastProgressFailureReason = "PQ_GEOMETRY_REPLACEMENT_TARGET_IDENTITY_CHANGED";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    const char* rejectionReason{};
    const KODI::VIDEO::PresentationTargetInstance oldCandidate{
        retirement.executionTargetIdentity, retirement.executionTargetGeneration,
        KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
        KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
    if (!m_host.CompletePqVideoGuiGeometrySupersession(
            *retirement.activationTicket, oldCandidate,
            retirement.initiallyRequestedSuccessor, retirement.cancelledCorrelation,
            &rejectionReason))
    {
      m_lastProgressFailureReason = rejectionReason ? rejectionReason
                                                     : "PQ_GEOMETRY_REPLACEMENT_FINALIZATION_PENDING";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    m_discardedGeometrySuccessorRetirement.reset();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-PQ-GEOMETRY-SUPERSESSION phase=NEW_CANDIDATE_AUTHORIZED drawable={} "
        "preparingTargetWasReleased=true physicalPredecessorRetained=true",
        m_state.LatestRequestedGeneration());
    return BuildAndPublishReplacement();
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
  if (!snapshot || !snapshot->drawableGeneration.IsValid())
  {
    m_lastProgressFailureReason = snapshot ? "OWNER_PROGRESS_DRAWABLE_INVALID"
                                           : "OWNER_PROGRESS_NATIVE_SNAPSHOT_UNAVAILABLE";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  // Native display admission and this controller run on the same owner sequence.
  // A native transaction admitted first must finish before we seal a new
  // activation to its changing output environment. Do not block shutdown,
  // existing activation feedback or retirement above this boundary. A still
  // exact active predecessor may continue to render; no stale target is admitted.
  if (m_host.NativeDisplayMutationInProgress())
  {
    m_lastProgressFailureReason = "NATIVE_DISPLAY_MUTATION_IN_PROGRESS";
    return m_state.CurrentState() == State::ACTIVE && m_currentRuntime &&
                   m_currentRuntime->IsActive() && m_currentRuntime->CanAcceptNewWork() &&
                   CurrentExecutionRuntime() == m_currentRuntime.get() &&
                   CanBeginRender(snapshot->drawableGeneration.value) &&
                   SnapshotMatchesRuntime(*snapshot, *m_currentRuntime)
               ? VulkanRuntimeGenerationProgress::CURRENT
               : VulkanRuntimeGenerationProgress::WAITING;
  }

  switch (m_state.CurrentState())
  {
    case State::NO_RUNTIME:
      return BuildAndPublishInitial(*snapshot);
    case State::ACTIVE:
      return ProgressActiveRuntime(*snapshot);
    case State::QUIESCING:
    {
      static_cast<void>(m_state.Observe(snapshot->drawableGeneration.value));
      if (m_discardedGeometrySuccessorRetirement)
        return ProgressDiscardedGeometrySuccessorRetirement(*snapshot);
      if (!m_currentRuntime || !m_currentRuntime->ProgressQuiesce() ||
          !m_currentRuntime->IsLocallyQuiescent())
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
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                  "VULKAN_RUNTIME_STAGE state=PROMOTE_PREPARED_STAGED_SUCCESSOR "
                                  "drawable_generation={} recipe_revision={}",
                                  snapshot->drawableGeneration.value, m_recipeRevision);

        return PromoteStagedSuccessor(*snapshot);
      }

      // Continue the exact geometry successor in the same owner-thread progression that
      // completed predecessor quiescence. Do not wait for a later video frame or unrelated event.
      return BuildAndPublishReplacement();
    }
    case State::REALIZING:
      if (m_state.LatestRequestedGeneration() != snapshot->drawableGeneration.value)
        m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
      if (m_currentRuntime && m_stagedSuccessor)
        return PromoteStagedSuccessor(*snapshot);
      if (m_currentRuntime)
      {
        const auto result = BuildAndPublishReplacement();
        if (result == VulkanRuntimeGenerationProgress::WAITING &&
            !m_lastProgressFailureReason)
          m_lastProgressFailureReason = "REALIZING_REPLACEMENT_WAITING_UNCLASSIFIED";
        return result;
      }
      return BuildAndPublishInitial(*snapshot);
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
  const auto unavailable = [](const char* reason) {
    CLog::Log(LOGERROR, "F10-SHUTDOWN stage=FINAL_PROGRESS result=UNAVAILABLE reason={}", reason);
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  };
  const auto hasOutstandingExecutionLease = [this]() noexcept {
    return (m_activeExecutionRecord && m_activeExecutionRecord->OutstandingLeases() != 0) ||
           (m_retainedExecutionRecord && m_retainedExecutionRecord->OutstandingLeases() != 0) ||
           (m_activationTransaction && m_activationTransaction->executionRecord &&
            m_activationTransaction->executionRecord->OutstandingLeases() != 0) ||
           (m_stagedSuccessor && m_stagedSuccessor->executionRecord &&
            m_stagedSuccessor->executionRecord->OutstandingLeases() != 0);
  };
  for (;;)
  {
    const auto before = ShutdownProgressSnapshot();
    const auto result = Progress();
    if (result != VulkanRuntimeGenerationProgress::WAITING)
    {
      CLog::Log(LOGINFO, "F10-SHUTDOWN stage=CONTROLLER_PROGRESS result={} reason={}",
                static_cast<int>(result), LastProgressFailureReason());
      return result;
    }
    // Existing execution leases are an explicit external owner event. Do not turn their
    // retryable drain into terminal device authority or an owner-task wait; the lease holder must
    // return before the controller can retire the exact bundle.
    if (hasOutstandingExecutionLease())
      return VulkanRuntimeGenerationProgress::WAITING;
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
    bool exactCompletionPending = false;
    // Guard only submitted work with an exact live runtime origin, not every command on
    // a Foundation merely because some graph has outstanding ownership. In particular,
    // standalone/unknown-origin commands must retain the established final device-idle
    // authority path; graph executors must consume their own submitted command slots.
    const auto graphOwnsCommand = [this](const VulkanRuntimeFoundation* foundation,
                                        const VulkanCommandOrigin& origin) {
      const auto owns = [foundation, &origin](const VulkanRuntimeBundle* runtime) {
        return origin.IsValid() && origin.runtimeLocalDependenciesQualified && runtime &&
               runtime->Foundation() == foundation &&
               !runtime->ObserveOutstandingOwnership().Empty() &&
               runtime->CommandOrigin() == origin;
      };
      return owns(m_currentRuntime.get()) || owns(m_retainedPredecessor.get()) ||
             (m_activationTransaction && owns(m_activationTransaction->candidate.get())) ||
             (m_stagedSuccessor && owns(m_stagedSuccessor->candidate.get()));
    };
    for (const auto& [foundation, runtime] : foundations)
    {
      const auto observation = foundation->ObserveShutdown();
      if (!observation.commandPoolAvailable)
        return unavailable("COMMAND_POOL_UNAVAILABLE");
      bool hasGraphOwnedCommand = false;
      for (const auto& obligation : observation.obligations)
      {
        if (!graphOwnsCommand(foundation, obligation.origin))
          continue;
        hasGraphOwnedCommand = true;
        if (obligation.action != VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION)
          continue; // Give recording/discard operations back to their graph owner.
        if (!obligation.completion.IsValid())
          return unavailable("INVALID_COMMAND_COMPLETION");
        // Waiting supplies evidence but must not release an executor-owned command slot.
        const auto waited = foundation->Completion().Wait(obligation.completion, UINT64_MAX);
        if (waited == VulkanCompletionPollStatus::PENDING)
        {
          // A Vulkan timeline wait may report a timeout even for the exact shutdown wait.
          // Keep QUIESCING and re-enter the runtime owner before issuing the same exact,
          // unbounded wait again. The wait is the completion event source; this is not a
          // completion poll and does not release or retire the executor-owned command slot.
          exactCompletionPending = true;
          break;
        }
        if (waited != VulkanCompletionPollStatus::COMPLETE)
        {
          // The exact wait failed: retain the normal terminal *device* authority route,
          // rather than treating this as ordinary completion or releasing the slot.
          if (!m_host.HasFinalShutdownAuthority(*runtime))
          {
            if (!m_host.AuthorizeFinalShutdownRuntime(*runtime))
              return unavailable("COMMAND_WAIT_TERMINAL_AUTHORITY_REJECTED");
            madeVulkanProgress = true;
          }
          break;
        }
        const auto beforeOwnerProgress = ShutdownProgressSnapshot();
        const auto ownerProgress = Progress();
        if (ownerProgress != VulkanRuntimeGenerationProgress::WAITING)
          return ownerProgress;
        if (ShutdownProgressSnapshot() != beforeOwnerProgress)
          madeVulkanProgress = true;
        // An unchanged owner snapshot is not evidence of completion and must not trigger
        // a second blind poll/release. Defer terminal policy to the existing host route.
        break;
      }
      if (madeVulkanProgress)
        break;
      if (hasGraphOwnedCommand)
        continue;
      // No graph-owned command obligation: use the original foundation shutdown path.
      // This handles standalone commands and original device-idle fallback semantics.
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
              return unavailable("FOUNDATION_TERMINAL_AUTHORITY_REJECTED");
            madeVulkanProgress = true;
          }
          break;
        case VulkanRuntimeFoundationShutdownProgress::PENDING:
        case VulkanRuntimeFoundationShutdownProgress::FAILED:
          return unavailable("FOUNDATION_COMMAND_PROGRESS_FAILED");
      }
      if (madeVulkanProgress)
        break;
    }
    if (exactCompletionPending)
      continue;
    if (madeVulkanProgress)
      continue;

    // The command pools and runtime owner progression above are clear. Before asking the
    // application owner to close admission or granting terminal device authority, service each
    // exact queued present fence. This is the shutdown wake/progression route for WSI ownership,
    // independent of a future render frame, GPU-idle inference, or Wayland feedback.
    for (const auto& [foundation, runtime] : foundations)
    {
      static_cast<void>(foundation);
      if (!runtime->HasOutstandingPresentationOwnership())
        continue;
      const auto release = runtime->WaitForFinalShutdownPresentationRelease();
      if (release == VulkanWaylandPresentReleaseStatus::RELEASED)
      {
        madeVulkanProgress = true;
        break;
      }
      // A pending acquired/submitted image or failed exact fence query has no final-shutdown
      // release certificate. Do not fall through to terminal device authority.
      return unavailable("NATIVE_PRESENT_RELEASE_NOT_PROVEN");
    }
    if (madeVulkanProgress)
      continue;

    const auto ownerTasks = m_host.WaitForFinalShutdownOwnerTasks();
    CLog::Log(LOGINFO, "F10-SHUTDOWN stage=OWNER_TASK_WAIT result={}",
              static_cast<int>(ownerTasks));
    switch (ownerTasks)
    {
      case VulkanRuntimeShutdownWaitStatus::COMPLETE:
        continue;
      case VulkanRuntimeShutdownWaitStatus::OWNER_UNAVAILABLE:
      case VulkanRuntimeShutdownWaitStatus::WOULD_DEADLOCK:
        return unavailable("OWNER_TASK_WAIT_FAILED");
      case VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS:
      {
        // The queue may already be idle because an accepted task completed between Progress()
        // and WaitForFinalShutdownOwnerTasks(). Idle is not proof that no completion occurred.
        // Re-enter the exact runtime owner once to consume its completion records before
        // deciding there is no progress source. Do not loop on an unchanged snapshot.
        const auto reobserved = Progress();
        const bool changed = ShutdownProgressSnapshot() != before;
        CLog::Log(LOGINFO, "F10-SHUTDOWN stage=OWNER_TASK_REOBSERVE result={} changed={}",
                  static_cast<int>(reobserved), changed);
        if (reobserved != VulkanRuntimeGenerationProgress::WAITING)
          return reobserved;
        if (hasOutstandingExecutionLease())
          return VulkanRuntimeGenerationProgress::WAITING;
        if (changed)
          continue;

        // No exact completion or owner-task event advanced the reobserved final snapshot.
        // This is the final-use-only point where device-idle authority may replace missing
        // completion evidence; normal IsQuiescent() remains untouched.
        bool authorized = false;
        for (const auto& [foundation, runtime] : foundations)
        {
          static_cast<void>(foundation);
          if (runtime->IsQuiescent() || m_host.HasFinalShutdownAuthority(*runtime))
            continue;
          if (!m_host.AuthorizeFinalShutdownRuntime(*runtime))
            return unavailable("FINAL_TERMINAL_AUTHORITY_REJECTED");
          authorized = true;
          break;
        }
        if (authorized)
          continue;
        return unavailable("NO_EXACT_PROGRESS_SOURCE");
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
  ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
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
  transaction.runtimeOutputRequest = m_recipe.runtimeOutputRequest;
  m_activationTransaction.emplace(std::move(transaction));
  return ContinueActivationTransaction();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::BuildAndPublishReplacement()
    noexcept
{
  m_lastProgressFailureReason = nullptr;
  m_lastProgressFailureCode = -1;
  if (m_state.ShutdownRequested())
  {
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }
  const auto snapshot = m_host.AcquireSnapshot();
  if (!snapshot || !snapshot->drawableGeneration.IsValid())
  {
    m_lastProgressFailureReason = snapshot ? "REPLACEMENT_NATIVE_DRAWABLE_UNAVAILABLE"
                                           : "REPLACEMENT_NATIVE_SNAPSHOT_UNAVAILABLE";
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (snapshot->drawableGeneration.value != m_state.LatestRequestedGeneration())
  {
    m_lastProgressFailureReason = "REPLACEMENT_NATIVE_DRAWABLE_NOT_LATEST";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-REPLACEMENT result=WAITING stage=NATIVE_DRAWABLE_NOT_LATEST "
        "snapshotDrawable={} controllerDesiredDrawable={} surface={} geometryDrawable={} "
        "extent={}x{}",
        snapshot->drawableGeneration.value, m_state.LatestRequestedGeneration(),
        snapshot->surfaceIdentity.generation,
        snapshot->geometry.drawableGeneration ? snapshot->geometry.drawableGeneration->value : 0,
        snapshot->guiExtent.width, snapshot->guiExtent.height);
    m_state.CandidateBecameStale(snapshot->drawableGeneration.value);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  const auto retainedProgress = ReapRetainedPredecessor();
  if (retainedProgress == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
  {
    m_lastProgressFailureReason = "REPLACEMENT_RETAINED_OWNER_ADMISSION_CLOSED";
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
  }
  if (m_retainedPredecessor)
  {
    m_lastProgressFailureReason = "REPLACEMENT_RETAINED_PREDECESSOR_NOT_RETIRED";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  // The preceding exact retirement can free the target slot in this very pass.
  // A configure rejected while the previous presentation was sealed must not
  // require another configure to nominate its replacement.
  if (!m_host.EnsureReplacementPresentationTarget(m_recipe, *snapshot,
                                                   m_currentRuntime.get()))
  {
    m_lastProgressFailureReason = "REPLACEMENT_PRESENTATION_TARGET_PENDING";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  CLog::Log(LOGINFO,
            "VULKAN_GEOMETRY_REREALIZE phase=SUCCESSOR_BUILD_BEGIN admittedDrawable={} "
            "requestedDrawable={} runtimeOwner={} runtimeGeneration={} "
            "successorDrawable={} successorExtent={}x{}",
            m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration(),
            m_currentRuntime ? m_currentRuntime->OwnerInstanceIdentity().value : 0,
            m_currentRuntime ? m_currentRuntime->Generation() : 0,
            snapshot->drawableGeneration.value, snapshot->guiExtent.width,
            snapshot->guiExtent.height);
  auto result = m_host.BuildCandidate(m_recipe, *snapshot, m_currentRuntime.get()); // One attempt/call.
  if (!result.Succeeded() || !result.bundle)
  {
    m_lastProgressFailureReason = "REPLACEMENT_CANDIDATE_BUILD_FAILED";
    m_lastProgressFailureCode = static_cast<int>(result.status);
    CLog::Log(LOGERROR,
              "VULKAN_GEOMETRY_REREALIZE state=BUILD_FAILED generation={} status={}",
              snapshot->drawableGeneration.value, static_cast<int>(result.status));
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  auto candidate = ShareCandidate(std::move(result.bundle));
  if (!candidate)
  {
    m_lastProgressFailureReason = "REPLACEMENT_CANDIDATE_OWNERSHIP_FAILED";
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  candidate->SetExecutionAuthority(m_executionAuthority);
  auto executionRecord = m_executionAuthority->CreateRecord(candidate);
  if (!executionRecord)
  {
    m_lastProgressFailureReason = "REPLACEMENT_EXECUTION_RECORD_FAILED";
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  const auto latest = m_host.AcquireSnapshot();
  if (m_state.ShutdownRequested())
  {
    m_state.FinishShutdown();
    return VulkanRuntimeGenerationProgress::SHUTDOWN;
  }
  if (!latest || !latest->drawableGeneration.IsValid())
  {
    m_lastProgressFailureReason = "REPLACEMENT_FINAL_SNAPSHOT_UNAVAILABLE";
    m_state.Fail();
    return latest ? VulkanRuntimeGenerationProgress::WAITING
                  : VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  if (!SnapshotMatchesRuntime(*latest, *candidate))
  {
    const auto latestKey = MakeVulkanRuntimeRealizationKey(
        *latest, RuntimePhysicalDevice(*candidate));
    const auto candidateKey = candidate->RealizationKey();
    const bool realizationIdentityMatches =
        latestKey && candidateKey && *latestKey == *candidateKey;
    const auto& candidateEnvironment = candidate->OutputEnvironment();
    const bool outputEnvironmentMatches =
        candidateEnvironment && latest->outputEnvironmentIdentity.IsValid() &&
        candidateEnvironment->Identity() == latest->outputEnvironmentIdentity;
    m_lastProgressFailureReason =
        realizationIdentityMatches ? "REPLACEMENT_FINAL_OUTPUT_ENVIRONMENT_MISMATCH"
                                   : "REPLACEMENT_FINAL_REALIZATION_IDENTITY_MISMATCH";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VULKAN-RUNTIME-REPLACEMENT result=WAITING stage=FINAL_SNAPSHOT_MISMATCH "
        "reason={} candidateOwner={} candidateRuntimeGeneration={} "
        "latestSurface={} latestPresentation={} latestDrawable={} "
        "candidateSurface={} candidatePresentation={} candidateDrawable={} "
        "latestEnvironment={}:{} candidateEnvironment={}:{} keyMatches={} environmentMatches={}",
        m_lastProgressFailureReason, candidate->OwnerInstanceIdentity().value,
        candidate->Generation(), latest->surfaceIdentity.generation,
        latest->geometry.generation ? latest->geometry.generation->value : 0,
        latest->drawableGeneration.value, candidateKey ? candidateKey->surface.generation : 0,
        candidateKey ? candidateKey->surface.generation : 0,
        candidateKey ? candidateKey->presentation.value : 0,
        candidateKey ? candidateKey->drawable.value : 0,
        latest->outputEnvironmentIdentity.displayGeneration,
        latest->outputEnvironmentIdentity.settingsGeneration,
        candidateEnvironment ? candidateEnvironment->Identity().displayGeneration : 0,
        candidateEnvironment ? candidateEnvironment->Identity().settingsGeneration : 0,
        realizationIdentityMatches, outputEnvironmentMatches);
    m_state.CandidateBecameStale(latest->drawableGeneration.value);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  // A new GUI-only request after predecessor quiescence still requires the
  // ordinary GUI-only coordinator correlation. A matching realization alone
  // cannot turn this replacement into an uncorrelated geometry activation.
  const auto targets = m_host.ObservePresentationTargets();
  const auto& request = m_recipe.runtimeOutputRequest;
  const bool newGuiOnlyRequestWithClosedPredecessor =
      m_host.DefersPhysicalActivationPromotion() && m_currentRuntime &&
      targets.active &&
      targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      targets.active->useAdmission == KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
      m_currentRuntime->OutputPresentationTargetGeneration() == targets.active->generation.value &&
      m_currentRuntime->OutputPresentationTargetIdentity() == targets.active->identity &&
      m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime) &&
      request && request->IsValid() &&
      request->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      m_currentRuntime->RuntimeOutputRequestProvenance() != request &&
      !m_recipe.videoRequest && !m_recipe.videoOutputPreparationIntent &&
      !m_recipe.outputTransitionCorrelation;
  if (newGuiOnlyRequestWithClosedPredecessor)
  {
    if (!targets.preparing || targets.retiring ||
        targets.preparing->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        targets.preparing->useAdmission != KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
        targets.preparing->generation.value <= targets.active->generation.value ||
        candidate->OutputPresentationTargetGeneration() != targets.preparing->generation.value ||
        candidate->OutputPresentationTargetIdentity() != targets.preparing->identity ||
        candidate->RuntimeOutputRequestProvenance() != request ||
        candidate->OutputTransitionProvenance() || !candidate->IsPreparedWithoutPresentation())
    {
      m_lastProgressFailureReason = "REALIZING_GUI_ONLY_CANDIDATE_NOT_EXACT";
      return VulkanRuntimeGenerationProgress::WAITING;
    }

    StagedSuccessor staged;
    staged.realizationKey = candidate->RealizationKey();
    staged.recipeRevision = m_recipeRevision;
    staged.candidate = std::move(candidate);
    staged.executionRecord = std::move(executionRecord);
    staged.outputRequest = request;
    staged.presentationArm = VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION;
    m_stagedSuccessor.emplace(std::move(staged));
    m_stagedPreparationFailure.reset();
    m_lastProgressFailureReason = "REALIZING_GUI_ONLY_WAITING_FOR_CORRELATION";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  ActivationTransaction transaction;
  transaction.candidate = std::move(candidate);
  transaction.executionRecord = std::move(executionRecord);
  transaction.drawableGeneration = snapshot->drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  transaction.runtimeOutputRequest = m_recipe.runtimeOutputRequest;
  transaction.videoOutputPreparationIntent = m_recipe.videoOutputPreparationIntent;
  m_activationTransaction.emplace(std::move(transaction));
  return ContinueActivationTransaction();
}

bool VulkanRuntimeGenerationController::HostCanStageBesideActive(
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (m_state.ShutdownRequested() ||
      m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE || !m_currentRuntime ||
      !m_currentRuntime->IsActive() || !m_currentRuntime->CanAcceptNewWork())
    return false;

  // The host gate owns the exact physical-target relationship. Most successors require the
  // snapshot to match the ACTIVE runtime realization; a same-domain drawable replacement may
  // instead be admitted against the exact ACTIVE PTA predecessor and PREPARING successor. Keep
  // that narrow exception reachable here rather than rejecting every newer drawable before the
  // host can validate it. CanPrepareSuccessorWhileActive remains fail-closed for any other stale
  // surface, generation, environment, request or target identity.
  return m_host.CanPrepareSuccessorWhileActive(*m_currentRuntime, desired, snapshot);
}

void VulkanRuntimeGenerationController::RevokeStagedSuccessor(const char* reason) noexcept
{
  if (!m_stagedSuccessor || m_stagedSuccessor->stale)
    return;
  auto& staged = *m_stagedSuccessor;
  if (staged.executionHandedOff)
  {
    const bool restored = staged.executionPredecessorRecord &&
                          m_executionAuthority->ReplaceActive(
                              staged.executionRecord, staged.executionPredecessorRecord,
                              "STAGED_SUCCESSOR_REVOKED_PREDECESSOR_RESUMED");
    if (restored)
      m_activeExecutionRecord = staged.executionPredecessorRecord;
    else
    {
      // Never overwrite a newer route or claim the predecessor is executable if the exact
      // handoff record is no longer current. Fail closed and clear only our own stale record.
      m_executionAuthority->ClearActive(staged.executionRecord,
                                        "STALE_CANDIDATE_HANDOFF_REVOKE_FAILED");
      if (m_activeExecutionRecord == staged.executionRecord)
        m_activeExecutionRecord.reset();
      m_state.Fail();
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-RUNTIME-EXECUTION-HANDOFF result=REVOKE_FAILED "
          "reason=EXACT_CANDIDATE_NOT_CURRENT candidateOwner={} candidateRuntimeGeneration={}",
          staged.candidate ? staged.candidate->OwnerInstanceIdentity().value : 0,
          staged.candidate ? staged.candidate->Generation() : 0);
    }
    staged.executionHandedOff = false;
    staged.executionPredecessorRecord.reset();
  }
  // A candidate named by a runtime output request already had its exact SURFACE and
  // RUNTIME_OUTPUT_TARGET owners registered by the output authority under that request's
  // correlation, even if this controller never attempted publication. Revocation releases
  // those owners exactly as a revoked publication does; otherwise they stay PREPARED and the
  // stale candidate's host retirement can never become terminal.
  if (staged.candidate &&
      (staged.candidatePublicationAttempted ||
       staged.candidate->OutputTransitionProvenance().has_value()))
  {
    m_host.CancelCandidatePublication(*staged.candidate);
    staged.candidatePublicationAttempted = false;
    staged.candidatePublicationReady = false;
    staged.candidate->SetOutputOwnerBindingsPublished(false);
  }
  if (staged.outputPreparation.deferralBegun)
  {
    m_host.FinishOutputActivationCancellation(staged.outputPreparation);
    staged.outputPreparation.deferralBegun = false;
  }
  m_executionAuthority->ClearCandidate(staged.executionRecord,
                                       reason ? reason : "STAGED_SUCCESSOR_REVOKED");
  staged.executionPublished = false;
  staged.stale = true;
  if (staged.candidate && staged.candidate->State() != VulkanRuntimeState::QUIESCING &&
      staged.candidate->State() != VulkanRuntimeState::QUIESCENT)
  {
    const auto priorState = staged.candidate->State();
    const bool unpresentedHeldCandidate =
        priorState == VulkanRuntimeState::PREPARING &&
        staged.presentationArm == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION;
    const bool unpresentedArmedCandidate =
        priorState == VulkanRuntimeState::PREPARING &&
        staged.presentationArm == VulkanRuntimePresentationArmState::ARMED &&
        !staged.candidate->PresentationCommitEntered() &&
        (!staged.outputPlanPreflightComplete ||
         (!staged.outputPreparation.videoOutputPreparation &&
          !staged.outputReservation.IsValid() &&
          !staged.executionHandedOff &&
          m_currentRuntime && m_currentRuntime->IsActive()));
    const bool unpresentedCandidate = unpresentedHeldCandidate || unpresentedArmedCandidate;
    const bool retirementAuthorized =
        !unpresentedCandidate || staged.candidate->AuthorizeUnpresentedCandidateRetirement();
    if (unpresentedCandidate && !retirementAuthorized)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                                "VULKAN-CANDIDATE-RETIREMENT authorization=REJECTED "
                                "reason=PHYSICAL_PRESENTATION_IN_FLIGHT "
                                "candidateOwner={} runtimeGeneration={} recipeRevision={}/{}",
                                staged.candidate->OwnerInstanceIdentity().value,
                                staged.candidate->Generation(), staged.recipeRevision,
                                m_recipeRevision);
    }
    const bool quiesceStarted = staged.candidate->BeginQuiesce();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        quiesceStarted ? LOGWARNING : LOGERROR,
        "VULKAN-CANDIDATE-EXECUTION transition={}->{} reason={} authority=RUNTIME_RECIPE "
        "candidateOwner={} "
        "runtimeGeneration={} sourceEpoch={} sourceSequence={} timelineGeneration={} "
        "targetGeneration={} drawableGeneration={} recipeRevision={}/{} arm={} "
        "executionPublished={} outstandingLeases={} quiesceStarted={}",
        RuntimeBundleStateName(priorState), RuntimeBundleStateName(staged.candidate->State()),
        reason, staged.candidate->OwnerInstanceIdentity().value, staged.candidate->Generation(),
        staged.preparationIntent ? staged.preparationIntent->sourceIdentity.epoch : 0,
        staged.preparationIntent ? staged.preparationIntent->sourceIdentity.sequence : 0,
        staged.preparationIntent ? staged.preparationIntent->sourceIdentity.timelineGeneration : 0,
        staged.preparationIntent ? staged.preparationIntent->presentationTargetGeneration.value : 0,
        staged.preparationIntent
            ? staged.preparationIntent->presentationTargetIdentity.drawable.value
            : 0,
        staged.recipeRevision, m_recipeRevision, static_cast<int>(staged.presentationArm),
        staged.executionPublished,
        staged.executionRecord ? staged.executionRecord->OutstandingLeases() : 0, quiesceStarted);
  }
}

bool VulkanRuntimeGenerationController::ProgressStagedSuccessorRetirement() noexcept
{
  if (!m_stagedSuccessor)
    return true;
  auto& staged = *m_stagedSuccessor;
  if (!staged.stale || !staged.candidate)
    return false;

  m_executionAuthority->ClearCandidate(staged.executionRecord,
                                       "STAGED_SUCCESSOR_RETIREMENT_BEGAN");
  auto& candidate = *staged.candidate;
  if (candidate.State() != VulkanRuntimeState::QUIESCING &&
      candidate.State() != VulkanRuntimeState::QUIESCENT && !candidate.BeginQuiesce())
  {
    ReportStagedSuccessorRetirement(staged, "BEGIN_QUIESCE_REJECTED");
    return false;
  }
  if (candidate.State() == VulkanRuntimeState::QUIESCING)
    static_cast<void>(candidate.ProgressQuiesce());
  // Accepted work may retain an execution lease until owner-side reconciliation.
  // Progress the revoked candidate before testing the lifetime barrier. No host
  // resource retirement or runtime destruction may cross that barrier.
  if (staged.executionRecord && staged.executionRecord->OutstandingLeases() != 0)
  {
    if (candidate.IsLocallyQuiescent() && !candidate.PresentationCommitEntered())
      m_host.RetireRevokedCandidateFrames(candidate);
    ReportStagedSuccessorRetirement(staged, "EXECUTION_LEASES");
    return false;
  }
  if (!candidate.IsLocallyQuiescent())
  {
    const auto ownership = candidate.ObserveOutstandingOwnership();
    const auto commandOwnership = candidate.ObserveRuntimeCommands();
    const auto certificate = candidate.ObserveLocalQuiescenceCertificate();
    const char* const reason =
        !ownership.Empty() ? "CANDIDATE_GRAPH_OWNERSHIP" :
        commandOwnership.runtimeOutstanding != 0 ? "CANDIDATE_COMMAND_COMPLETION" :
        commandOwnership.sameOwnerOtherGenerationOutstanding != 0
            ? "SAME_OWNER_PRIOR_GENERATION_COMMAND"
        : commandOwnership.unknownOutstanding != 0 ? "UNATTRIBUTED_COMMAND_DEPENDENCY" :
        certificate &&
                !certificate->foundationCommands.commandPoolAvailable
            ? "FOUNDATION_COMMAND_POOL_UNAVAILABLE"
        : certificate && certificate->foundationCommands.status ==
                             VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE
            ? "FOUNDATION_COMMAND_TERMINAL_FAILURE"
        : "LOCAL_QUIESCENCE_NOT_LATCHED";
    ReportStagedSuccessorRetirement(staged, reason);
    return false;
  }

  const auto retirement = m_host.ProgressRetiredRuntimeResourcesWithStatus(candidate);
  if (retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED ||
      retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_UNAVAILABLE ||
      retirement == VulkanRuntimeRetiredResourcesProgress::PENDING)
  {
    const char* const reason =
        retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED
            ? "HOST_OWNER_ADMISSION_CLOSED"
        : retirement == VulkanRuntimeRetiredResourcesProgress::OWNER_UNAVAILABLE
            ? "HOST_OWNER_UNAVAILABLE"
            : "HOST_RESOURCE_RETIREMENT_PENDING";
    ReportStagedSuccessorRetirement(staged, reason, retirement);
    return false;
  }
  if (retirement != VulkanRuntimeRetiredResourcesProgress::COMPLETE)
  {
    ReportStagedSuccessorRetirement(staged, "HOST_RESOURCE_RETIREMENT_FAILED", retirement);
    return false;
  }
  if (!m_host.RetiredRuntimeResourcesTerminal(candidate))
  {
    ReportStagedSuccessorRetirement(staged, "HOST_RESOURCES_NOT_TERMINAL", retirement);
    return false;
  }
  if (!m_host.RetireSupersededRuntime(candidate))
  {
    ReportStagedSuccessorRetirement(staged, "RUNTIME_RETIRE_REJECTED", retirement, true);
    return false;
  }

  ReportStagedSuccessorRetirement(staged, "COMPLETE", retirement, true, true);
  m_stagedSuccessor.reset();
  return true;
}

void VulkanRuntimeGenerationController::ReportStagedSuccessorRetirement(
    const StagedSuccessor& staged,
    const char* reason,
    VulkanRuntimeRetiredResourcesProgress hostProgress,
    bool hostResourcesTerminal,
    bool runtimeRetired) noexcept
{
  if (!staged.candidate)
    return;

  const auto& candidate = *staged.candidate;
  const auto ownership = candidate.ObserveOutstandingOwnership();
  const auto* const foundation = candidate.Foundation();
  const auto commandObservation = foundation ? foundation->Commands().ObserveShutdown()
                                             : VulkanCommandShutdownObservation{};
  const auto runtimeCommands = candidate.ObserveRuntimeCommands();
  const auto* const pqOutput = candidate.PqOutputGraph();
  const auto* const completedPq = pqOutput && pqOutput->Publication().Current()
                                      ? &*pqOutput->Publication().Current()
                                      : nullptr;
  const auto pqOutputExecutorState = pqOutput
                                        ? static_cast<uint64_t>(
                                              pqOutput->NormalExecutorState())
                                        : 0;
  const bool pqOutputExecutorLease = pqOutput && pqOutput->HasNormalOutputLease();
  const bool pqOutputExecutorResult = pqOutput && pqOutput->HasNormalCompletedResult();
  const bool pqOutputPoolOwned = pqOutput && pqOutput->Targets().HasOutstandingOwnership();
  const uint64_t pqOutputCompletion = completedPq ? completedPq->completion.timelineValue : 0;
  const uint64_t pqOutputSlot = completedPq ? completedPq->view.handle.slot : 0;
  const uint64_t pqOutputSlotGeneration = completedPq ? completedPq->view.handle.slotGeneration : 0;
  const uint64_t pqOutputTargetGeneration = completedPq ? completedPq->view.handle.targetGeneration : 0;
  const uint64_t pqOutputTargetState =
      completedPq ? static_cast<uint64_t>(pqOutput->Targets().State(completedPq->view.handle.slot))
                  : 0;
  const uint64_t pqOutputSourceEpoch = completedPq && completedPq->videoSourceIdentity
                                           ? completedPq->videoSourceIdentity->epoch
                                           : 0;
  const uint64_t pqOutputSourceSequence = completedPq && completedPq->videoSourceIdentity
                                              ? completedPq->videoSourceIdentity->sequence
                                              : 0;
  const uint64_t pqOutputSourceTimeline = completedPq && completedPq->videoSourceIdentity
                                              ? completedPq->videoSourceIdentity->timelineGeneration
                                              : 0;

  std::vector<uint64_t> key{
      candidate.OwnerInstanceIdentity().value,
      candidate.Generation(),
      staged.recipeRevision,
      m_recipeRevision,
      static_cast<uint64_t>(candidate.State()),
      staged.executionRecord ? staged.executionRecord->OutstandingLeases() : 0,
      ownership.gui,
      ownership.video,
      ownership.composition,
      ownership.output,
      ownership.presentation,
      candidate.IsLocallyQuiescent(),
      candidate.IsSharedFoundationQuiescent(),
      runtimeCommands.runtimeOutstanding,
      runtimeCommands.sameOwnerOtherGenerationOutstanding,
      runtimeCommands.unknownOutstanding,
      runtimeCommands.otherRuntimeOutstanding,
      static_cast<uint64_t>(commandObservation.status),
      commandObservation.commandPoolAvailable,
      commandObservation.obligations.size(),
      static_cast<uint64_t>(hostProgress),
      hostResourcesTerminal,
      runtimeRetired,
      pqOutput != nullptr,
      pqOutputExecutorState,
      pqOutputExecutorLease,
      pqOutputExecutorResult,
      pqOutputPoolOwned,
      completedPq != nullptr,
      pqOutputCompletion,
      pqOutputSlot,
      pqOutputSlotGeneration,
      pqOutputTargetGeneration,
      pqOutputTargetState,
      pqOutputSourceEpoch,
      pqOutputSourceSequence,
      pqOutputSourceTimeline};
  for (const auto& command : commandObservation.obligations)
  {
    key.insert(key.end(),
               {command.slot,
                command.instance.value,
                command.origin.ownerIdentity,
                command.origin.runtimeGeneration,
                static_cast<uint64_t>(command.origin.executionContext.backendType),
                command.origin.executionContext.physicalDevice.value,
                command.origin.executionContext.contextGeneration,
                command.origin.runtimeLocalDependenciesQualified,
                static_cast<uint64_t>(command.state),
                static_cast<uint64_t>(command.action),
                command.completion.executionContext.contextGeneration,
                command.completion.queue.family,
                command.completion.queue.index,
                command.completion.timelineValue,
                static_cast<uint64_t>(command.failure.phase),
                static_cast<uint64_t>(command.failure.submission),
                static_cast<uint64_t>(command.failure.queueSubmitResult),
                static_cast<uint64_t>(command.failure.markerStatus),
                static_cast<uint64_t>(command.failure.completionStatus)});
  }
  for (const char* cursor = reason; cursor && *cursor != '\0'; ++cursor)
    key.push_back(static_cast<uint64_t>(*cursor));

  if (key == m_lastStagedSuccessorRetirementDiagnostic)
    return;
  m_lastStagedSuccessorRetirementDiagnostic = std::move(key);

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-STALE-CANDIDATE-RETIREMENT owner={} runtimeGeneration={} "
      "desiredRecipeRevision={} stagedRecipeRevision={} lifecycle={} executionLeases={} "
      "candidateGraphOwnership={}/{}/{}/{}/{} localQuiescence={} sharedFoundationQuiescent={} "
      "runtimeCommands={} priorRuntimeGenerationCommands={} unownedCommands={} "
      "otherRuntimeCommands={} globalCommandPoolStatus={} globalOutstandingCommands={} "
      "hostProgress={} "
      "hostTerminalEvaluated={} hostOwnerBindingsTerminal={} runtimeRetired={} reason={}",
      candidate.OwnerInstanceIdentity().value, candidate.Generation(), m_recipeRevision,
      staged.recipeRevision, RuntimeBundleStateName(candidate.State()),
      staged.executionRecord ? staged.executionRecord->OutstandingLeases() : 0, ownership.gui,
      ownership.video, ownership.composition, ownership.output, ownership.presentation,
      candidate.IsLocallyQuiescent(), candidate.IsSharedFoundationQuiescent(),
      runtimeCommands.runtimeOutstanding, runtimeCommands.sameOwnerOtherGenerationOutstanding,
      runtimeCommands.unknownOutstanding, runtimeCommands.otherRuntimeOutstanding,
      static_cast<int>(commandObservation.status), commandObservation.obligations.size(),
      static_cast<int>(hostProgress),
      hostProgress == VulkanRuntimeRetiredResourcesProgress::COMPLETE, hostResourcesTerminal,
      runtimeRetired, reason);

  if (pqOutput)
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-STALE-CANDIDATE-PQ-OUTPUT owner={} runtimeGeneration={} "
        "executorState={} executorLease={} executorCompletedResult={} "
        "targetPoolOwned={} publicationCurrent={} publicationCandidate={} "
        "publicationRuntimeGeneration={} videoSource={}:{}:{} completionTimelineValue={} "
        "slot={} slotGeneration={} targetGeneration={} targetState={}",
        candidate.OwnerInstanceIdentity().value, candidate.Generation(), pqOutputExecutorState,
        pqOutputExecutorLease, pqOutputExecutorResult, pqOutputPoolOwned, completedPq != nullptr,
        completedPq ? completedPq->candidate.value : 0,
        completedPq ? completedPq->runtimeGeneration : 0, pqOutputSourceEpoch,
        pqOutputSourceSequence, pqOutputSourceTimeline, pqOutputCompletion, pqOutputSlot,
        pqOutputSlotGeneration, pqOutputTargetGeneration, pqOutputTargetState);

  // Emit exact command-origin and completion observations only when retirement state changes.
  if (foundation)
  {
    for (const auto& command : commandObservation.obligations)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-STALE-CANDIDATE-COMMAND owner={} runtimeGeneration={} "
          "commandOwner={} commandRuntimeGeneration={} commandBackend={} commandPhysicalDevice={} "
          "commandContextGeneration={} commandDependenciesQualified={} "
          "slot={} recordingInstance={} state={} "
          "action={} executionContextGeneration={} queue={}:{} timelineValue={} "
          "failurePhase={} submissionDisposition={} submitResult={} markerStatus={} "
          "completionStatus={}",
          candidate.OwnerInstanceIdentity().value, candidate.Generation(),
          command.origin.ownerIdentity, command.origin.runtimeGeneration,
          static_cast<int>(command.origin.executionContext.backendType),
          command.origin.executionContext.physicalDevice.value,
          command.origin.executionContext.contextGeneration,
          command.origin.runtimeLocalDependenciesQualified, command.slot, command.instance.value,
          static_cast<int>(command.state), static_cast<int>(command.action),
          command.completion.executionContext.contextGeneration, command.completion.queue.family,
          command.completion.queue.index, command.completion.timelineValue,
          static_cast<int>(command.failure.phase), static_cast<int>(command.failure.submission),
          static_cast<int>(command.failure.queueSubmitResult),
          static_cast<int>(command.failure.markerStatus),
          static_cast<int>(command.failure.completionStatus));
    }
  }
}

bool VulkanRuntimeGenerationController::IsDiscardedGeometrySuccessorRetirementCurrent(
    const VulkanNativeRuntimeSnapshot& snapshot,
    const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& targets,
    bool requireInitialSuccessor) const noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  using State = VulkanRuntimeGenerationState::State;
  const auto& retirement = m_discardedGeometrySuccessorRetirement;
  if (retirement && retirement->videoGui)
  {
    // The exact cancelled candidate and its retained predecessor are the authority
    // for retirement. The desired recipe may already have withdrawn VIDEO_GUI or
    // replaced its preparation intent. That cannot revoke ownership of work which
    // has already been admitted. The host still independently requalifies any
    // replacement before it is allowed to execute or present.
    if (m_state.CurrentState() != State::QUIESCING || retirement->executionRuntimeRetired ||
        !m_currentRuntime || !retirement->executionRecord ||
        retirement->executionRecord->Runtime() != m_currentRuntime.get() ||
        retirement->executionRecord->OwnerIdentity() != retirement->executionRuntime.owner ||
        retirement->executionRecord->RuntimeGeneration() !=
            retirement->executionRuntime.runtimeGeneration ||
        PhysicalActivationRuntimeIdentity{m_currentRuntime->OwnerInstanceIdentity(),
                                          m_currentRuntime->Generation()} !=
            retirement->executionRuntime ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            retirement->executionTargetGeneration.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() != retirement->executionTargetIdentity ||
        !m_currentRuntime->WasUnsubmittedPresentationRevokedFor(
            retirement->executionTargetGeneration, retirement->executionTargetIdentity) ||
        !m_retainedPredecessor || !m_retainedExecutionRecord ||
        m_retainedExecutionRecord->Runtime() != m_retainedPredecessor.get() ||
        PhysicalActivationRuntimeIdentity{m_retainedPredecessor->OwnerInstanceIdentity(),
                                          m_retainedPredecessor->Generation()} !=
            retirement->physicalPredecessorRuntime ||
        m_retainedExecutionRecord->OwnerIdentity() !=
            retirement->physicalPredecessorRuntime.owner ||
        m_retainedExecutionRecord->RuntimeGeneration() !=
            retirement->physicalPredecessorRuntime.runtimeGeneration ||
        !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor) ||
        !targets.active || !targets.preparing || targets.retiring ||
        targets.active->generation != retirement->physicalPredecessorTarget.generation ||
        targets.active->identity != retirement->physicalPredecessorTarget.identity ||
        targets.active->lifecycle != PresentationTargetLifecycle::ACTIVE ||
        targets.preparing->generation != retirement->executionTargetGeneration ||
        targets.preparing->identity != retirement->executionTargetIdentity ||
        targets.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
        !retirement->activationTicket ||
        (m_currentRuntime->OutputTransform().surfaceEncoding != OutputSurfaceEncoding::PQ &&
          !(retirement->releaseForFreshPreparation &&
            retirement->executionTargetIdentity.output.surfaceEncoding ==
                OutputSurfaceEncoding::SDR &&
            m_currentRuntime->OutputTransform().surfaceEncoding ==
                OutputSurfaceEncoding::SDR)))
      return false;

    if (retirement->releaseForFreshPreparation)
      return true;

    if (snapshot.surfaceIdentity != retirement->initiallyRequestedSuccessor.surface ||
        snapshot.drawableGeneration != retirement->initiallyRequestedSuccessor.drawable ||
        retirement->initiallyRequestedSuccessor.surface != targets.active->identity.surface ||
        retirement->initiallyRequestedSuccessor.output != targets.active->identity.output ||
        retirement->initiallyRequestedSuccessor.formatAlpha !=
            targets.active->identity.formatAlpha ||
        retirement->initiallyRequestedSuccessor.drawable == targets.active->identity.drawable ||
        m_retainedPredecessor->OutputTransform().surfaceEncoding != OutputSurfaceEncoding::PQ)
      return false;

    const auto& candidateTransform = m_currentRuntime->OutputTransform();
    const auto& predecessorTransform = m_retainedPredecessor->OutputTransform();
    if (candidateTransform.primaries != predecessorTransform.primaries ||
        candidateTransform.transfer != predecessorTransform.transfer ||
        candidateTransform.range != predecessorTransform.range ||
        candidateTransform.channelDepth != predecessorTransform.channelDepth ||
        candidateTransform.encoding != predecessorTransform.encoding ||
        candidateTransform.targetFormat != predecessorTransform.targetFormat ||
        candidateTransform.minimumLuminanceNits != predecessorTransform.minimumLuminanceNits ||
        candidateTransform.peakLuminanceNits != predecessorTransform.peakLuminanceNits ||
        candidateTransform.luminanceSource != predecessorTransform.luminanceSource ||
        candidateTransform.runtimeOutputRequest != predecessorTransform.runtimeOutputRequest ||
        candidateTransform.videoProvenance.has_value() !=
            predecessorTransform.videoProvenance.has_value())
      return false;
    if (candidateTransform.videoProvenance && predecessorTransform.videoProvenance)
    {
      const auto& a = *candidateTransform.videoProvenance;
      const auto& b = *predecessorTransform.videoProvenance;
      if (a.policyRendererGeneration != b.policyRendererGeneration ||
          a.policyDisplayGeneration != b.policyDisplayGeneration ||
          a.policySettingsGeneration != b.policySettingsGeneration ||
          a.surfaceAdapterGeneration != b.surfaceAdapterGeneration ||
          a.metadataAdapterGeneration != b.metadataAdapterGeneration ||
          a.metadataPreparedResourceGeneration != b.metadataPreparedResourceGeneration ||
          a.renderTargetAdapterGeneration != b.renderTargetAdapterGeneration ||
          a.executionContextGeneration != b.executionContextGeneration ||
          a.guiAdapterGeneration != b.guiAdapterGeneration ||
          a.guiPreparedResourceGeneration != b.guiPreparedResourceGeneration)
        return false;
    }

    auto expectedSuccessor = targets.active->identity;
    expectedSuccessor.drawable = retirement->initiallyRequestedSuccessor.drawable;
    return expectedSuccessor == retirement->initiallyRequestedSuccessor &&
           m_state.LatestRequestedGeneration() == snapshot.drawableGeneration.value;
  }
  if (!retirement || !m_currentRuntime || !m_activeExecutionRecord ||
      m_activeExecutionRecord->Runtime() != m_currentRuntime.get() ||
      m_activeExecutionRecord->OwnerIdentity() != retirement->executionRuntime.owner ||
      m_activeExecutionRecord->RuntimeGeneration() != retirement->executionRuntime.runtimeGeneration ||
      KODI::VIDEO::PhysicalActivationRuntimeIdentity{m_currentRuntime->OwnerInstanceIdentity(),
                                                     m_currentRuntime->Generation()} !=
          retirement->executionRuntime ||
      m_currentRuntime->OutputPresentationTargetGeneration() !=
          retirement->executionTargetGeneration.value ||
      m_currentRuntime->OutputPresentationTargetIdentity() !=
          retirement->executionTargetIdentity ||
      !m_currentRuntime->WasUnsubmittedPresentationRevokedFor(
          retirement->executionTargetGeneration, retirement->executionTargetIdentity) ||
      !m_retainedPredecessor || !m_retainedExecutionRecord ||
      m_retainedExecutionRecord->Runtime() != m_retainedPredecessor.get() ||
      PhysicalActivationRuntimeIdentity{m_retainedPredecessor->OwnerInstanceIdentity(),
                                        m_retainedPredecessor->Generation()} !=
          retirement->physicalPredecessorRuntime ||
      m_retainedExecutionRecord->OwnerIdentity() !=
          retirement->physicalPredecessorRuntime.owner ||
      m_retainedExecutionRecord->RuntimeGeneration() !=
          retirement->physicalPredecessorRuntime.runtimeGeneration ||
      !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor) ||
      !targets.active || !targets.preparing || targets.retiring ||
      targets.active->lifecycle != PresentationTargetLifecycle::ACTIVE ||
      targets.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      targets.active->generation != retirement->physicalPredecessorTarget.generation ||
      targets.active->identity != retirement->physicalPredecessorTarget.identity ||
      targets.preparing->identity.surface != snapshot.surfaceIdentity ||
      targets.preparing->identity.drawable != snapshot.drawableGeneration ||
      targets.preparing->generation == retirement->executionTargetGeneration ||
      !m_recipe.runtimeOutputRequest || !m_recipe.runtimeOutputRequest->IsValid() ||
      m_recipe.runtimeOutputRequest->domain != RuntimeOutputDomain::SDR ||
      m_recipe.runtimeOutputRequest->participants != RuntimeOutputParticipants::GUI_ONLY ||
      m_recipe.outputTransitionCorrelation || m_recipe.videoOutputPreparationIntent ||
      m_host.HasPendingOutputTransition() || m_pendingFirstPresentationAuthority ||
      m_currentRuntime->OutputTransitionProvenance() ||
      m_retainedPredecessor->OutputTransitionProvenance() ||
      m_currentRuntime->VideoGraph() || m_retainedPredecessor->VideoGraph() ||
      m_currentRuntime->PqOutputContract() || m_retainedPredecessor->PqOutputContract())
    return false;

  if (requireInitialSuccessor &&
      targets.preparing->identity != retirement->initiallyRequestedSuccessor)
    return false;

  auto expectedSuccessor = targets.active->identity;
  expectedSuccessor.drawable = snapshot.drawableGeneration;
  if (expectedSuccessor != targets.preparing->identity ||
      targets.active->identity.output != targets.preparing->identity.output ||
      m_currentRuntime->OutputPresentationTargetIdentity() != retirement->executionTargetIdentity ||
      retirement->executionTargetIdentity.output != targets.active->identity.output)
    return false;

  const auto& currentPolicy = m_currentRuntime->OutputPolicy();
  const auto& predecessorPolicy = m_retainedPredecessor->OutputPolicy();
  const auto& currentEnvironment = m_currentRuntime->OutputEnvironment();
  const auto& predecessorEnvironment = m_retainedPredecessor->OutputEnvironment();
  if (!currentPolicy || !predecessorPolicy || *currentPolicy != *predecessorPolicy ||
      !currentEnvironment || !predecessorEnvironment ||
      currentEnvironment->Identity() != predecessorEnvironment->Identity() ||
      currentEnvironment->Identity() != snapshot.outputEnvironmentIdentity ||
      m_currentRuntime->OutputTransform().runtimeOutputRequest != m_recipe.runtimeOutputRequest ||
      m_retainedPredecessor->OutputTransform().runtimeOutputRequest !=
          m_recipe.runtimeOutputRequest)
    return false;

  const auto& currentTransform = m_currentRuntime->OutputTransform();
  const auto& predecessorTransform = m_retainedPredecessor->OutputTransform();
  return currentTransform.IsValid() && predecessorTransform.IsValid() &&
         currentTransform.surfaceEncoding == OutputSurfaceEncoding::SDR &&
         currentTransform.surfaceEncoding == predecessorTransform.surfaceEncoding &&
         currentTransform.primaries == predecessorTransform.primaries &&
         currentTransform.transfer == predecessorTransform.transfer &&
         currentTransform.range == predecessorTransform.range &&
         currentTransform.channelDepth == predecessorTransform.channelDepth &&
         currentTransform.encoding == predecessorTransform.encoding &&
         currentTransform.targetFormat == predecessorTransform.targetFormat &&
         currentTransform.minimumLuminanceNits == predecessorTransform.minimumLuminanceNits &&
         currentTransform.peakLuminanceNits == predecessorTransform.peakLuminanceNits &&
         currentTransform.luminanceSource == predecessorTransform.luminanceSource &&
         currentTransform.sdrReferenceWhiteNits == predecessorTransform.sdrReferenceWhiteNits &&
         !currentTransform.videoProvenance && !predecessorTransform.videoProvenance &&
         !currentTransform.nativeSdrVideoPreparation &&
         !predecessorTransform.nativeSdrVideoPreparation;
}

VulkanRuntimeGenerationProgress
VulkanRuntimeGenerationController::ProgressDiscardedGeometrySuccessorRetirement(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  using Progress = VulkanRuntimeGenerationProgress;
  using State = VulkanRuntimeGenerationState::State;
  using RetiredProgress = VulkanRuntimeRetiredResourcesProgress;

  const auto targets = m_host.ObservePresentationTargets();
  if (m_state.CurrentState() != State::QUIESCING ||
      !IsDiscardedGeometrySuccessorRetirementCurrent(snapshot, targets, false) ||
      !m_currentRuntime || !m_discardedGeometrySuccessorRetirement->executionRecord)
  {
    m_lastProgressFailureReason = "DISCARDED_GEOMETRY_RETIREMENT_AUTHORITY_CHANGED";
    return Progress::WAITING;
  }

  auto& discarded = *m_currentRuntime;
  if (!discarded.ProgressQuiesce() || !discarded.IsLocallyQuiescent())
  {
    m_lastProgressFailureReason = "DISCARDED_GEOMETRY_RUNTIME_QUIESCE_PENDING";
    return Progress::WAITING;
  }
  // Cancellation retires the sealed first frame, not later accepted scheduler work.
  // Drain those exact revoked candidate references before testing the lease barrier.
  // This does not release native ownership or authorize the replacement.
  if (m_discardedGeometrySuccessorRetirement->videoGui &&
      m_discardedGeometrySuccessorRetirement->executionRecord->OutstandingLeases() != 0)
    m_host.RetireRevokedCandidateFrames(discarded);

  if (m_discardedGeometrySuccessorRetirement->executionRecord->OutstandingLeases() != 0 ||
      !discarded.ObserveOutstandingOwnership().Empty())
  {
    m_lastProgressFailureReason =
        m_discardedGeometrySuccessorRetirement->executionRecord->OutstandingLeases() != 0
            ? "DISCARDED_GEOMETRY_EXECUTION_LEASES_PENDING"
            : "DISCARDED_GEOMETRY_GRAPH_OWNERSHIP_PENDING";
    return Progress::WAITING;
  }

  const auto resourceProgress = m_host.ProgressRetiredRuntimeResourcesWithStatus(discarded);
  if (resourceProgress == RetiredProgress::OWNER_ADMISSION_CLOSED)
    return Progress::OWNER_ADMISSION_CLOSED;
  if (resourceProgress == RetiredProgress::FAILED)
  {
    m_lastProgressFailureReason = "DISCARDED_GEOMETRY_RESOURCE_RETIREMENT_FAILED";
    m_state.Fail();
    return Progress::UNAVAILABLE;
  }
  if (resourceProgress != RetiredProgress::COMPLETE ||
      !m_host.RetiredRuntimeResourcesTerminal(discarded))
  {
    m_lastProgressFailureReason =
        resourceProgress == RetiredProgress::OWNER_UNAVAILABLE
            ? "DISCARDED_GEOMETRY_OWNER_UNAVAILABLE"
            : "DISCARDED_GEOMETRY_EXTERNAL_RESOURCES_PENDING";
    return Progress::WAITING;
  }

  const auto discardedIdentity = m_discardedGeometrySuccessorRetirement->executionRuntime;
  const auto videoGui = m_discardedGeometrySuccessorRetirement->videoGui;
  const auto predecessorIdentity =
      m_discardedGeometrySuccessorRetirement->physicalPredecessorRuntime;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-GEOMETRY-RETIREMENT phase=DISCARDED_EXECUTION_SUCCESSOR_TERMINAL "
      "discardedOwner={} discardedRuntimeGeneration={} discardedTargetGeneration={} "
      "discardedDrawable={} physicalPredecessorOwner={} physicalPredecessorRuntimeGeneration={} "
      "physicalPredecessorDrawable={} leases=0 graphOwnership=EMPTY hostResourcesTerminal=true",
      discardedIdentity.owner.value, discardedIdentity.runtimeGeneration,
      m_discardedGeometrySuccessorRetirement->executionTargetGeneration.value,
      m_discardedGeometrySuccessorRetirement->executionTargetIdentity.drawable.value,
      predecessorIdentity.owner.value, predecessorIdentity.runtimeGeneration,
      m_discardedGeometrySuccessorRetirement->physicalPredecessorTarget.identity.drawable.value);

  // RetireSupersededRuntime intentionally refuses to detach the renderer's currently attached
  // bundle. Detach only after all exact D4 ownership and external-resource certificates are
  // terminal, then use the ordinary owner retirement operation. D3 remains in the separate
  // retained-predecessor role and continues to own PTA ACTIVE throughout.
  m_host.Detach(discarded);
  if (!m_host.RetireSupersededRuntime(discarded))
  {
    m_lastProgressFailureReason = "DISCARDED_GEOMETRY_RUNTIME_RETIRE_REJECTED";
    return Progress::WAITING;
  }

  m_currentRuntime.reset();
  m_activeExecutionRecord.reset();
  m_currentRuntime = std::move(m_retainedPredecessor);
  m_activeExecutionRecord = std::move(m_retainedExecutionRecord);
  if (!m_currentRuntime || !m_activeExecutionRecord ||
      KODI::VIDEO::PhysicalActivationRuntimeIdentity{m_currentRuntime->OwnerInstanceIdentity(),
                                                     m_currentRuntime->Generation()} !=
          predecessorIdentity ||
      !m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime) ||
      !m_state.MarkQuiescent())
  {
    m_lastProgressFailureReason = "PHYSICAL_PREDECESSOR_RESTORE_FAILED";
    m_state.Fail();
    return Progress::UNAVAILABLE;
  }

  if (videoGui)
  {
    m_discardedGeometrySuccessorRetirement->executionRuntimeRetired = true;
    if (m_discardedGeometrySuccessorRetirement->releaseForFreshPreparation)
    {
      // The detached record owns a shared runtime reference. Once the exact lease and
      // resource checks have passed, retaining it until a future request is unnecessary.
      m_discardedGeometrySuccessorRetirement->executionRecord.reset();
      return Progress::WAITING;
    }
    if (!targets.preparing ||
        targets.preparing->generation !=
            m_discardedGeometrySuccessorRetirement->executionTargetGeneration ||
        targets.preparing->identity !=
            m_discardedGeometrySuccessorRetirement->executionTargetIdentity ||
        targets.preparing->lifecycle !=
            KODI::VIDEO::PresentationTargetLifecycle::PREPARING)
    {
      m_lastProgressFailureReason = "PQ_GEOMETRY_REPLACEMENT_TARGET_IDENTITY_CHANGED";
      return Progress::WAITING;
    }
    const char* rejectionReason{};
    if (!m_host.CompletePqVideoGuiGeometrySupersession(
            *m_discardedGeometrySuccessorRetirement->activationTicket,
            *targets.preparing,
            m_discardedGeometrySuccessorRetirement->initiallyRequestedSuccessor,
            m_discardedGeometrySuccessorRetirement->cancelledCorrelation,
            &rejectionReason))
    {
      m_lastProgressFailureReason = rejectionReason ? rejectionReason
                                                     : "PQ_GEOMETRY_REPLACEMENT_FINALIZATION_PENDING";
      return Progress::WAITING;
    }
    m_discardedGeometrySuccessorRetirement.reset();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-PQ-GEOMETRY-SUPERSESSION phase=NEW_CANDIDATE_AUTHORIZED drawable={} "
        "preparingTargetWasReleased=true physicalPredecessorRetained=true",
        m_state.LatestRequestedGeneration());
    return BuildAndPublishReplacement();
  }

  m_discardedGeometrySuccessorRetirement.reset();

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-GEOMETRY-RETIREMENT phase=PHYSICAL_PREDECESSOR_RETAINED_FOR_BUILD "
      "owner={} runtimeGeneration={} activeDrawable={} requestedDrawable={}",
      predecessorIdentity.owner.value, predecessorIdentity.runtimeGeneration,
      m_currentRuntime->OutputPresentationTargetIdentity().drawable.value,
      m_state.LatestRequestedGeneration());
  return BuildAndPublishReplacement();
}

VulkanRuntimeGenerationProgress VulkanRuntimeGenerationController::ProgressActiveRuntime(
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  m_lastProgressFailureReason = nullptr;

  // J6E5FB: diagnostic-only observation at the ACTIVE replacement boundary.
  {
    const auto targets = m_host.ObservePresentationTargets();
    const uint64_t realizedDrawable =
        m_currentRuntime && m_currentRuntime->RealizationKey()
            ? m_currentRuntime->RealizationKey()->drawable.value : 0;

    const std::vector<uint64_t> key{
        reinterpret_cast<uint64_t>(this),
        snapshot.drawableGeneration.value,
        realizedDrawable,
        targets.active ? targets.active->generation.value : 0,
        targets.active ? targets.active->identity.drawable.value : 0,
        targets.preparing ? targets.preparing->generation.value : 0,
        targets.preparing ? targets.preparing->identity.drawable.value : 0,
        targets.retiring ? targets.retiring->generation.value : 0};

    static std::vector<uint64_t> previousKey;
    if (key != previousKey)
    {
      previousKey = key;
      CLog::Log(
          LOGINFO,
          "J6E5FB-ACTIVE snapshotDrawable={} realizedDrawable={} "
          "ptaActive={} activeDrawable={} ptaPreparing={} preparingDrawable={} "
          "ptaRetiring={} snapshotExtent={}x{}",
          snapshot.drawableGeneration.value, realizedDrawable,
          targets.active ? targets.active->generation.value : 0,
          targets.active ? targets.active->identity.drawable.value : 0,
          targets.preparing ? targets.preparing->generation.value : 0,
          targets.preparing ? targets.preparing->identity.drawable.value : 0,
          targets.retiring ? targets.retiring->generation.value : 0,
          snapshot.guiExtent.width, snapshot.guiExtent.height);
    }
  }

  if (!m_currentRuntime)
  {
    m_lastProgressFailureReason = "ACTIVE_RUNTIME_MISSING";
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  // A discarded geometry successor can be execution-current without ever becoming the physical
  // predecessor. Once the exact PTA transition is ACTIVE D3 / PREPARING D5, quiesce only D4;
  // retain D3 in the existing predecessor slot until D5 independently presents.
  if (m_discardedGeometrySuccessorRetirement)
  {
    const auto targets = m_host.ObservePresentationTargets();
    // The revoked execution successor is the retirement authority, not the first
    // replacement drawable. Further configures can replace PREPARING before this
    // owner pass. Validate the exact latest target just as during retirement.
    if (!IsDiscardedGeometrySuccessorRetirementCurrent(snapshot, targets, false))
    {
      m_lastProgressFailureReason = "DISCARDED_GEOMETRY_SUCCESSOR_NOT_CURRENT";
      return VulkanRuntimeGenerationProgress::CURRENT;
    }
    if (m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        snapshot.drawableGeneration.value == m_state.AdmittedGeneration() ||
        m_state.Observe(snapshot.drawableGeneration.value) !=
            VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED ||
        !m_currentRuntime->BeginQuiesce())
    {
      m_lastProgressFailureReason = "DISCARDED_GEOMETRY_QUIESCE_START_REJECTED";
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                       "DISCARDED_GEOMETRY_SUCCESSOR_QUIESCE");
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GEOMETRY-RETIREMENT phase=DISCARDED_EXECUTION_SUCCESSOR_QUIESCING "
        "discardedOwner={} discardedRuntimeGeneration={} discardedDrawable={} "
        "physicalPredecessorOwner={} physicalPredecessorRuntimeGeneration={} "
        "physicalPredecessorDrawable={} desiredDrawable={} ptaActiveRetained=true",
        m_discardedGeometrySuccessorRetirement->executionRuntime.owner.value,
        m_discardedGeometrySuccessorRetirement->executionRuntime.runtimeGeneration,
        m_discardedGeometrySuccessorRetirement->executionTargetIdentity.drawable.value,
        m_discardedGeometrySuccessorRetirement->physicalPredecessorRuntime.owner.value,
        m_discardedGeometrySuccessorRetirement->physicalPredecessorRuntime.runtimeGeneration,
        m_discardedGeometrySuccessorRetirement->physicalPredecessorTarget.identity.drawable.value,
        snapshot.drawableGeneration.value);
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  const auto activeExecutionRouteCanRender = [this]() noexcept {
    if (!m_currentRuntime || !m_currentRuntime->IsActive() || !m_activeExecutionRecord ||
        m_activeExecutionRecord->Runtime() != m_currentRuntime.get() ||
        m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !CanBeginRender(AdmittedGeneration()))
      return false;
    const auto execution = m_executionAuthority->ObserveExecution();
    return execution.active.published &&
           execution.active.owner == m_currentRuntime->OwnerInstanceIdentity() &&
           execution.active.runtimeGeneration == m_currentRuntime->Generation() &&
           m_activeExecutionRecord->OwnerIdentity() == execution.active.owner;
  };

  // A staged successor may replace the physical output without using the later activation-
  // transaction path (for example, a candidate whose presentation eligibility is already
  // complete). In that case the same exact, current physical plan is the authority for retaining
  // the predecessor's GUI content during quiescence. A recipe/realization replacement without
  // this plan must continue through generic quiescence.
  const auto stagedPhysicalReplacementPlanCurrent = [this](StagedSuccessor& staged) noexcept {
    if (!staged.presentationCorrelation)
      return true;
    if (!m_currentRuntime || !staged.candidate || !staged.outputPlanPreflightComplete ||
        !m_host.PreparePhysicalActivationPlan(*staged.candidate, m_currentRuntime.get(),
                                              staged.outputPreparation))
    {
      const char* reason = !m_currentRuntime ? "NO_CURRENT_RUNTIME"
                           : !staged.candidate ? "NO_CANDIDATE"
                           : !staged.outputPlanPreflightComplete ? "PREFLIGHT_NOT_COMPLETE"
                                                                 : "HOST_PLAN_NOT_CURRENT";
      static std::string lastEarlyReason;
      if (lastEarlyReason != reason)
      {
        lastEarlyReason = reason;
        KODI_OUTPUT_TRANSITION_DIAG_LOG(
            LOGWARNING,
            "TRANSITION-ACTIVATION-EXACT-PLAN-PROBE reason={} planValid={} preflightResult={} "
            "rejection={} deferralBegun={}",
            reason, staged.outputPreparation.physicalActivationPlan.IsValid(),
            staged.outputPreparation.physicalPlanPreflightResult,
            staged.outputPreparation.physicalPlanPreflightRejection,
            staged.outputPreparation.deferralBegun);
      }
      return false;
    }
    const auto& plan = staged.outputPreparation.physicalActivationPlan;
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessorIdentity{
        m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()};
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity candidateIdentity{
        staged.candidate->OwnerInstanceIdentity(), staged.candidate->Generation()};
    const bool exactPlan = plan.IsValid() && plan.correlation == *staged.presentationCorrelation &&
                           plan.predecessorRuntimeIdentity == predecessorIdentity &&
                           plan.candidateRuntimeIdentity == candidateIdentity &&
                           plan.predecessorTargetUse && plan.predecessorTargetUse->IsValid() &&
                           plan.predecessorTargetUse->targetGeneration.value ==
                               m_currentRuntime->OutputPresentationTargetGeneration() &&
                           plan.predecessorTargetUse->targetIdentity ==
                               m_currentRuntime->OutputPresentationTargetIdentity() &&
                           plan.candidateTargetUse && plan.candidateTargetUse->IsValid() &&
                           plan.candidateTargetUse->targetGeneration.value ==
                               staged.candidate->OutputPresentationTargetGeneration() &&
                           plan.candidateTargetUse->targetIdentity ==
                               staged.candidate->OutputPresentationTargetIdentity();
    if (!exactPlan)
    {
      const char* reason =
          !plan.IsValid() ? "PLAN_INVALID"
          : plan.correlation != *staged.presentationCorrelation ? "CORRELATION"
          : plan.predecessorRuntimeIdentity != predecessorIdentity ? "PREDECESSOR_RUNTIME_IDENTITY"
          : plan.candidateRuntimeIdentity != candidateIdentity ? "CANDIDATE_RUNTIME_IDENTITY"
          : !plan.predecessorTargetUse || !plan.predecessorTargetUse->IsValid()
              ? "PREDECESSOR_TARGET_USE_ABSENT"
          : plan.predecessorTargetUse->targetGeneration.value !=
                    m_currentRuntime->OutputPresentationTargetGeneration()
              ? "PREDECESSOR_TARGET_GENERATION"
          : plan.predecessorTargetUse->targetIdentity !=
                    m_currentRuntime->OutputPresentationTargetIdentity()
              ? "PREDECESSOR_TARGET_IDENTITY"
          : !plan.candidateTargetUse || !plan.candidateTargetUse->IsValid()
              ? "CANDIDATE_TARGET_USE_ABSENT"
          : plan.candidateTargetUse->targetGeneration.value !=
                    staged.candidate->OutputPresentationTargetGeneration()
              ? "CANDIDATE_TARGET_GENERATION"
              : "CANDIDATE_TARGET_IDENTITY";
      static std::string lastReason;
      if (lastReason != reason)
      {
        lastReason = reason;
        KODI_OUTPUT_TRANSITION_DIAG_LOG(
            LOGWARNING,
            "TRANSITION-ACTIVATION-EXACT-PLAN-PROBE reason={} planPredecessor={}:{} current={}:{} "
            "planPredTarget={} currentTarget={} planCandTarget={} candidateTarget={}",
            reason,
            plan.predecessorRuntimeIdentity ? plan.predecessorRuntimeIdentity->owner.value : 0,
            plan.predecessorRuntimeIdentity ? plan.predecessorRuntimeIdentity->runtimeGeneration
                                            : 0,
            predecessorIdentity.owner.value, predecessorIdentity.runtimeGeneration,
            plan.predecessorTargetUse ? plan.predecessorTargetUse->targetGeneration.value : 0,
            m_currentRuntime->OutputPresentationTargetGeneration(),
            plan.candidateTargetUse ? plan.candidateTargetUse->targetGeneration.value : 0,
            staged.candidate->OutputPresentationTargetGeneration());
      }
    }
    return exactPlan;
  };
  const auto beginStagedPredecessorQuiescence = [this](StagedSuccessor& staged) noexcept {
    if (!m_currentRuntime || !m_state.RequestReplacement())
      return false;
    if (!staged.presentationCorrelation)
    {
      // Geometry-only successor: qualify the native presentation handoff
      // exclusively from the exact PTA ACTIVE predecessor and PREPARING successor.
      // Ordinary unmatched quiescence retains the strict retirement certificate.
      const auto targets = m_host.ObservePresentationTargets();
      const bool exactPhysicalSuccessor =
          targets.active && targets.preparing && staged.candidate &&
          targets.active->identity.IsValid() && targets.preparing->identity.IsValid() &&
          targets.active->identity.surface == targets.preparing->identity.surface &&
          m_currentRuntime->OutputPresentationTargetGeneration() == targets.active->generation.value &&
          m_currentRuntime->OutputPresentationTargetIdentity() == targets.active->identity &&
          staged.candidate->OutputPresentationTargetGeneration() == targets.preparing->generation.value &&
          staged.candidate->OutputPresentationTargetIdentity() == targets.preparing->identity;
      if (exactPhysicalSuccessor)
      {
        return m_currentRuntime->BeginQuiesceForPhysicalReplacement(
            {m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()},
            {targets.active->generation, targets.active->identity});
      }
      return m_currentRuntime->BeginQuiesce();
    }
    const auto& plan = staged.outputPreparation.physicalActivationPlan;
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessorIdentity{
        m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()};
    return plan.predecessorTargetUse &&
           m_currentRuntime->BeginQuiesceForPhysicalReplacement(
               predecessorIdentity, *plan.predecessorTargetUse);
  };

  if (m_stagedSuccessor && !m_stagedSuccessor->stale &&
      m_stagedSuccessor->presentationArm == VulkanRuntimePresentationArmState::ARMED &&
      m_stagedSuccessor->outputCandidateScope && m_stagedSuccessor->presentationCorrelation &&
      !m_host.IsRuntimeOutputCandidateArmCurrent(*m_stagedSuccessor->outputCandidateScope,
                                                 *m_stagedSuccessor->presentationCorrelation))
  {
    // The output coordinator is the authority for a GUI-only candidate's exact activation
    // correlation. Mailbox invalidation may cancel that pending transition while the candidate
    // remains structurally prepared. Do not let cached recipe/arm fields keep that candidate
    // eligible: revoke it and progress only its existing exact retirement obligations.
    RevokeStagedSuccessor("OUTPUT_AUTHORITY_CORRELATION_REVOKED");
  }

  const auto revokedUnsealedCandidateWork = [this](const StagedSuccessor& staged) noexcept
  {
    return !staged.stale && staged.candidate && staged.preparationIntent &&
           !staged.executionHandedOff &&
           !staged.outputPreparation.videoOutputPreparation &&
           !staged.outputReservation.IsValid() &&
           !staged.candidate->PresentationCommitEntered() &&
           m_currentRuntime && m_currentRuntime->IsActive() &&
           m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
           m_host.HasRevokedCandidateVideoWorkAuthority(*staged.candidate);
  };

  if (m_stagedSuccessor && revokedUnsealedCandidateWork(*m_stagedSuccessor))
    RevokeStagedSuccessor("CANDIDATE_VIDEO_WORK_AUTHORITY_REVOKED");

  if (m_stagedSuccessor && m_stagedSuccessor->stale)
  {
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::CURRENT;

    // Retirement may have terminalized the target still named by the
    // desired preparation. Let the host consume its retained request
    // before testing successor admission or quiescing the predecessor.
    if (DesiredPreparationTargetWasTerminalized())
    {
      m_lastProgressFailureReason = "PREPARATION_TARGET_RENOMINATION_REQUIRED";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
  }

  const bool hasArmedGuiOutputSuccessor =
      m_stagedSuccessor && !m_stagedSuccessor->stale &&
      m_stagedSuccessor->outputRequest && m_stagedSuccessor->outputCandidateScope &&
      m_stagedSuccessor->presentationCorrelation &&
      m_stagedSuccessor->presentationArm == VulkanRuntimePresentationArmState::ARMED &&
      !m_stagedSuccessor->preparationIntent &&
      m_stagedSuccessor->outputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY;
  // RuntimeMatchesDesiredRecipe() describes the native realization and output policy. A new
  // GUI_ONLY request can still require its own target-qualified candidate even when those
  // physical fields are unchanged: the active runtime's transform must carry that exact request
  // (SDR), or its target/policy must already realize the requested PQ domain (HDR). Do not let
  // the ACTIVE fast path swallow that request before the candidate admission below.
  const auto outputTargets = m_host.ObservePresentationTargets();
  const auto outputRequestMatchesTarget = [&](
      const std::optional<KODI::VIDEO::PresentationTargetInstance>& target) {
    if (!target || !m_recipe.runtimeOutputRequest)
      return false;
    const bool hdr = m_recipe.runtimeOutputRequest->domain ==
                     KODI::WINDOWING::RuntimeOutputDomain::HDR;
    return target->identity.output.surfaceEncoding ==
               (hdr ? KODI::VIDEO::OutputSurfaceEncoding::PQ
                    : KODI::VIDEO::OutputSurfaceEncoding::SDR) &&
           target->identity.output.primaries ==
               (hdr ? KODI::VIDEO::OutputColorPrimaries::BT2020
                    : KODI::VIDEO::OutputColorPrimaries::BT709) &&
           target->identity.output.transfer ==
               (hdr ? KODI::VIDEO::OutputColorTransfer::PQ
                    : KODI::VIDEO::OutputColorTransfer::SDR) &&
           target->identity.output.targetEncoding ==
               (hdr ? KODI::VIDEO::OutputEncoding::PQ_BT2020
                    : KODI::VIDEO::OutputEncoding::SDR_BT709);
  };
  const bool preparingOutputRequestTarget =
      m_recipe.runtimeOutputRequest && m_recipe.runtimeOutputRequest->IsValid() &&
      m_recipe.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      outputRequestMatchesTarget(outputTargets.preparing) &&
      (m_currentRuntime->OutputPresentationTargetGeneration() !=
           outputTargets.preparing->generation.value ||
       m_currentRuntime->OutputPresentationTargetIdentity() != outputTargets.preparing->identity);
  const bool guiOnlyOutputRequestNeedsCandidate =
      m_recipe.runtimeOutputRequest && m_recipe.runtimeOutputRequest->IsValid() &&
      m_recipe.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      (preparingOutputRequestTarget ||
       (m_recipe.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
        m_currentRuntime->OutputTransform().runtimeOutputRequest !=
            m_recipe.runtimeOutputRequest) ||
       (m_recipe.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
        (m_currentRuntime->OutputPresentationTargetIdentity().output.surfaceEncoding !=
             KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         m_currentRuntime->OutputPresentationTargetIdentity().output.primaries !=
             KODI::VIDEO::OutputColorPrimaries::BT2020 ||
         !m_currentRuntime->OutputPolicy() ||
         m_currentRuntime->OutputPolicy()->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         m_currentRuntime->OutputPolicy()->outputPrimaries !=
             KODI::VIDEO::OutputColorPrimaries::BT2020)));
  // Before the first physical promotion there is no ACTIVE or RETIRING target whose output
  // contract must be preserved while a GUI_ONLY candidate is prepared. If the exact current PTA
  // PREPARING target matches this drawable, a non-stageable D1 runtime may be quiesced and
  // rebuilt for that target. Holding the request for a beside-active candidate here deadlocks
  // initial drawable supersession: no physical predecessor exists to retain.
  const bool exactUnpresentedGuiOnlyDrawableSuccessor =
      guiOnlyOutputRequestNeedsCandidate && !outputTargets.active && !outputTargets.retiring &&
      outputTargets.preparing &&
      outputTargets.preparing->lifecycle ==
          KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
      outputTargets.preparing->identity.surface == snapshot.surfaceIdentity &&
      outputTargets.preparing->identity.drawable == snapshot.drawableGeneration &&
      outputRequestMatchesTarget(outputTargets.preparing);
  // A quiescent predecessor can retain a RETIRING GUI_COMPOSITE binding until the output
  // coordinator sees the exact GUI-only successor candidate. Permit only that candidate to be
  // constructed when the retained runtime is no longer required by physical presentation
  // authority. The staged-successor path below continues to wait for exact predecessor
  // retirement before activation; a PTA-required runtime remains an absolute staging barrier.
  // J6E5FF: a same-contract physical drawable successor is not a new
  // output-domain candidate. Admission uses the same exact PTA identity
  // certificate as the non-stageable replacement path below.
  const bool exactPresentedGuiOnlyDrawableSuccessor = [&]() noexcept {
    if (!guiOnlyOutputRequestNeedsCandidate ||
        !outputTargets.active || !outputTargets.preparing || outputTargets.retiring ||
        m_stagedSuccessor || m_retainedPredecessor ||
        m_recipe.outputTransitionCorrelation || m_recipe.videoOutputPreparationIntent ||
        m_host.HasPendingOutputTransition() ||
        outputTargets.active->lifecycle !=
            KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        outputTargets.preparing->lifecycle !=
            KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        !outputTargets.active->identity.IsValid() ||
        !outputTargets.preparing->identity.IsValid() ||
        !outputRequestMatchesTarget(outputTargets.active) ||
        !outputRequestMatchesTarget(outputTargets.preparing) ||
        !m_currentRuntime->RealizationKey() ||
        m_currentRuntime->RealizationKey()->drawable !=
            outputTargets.active->identity.drawable ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            outputTargets.active->generation.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() !=
            outputTargets.active->identity ||
        outputTargets.active->identity.surface != snapshot.surfaceIdentity ||
        outputTargets.active->identity.drawable == snapshot.drawableGeneration ||
        outputTargets.preparing->identity.drawable != snapshot.drawableGeneration ||
        !m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime))
      return false;

    // A changed SDR transform or unresolved HDR output policy must still
    // use exact output-request candidate admission.
    if (m_recipe.runtimeOutputRequest->domain ==
            KODI::WINDOWING::RuntimeOutputDomain::SDR &&
        m_currentRuntime->OutputTransform().runtimeOutputRequest !=
            m_recipe.runtimeOutputRequest)
      return false;

    if (m_recipe.runtimeOutputRequest->domain ==
            KODI::WINDOWING::RuntimeOutputDomain::HDR &&
        (!m_currentRuntime->OutputPolicy() ||
         m_currentRuntime->OutputPolicy()->encoding !=
             KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         m_currentRuntime->OutputPolicy()->outputPrimaries !=
             KODI::VIDEO::OutputColorPrimaries::BT2020))
      return false;

    auto expectedSuccessor = outputTargets.active->identity;
    expectedSuccessor.drawable = snapshot.drawableGeneration;
    return expectedSuccessor == outputTargets.preparing->identity;
  }();

  const bool guiOnlyOutputCanReconcileUnrequiredPredecessor =
      guiOnlyOutputRequestNeedsCandidate && m_retainedPredecessor &&
      !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor);
  // A physically promoted output runtime keeps the immutable transition correlation that
  // qualified its candidate-owned resources. Once this exact runtime is the published active
  // execution route and its target is still required by presentation authority, that correlation
  // is completed provenance rather than a new desired-state difference. Accept it only for the
  // active fast path: a later recipe correlation must still match exactly, and output policy,
  // environment, realization and GUI-only request checks below remain authoritative.
  const auto committedActiveCorrelation =
      m_currentRuntime->OutputTransitionProvenance() && activeExecutionRouteCanRender() &&
              m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime)
          ? m_currentRuntime->OutputTransitionProvenance()
          : std::nullopt;
  if (SnapshotMatchesRuntime(snapshot, *m_currentRuntime) &&
      RuntimeMatchesDesiredRecipe(*m_currentRuntime, m_recipe, committedActiveCorrelation) &&
      !hasArmedGuiOutputSuccessor && !guiOnlyOutputRequestNeedsCandidate)
  {
    m_stagedPreparationFailure.reset();
    m_lastProgressFailureReason = "ACTIVE_RUNTIME_ALREADY_SATISFIES_DESIRED_RECIPE";
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  const auto hostCanStage = [&]() noexcept {
    return HostCanStageBesideActive(m_recipe, snapshot);
  };
  const auto canStage = [&]() noexcept {
    return (!m_retainedPredecessor || guiOnlyOutputCanReconcileUnrequiredPredecessor) &&
           hostCanStage();
  };
  const auto presentationTargets = m_host.ObservePresentationTargets();
  const auto stageFailureKey = [&]() {
    StagedPreparationFailureKey key;
    key.activeKey = m_currentRuntime->RealizationKey();
    key.recipeRevision = m_recipeRevision;
    key.outputRequestGeneration = m_recipe.runtimeOutputRequest
                                      ? m_recipe.runtimeOutputRequest->generation
                                      : 0;
    if (presentationTargets.preparing)
    {
      key.preparingTargetGeneration = presentationTargets.preparing->generation.value;
      key.preparingSurfaceGeneration =
          presentationTargets.preparing->identity.surface.generation;
      key.preparingDrawable = presentationTargets.preparing->identity.drawable.value;
    }
    return key;
  };
  const auto releaseFailedPreparationTarget = [&]() noexcept {
    if (m_failedPreparationTargetCancellationComplete || !m_recipe.videoOutputPreparationIntent)
    {
      m_failedPreparationTargetCancellationComplete = true;
      return true;
    }
    m_failedPreparationTargetCancellationComplete =
        m_host.CancelFailedVideoOutputPreparation(*m_recipe.videoOutputPreparationIntent);
    if (m_failedPreparationTargetCancellationComplete)
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-CANDIDATE-PREPARATION result=PARKED targetCancelled=true "
          "intent={} targetGeneration={} source={}:{}:{}",
          m_recipe.videoOutputPreparationIntent->intentGeneration,
          m_recipe.videoOutputPreparationIntent->presentationTargetGeneration.value,
          m_recipe.videoOutputPreparationIntent->sourceIdentity.epoch,
          m_recipe.videoOutputPreparationIntent->sourceIdentity.sequence,
          m_recipe.videoOutputPreparationIntent->sourceIdentity.timelineGeneration);
    return m_failedPreparationTargetCancellationComplete;
  };
  const auto appendTarget = [](std::vector<uint64_t>& key,
                               const std::optional<KODI::VIDEO::PresentationTargetInstance>& target)
  {
    key.push_back(target.has_value());
    if (!target)
      return;
    key.push_back(target->generation.value);
    key.push_back(target->identity.surface.generation);
    key.push_back(target->identity.drawable.value);
    key.push_back(static_cast<uint64_t>(target->identity.output.surfaceEncoding));
    key.push_back(static_cast<uint64_t>(target->identity.output.primaries));
    key.push_back(static_cast<uint64_t>(target->identity.output.transfer));
    key.push_back(static_cast<uint64_t>(target->identity.output.range));
    key.push_back(static_cast<uint64_t>(target->identity.output.targetEncoding));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.componentModel));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.precision));
    key.push_back(static_cast<uint64_t>(target->identity.formatAlpha.alpha));
    key.push_back(static_cast<uint64_t>(target->lifecycle));
  };
  const auto appendText = [](std::vector<uint64_t>& key, const char* text) {
    for (const char* cursor = text; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
  };
  const auto reportStageGate = [&](const char* result, const char* reason,
                                   bool candidateConstructionAttempted,
                                   CandidateBuildReadiness buildReadiness,
                                   VulkanRuntimePresentationEligibility eligibility,
                                   const VulkanRuntimeBundle* candidate)
  {
    const auto activeOwnership = m_currentRuntime->ObserveOutstandingOwnership();
    const auto retainedOwnership = m_retainedPredecessor
                                      ? m_retainedPredecessor->ObserveOutstandingOwnership()
                                      : VulkanRuntimeOutstandingOwnership{};
    const bool retainedRequiredByPta =
        m_retainedPredecessor &&
        m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor);
    const bool retainedResourcesTerminal =
        m_retainedPredecessor && m_host.RetiredRuntimeResourcesTerminal(*m_retainedPredecessor);
    std::vector<uint64_t> key;
    key.reserve(80);
    key.push_back(m_recipeRevision);
    key.push_back(static_cast<uint64_t>(m_recipe.outputPolicy.encoding));
    key.push_back(static_cast<uint64_t>(m_recipe.outputPolicy.outputPrimaries));
    key.push_back(m_recipe.outputPolicy.authorityIdentity);
    key.push_back(m_recipe.outputPolicy.generation);
    key.push_back(m_recipe.videoRequest.has_value());
    key.push_back(m_recipe.videoOutputPreparationIntent.has_value());
    if (m_recipe.videoOutputPreparationIntent)
    {
      const auto& intent = *m_recipe.videoOutputPreparationIntent;
      key.push_back(intent.sourceIdentity.epoch);
      key.push_back(intent.sourceIdentity.timelineGeneration);
      key.push_back(intent.rendererLifecycleGeneration);
      key.push_back(intent.rendererExecutionGeneration);
      key.push_back(intent.rendererPolicyGeneration);
      key.push_back(intent.displayPolicyGeneration);
      key.push_back(intent.settingsPolicyGeneration);
      key.push_back(intent.outputPolicyAuthorityIdentity);
      key.push_back(intent.outputPolicyGeneration);
      key.push_back(intent.presentationTargetGeneration.value);
      key.push_back(intent.presentationTargetIdentity.surface.generation);
      key.push_back(intent.presentationTargetIdentity.drawable.value);
    }
    appendTarget(key, presentationTargets.active);
    appendTarget(key, presentationTargets.preparing);
    appendTarget(key, presentationTargets.retiring);
    key.push_back(m_currentRuntime->Generation());
    key.push_back(m_currentRuntime->OutputPresentationTargetGeneration());
    key.push_back(m_currentRuntime->OutputPresentationTargetIdentity().surface.generation);
    key.push_back(m_currentRuntime->OutputPresentationTargetIdentity().drawable.value);
    key.push_back(m_activeExecutionRecord ? m_activeExecutionRecord->OutstandingLeases() : 0);
    key.push_back(activeOwnership.gui);
    key.push_back(activeOwnership.composition);
    key.push_back(activeOwnership.output);
    key.push_back(activeOwnership.presentation);
    key.push_back(activeOwnership.video);
    key.push_back(m_currentRuntime->IsLocallyQuiescent());
    key.push_back(m_currentRuntime->IsSharedFoundationQuiescent());
    key.push_back(m_retainedPredecessor != nullptr);
    if (m_retainedPredecessor)
    {
      key.push_back(m_retainedPredecessor->Generation());
      key.push_back(m_retainedPredecessor->OutputPresentationTargetGeneration());
      key.push_back(m_retainedPredecessor->OutputPresentationTargetIdentity().surface.generation);
      key.push_back(m_retainedPredecessor->OutputPresentationTargetIdentity().drawable.value);
      key.push_back(m_retainedExecutionRecord
                        ? m_retainedExecutionRecord->OutstandingLeases()
                        : 0);
      key.push_back(retainedRequiredByPta);
      key.push_back(retainedOwnership.gui);
      key.push_back(retainedOwnership.composition);
      key.push_back(retainedOwnership.output);
      key.push_back(retainedOwnership.presentation);
      key.push_back(retainedOwnership.video);
      key.push_back(m_retainedPredecessor->IsCandidateImageDescriptionRetirementTerminal());
      key.push_back(m_retainedPredecessor->IsLocallyQuiescent());
      key.push_back(m_retainedPredecessor->IsSharedFoundationQuiescent());
      key.push_back(retainedResourcesTerminal);
    }
    key.push_back(hostCanStage());
    key.push_back(canStage());
    key.push_back(static_cast<uint64_t>(eligibility));
    key.push_back(static_cast<uint64_t>(buildReadiness));
    key.push_back(candidateConstructionAttempted);
    key.push_back(candidate != nullptr);
    if (candidate)
    {
      key.push_back(candidate->Generation());
      key.push_back(candidate->IsCandidateVideoExecutionReady());
    }
    appendText(key, result);
    appendText(key, reason);
    if (key == m_lastStageGateDiagnostic)
      return;
    m_lastStageGateDiagnostic = std::move(key);

    const auto targetGeneration = [](const auto& target)
    { return target ? target->generation.value : uint64_t{0}; };
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-STAGE-GATE recipeRevision={} route={} outputPolicy={}/{} "
        "prepPresent={} prepSource={}:{} prepTarget={}/{}:{} "
        "ptaActive={}/{}:{}:{}/{}/{}/{}/{} ptaPreparing={}/{}:{}:{}/{}/{}/{}/{} "
        "ptaRetiring={}/{}:{}:{}/{}/{}/{}/{} activeRuntime={} activePta={}/{}:{} "
        "retainedRuntime={} retainedPta={}/{}:{} requiredByPTA={} retainedLeases={} "
        "retainedRefs={}/{}/{}/{}/{} candidateDescriptionTerminal={} "
        "retainedResourcesTerminal={} hostCanStage={} eligible={} buildReadiness={} "
        "candidateAttempted={} candidateGeneration={} result={} reason={}",
        m_recipeRevision,
        m_recipe.videoOutputPreparationIntent ? "VIDEO_GUI_SUCCESSOR" : "RUNTIME_SUCCESSOR",
        static_cast<int>(m_recipe.outputPolicy.encoding),
        static_cast<int>(m_recipe.outputPolicy.outputPrimaries),
        m_recipe.videoOutputPreparationIntent.has_value(),
        m_recipe.videoOutputPreparationIntent
            ? m_recipe.videoOutputPreparationIntent->sourceIdentity.epoch
            : 0,
        m_recipe.videoOutputPreparationIntent
            ? m_recipe.videoOutputPreparationIntent->sourceIdentity.timelineGeneration
            : 0,
        m_recipe.videoOutputPreparationIntent
            ? m_recipe.videoOutputPreparationIntent->presentationTargetGeneration.value
            : 0,
        m_recipe.videoOutputPreparationIntent
            ? m_recipe.videoOutputPreparationIntent->presentationTargetIdentity.surface.generation
            : 0,
        m_recipe.videoOutputPreparationIntent
            ? m_recipe.videoOutputPreparationIntent->presentationTargetIdentity.drawable.value
            : 0,
        targetGeneration(presentationTargets.active),
        presentationTargets.active ? presentationTargets.active->identity.surface.generation : 0,
        presentationTargets.active ? presentationTargets.active->identity.drawable.value : 0,
        presentationTargets.active
            ? static_cast<int>(presentationTargets.active->identity.output.surfaceEncoding)
            : -1,
        presentationTargets.active
            ? static_cast<int>(presentationTargets.active->identity.output.primaries)
            : -1,
        presentationTargets.active
            ? static_cast<int>(presentationTargets.active->identity.output.transfer)
            : -1,
        presentationTargets.active
            ? static_cast<int>(presentationTargets.active->identity.output.range)
            : -1,
        presentationTargets.active
            ? static_cast<int>(presentationTargets.active->identity.output.targetEncoding)
            : -1,
        targetGeneration(presentationTargets.preparing),
        presentationTargets.preparing ? presentationTargets.preparing->identity.surface.generation
                                      : 0,
        presentationTargets.preparing ? presentationTargets.preparing->identity.drawable.value : 0,
        presentationTargets.preparing
            ? static_cast<int>(presentationTargets.preparing->identity.output.surfaceEncoding)
            : -1,
        presentationTargets.preparing
            ? static_cast<int>(presentationTargets.preparing->identity.output.primaries)
            : -1,
        presentationTargets.preparing
            ? static_cast<int>(presentationTargets.preparing->identity.output.transfer)
            : -1,
        presentationTargets.preparing
            ? static_cast<int>(presentationTargets.preparing->identity.output.range)
            : -1,
        presentationTargets.preparing
            ? static_cast<int>(presentationTargets.preparing->identity.output.targetEncoding)
            : -1,
        targetGeneration(presentationTargets.retiring),
        presentationTargets.retiring ? presentationTargets.retiring->identity.surface.generation
                                     : 0,
        presentationTargets.retiring ? presentationTargets.retiring->identity.drawable.value : 0,
        presentationTargets.retiring
            ? static_cast<int>(presentationTargets.retiring->identity.output.surfaceEncoding)
            : -1,
        presentationTargets.retiring
            ? static_cast<int>(presentationTargets.retiring->identity.output.primaries)
            : -1,
        presentationTargets.retiring
            ? static_cast<int>(presentationTargets.retiring->identity.output.transfer)
            : -1,
        presentationTargets.retiring
            ? static_cast<int>(presentationTargets.retiring->identity.output.range)
            : -1,
        presentationTargets.retiring
            ? static_cast<int>(presentationTargets.retiring->identity.output.targetEncoding)
            : -1,
        m_currentRuntime->Generation(), m_currentRuntime->OutputPresentationTargetGeneration(),
        m_currentRuntime->OutputPresentationTargetIdentity().surface.generation,
        m_currentRuntime->OutputPresentationTargetIdentity().drawable.value,
        m_retainedPredecessor ? m_retainedPredecessor->Generation() : 0,
        m_retainedPredecessor ? m_retainedPredecessor->OutputPresentationTargetGeneration() : 0,
        m_retainedPredecessor
            ? m_retainedPredecessor->OutputPresentationTargetIdentity().surface.generation
            : 0,
        m_retainedPredecessor
            ? m_retainedPredecessor->OutputPresentationTargetIdentity().drawable.value
            : 0,
        retainedRequiredByPta,
        m_retainedExecutionRecord ? m_retainedExecutionRecord->OutstandingLeases() : 0,
        retainedOwnership.gui, retainedOwnership.composition, retainedOwnership.output,
        retainedOwnership.presentation, retainedOwnership.video,
        m_retainedPredecessor
            ? m_retainedPredecessor->IsCandidateImageDescriptionRetirementTerminal()
            : true,
        retainedResourcesTerminal, hostCanStage(), static_cast<int>(eligibility),
        static_cast<int>(buildReadiness), candidateConstructionAttempted,
        candidate ? candidate->Generation() : 0, result, reason);
  };
  const auto prepareCandidatePublication =
      [this](const std::shared_ptr<VulkanRuntimeBundle>& candidate, bool& attempted,
             bool& ready) noexcept {
        if (ready)
          return CandidatePublicationReadiness::READY;

        attempted = true;
        const auto result = m_host.PrepareCandidatePublication(*candidate);
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                  "TRANSITION-ACTIVATION-CANDIDATE-PUBLICATION readiness={} "
                                  "correlation={} candidateOwner={} "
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
                         RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe,
                                                     staged.presentationCorrelation) &&
                         staged.candidate->IsPreparedWithoutPresentation() &&
                         (staged.preparationIntent || staged.outputRequest ||
                          HostCanStageBesideActive(m_recipe, *latest));
    if (current)
    {
      const bool requiresCandidateExecution =
          staged.candidate->RequiresCandidateVideoExecution();
      if (!requiresCandidateExecution && staged.preparationIntent &&
          staged.candidate->OutputPolicy() &&
          staged.candidate->OutputPolicy()->encoding ==
              KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          !staged.executionReadinessDiagnosticEmitted)
      {
        staged.executionReadinessDiagnosticEmitted = true;
        staged.candidate->LogPrePresentationSdrVideoOutputBlocker(
            m_recipeRevision, staged.recipeRevision, staged.stale, staged.executionPublished);
      }
      if (requiresCandidateExecution)
      {
        staged.candidate->ProgressCandidateVideoExecution();
        if (staged.candidate->IsCandidateVideoExecutionReady() &&
            !staged.executionPublished && !staged.executionClosed)
        {
          m_executionAuthority->PublishCandidate(staged.executionRecord,
                                                 "CANDIDATE_VIDEO_EXECUTION_READY");
          staged.executionPublished = true;
          KODI_VIDEO_DIAGNOSTIC_LOG(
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
      {
        reportStageGate("BLOCKED", "RETAINED_PREDECESSOR", false,
                        CandidateBuildReadiness::WAITING,
                        VulkanRuntimePresentationEligibility::BLOCKED,
                        staged.candidate.get());
        return VulkanRuntimeGenerationProgress::CURRENT;
      }

      if (staged.presentationArm == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
      {
        const bool collectorSdrVideoGui = staged.outputRequest && !staged.preparationIntent &&
            staged.outputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
            staged.outputRequest->participants ==
                KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
        if (!collectorSdrVideoGui || !m_recipe.outputTransitionCorrelation ||
            !ArmStagedSdrVideoGuiCandidate(*m_recipe.outputTransitionCorrelation))
        {
          reportStageGate("HELD",
                          collectorSdrVideoGui
                              ? "WAITING_FOR_EXACT_SDR_VIDEO_GUI_CORRELATION"
                              : "WAITING_FOR_EXACT_FRAME_CORRELATION",
                          false, CandidateBuildReadiness::READY,
                          VulkanRuntimePresentationEligibility::ELIGIBLE,
                          staged.candidate.get());
          // reportStageGate is transition-keyed; unchanged authority waits do not emit once
          // per owner visit. Only the collector-SDR VIDEO_GUI route can acquire its exact
          // already-open coordinator correlation here.
          return VulkanRuntimeGenerationProgress::CURRENT;
        }
      }

      const bool collectorSdrVideoGui = staged.outputRequest && !staged.preparationIntent &&
          staged.outputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
          staged.outputRequest->participants ==
              KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
      if (collectorSdrVideoGui && !staged.candidatePublicationReady &&
          !staged.outputPlanPreflightComplete &&
          (!staged.presentationCorrelation ||
           !ArmStagedSdrVideoGuiCandidate(*staged.presentationCorrelation)))
      {
        RevokeStagedSuccessor("SDR_VIDEO_GUI_CORRELATION_SUPERSEDED");
        if (!ProgressStagedSuccessorRetirement())
          return VulkanRuntimeGenerationProgress::WAITING;
        return VulkanRuntimeGenerationProgress::CURRENT;
      }

      // A video preparation intent must complete its exact output before it can cross the
      // physical boundary. GUI-only output candidates instead use domain-specific qualification
      // and exact presentation authority below.
      const auto stagedVideoDomain = staged.preparationIntent
                                         ? KODI::VIDEO::ExpectedVideoGuiDomainContract(
                                               staged.preparationIntent->desiredEncoding,
                                               staged.preparationIntent->desiredMode)
                                         : std::nullopt;
      const bool stagedVideoOutputReady =
          stagedVideoDomain &&
          (stagedVideoDomain->imageDescriptionResourceRequired
               ? staged.candidate->HasCompletedVideoPqOutputForPresentation()
               : staged.candidate->HasCompletedVideoSdrOutputForPresentation());
      if (staged.preparationIntent && !stagedVideoOutputReady)
        return VulkanRuntimeGenerationProgress::CURRENT;

      // Candidate T becomes immutable once correlated. If its exact completed output
      // was overwritten by a later picture on the SAME timeline, retrying T is STALE
      // forever, even though the decoded pictures and output graph keep progressing.
      // Do not replace T in place or use the latest picture as a surrogate witness.
      // Before any physical plan/predecessor quiescence, revoke the exact unpresented
      // candidate and let the normal resource-retirement gate establish a new owner.
      if (staged.preparationIntent && stagedVideoOutputReady &&
          staged.presentationArm == VulkanRuntimePresentationArmState::ARMED &&
          staged.presentationCorrelation && !staged.outputPlanPreflightComplete &&
          !staged.executionHandedOff &&
          !staged.candidate->PresentationCommitEntered() &&
          m_host.IsSealedCandidateVideoOutputOvertaken(
              *staged.candidate, *staged.presentationCorrelation))
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGINFO,
            "TRANSITION-CANDIDATE-T-SUPERSESSION action=REVOKE_UNPRESENTED_CANDIDATE "
            "owner={} runtime={} correlation={}:{} predecessorRetained=true",
            staged.candidate->OwnerInstanceIdentity().value, staged.candidate->Generation(),
            staged.presentationCorrelation->coordinatorLifetimeIdentity.value,
            staged.presentationCorrelation->transitionGeneration);
        RevokeStagedSuccessor("SEALED_VIDEO_OUTPUT_OVERTAKEN");
        if (!ProgressStagedSuccessorRetirement())
          return VulkanRuntimeGenerationProgress::WAITING;
        return VulkanRuntimeGenerationProgress::CURRENT;
      }

      const auto eligibility = m_host.PresentationEligibility(*staged.candidate);
      const bool qualifiedGuiOnlyActivation =
          hasArmedGuiOutputSuccessor && staged.outputRequest &&
          staged.outputCandidateScope && staged.presentationCorrelation &&
          IsExactArmedGuiOnlyOutputCandidate(*staged.outputRequest,
                                         *staged.outputCandidateScope,
                                         *staged.presentationCorrelation, *staged.candidate);
      reportStageGate(eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE ||
                              qualifiedGuiOnlyActivation
                          ? "STAGED"
                          : eligibility == VulkanRuntimePresentationEligibility::BLOCKED ? "BLOCKED"
                                                                                         : "FAILED",
                      qualifiedGuiOnlyActivation ? "QUALIFIED_GUI_ONLY_OUTPUT" :
                      eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE ? "ELIGIBLE" :
                      eligibility == VulkanRuntimePresentationEligibility::BLOCKED ? "HOST_BLOCKED" :
                                                                                      "NOT_PREPARED",
                      false, CandidateBuildReadiness::READY, eligibility, staged.candidate.get());
      if (eligibility == VulkanRuntimePresentationEligibility::BLOCKED &&
          !qualifiedGuiOnlyActivation)
        return VulkanRuntimeGenerationProgress::CURRENT;
      if (eligibility == VulkanRuntimePresentationEligibility::ELIGIBLE ||
          qualifiedGuiOnlyActivation)
      {
        const auto publication = prepareCandidatePublication(
            staged.candidate, staged.candidatePublicationAttempted,
            staged.candidatePublicationReady);
        if (publication == CandidatePublicationReadiness::WAITING)
          return VulkanRuntimeGenerationProgress::WAITING;
        if (publication == CandidatePublicationReadiness::FAILED)
        {
          m_stagedPreparationFailure = stageFailureKey();
          RevokeStagedSuccessor();
          if (!ProgressStagedSuccessorRetirement())
            return VulkanRuntimeGenerationProgress::WAITING;
          return VulkanRuntimeGenerationProgress::CURRENT;
        }

        // Candidate execution is a separate authority from physical currentness. Publish the
        // exact ready route before retiring predecessor admission, and retain it as CANDIDATE
        // while the predecessor drains and the prepared physical plan is consumed.
        if (!staged.executionPublished)
        {
          m_executionAuthority->PublishCandidate(staged.executionRecord,
                                                 "STAGED_SUCCESSOR_READY_FOR_ACTIVATION");
          staged.executionPublished = true;
        }

        // Seal the exact reversible coordinator plan while the candidate remains in the
        // staged slot. Frame admission and candidate-scope consumers continue to resolve this
        // exact staged identity while the predecessor drains. Do not withdraw predecessor
        // execution until the plan is valid.
        if (staged.presentationCorrelation && !staged.outputPlanPreflightComplete)
        {
          const auto progressState = m_host.OutputActivationProgressState();
          if (staged.blockedOutputPlanState && *staged.blockedOutputPlanState == progressState)
            return activeExecutionRouteCanRender() ? VulkanRuntimeGenerationProgress::CURRENT
                                                   : VulkanRuntimeGenerationProgress::WAITING;

          if (!m_host.PreparePhysicalActivationPlan(*staged.candidate, m_currentRuntime.get(),
                                                    staged.outputPreparation))
          {
            staged.blockedOutputPlanState = m_host.OutputActivationProgressState();
            if (staged.outputPreparation.deferralBegun)
            {
              m_host.FinishOutputActivationCancellation(staged.outputPreparation);
              staged.outputPreparation.deferralBegun = false;
            }
            KODI_VIDEO_DIAGNOSTIC_LOG(
                LOGWARNING,
                "TRANSITION-ACTIVATION-PREFLIGHT result=WAITING candidateOwner={} "
                "candidateRuntime={} "
                "predecessorOwner={} predecessorRuntime={} correlation={}:{} "
                "planValid={} coordinatorCode={} rejection={} retry=ON_AUTHORITY_STATE_CHANGE",
                staged.candidate->OwnerInstanceIdentity().value, staged.candidate->Generation(),
                m_currentRuntime ? m_currentRuntime->OwnerInstanceIdentity().value : 0,
                m_currentRuntime ? m_currentRuntime->Generation() : 0,
                staged.presentationCorrelation->coordinatorLifetimeIdentity.value,
                staged.presentationCorrelation->transitionGeneration,
                staged.outputPreparation.physicalActivationPlan.IsValid(),
                staged.outputPreparation.physicalPlanPreflightResult,
                staged.outputPreparation.physicalPlanPreflightRejection);
            // No execution handoff or predecessor quiescence has occurred at this point. Keep
            // the physically active predecessor as the usable GUI route while this exact
            // candidate waits for an authoritative plan prerequisite change.
            return activeExecutionRouteCanRender()
                       ? VulkanRuntimeGenerationProgress::CURRENT
                       : VulkanRuntimeGenerationProgress::WAITING;
          }
          staged.blockedOutputPlanState.reset();
          staged.outputPlanPreflightComplete = true;
        }

        if (staged.preparationIntent && staged.presentationCorrelation)
        {
          if (revokedUnsealedCandidateWork(staged))
          {
            RevokeStagedSuccessor("CANDIDATE_VIDEO_WORK_AUTHORITY_REVOKED");
            if (!ProgressStagedSuccessorRetirement())
              return VulkanRuntimeGenerationProgress::WAITING;
            return VulkanRuntimeGenerationProgress::CURRENT;
          }

          const auto seal = m_host.PrepareOutputActivation(
              *staged.candidate, m_currentRuntime.get(), staged.outputPreparation,
              staged.outputReservation);
          if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::FAILED)
          {
            RevokeStagedSuccessor("FIRST_VIDEO_OUTPUT_SEAL_REJECTED");
            if (!ProgressStagedSuccessorRetirement())
              return VulkanRuntimeGenerationProgress::WAITING;
            m_stagedPreparationFailure = stageFailureKey();
            return activeExecutionRouteCanRender() ? VulkanRuntimeGenerationProgress::CURRENT
                                                   : VulkanRuntimeGenerationProgress::WAITING;
          }
          if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING)
            return activeExecutionRouteCanRender() ? VulkanRuntimeGenerationProgress::CURRENT
                                                   : VulkanRuntimeGenerationProgress::WAITING;
          if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING_FOR_PREDECESSOR &&
              (!staged.outputPreparation.videoOutputPreparation ||
               !staged.outputPreparation.physicalActivationPlan.IsValid()))
            return activeExecutionRouteCanRender() ? VulkanRuntimeGenerationProgress::CURRENT
                                                   : VulkanRuntimeGenerationProgress::WAITING;
        }

        // A GUI-only PQ candidate is fully staged and exactly correlated before it takes the
        // execution route. Keep the ACTIVE SDR runtime executable while output-plan preflight is
        // parked; only after that reversible plan is sealed may execution hand off and the
        // predecessor enter quiescence.
        if (qualifiedGuiOnlyActivation && staged.outputCandidateScope &&
            staged.presentationCorrelation && !staged.executionHandedOff)
        {
          const auto handoff = HandoffArmedRuntimeOutputCandidate(
              *staged.outputCandidateScope, *staged.presentationCorrelation);
          if (handoff == VulkanRuntimeExecutionHandoffResult::STALE)
          {
            RevokeStagedSuccessor();
            if (!ProgressStagedSuccessorRetirement())
              return VulkanRuntimeGenerationProgress::WAITING;
            return VulkanRuntimeGenerationProgress::CURRENT;
          }
          if (handoff != VulkanRuntimeExecutionHandoffResult::HANDED_OFF &&
              handoff != VulkanRuntimeExecutionHandoffResult::ALREADY_CURRENT)
          {
            // Keep the predecessor's execution route intact on any exact handoff rejection.
            return VulkanRuntimeGenerationProgress::CURRENT;
          }
        }

        if (m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE)
        {
          if (!stagedPhysicalReplacementPlanCurrent(staged))
          {
            m_lastProgressFailureReason = "ACTIVATION_PHYSICAL_PLAN_STALE";
            return VulkanRuntimeGenerationProgress::WAITING;
          }
          if (m_activeExecutionRecord != staged.executionRecord)
            ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                               "REPLACEMENT_TRANSACTION_QUIESCE");
          if (!beginStagedPredecessorQuiescence(staged))
          {
            m_lastProgressFailureReason = "ACTIVATION_PREDECESSOR_QUIESCE_FAILED";
            return VulkanRuntimeGenerationProgress::UNAVAILABLE;
          }
          return VulkanRuntimeGenerationProgress::WAITING;
        }
        if (m_state.CurrentState() == VulkanRuntimeGenerationState::State::REALIZING)
          return PromoteStagedSuccessor(*latest);
      }
      if (eligibility == VulkanRuntimePresentationEligibility::NOT_PREPARED)
      {
        RevokeStagedSuccessor();
        static_cast<void>(ProgressStagedSuccessorRetirement());
        m_stagedPreparationFailure = stageFailureKey();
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
  if (m_retainedPredecessor && hostCanStage() &&
      !guiOnlyOutputCanReconcileUnrequiredPredecessor)
  {
    m_lastProgressFailureReason = "RETAINED_PREDECESSOR_BLOCKS_SUCCESSOR_STAGE";
    reportStageGate("BLOCKED", "RETAINED_PREDECESSOR", false,
                    CandidateBuildReadiness::WAITING,
                    VulkanRuntimePresentationEligibility::BLOCKED, nullptr);
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  // A GUI-only RuntimeOutputRequest changes the physically presented output domain. If this
  // exact request is not already realized by the active runtime, it may only progress through a
  // candidate that owns the matching presentation target. Generic non-stageable replacement
  // would quiesce the physical predecessor before that candidate exists, losing the request's
  // exact admission/ARM path. Keep the request unresolved until staging becomes possible.
  // An output request is not allowed to take the generic replacement path when its exact
  // candidate cannot be staged: that path would close the only physical predecessor before a
  // successor owns the requested target. SDR requests are represented in the SDR transform;
  // HDR requests instead carry their authority in the candidate PQ contract and exact PTA
  // target, so test the requested domain against the active runtime's physical target.
  // J6E5FD: observe admission gates without changing their decisions.
  {
    const uint64_t nativeDrawable = snapshot.drawableGeneration.value;
    const uint64_t realizedDrawable =
        m_currentRuntime->RealizationKey()
            ? m_currentRuntime->RealizationKey()->drawable.value : 0;
    const bool stagingAvailable = canStage();
    const bool outputTransitionPending = m_host.HasPendingOutputTransition();
    const bool guiOnlyHeld =
        guiOnlyOutputRequestNeedsCandidate && !stagingAvailable &&
        !exactUnpresentedGuiOnlyDrawableSuccessor &&
        !exactPresentedGuiOnlyDrawableSuccessor;
    const bool transitionHeld =
        !stagingAvailable && outputTransitionPending;

    const std::vector<uint64_t> key{
        nativeDrawable, realizedDrawable,
        static_cast<uint64_t>(guiOnlyHeld),
        static_cast<uint64_t>(transitionHeld),
        static_cast<uint64_t>(guiOnlyOutputRequestNeedsCandidate),
        static_cast<uint64_t>(stagingAvailable),
        static_cast<uint64_t>(exactUnpresentedGuiOnlyDrawableSuccessor),
        static_cast<uint64_t>(exactPresentedGuiOnlyDrawableSuccessor),
        static_cast<uint64_t>(m_recipe.runtimeOutputRequest.has_value()),
        static_cast<uint64_t>(m_recipe.videoOutputPreparationIntent.has_value()),
        m_recipeRevision};

    static std::vector<uint64_t> previousKey;
    if (nativeDrawable != realizedDrawable && key != previousKey)
    {
      previousKey = key;
      CLog::Log(
          LOGINFO,
          "J6E5FD-GATE nativeDrawable={} realizedDrawable={} "
          "guiOnlyHeld={} transitionHeld={} guiOnlyNeedsCandidate={} "
          "canStage={} exactUnpresented={} exactPresented={} pendingTransition={} "
          "outputRequest={} videoPreparation={} recipeRevision={}",
          nativeDrawable, realizedDrawable, guiOnlyHeld, transitionHeld,
          guiOnlyOutputRequestNeedsCandidate, stagingAvailable,
          exactUnpresentedGuiOnlyDrawableSuccessor,
          exactPresentedGuiOnlyDrawableSuccessor, outputTransitionPending,
          m_recipe.runtimeOutputRequest.has_value(),
          m_recipe.videoOutputPreparationIntent.has_value(), m_recipeRevision);
    }
  }

  if (guiOnlyOutputRequestNeedsCandidate && !canStage() &&
      !exactUnpresentedGuiOnlyDrawableSuccessor &&
      !exactPresentedGuiOnlyDrawableSuccessor)
  {
    reportStageGate("HELD", "EXACT_OUTPUT_REQUEST_REQUIRES_CANDIDATE", false,
                    CandidateBuildReadiness::WAITING,
                    VulkanRuntimePresentationEligibility::BLOCKED, nullptr);
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  // A live physical-output transition can make the successor gate temporarily non-stageable
  // while its coordinator work still needs application/GUI owner progress. Keep the current
  // runtime and its execution route intact; generic semantic replacement would close that route
  // and wait for the very owner work that the main loop must continue servicing. Park the exact
  // latest recipe against the coordinator's existing progress identity and retry only when that
  // identity changes. This is a scheduling suppression key, not another transition authority.
  if (!canStage() && m_host.HasPendingOutputTransition())
  {
    const auto coordinatorState = m_host.OutputActivationProgressState();
    if (m_deferredSuccessorAdmission &&
        m_deferredSuccessorAdmission->recipeRevision == m_recipeRevision &&
        m_deferredSuccessorAdmission->coordinatorState == coordinatorState)
      return VulkanRuntimeGenerationProgress::CURRENT;

    m_deferredSuccessorAdmission =
        DeferredSuccessorAdmission{m_recipeRevision, coordinatorState};
    m_lastProgressFailureReason = "SUCCESSOR_WAITING_FOR_OUTPUT_TRANSITION";
    reportStageGate("HELD", "OUTPUT_TRANSITION_PENDING", false,
                    CandidateBuildReadiness::WAITING,
                    VulkanRuntimePresentationEligibility::BLOCKED, nullptr);
    return VulkanRuntimeGenerationProgress::CURRENT;
  }
  m_deferredSuccessorAdmission.reset();

  if (canStage())
  {
    const StagedPreparationFailureKey failureKey = stageFailureKey();
    if (m_stagedPreparationFailure && *m_stagedPreparationFailure == failureKey)
    {
      static_cast<void>(releaseFailedPreparationTarget());
      m_lastProgressFailureReason = "STAGED_PREPARATION_FAILURE_STILL_CURRENT";
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    const auto buildReadiness =
        m_host.EvaluateCandidateBuildReadiness(*m_currentRuntime, m_recipe, snapshot);

    reportStageGate(buildReadiness == CandidateBuildReadiness::READY ? "STAGE" : "BLOCKED",
                    buildReadiness == CandidateBuildReadiness::READY ? "BUILD_READY" :
                    buildReadiness == CandidateBuildReadiness::WAITING ? "BUILD_WAITING" :
                                                                        "BUILD_FAILED",
                    false, buildReadiness,
                    VulkanRuntimePresentationEligibility::NOT_PREPARED, nullptr);

    if (buildReadiness == CandidateBuildReadiness::WAITING)
    {
      m_lastProgressFailureReason = "CANDIDATE_BUILD_READINESS_WAITING";
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    if (buildReadiness == CandidateBuildReadiness::FAILED)
    {
      m_stagedPreparationFailure = failureKey;
      m_failedPreparationTargetCancellationComplete = false;
      CLog::Log(LOGERROR,
                "VULKAN_RUNTIME_STAGE status=BUILD_PREREQUISITE_FAILED "
                "drawable_generation={} recipe_revision={}",
                snapshot.drawableGeneration.value, m_recipeRevision);
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    reportStageGate("BUILD", "CANDIDATE_CONSTRUCTION", true, buildReadiness,
                    VulkanRuntimePresentationEligibility::NOT_PREPARED, nullptr);
    auto result = m_host.BuildCandidate(m_recipe, snapshot, m_currentRuntime.get());
    if (m_state.ShutdownRequested())
      return VulkanRuntimeGenerationProgress::WAITING;
    if (!result.Succeeded() || !result.bundle ||
        !result.bundle->IsPreparedWithoutPresentation())
    {
      m_lastProgressFailureReason = "CANDIDATE_BUILD_REJECTED";
      m_lastProgressFailureCode = static_cast<int>(result.status);
      reportStageGate("BLOCKED", "CANDIDATE_BUILD_REJECTED", true, buildReadiness,
                      VulkanRuntimePresentationEligibility::NOT_PREPARED,
                      result.bundle.get());
      m_stagedPreparationFailure = failureKey;
      m_failedPreparationTargetCancellationComplete = false;
      CLog::Log(LOGERROR,
                "VULKAN_RUNTIME_STAGE status=PREPARATION_FAILED drawable_generation={} "
                "recipe_revision={} builder_status={}",
                snapshot.drawableGeneration.value, m_recipeRevision,
                static_cast<int>(result.status));
      static_cast<void>(releaseFailedPreparationTarget());
      return VulkanRuntimeGenerationProgress::CURRENT;
    }

    auto candidate = ShareCandidate(std::move(result.bundle));
    if (!candidate)
    {
      m_lastProgressFailureReason = "CANDIDATE_OWNERSHIP_SHARE_REJECTED";
      m_stagedPreparationFailure = failureKey;
      m_failedPreparationTargetCancellationComplete = false;
      return VulkanRuntimeGenerationProgress::CURRENT;
    }
    candidate->SetExecutionAuthority(m_executionAuthority);
    auto executionRecord = m_executionAuthority->CreateRecord(candidate);
    if (!executionRecord)
    {
      m_lastProgressFailureReason = "CANDIDATE_EXECUTION_RECORD_REJECTED";
      m_stagedPreparationFailure = failureKey;
      m_failedPreparationTargetCancellationComplete = false;
      return VulkanRuntimeGenerationProgress::CURRENT;
    }
    const auto latest = m_host.AcquireSnapshot();
    if (!latest || !latest->drawableGeneration.IsValid() ||
        !SnapshotMatchesRuntime(*latest, *candidate) ||
        !RuntimeMatchesDesiredRecipe(*candidate, m_recipe) ||
        !canStage())
    {
      m_lastProgressFailureReason = "CANDIDATE_BECAME_STALE_BEFORE_STAGING";
      return VulkanRuntimeGenerationProgress::WAITING;
    }

    StagedSuccessor staged;
    staged.realizationKey = candidate->RealizationKey();
    staged.recipeRevision = m_recipeRevision;
    staged.candidate = std::move(candidate);
    staged.executionRecord = std::move(executionRecord);
    staged.preparationIntent = m_recipe.videoOutputPreparationIntent;
    staged.outputRequest = m_recipe.runtimeOutputRequest;
    if (staged.preparationIntent || staged.outputRequest)
      staged.presentationArm = VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION;
    m_stagedSuccessor.emplace(std::move(staged));
    m_stagedPreparationFailure.reset();
    reportStageGate("STAGED", "CANDIDATE_CREATED", true, buildReadiness,
                    VulkanRuntimePresentationEligibility::NOT_PREPARED,
                    m_stagedSuccessor->candidate.get());

    // Preserve the existing same-call activation progression for candidates that need no
    // candidate-side video execution. A PQ video successor is different: its presentation
    // eligibility is intentionally deferred until this exact candidate has completed PQ output.
    if (!m_stagedSuccessor->candidate->RequiresCandidateVideoExecution())
    {
      const auto eligibility = m_host.PresentationEligibility(*m_stagedSuccessor->candidate);
      if (eligibility == VulkanRuntimePresentationEligibility::BLOCKED)
        return VulkanRuntimeGenerationProgress::CURRENT;
      if (m_stagedSuccessor->presentationArm ==
          VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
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

        if (!stagedPhysicalReplacementPlanCurrent(*m_stagedSuccessor))
        {
          m_lastProgressFailureReason = "ACTIVATION_PHYSICAL_PLAN_STALE";
          return VulkanRuntimeGenerationProgress::CURRENT;
        }
        if (!m_stagedSuccessor->executionPublished)
        {
          m_executionAuthority->PublishCandidate(m_stagedSuccessor->executionRecord,
                                                 "SUCCESSOR_READY_FOR_ACTIVATION");
          m_stagedSuccessor->executionPublished = true;
        }
        ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                           "SUCCESSOR_ELIGIBLE_FOR_ACTIVATION");
        const bool runtimeQuiesceStarted = beginStagedPredecessorQuiescence(*m_stagedSuccessor);
        if (!runtimeQuiesceStarted)
        {
          m_lastProgressFailureReason = "ARMED_CANDIDATE_RUNTIME_QUIESCE_REJECTED";
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGERROR,
              "VULKAN-RUNTIME-REVERSE-OUTPUT result=UNAVAILABLE "
              "reason={} state={} runtimeState={} "
              "candidateRuntime={} candidateGeneration={}",
              m_lastProgressFailureReason, GenerationStateName(m_state.CurrentState()),
              static_cast<int>(m_currentRuntime->State()),
              m_currentRuntime->OwnerInstanceIdentity().value, m_currentRuntime->Generation());
          RevokeStagedSuccessor();
          m_state.Fail();
          return VulkanRuntimeGenerationProgress::UNAVAILABLE;
        }
        return VulkanRuntimeGenerationProgress::WAITING;
      }

      RevokeStagedSuccessor();
      static_cast<void>(ProgressStagedSuccessorRetirement());
      m_stagedPreparationFailure = failureKey;
      m_failedPreparationTargetCancellationComplete = false;
    }
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  // A semantic successor can be temporarily unstageable even though the active runtime still
  // exactly matches the native realization. Keep that predecessor's execution authority and
  // allow owner progress (including stop/shutdown) instead of entering destructive quiescence
  // without a prepared successor.
  const auto& activeEnvironment = m_currentRuntime->OutputEnvironment();
  const bool publishedEnvironmentSuccessor =
      activeEnvironment && m_recipe.outputEnvironment.Identity().IsValid() &&
      activeEnvironment->Identity() != m_recipe.outputEnvironment.Identity() &&
      snapshot.outputEnvironmentIdentity == m_recipe.outputEnvironment.Identity();
  const auto environmentRecoveryTargets = m_host.ObservePresentationTargets();
  // During persistent HDR GUI startup the graph is attached before VIDEO_GUI participation
  // has been qualified. The desired recipe still names GUI_ONLY until the fresh source intent
  // owns a target. Preserve that exact physical predecessor just as for VIDEO_GUI recovery;
  // do not let an environment refresh enter irreversible retirement before source preparation.
  const auto& bootstrapRequest = m_recipe.runtimeOutputRequest;
  const auto activeOutputPolicy = m_currentRuntime->OutputPolicy();
  const bool hdrGuiVideoBootstrap =
      bootstrapRequest && bootstrapRequest->IsValid() &&
      bootstrapRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
      bootstrapRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      m_currentRuntime->RuntimeOutputRequestProvenance() == bootstrapRequest &&
      m_currentRuntime->VideoGraph() && m_currentRuntime->PqOutputContract() &&
      activeOutputPolicy && *activeOutputPolicy == m_recipe.outputPolicy &&
      activeOutputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      activeOutputPolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      !environmentRecoveryTargets.preparing;
  const bool awaitingFreshEnvironmentVideoPreparation =
      publishedEnvironmentSuccessor &&
      m_recipe.videoRequest &&
      m_recipe.runtimeOutputRequest &&
      m_recipe.runtimeOutputRequest->IsValid() &&
      (m_recipe.runtimeOutputRequest->participants ==
           KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI || hdrGuiVideoBootstrap) &&
      !m_recipe.videoOutputPreparationIntent &&
      !m_recipe.outputTransitionCorrelation &&
      !m_stagedSuccessor &&
      environmentRecoveryTargets.active &&
      !environmentRecoveryTargets.retiring &&
      environmentRecoveryTargets.active->lifecycle ==
          KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      environmentRecoveryTargets.active->generation.value ==
          m_currentRuntime->OutputPresentationTargetGeneration() &&
      environmentRecoveryTargets.active->identity ==
          m_currentRuntime->OutputPresentationTargetIdentity() &&
      environmentRecoveryTargets.active->identity.surface == snapshot.surfaceIdentity &&
      environmentRecoveryTargets.active->identity.drawable == snapshot.drawableGeneration;

  if (awaitingFreshEnvironmentVideoPreparation)
  {
    // Preserve planning-only source import and processing capabilities across
    // the environment handoff. The exact retained foundation still supplies
    // these facts, but the superseded output must not authorize execution.
    const auto* graph = m_currentRuntime->VideoGraphForExecution();
    const auto valid = graph ? graph->RuntimeValidityToken() : nullptr;
    if (graph && valid && valid->load(std::memory_order_acquire))
      m_executionAuthority->PublishProspectiveColorCapabilities(
          m_currentRuntime->FoundationDomain(), DescribeVulkanGraphColorCapabilities(*graph),
          snapshot.physicalDeviceIdentity);
    else
      m_executionAuthority->ClearProspectiveColorCapabilities();

    // Keep physical backing intact, but do not permit execution against
    // the superseded environment. Fresh source preparation will nominate
    // the successor through the ordinary video preparation owner.
    ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority,
                                       m_activeExecutionRecord,
                                       "AWAITING_FRESH_ENVIRONMENT_VIDEO_PREPARATION");
    m_lastProgressFailureReason =
        "AWAITING_FRESH_ENVIRONMENT_VIDEO_PREPARATION";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  // A configure can publish the replacement drawable before the video owner publishes
  // its preparation intent for that target. The old intent is not a staging certificate,
  // but neither is it permission to retire the still-committed physical predecessor.
  // Leave the runtime ACTIVE until the ordinary preparation owner refreshes the recipe.
  const auto& drawableIntent = m_recipe.videoOutputPreparationIntent;
  const bool awaitingFreshDrawableVideoPreparation = [&]() noexcept {
    const auto& targets = environmentRecoveryTargets;
    if (!m_recipe.videoRequest || !m_recipe.runtimeOutputRequest ||
        !m_recipe.runtimeOutputRequest->IsValid() ||
        m_recipe.runtimeOutputRequest->participants !=
            KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI ||
        m_currentRuntime->RuntimeOutputRequestProvenance() != m_recipe.runtimeOutputRequest ||
        !drawableIntent || !drawableIntent->IsValid() ||
        m_stagedSuccessor || m_retainedPredecessor ||
        m_host.HasPendingOutputTransition() || !targets.active || !targets.preparing ||
        targets.retiring || !targets.active->AdmitsNewUse() ||
        targets.preparing->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        targets.preparing->useAdmission != KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
        !targets.active->IsStructurallyValid() || !targets.preparing->IsStructurallyValid() ||
        targets.preparing->generation.value <= targets.active->generation.value ||
        targets.active->identity.surface != snapshot.surfaceIdentity ||
        targets.active->identity.drawable == snapshot.drawableGeneration ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            targets.active->generation.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() != targets.active->identity ||
        !m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime) ||
        (m_recipe.outputTransitionCorrelation &&
         m_recipe.outputTransitionCorrelation != m_currentRuntime->OutputTransitionProvenance()) ||
        drawableIntent->presentationTargetGeneration != targets.active->generation ||
        drawableIntent->presentationTargetIdentity != targets.active->identity)
      return false;

    auto expectedSuccessor = targets.active->identity;
    expectedSuccessor.drawable = snapshot.drawableGeneration;
    return expectedSuccessor == targets.preparing->identity;
  }();
  if (awaitingFreshDrawableVideoPreparation)
  {
    // WAITING excludes ordinary BeginRender, including the old drawable. Retain
    // the selected predecessor execution record so the video preparation owner
    // and the ordinary successor handoff can still progress. Only the qualified
    // replacement may take that record away.
    m_lastProgressFailureReason = "AWAITING_FRESH_DRAWABLE_VIDEO_PREPARATION";
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  if (NativeSnapshotMatchesRuntime(snapshot, *m_currentRuntime) &&
      !publishedEnvironmentSuccessor && activeExecutionRouteCanRender())
  {
    m_lastProgressFailureReason = "NO_STAGEABLE_SUCCESSOR_ACTIVE_PREDECESSOR_RETAINED";
    return VulkanRuntimeGenerationProgress::CURRENT;
  }

  m_stagedPreparationFailure.reset();
  m_failedPreparationTargetCancellationComplete = false;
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
  ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                     "ACTIVE_REALIZATION_MISMATCH");
  bool runtimeQuiesceStarted = false;
  if (observation == VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED)
  {
    // A non-stageable drawable successor has no candidate runtime yet. Authorize
    // only its exact same-surface PTA ACTIVE -> PREPARING geometry replacement;
    // otherwise ordinary quiescence remains strict. This does not release WSI
    // presentation ownership or grant destructive retirement.
    const auto targets = m_host.ObservePresentationTargets();
    bool exactGeometrySuccessor = false;
    const bool exactGeometryTargetPair =
        targets.active && targets.preparing && !targets.retiring &&
        targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
        targets.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
        targets.active->identity.IsValid() && targets.preparing->identity.IsValid() &&
        targets.active->identity.surface == snapshot.surfaceIdentity &&
        !(targets.active->identity.drawable == snapshot.drawableGeneration) &&
        targets.preparing->identity.drawable == snapshot.drawableGeneration &&
        m_currentRuntime->OutputPresentationTargetGeneration() ==
            targets.active->generation.value &&
        m_currentRuntime->OutputPresentationTargetIdentity() == targets.active->identity &&
        !m_recipe.outputTransitionCorrelation;
    bool exactVideoGuiGeometrySuccessor = false;
    if (exactGeometryTargetPair && m_recipe.videoRequest &&
        m_recipe.runtimeOutputRequest && m_recipe.runtimeOutputRequest->IsValid() &&
        m_recipe.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
        m_recipe.runtimeOutputRequest->participants ==
            KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
        m_recipe.videoOutputPreparationIntent && !m_host.HasPendingOutputTransition())
    {
      const auto& intent = *m_recipe.videoOutputPreparationIntent;
      const auto domain = KODI::VIDEO::ExpectedVideoGuiDomainContract(
          intent.desiredEncoding, intent.desiredMode);
      const auto activeEnvironment = m_currentRuntime->OutputEnvironment();
      auto expectedSuccessor = targets.active->identity;
      expectedSuccessor.drawable = targets.preparing->identity.drawable;
      exactVideoGuiGeometrySuccessor =
          intent.IsValid() && domain && !domain->imageDescriptionResourceRequired &&
          intent.desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
          intent.desiredMode == KODI::VIDEO::VideoOutputMode::SDR &&
          !intent.outputProcessingIntent && intent.presentationTargetGeneration ==
                                                   targets.preparing->generation &&
          intent.presentationTargetIdentity == targets.preparing->identity &&
          intent.outputPolicyAuthorityIdentity == m_recipe.outputPolicy.authorityIdentity &&
          intent.outputPolicyGeneration == m_recipe.outputPolicy.generation &&
          m_recipe.outputPolicy.IsValid() &&
          m_recipe.outputPolicy.encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          m_recipe.outputPolicy.outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
          activeEnvironment &&
          activeEnvironment->Identity() == m_recipe.outputEnvironment.Identity() &&
          snapshot.outputEnvironmentIdentity == m_recipe.outputEnvironment.Identity() &&
          expectedSuccessor == targets.preparing->identity;
    }
    if (exactGeometryTargetPair &&
        (!m_recipe.videoOutputPreparationIntent || exactVideoGuiGeometrySuccessor))
    {
      // Equality of the complete identities also proves the color/format/alpha
      // contract is unchanged. The drawable is the only permitted difference. A native SDR
      // VIDEO_GUI intent is admitted only after its owner has rebound it to this exact PREPARING
      // target; the old ACTIVE target can never authorize the successor.
      auto expectedSuccessor = targets.active->identity;
      expectedSuccessor.drawable = snapshot.drawableGeneration;
      exactGeometrySuccessor = expectedSuccessor == targets.preparing->identity;
    }
    runtimeQuiesceStarted =
        exactGeometrySuccessor
            ? m_currentRuntime->BeginQuiesceForPhysicalReplacement(
                  {m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()},
                  {targets.active->generation, targets.active->identity})
            : m_currentRuntime->BeginQuiesce();
  }
  if (observation != VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED ||
      !runtimeQuiesceStarted)
  {
    m_lastProgressFailureReason =
        observation != VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED
            ? "NON_STAGEABLE_REPLACEMENT_REJECTED"
            : "NON_STAGEABLE_RUNTIME_QUIESCE_REJECTED";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-RUNTIME-REVERSE-OUTPUT result=UNAVAILABLE "
        "reason={} observation={} state={} runtimeState={} "
        "candidateRuntime={} candidateGeneration={}",
        m_lastProgressFailureReason, static_cast<int>(observation),
        GenerationStateName(m_state.CurrentState()), static_cast<int>(m_currentRuntime->State()),
        m_currentRuntime->OwnerInstanceIdentity().value, m_currentRuntime->Generation());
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
    CLog::Log(LOGINFO,
              "VULKAN_GEOMETRY_REREALIZE phase=REREALIZE_SUCCESSOR_REQUESTED "
              "runtimeOwner={} runtimeGeneration={} admittedDrawable={} latestDrawable={} "
              "runtimeState=QUIESCING executionAuthority=CLEARED",
              m_currentRuntime->OwnerInstanceIdentity().value, m_currentRuntime->Generation(),
              m_state.AdmittedGeneration(), m_state.LatestRequestedGeneration());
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

  // A cancelled activation can retain its candidate in the staged slot solely
  // to drain outstanding execution and resource ownership. That record is
  // retirement-only and must never re-enter activation or presentation.
  // Once it has drained, build the replacement in this same pass unless its
  // exact preparation target was terminalized and requires host renomination.
  if (m_stagedSuccessor->stale)
  {
    if (!ProgressStagedSuccessorRetirement())
    {
      m_lastProgressFailureReason = "STALE_STAGED_SUCCESSOR_RETIREMENT_PENDING";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    if (DesiredPreparationTargetWasTerminalized())
    {
      m_lastProgressFailureReason = "PREPARATION_TARGET_RENOMINATION_REQUIRED";
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    return BuildAndPublishReplacement();
  }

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
      RuntimeMatchesDesiredRecipe(*staged.candidate, m_recipe,
                                  staged.presentationCorrelation);
  const bool preparedWithoutPresentation =
      staged.candidate->IsPreparedWithoutPresentation();
  const bool requiresCandidateExecution =
      staged.candidate->RequiresCandidateVideoExecution();

  if (!recipeRevisionCurrent || !stagedKeyPresent ||
      !candidateKeyPresent || !realizationKeyMatch ||
      !suppliedSnapshotMatch || !latestSnapshotMatch ||
      !desiredRecipeMatch || !preparedWithoutPresentation)
  {
    RevokeStagedSuccessor();
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::WAITING;
    return BuildAndPublishReplacement();
  }

  // A replacement may reach REALIZING after an ARMED-but-unsubmitted PQ candidate has been
  // cancelled and its exact PREPARING target released. In that path, the predecessor's
  // execution route is already closed, so the normal ACTIVE-state candidate bootstrap did not
  // run. Reuse that same candidate-local progress and publish only its exact execution record
  // once the runtime is ready to accept the newly admitted source frame. This grants no physical
  // presentation authority; output sealing and matching PRESENTED feedback remain below.
  if (requiresCandidateExecution)
  {
    staged.candidate->ProgressCandidateVideoExecution();
    if (staged.candidate->IsCandidateVideoExecutionReady() &&
        !staged.executionPublished && !staged.executionClosed)
    {
      m_executionAuthority->PublishCandidate(staged.executionRecord,
                                             "REALIZING_VIDEO_SUCCESSOR_EXECUTION_READY");
      staged.executionPublished = true;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} authority=AVAILABLE "
          "presentation=UNCHANGED reason=REALIZING_VIDEO_SUCCESSOR_READY",
          staged.candidate->OwnerInstanceIdentity().value, staged.candidate->Generation());
    }
  }

  const bool candidateExecutionReady = staged.candidate->IsCandidateVideoExecutionReady();
  const auto stagedVideoDomain = staged.preparationIntent
                                     ? KODI::VIDEO::ExpectedVideoGuiDomainContract(
                                           staged.preparationIntent->desiredEncoding,
                                           staged.preparationIntent->desiredMode)
                                     : std::nullopt;
  const bool pqOutputReady = staged.preparationIntent
                                 ? stagedVideoDomain &&
                                       (stagedVideoDomain->imageDescriptionResourceRequired
                                            ? staged.candidate
                                                  ->HasCompletedVideoPqOutputForPresentation()
                                            : staged.candidate
                                                  ->HasCompletedVideoSdrOutputForPresentation())
                                 : staged.candidate->HasCompletedPqOutputForPresentation();
  const bool candidateExecutionSatisfied =
      !requiresCandidateExecution ||
      (candidateExecutionReady && pqOutputReady);

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "TRANSITION-PROMOTE-CHECK "
      "recipeRevisionCurrent={} stagedKeyPresent={} candidateKeyPresent={} "
      "realizationKeyMatch={} suppliedSnapshotMatch={} latestSnapshotMatch={} "
      "desiredRecipeMatch={} preparedWithoutPresentation={} "
      "requiresCandidateExecution={} candidateExecutionReady={} pqOutputReady={} "
      "candidateExecutionSatisfied={} state={}",
      recipeRevisionCurrent, stagedKeyPresent, candidateKeyPresent, realizationKeyMatch,
      suppliedSnapshotMatch, latestSnapshotMatch, desiredRecipeMatch, preparedWithoutPresentation,
      requiresCandidateExecution, candidateExecutionReady, pqOutputReady,
      candidateExecutionSatisfied, static_cast<int>(m_state.CurrentState()));

  if (!candidateExecutionSatisfied && !staged.preparationIntent)
  {
    RevokeStagedSuccessor();
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::WAITING;
    return BuildAndPublishReplacement();
  }

  if (staged.preparationIntent &&
      staged.presentationArm == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
    return VulkanRuntimeGenerationProgress::CURRENT;

  if (staged.preparationIntent && !candidateExecutionSatisfied)
    return VulkanRuntimeGenerationProgress::CURRENT;

  const auto promotionEligibility =
      m_host.PresentationEligibility(*staged.candidate);
  const bool qualifiedGuiOnlyActivation =
      staged.outputRequest && staged.outputCandidateScope && staged.presentationCorrelation &&
      staged.presentationArm == VulkanRuntimePresentationArmState::ARMED &&
      !staged.preparationIntent &&
      IsExactArmedGuiOnlyOutputCandidate(*staged.outputRequest, *staged.outputCandidateScope,
                                     *staged.presentationCorrelation, *staged.candidate);

  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "TRANSITION-PROMOTE-ELIGIBILITY result={}",
                            static_cast<int>(promotionEligibility));

  if (promotionEligibility != VulkanRuntimePresentationEligibility::ELIGIBLE &&
      !qualifiedGuiOnlyActivation)
    return VulkanRuntimeGenerationProgress::WAITING;

  if (staged.presentationArm == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
    return VulkanRuntimeGenerationProgress::CURRENT;

  ActivationTransaction transaction;
  if (staged.executionHandedOff &&
      (!staged.executionPredecessorRecord ||
       staged.executionPredecessorRecord->Runtime() != m_currentRuntime.get() ||
       m_activeExecutionRecord != staged.executionRecord))
  {
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }
  transaction.candidate = std::move(staged.candidate);
  transaction.executionRecord = std::move(staged.executionRecord);
  if (staged.executionHandedOff)
    transaction.predecessorExecutionRecord = std::move(staged.executionPredecessorRecord);
  transaction.drawableGeneration = latest->drawableGeneration.value;
  transaction.realizationKey = transaction.candidate->RealizationKey();
  transaction.correlation = transaction.candidate->OutputTransitionProvenance();
  transaction.runtimeOutputRequest = staged.outputRequest;
  transaction.runtimeOutputCandidateScope = staged.outputCandidateScope;
  transaction.videoOutputPreparationIntent = staged.preparationIntent;
  transaction.outputPreparation = staged.outputPreparation;
  transaction.outputReservation = staged.outputReservation;
  transaction.blockedOutputPlanState = staged.blockedOutputPlanState;
  transaction.outputPlanPreflightComplete = staged.outputPlanPreflightComplete;
  transaction.candidatePublicationAttempted = staged.candidatePublicationAttempted;
  transaction.candidatePublicationReady = staged.candidatePublicationReady;
  transaction.candidateVideoExecutionPublished = staged.executionPublished;
  m_stagedSuccessor.reset();
  m_activationTransaction.emplace(std::move(transaction));

  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "TRANSITION-PROMOTE-TX-CREATE correlation={} state={}",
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

  const std::array<uint64_t, 7> activationDiagnosticState{
      static_cast<uint64_t>(transaction.phase), transaction.initial,
      transaction.candidatePublicationAttempted, transaction.candidatePublicationReady,
      transaction.correlation ? transaction.correlation->transitionGeneration : 0,
      transaction.outputReservation.IsValid(),
      static_cast<uint64_t>(m_state.CurrentState())};
  if (transaction.lastActivationDiagnosticState != activationDiagnosticState)
  {
    transaction.lastActivationDiagnosticState = activationDiagnosticState;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "TRANSITION-ACTIVATION-TX phase={} initial={} candidatePublicationAttempted={} "
        "candidatePublicationReady={} correlationPresent={} reservationValid={} state={}",
        static_cast<int>(transaction.phase), transaction.initial,
        transaction.candidatePublicationAttempted, transaction.candidatePublicationReady,
        transaction.correlation.has_value(), transaction.outputReservation.IsValid(),
        static_cast<int>(m_state.CurrentState()));
  }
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
      if (!transaction.candidate->IsLocallyQuiescent())
      {
        if (transaction.candidate->State() != VulkanRuntimeState::QUIESCING &&
            !transaction.candidate->BeginQuiesce())
          return VulkanRuntimeGenerationProgress::WAITING;
        if (transaction.candidate->State() == VulkanRuntimeState::QUIESCING)
          static_cast<void>(transaction.candidate->ProgressQuiesce());
        if (!transaction.candidate->IsLocallyQuiescent() &&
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
      if (!transaction.candidate->IsLocallyQuiescent())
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

  // A recipe refresh can revoke a staged successor after ProgressActiveRuntime() has
  // already passed its normal stale-candidate retirement check. Do not let a replacement
  // activation cross host preparation/commit while that exact stale owner is still draining:
  // the deferred first-presentation authority is evaluated only once, at commit, and requires
  // the staged-successor slot to be empty. A COMMITTING transaction is still reversible when
  // its output gate returned BUSY before invoking CommitHostAndRuntime; release those tickets
  // and retry them after the superseded owner reaches its existing terminal retirement boundary.
  const bool activationCommitStillReversible =
      transaction.phase != Phase::COMMITTING ||
      (!transaction.presentationCommitAttempted && !transaction.presentationCommitted);
  if (m_stagedSuccessor && m_stagedSuccessor->stale && activationCommitStillReversible)
  {
    const bool hostTicketCancelled = transaction.hostTicket.has_value();
    const bool runtimeTicketCancelled = transaction.runtimeTicket.has_value();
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
    if (transaction.phase == Phase::COMMITTING)
      transaction.phase = Phase::RESERVED;
    if (!ProgressStagedSuccessorRetirement())
      return VulkanRuntimeGenerationProgress::WAITING;
    if (hostTicketCancelled || runtimeTicketCancelled)
      return VulkanRuntimeGenerationProgress::WAITING;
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
    m_lastProgressFailureReason = "ACTIVATION_CANDIDATE_REALIZATION_BECAME_STALE";
    CancelActivationTransaction();
    m_state.CandidateBecameStale(generation);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  // A VIDEO_GUI activation seals the preparation intent together with its completed output.
  // RenderManager may publish a newer exact-source intent while this pre-commit transaction is
  // waiting for output/PRESENTED. Keep the transaction immutable: withdraw this candidate and
  // let the ordinary REALIZING path build from the latest recipe. In particular, do not turn a
  // correctly rejected mixed-source seal into a sticky controller failure after the
  // predecessor has already quiesced.
  if (transaction.phase != Phase::COMMITTING &&
      transaction.videoOutputPreparationIntent != m_recipe.videoOutputPreparationIntent)
  {
    const auto generation = snapshot->drawableGeneration.value;
    const auto& sealed = transaction.videoOutputPreparationIntent;
    const auto& desired = m_recipe.videoOutputPreparationIntent;
    m_lastProgressFailureReason = "ACTIVATION_VIDEO_PREPARATION_INTENT_CHANGED";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-ACTIVATION candidate=STALE reason=VIDEO_PREPARATION_INTENT_CHANGED "
        "sealedPresent={} sealedSource={}:{}:{} desiredPresent={} desiredSource={}:{}:{} "
        "drawableGeneration={} predecessorQuiescent={}",
        sealed.has_value(), sealed ? sealed->sourceIdentity.epoch : 0,
        sealed ? sealed->sourceIdentity.sequence : 0,
        sealed ? sealed->sourceIdentity.timelineGeneration : 0, desired.has_value(),
        desired ? desired->sourceIdentity.epoch : 0, desired ? desired->sourceIdentity.sequence : 0,
        desired ? desired->sourceIdentity.timelineGeneration : 0, generation,
        m_currentRuntime && m_currentRuntime->IsLocallyQuiescent());
    CancelActivationTransaction();
    m_state.CandidateBecameStale(generation);
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (transaction.phase != Phase::COMMITTING &&
      (!SnapshotMatchesRuntime(*snapshot, *transaction.candidate) ||
       !RuntimeMatchesDesiredRecipe(*transaction.candidate, m_recipe,
                                    transaction.correlation)))
  {
    const auto generation = snapshot->drawableGeneration.value;
    m_lastProgressFailureReason = "ACTIVATION_CANDIDATE_NO_LONGER_MATCHES_DESIRED_RECIPE";
    CancelActivationTransaction();
    m_state.CandidateBecameStale(generation);
    return VulkanRuntimeGenerationProgress::WAITING;
  }

  const auto presentationEligibility = m_host.PresentationEligibility(*transaction.candidate);
  // A correlated PQ VIDEO_GUI candidate cannot become presentation-eligible until it has
  // completed output for an exact source frame. That source, however, can only be admitted
  // through the candidate execution route. Establish that route from the already validated
  // immutable transaction identities before applying the output-readiness gate below. This is
  // execution authority only: the active physical target, output reservation and presentation
  // authority remain unchanged until the normal activation and PRESENTED path completes.
  const auto& candidateIntent = transaction.videoOutputPreparationIntent;
  const auto& candidateRequest = transaction.runtimeOutputRequest;
  const auto& candidatePolicy = transaction.candidate->OutputPolicy();
  const auto& candidateEnvironment = transaction.candidate->OutputEnvironment();
  const auto& candidateTarget = transaction.candidate->OutputPresentationTargetIdentity();
  const auto physicalTargets = m_host.ObservePresentationTargets();
  const bool exactPqVideoGuiCandidateBase =
      !transaction.initial &&
      candidateRequest && candidateRequest->IsValid() &&
      candidateRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
      candidateRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      m_recipe.runtimeOutputRequest == candidateRequest &&
      transaction.candidate->RuntimeOutputRequestProvenance() == candidateRequest &&
      candidateIntent && candidateIntent->IsValid() &&
      candidateIntent->desiredEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
      candidateIntent->desiredMode == KODI::VIDEO::VideoOutputMode::HDR_PQ &&
      candidateIntent->presentationTargetGeneration.value ==
          transaction.candidate->OutputPresentationTargetGeneration() &&
      candidateIntent->presentationTargetIdentity == candidateTarget && candidatePolicy &&
      candidatePolicy->IsValid() &&
      candidatePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      candidatePolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      candidatePolicy->authorityIdentity == candidateIntent->outputPolicyAuthorityIdentity &&
      candidatePolicy->generation == candidateIntent->outputPolicyGeneration &&
      candidateTarget.IsValid() &&
      candidateTarget.output.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      candidateTarget.output.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      candidateTarget.output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
      candidateTarget.output.targetEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
      candidateEnvironment && candidateEnvironment->Identity().displayGeneration ==
                                  candidateIntent->displayPolicyGeneration &&
      candidateEnvironment->Identity().IsValid() &&
      (!candidateIntent->outputProcessingIntent ||
       candidateIntent->outputProcessingIntent->outputEnvironment ==
           candidateEnvironment->Identity()) &&
      transaction.candidate->IsPreparedWithoutPresentation() &&
      transaction.candidate->RequiresCandidateVideoExecution() &&
      transaction.candidate->PqOutputContract() &&
      transaction.candidate->PqOutputContract()->IsValid() &&
      transaction.candidate->PqPresentationGraph();
  const bool exactCorrelatedPqVideoGuiExecutionCandidate =
      exactPqVideoGuiCandidateBase && transaction.correlation &&
      transaction.correlation->IsValid() &&
      transaction.candidate->OutputTransitionProvenance() == transaction.correlation;
  const bool exactPhysicalPqGeometrySuccessor = [&]() noexcept {
    if (!exactPqVideoGuiCandidateBase || transaction.correlation ||
        transaction.candidate->OutputTransitionProvenance() ||
        m_recipe.outputTransitionCorrelation || !physicalTargets.active ||
        !physicalTargets.preparing || physicalTargets.retiring ||
        physicalTargets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        physicalTargets.preparing->lifecycle !=
            KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        physicalTargets.active->identity.surface != physicalTargets.preparing->identity.surface ||
        (physicalTargets.active->identity.drawable == physicalTargets.preparing->identity.drawable &&
         !HasExactClosedSameDrawableRecovery(physicalTargets)) ||
        physicalTargets.active->identity.output != physicalTargets.preparing->identity.output ||
        physicalTargets.active->identity.formatAlpha !=
            physicalTargets.preparing->identity.formatAlpha ||
        physicalTargets.active->generation.value >= physicalTargets.preparing->generation.value ||
        physicalTargets.preparing->generation != candidateIntent->presentationTargetGeneration ||
        physicalTargets.preparing->identity != candidateIntent->presentationTargetIdentity ||
        physicalTargets.preparing->identity != candidateTarget ||
        !snapshot || snapshot->drawableGeneration != physicalTargets.preparing->identity.drawable)
      return false;

    return (m_currentRuntime &&
            m_host.RuntimeRequiredByPresentationAuthority(*m_currentRuntime)) ||
           (m_retainedPredecessor &&
            m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor));
  }();
  const bool exactPreCorrelationPqVideoGuiExecutionCandidate =
      exactPqVideoGuiCandidateBase && exactPhysicalPqGeometrySuccessor;
  const bool exactPqVideoGuiExecutionCandidate =
      exactCorrelatedPqVideoGuiExecutionCandidate ||
      exactPreCorrelationPqVideoGuiExecutionCandidate;
  if (exactPqVideoGuiExecutionCandidate)
  {
    transaction.candidate->ProgressCandidateVideoExecution();
    if (transaction.candidate->IsCandidateVideoExecutionReady() &&
        !transaction.candidateVideoExecutionPublished && transaction.executionRecord)
    {
      m_executionAuthority->PublishCandidate(transaction.executionRecord,
                                             "ACTIVATION_PQ_VIDEO_GUI_EXECUTION_READY");
      transaction.candidateVideoExecutionPublished = true;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} authority=AVAILABLE "
          "presentation=UNCHANGED reason=ACTIVATION_PQ_VIDEO_GUI_OUTPUT_BOOTSTRAP "
          "targetGeneration={} drawableGeneration={} correlationPresent={} correlation={}:{}",
          transaction.candidate->OwnerInstanceIdentity().value, transaction.candidate->Generation(),
          transaction.candidate->OutputPresentationTargetGeneration(),
          candidateTarget.drawable.value, transaction.correlation.has_value(),
          transaction.correlation ? transaction.correlation->coordinatorLifetimeIdentity.value : 0,
          transaction.correlation ? transaction.correlation->transitionGeneration : 0);
    }
  }
  // This exact same-contract successor is allowed to execute a source frame only so the normal
  // output-authority/coordinator path can create a fresh correlation from that frame's exact target
  // use. It must remain in this existing transaction until that correlation is bound; it cannot
  // prepare activation, reserve PTA, submit natively, or promote without it.
  if (exactPreCorrelationPqVideoGuiExecutionCandidate)
  {
    m_lastProgressFailureReason = transaction.candidateVideoExecutionPublished
                                      ? "PQ_VIDEO_GUI_WAITING_FOR_EXACT_FRAME_CORRELATION"
                                      : "PQ_VIDEO_GUI_WAITING_FOR_CANDIDATE_EXECUTION";
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  const auto& candidateTargetIdentity =
      transaction.candidate->OutputPresentationTargetIdentity();
  const bool exactNoPhysicalPredecessor =
      !transaction.correlation && !physicalTargets.active && !physicalTargets.retiring &&
      physicalTargets.preparing && candidateTargetIdentity.IsValid() &&
      physicalTargets.preparing->generation.value ==
          transaction.candidate->OutputPresentationTargetGeneration() &&
      physicalTargets.preparing->identity == candidateTargetIdentity;
  const bool qualifiedGuiOnlyActivation =
      transaction.runtimeOutputRequest && transaction.runtimeOutputCandidateScope &&
      transaction.correlation &&
      IsExactArmedGuiOnlyOutputCandidate(*transaction.runtimeOutputRequest,
                                     *transaction.runtimeOutputCandidateScope,
                                     *transaction.correlation, *transaction.candidate);
  const auto outputPolicy = transaction.candidate->OutputPolicy();
  const bool initialGuiOnlyPqHandoff =
      exactNoPhysicalPredecessor &&
      m_host.DefersPhysicalActivationPromotion() && transaction.runtimeOutputRequest &&
      transaction.runtimeOutputRequest->IsValid() &&
      transaction.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
      transaction.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      outputPolicy && outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      outputPolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      candidateTargetIdentity.output.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      candidateTargetIdentity.output.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      candidateTargetIdentity.output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
      candidateTargetIdentity.output.targetEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
      transaction.candidate->OutputPresentationTargetGeneration() != 0 &&
      transaction.candidate->HasNativeGraph() &&
      transaction.candidate->IsPreparedWithoutPresentation();
  const bool exactPqVideoGuiOutputPreparation =
      exactCorrelatedPqVideoGuiExecutionCandidate &&
      presentationEligibility == VulkanRuntimePresentationEligibility::BLOCKED &&
      transaction.candidateVideoExecutionPublished;
  if (presentationEligibility != VulkanRuntimePresentationEligibility::ELIGIBLE &&
      !qualifiedGuiOnlyActivation && !initialGuiOnlyPqHandoff &&
      !exactPqVideoGuiOutputPreparation)
  {
    if (transaction.initial && transaction.runtimeOutputRequest &&
        transaction.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR)
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "TRANSITION-INITIAL-PQ-HANDOFF result=BLOCKED reason=INITIAL_CANDIDATE_NOT_EXACT "
          "eligibility={} requestValid={} guiOnly={} policyPq={} targetPq={} "
          "preparedWithoutPresentation={} deferredPromotion={}",
          static_cast<int>(presentationEligibility), transaction.runtimeOutputRequest->IsValid(),
          transaction.runtimeOutputRequest->participants ==
              KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY,
          outputPolicy && outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ,
          candidateTargetIdentity.IsValid() && candidateTargetIdentity.output.targetEncoding ==
                                                   KODI::VIDEO::OutputEncoding::PQ_BT2020,
          transaction.candidate->IsPreparedWithoutPresentation(),
          m_host.DefersPhysicalActivationPromotion());
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (initialGuiOnlyPqHandoff &&
      presentationEligibility != VulkanRuntimePresentationEligibility::ELIGIBLE)
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "TRANSITION-INITIAL-PQ-HANDOFF result=ALLOW_INTERNAL_PREPARATION eligibility={} "
        "request={} targetGeneration={} physicalPromotion=DEFERRED",
        static_cast<int>(presentationEligibility), transaction.runtimeOutputRequest->generation,
        transaction.candidate->OutputPresentationTargetGeneration());

  // Candidate-local owner registration is reversible preparation. Complete it while the
  // predecessor still admits work; a WAITING result must never strand the only runtime capable
  // of producing the missing evidence after quiescence has closed its admission.
  if (!transaction.candidatePublicationReady)
  {
    transaction.candidatePublicationAttempted = true;
    const auto readiness = m_host.PrepareCandidatePublication(*transaction.candidate);

    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "TRANSITION-ACTIVATION-CANDIDATE-PUBLICATION readiness={} "
                              "correlation={} candidateOwner={} beforeQuiescence=true",
                              static_cast<int>(readiness), transaction.correlation.has_value(),
                              transaction.candidate->OwnerInstanceIdentity().value);

    if (readiness == CandidatePublicationReadiness::WAITING)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (readiness == CandidatePublicationReadiness::FAILED)
    {
      m_lastProgressFailureReason = "ACTIVATION_CANDIDATE_PUBLICATION_FAILED";
      // Keep a drawable predecessor authoritative when a reversible candidate preparation is
      // rejected. Cancel only the candidate and its staged owner bindings.
      CancelActivationTransaction();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    transaction.candidatePublicationReady = true;
    if (transaction.candidate->OutputTransitionProvenance())
      transaction.candidate->SetOutputOwnerBindingsPublished(true);
  }

  // Resolve the exact coordinator plan before withdrawing the physically active predecessor.
  // This operation is reversible and does not reserve a native presentation attempt. If the
  // coordinator cannot prove the exact active/pending tuple, park on its existing state rather
  // than quiescing the only drawable runtime and re-evaluating the same failure every render.
  if (transaction.correlation && !transaction.outputPlanPreflightComplete)
  {
    const auto state = m_host.OutputActivationProgressState();
    if (transaction.blockedOutputPlanState &&
        *transaction.blockedOutputPlanState == state)
      return VulkanRuntimeGenerationProgress::WAITING;

    if (!m_host.PreparePhysicalActivationPlan(*transaction.candidate, m_currentRuntime.get(),
                                              transaction.outputPreparation))
    {
      transaction.blockedOutputPlanState = m_host.OutputActivationProgressState();
      if (transaction.outputPreparation.deferralBegun)
      {
        m_host.FinishOutputActivationCancellation(transaction.outputPreparation);
        transaction.outputPreparation.deferralBegun = false;
      }
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGWARNING,
          "TRANSITION-ACTIVATION-PREFLIGHT result=WAITING candidateOwner={} candidateRuntime={} "
          "predecessorOwner={} predecessorRuntime={} correlation={}:{} "
          "planValid={} coordinatorCode={} rejection={} retry=ON_AUTHORITY_STATE_CHANGE",
          transaction.candidate->OwnerInstanceIdentity().value, transaction.candidate->Generation(),
          m_currentRuntime ? m_currentRuntime->OwnerInstanceIdentity().value : 0,
          m_currentRuntime ? m_currentRuntime->Generation() : 0,
          transaction.correlation->coordinatorLifetimeIdentity.value,
          transaction.correlation->transitionGeneration,
          transaction.outputPreparation.physicalActivationPlan.IsValid(),
          transaction.outputPreparation.physicalPlanPreflightResult,
          transaction.outputPreparation.physicalPlanPreflightRejection);
      return VulkanRuntimeGenerationProgress::WAITING;
    }
    transaction.blockedOutputPlanState.reset();
    transaction.outputPlanPreflightComplete = true;
  }

  if (!transaction.initial && transaction.correlation &&
      transaction.videoOutputPreparationIntent &&
      !transaction.outputPreparation.videoOutputPreparation)
  {
    const auto seal = m_host.PrepareOutputActivation(
        *transaction.candidate, m_currentRuntime.get(), transaction.outputPreparation,
        transaction.outputReservation);
    if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::FAILED)
    {
      // The predecessor is still authoritative here. Cancel only the rejected candidate and
      // preserve the active route so a newer exact frame or output transaction can retry.
      CancelActivationTransaction();
      return m_currentRuntime && m_currentRuntime->IsActive()
                 ? VulkanRuntimeGenerationProgress::CURRENT
                 : VulkanRuntimeGenerationProgress::WAITING;
    }
    if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING)
      return m_currentRuntime && m_currentRuntime->IsActive()
                 ? VulkanRuntimeGenerationProgress::CURRENT
                 : VulkanRuntimeGenerationProgress::WAITING;
    if (seal == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING_FOR_PREDECESSOR &&
        (!transaction.outputPreparation.videoOutputPreparation ||
         !transaction.outputPreparation.physicalActivationPlan.IsValid()))
      return m_currentRuntime && m_currentRuntime->IsActive()
                 ? VulkanRuntimeGenerationProgress::CURRENT
                 : VulkanRuntimeGenerationProgress::WAITING;
  }

  if (!transaction.initial && m_state.CurrentState() ==
                                  VulkanRuntimeGenerationState::State::ACTIVE)
  {
    const auto& physicalPlan = transaction.outputPreparation.physicalActivationPlan;
    const bool exactPhysicalPredecessor =
        m_currentRuntime && physicalPlan.IsValid() &&
        physicalPlan.predecessorRuntimeIdentity && physicalPlan.predecessorTargetUse &&
        *physicalPlan.predecessorRuntimeIdentity ==
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()} &&
        physicalPlan.predecessorTargetUse->targetGeneration.value ==
            m_currentRuntime->OutputPresentationTargetGeneration() &&
        physicalPlan.predecessorTargetUse->targetIdentity ==
            m_currentRuntime->OutputPresentationTargetIdentity();
    if (!exactPhysicalPredecessor)
    {
      m_lastProgressFailureReason = "ACTIVATION_PREDECESSOR_PHYSICAL_AUTHORITY_MISMATCH";
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    if (m_activeExecutionRecord != transaction.executionRecord)
      ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                         "REPLACEMENT_TRANSACTION_QUIESCE");
    if (!m_state.RequestReplacement() ||
        !m_currentRuntime->BeginQuiesceForPhysicalReplacement(
            *physicalPlan.predecessorRuntimeIdentity, *physicalPlan.predecessorTargetUse))
    {
      m_lastProgressFailureReason = "ACTIVATION_PREDECESSOR_QUIESCE_FAILED";
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    return VulkanRuntimeGenerationProgress::WAITING;
  }
  if (!transaction.initial && m_state.CurrentState() ==
                                  VulkanRuntimeGenerationState::State::QUIESCING)
  {
    // The candidate execution record was published before the predecessor entered
    // QUIESCING. Keep progressing that exact PREPARING runtime while the predecessor drains:
    // candidate VIDEO_GUI/PQ completion is independent of physical currentness and must not
    // depend on predecessor quiescence completing first. The candidate still cannot acquire
    // physical activation or a native presentation permit here; those remain behind the normal
    // REALIZING and PRESENTED gates below.
    if (transaction.candidate && transaction.candidate->RequiresCandidateVideoExecution())
      transaction.candidate->ProgressCandidateVideoExecution();

    if (!m_currentRuntime || !m_currentRuntime->ProgressQuiesce() ||
        !m_currentRuntime->IsLocallyQuiescent())
      return VulkanRuntimeGenerationProgress::WAITING;
    if (!m_state.MarkQuiescent())
    {
      m_lastProgressFailureReason = "ACTIVATION_MARK_QUIESCENT_FAILED";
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
    // The candidate may have entered this activation transaction with a completed GUI-only PQ
    // output while the exact VIDEO_GUI frame is still being produced. Keep advancing that same
    // candidate while output activation is pending; otherwise the stale GUI-only publication can
    // block the candidate output slot and the activation transaction would wait on work it has
    // stopped scheduling.
    if (transaction.candidate->RequiresCandidateVideoExecution())
      transaction.candidate->ProgressCandidateVideoExecution();

    const auto preparation = m_host.PrepareOutputActivation(
        *transaction.candidate, m_currentRuntime.get(), transaction.outputPreparation,
        transaction.outputReservation);

    const bool reservationCorrelationMatches =
        transaction.correlation && transaction.outputReservation.IsValid() &&
        transaction.outputReservation.correlation == *transaction.correlation;
    const std::array<uint64_t, 5> outputPreparationDiagnosticState{
        static_cast<uint64_t>(preparation), transaction.outputReservation.IsValid(),
        transaction.correlation.has_value(), reservationCorrelationMatches,
        transaction.outputPreparation.physicalPlanPreflightResult < 0
            ? 0
            : static_cast<uint64_t>(transaction.outputPreparation.physicalPlanPreflightResult) + 1};
    if (transaction.lastOutputPreparationDiagnosticState != outputPreparationDiagnosticState)
    {
      transaction.lastOutputPreparationDiagnosticState = outputPreparationDiagnosticState;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "TRANSITION-ACTIVATION-OUTPUT-PREP result={} reservationState={} "
          "correlationPresent={} reservationCorrelationMatch={} preflightCoordinatorCode={}",
          static_cast<int>(preparation),
          transaction.outputReservation.IsValid() ? "VALID" : "NOT_CREATED",
          transaction.correlation.has_value(), reservationCorrelationMatches,
          transaction.outputPreparation.physicalPlanPreflightResult);
    }

    if (preparation == VulkanRuntimeGenerationHost::OutputActivationPreparation::WAITING)
      return VulkanRuntimeGenerationProgress::WAITING;
    if (preparation != VulkanRuntimeGenerationHost::OutputActivationPreparation::READY ||
        !transaction.outputReservation.IsValid() ||
        transaction.outputReservation.correlation != *transaction.correlation)
    {
      m_lastProgressFailureReason = "ACTIVATION_OUTPUT_RESERVATION_FAILED";
      CancelActivationTransaction();
      m_state.Fail();
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }

    // A video preparation intent and its candidate-scoped S/I/T/G result are one authority.
    // Never create a first-presentation transaction with only one half: the PRESENTED callback
    // must consume the exact source/output preparation sealed before activation, not reconstruct
    // or rediscover it later.
    if (transaction.videoOutputPreparationIntent.has_value() !=
        transaction.outputPreparation.videoOutputPreparation.has_value())
    {
      m_lastProgressFailureReason = "ACTIVATION_VIDEO_PREPARATION_AUTHORITY_MISMATCH";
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
      m_lastProgressFailureReason = "ACTIVATION_OUTPUT_RESERVATION_STALE";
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
      m_lastProgressFailureReason = "ACTIVATION_HOST_TICKET_FAILED";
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
      m_lastProgressFailureReason = "ACTIVATION_RUNTIME_TICKET_FAILED";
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
    m_lastProgressFailureReason = "ACTIVATION_PARTICIPANTS_STALE";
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
        !RuntimeMatchesDesiredRecipe(*transaction.candidate, m_recipe,
                                     transaction.correlation) ||
        !finalSnapshot->drawableGeneration.IsValid() ||
        finalSnapshot->drawableGeneration.value != transaction.drawableGeneration)
    {
      m_lastProgressFailureReason = "ACTIVATION_FINAL_REALIZATION_MISMATCH";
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

    // A host/snapshot callback above may itself publish a newer recipe and revoke a staged
    // successor after the entry gate. Recheck immediately before the irreversible boundary.
    // If that happened, release only this transaction's still-reversible host/PTA tickets, drain
    // the exact stale owner, and retry preparation from the unchanged candidate transaction.
    if (m_stagedSuccessor && m_stagedSuccessor->stale)
    {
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
      if (!ProgressStagedSuccessorRetirement())
        return VulkanRuntimeGenerationProgress::WAITING;
      return VulkanRuntimeGenerationProgress::WAITING;
    }

    // Shape B and conductor reservations are current. The output commit gate must be acquired
    // before its callback crosses the irreversible WSI boundary.
    transaction.phase = Phase::COMMITTING;
  }

  CommitContext context{this, &transaction};
  KODI::VIDEO::OutputActivationCommitGateResult gate =
      KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED;
  if (transaction.correlation)
  {
    gate = m_host.DefersPhysicalActivationPromotion()
               ? m_host.PublishOutputExecution(
                     transaction.outputReservation,
                     &VulkanRuntimeGenerationController::CommitHostAndRuntime, &context)
               : m_host.CommitOutputActivation(
                     transaction.outputReservation,
                     &VulkanRuntimeGenerationController::CommitHostAndRuntime, &context);
  }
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
  if (m_host.DefersPhysicalActivationPromotion() && completed.correlation)
  {
    const auto targets = m_host.ObservePresentationTargets();
    FirstPresentationAuthority authority;
    authority.feedbackProvenanceIdentity = m_nextFeedbackProvenanceIdentity;
    authority.plan = completed.outputReservation.physicalPlan;
    authority.reservation = completed.outputReservation;
    authority.hostTicket = *completed.hostTicket;
    authority.candidateRuntime = {candidate->OwnerInstanceIdentity(), candidate->Generation()};
    authority.candidateTarget = {
        candidate->OutputPresentationTargetIdentity(),
        KODI::VIDEO::PresentationTargetGeneration{
            candidate->OutputPresentationTargetGeneration()},
        KODI::VIDEO::PresentationTargetLifecycle::PREPARING,
        KODI::VIDEO::PresentationTargetUseAdmission::CLOSED};
    authority.runtimeOutputCandidateScope = completed.runtimeOutputCandidateScope;
    if (completed.videoOutputPreparationIntent &&
        completed.outputPreparation.videoOutputPreparation)
    {
      authority.videoOutputActivationAuthority = VulkanVideoOutputActivationAuthority{
          *completed.videoOutputPreparationIntent,
          *completed.outputPreparation.videoOutputPreparation};
    }
    authority.predecessorTarget = targets.active;
    if (targets.active)
    {
      if (completed.outputReservation.physicalPlan.destructiveActivationRequired)
      {
        authority.predecessorBacking =
            PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED;
        if (m_retainedPredecessor && m_retainedPredecessor->WaylandTarget())
          authority.predecessorRetiredTarget =
              m_retainedPredecessor->WaylandTarget()->DestructivelyRetiredTargetIdentity();
      }
      else if (m_retainedPredecessor && candidate && m_retainedPredecessor->WaylandTarget() &&
               candidate->WaylandTarget())
      {
        const auto* predecessorTarget = m_retainedPredecessor->WaylandTarget();
        const auto* successorTarget = candidate->WaylandTarget();
        const auto predecessorDomain = predecessorTarget->SurfaceDomain();
        const auto successorDomain = successorTarget->SurfaceDomain();
        if (predecessorTarget->Target().IsReady() && successorTarget->Target().IsReady() &&
            predecessorDomain && successorDomain && predecessorDomain == successorDomain &&
            predecessorDomain->IsValid() &&
            predecessorDomain->SurfaceIdentity() == targets.active->identity.surface &&
            predecessorDomain->ExecutionContext() == successorDomain->ExecutionContext())
        {
          authority.predecessorBacking = PredecessorBackingDisposition::PRESERVED;
          authority.preservedPredecessorBacking = PreservedPredecessorBackingEvidence{
              {m_retainedPredecessor->OwnerInstanceIdentity(), m_retainedPredecessor->Generation()},
              {candidate->OwnerInstanceIdentity(), candidate->Generation()},
              predecessorTarget->Target().Identity(), successorTarget->Target().Identity(),
              predecessorDomain->SurfaceIdentity(), true};
        }
      }
    }
    const bool exactRoles = targets.preparing && targets.preparing->identity ==
                                                       authority.candidateTarget.identity &&
                            targets.preparing->generation ==
                                authority.candidateTarget.generation &&
                            (!authority.hostTicket.presentation->expectedActive ||
                             (targets.active && targets.active->generation ==
                                                    *authority.hostTicket.presentation->expectedActive)) &&
                            (authority.plan.predecessorRuntimeIdentity.has_value() ==
                             (m_retainedPredecessor != nullptr)) &&
                            (!m_retainedPredecessor ||
                             (authority.plan.predecessorRuntimeIdentity->owner ==
                                  m_retainedPredecessor->OwnerInstanceIdentity() &&
                              authority.plan.predecessorRuntimeIdentity->runtimeGeneration ==
                                  m_retainedPredecessor->Generation() && targets.active &&
                              m_retainedPredecessor->OutputPresentationTargetGeneration() ==
                                  targets.active->generation.value &&
                              m_retainedPredecessor->OutputPresentationTargetIdentity() ==
                                  targets.active->identity &&
                              targets.active->useAdmission ==
                                  KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
                              m_retainedPredecessor->WaylandTarget() &&
                              (authority.predecessorBacking ==
                                       PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED
                                   ? (!m_retainedPredecessor->WaylandTarget()->Target().IsReady() &&
                                      !m_retainedPredecessor->WaylandTarget()->SurfaceDomain() &&
                                      authority.predecessorRetiredTarget.has_value())
                                   : (authority.predecessorBacking ==
                                          PredecessorBackingDisposition::PRESERVED &&
                                      authority.preservedPredecessorBacking.has_value()))));
    if (m_nextFeedbackProvenanceIdentity == std::numeric_limits<uint64_t>::max() ||
        !exactRoles || !authority.IsValid())
    {
      m_state.Fail();
      CLog::Log(LOGFATAL,
                "VULKAN_RUNTIME_ACTIVATION state=FAIL_CLOSED "
                "stage=DEFERRED_PROMOTION_PROVENANCE plan={} exactRoles={} authorityValid={}",
                authority.plan.generation, exactRoles, authority.IsValid());
      m_host.OutputExecutionPublished(predecessor, *candidate, completed.outputReservation,
                                      *completed.hostTicket,
                                      completed.runtimeOutputCandidateScope);
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    }
    ++m_nextFeedbackProvenanceIdentity;
    m_firstPresentationAuthorityClaimed = false;
    m_firstPresentationAttemptState = FirstPresentationAttemptState::READY;
    m_firstPresentationPromotionConsumed = false;
    m_firstPresentationFeedbackId = 0;
    m_pendingFirstPresentationOutcome.reset();
    m_pendingFirstPresentationAuthority = std::move(authority);
    m_host.OutputExecutionPublished(predecessor, *candidate, completed.outputReservation,
                                    *completed.hostTicket,
                                    completed.runtimeOutputCandidateScope);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-ACTIVATION phase=EXECUTION_CURRENT promotion=HELD "
        "feedbackProvenance={} plan={} request={} transition={} candidateOwner={} "
        "candidateRuntime={} candidatePta={} predecessorPta={}",
        m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity, authority.plan.generation,
        authority.plan.requestGeneration, authority.plan.correlation.transitionGeneration,
        authority.candidateRuntime.owner.value, authority.candidateRuntime.runtimeGeneration,
        authority.candidateTarget.generation.value,
        authority.predecessorTarget ? authority.predecessorTarget->generation.value : 0);
  }
  else
  {
    m_host.OutputActivationCommitted(predecessor, *candidate, completed.outputReservation,
                                     *completed.hostTicket);
    if (m_host.DefersPhysicalActivationPromotion() && !completed.correlation)
    {
      const auto targets = m_host.ObservePresentationTargets();
      const auto realization = candidate->RealizationKey();
      const auto* wayland = candidate->WaylandTarget();
      const auto* composition = candidate->CompositionGraph();
      const auto compositionPreparation = composition ? composition->ObserveLogicalPreparation()
                                                     : std::nullopt;
      const auto* surfaceOwner = wayland ? wayland->SurfaceOwner() : nullptr;
      const auto executionContext = candidate->Foundation()
                                        ? candidate->Foundation()->Device().ExecutionContext()
                                        : GraphicsExecutionContextIdentity{};
      // A runtime retained for asynchronous cleanup is not necessarily a physical predecessor.
      // INITIAL authority is prohibited only while the canonical physical authority still has
      // an ACTIVE/RETIRING target; a superseded, never-presented drawable may still be retained
      // briefly after its PTA target has left those roles.
      const bool noPredecessorState = !targets.active && !targets.retiring;
      const bool noConflictingTransition = !m_activationTransaction && !m_stagedSuccessor &&
                                           !m_pendingFirstPresentationAuthority;
      const bool exactPreparingTicket = targets.preparing &&
          targets.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
          targets.preparing->useAdmission == KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          completed.hostTicket->candidate == candidate && completed.hostTicket->presentation &&
          !completed.hostTicket->presentation->expectedActive &&
          !completed.hostTicket->presentation->reaffirmsActive &&
          completed.hostTicket->presentation->generation == targets.preparing->generation &&
          completed.hostTicket->presentation->identity == targets.preparing->identity;
      const bool exactRuntimeIdentity = targets.preparing && candidate->IsActive() &&
          candidate->OwnerInstanceIdentity().IsValid() && candidate->Generation() != 0 &&
          candidate->OutputPresentationTargetGeneration() == targets.preparing->generation.value &&
          candidate->OutputPresentationTargetIdentity() == targets.preparing->identity &&
          m_currentRuntime.get() == candidate && m_activeExecutionRecord &&
          m_executionAuthority->AcquireActive().Runtime() == candidate;
      // RealizationKey::presentation is PresentationGeometry::generation, while PTA's
      // PresentationTargetGeneration is independently allocated. Bind the realization to the
      // target through their shared native surface/drawable identity; validate the candidate's
      // PTA generation separately through exactRuntimeIdentity and exactNativeOwner below.
      const bool exactRealization = targets.preparing && realization && realization->IsValid() &&
          realization->surface == targets.preparing->identity.surface &&
          realization->drawable == targets.preparing->identity.drawable;
      const bool exactNativeOwner = targets.preparing && wayland && surfaceOwner &&
          surfaceOwner->IsValid() && wayland->Target().IsReady() &&
          wayland->Target().Identity().IsValid() &&
          wayland->Target().Identity().presentationGeneration == targets.preparing->generation.value &&
          wayland->Target().Identity().surface == targets.preparing->identity.surface &&
          wayland->Target().Identity().drawable == targets.preparing->identity.drawable;
      const bool exactExecutionAndComposition = executionContext.IsValid() && realization &&
          wayland && surfaceOwner && compositionPreparation && compositionPreparation->IsValid() &&
          realization->physicalDevice == executionContext.physicalDevice &&
          wayland->Target().Identity().executionContext == executionContext &&
          surfaceOwner->ExecutionContext() == executionContext &&
          compositionPreparation->executionContext == executionContext;
      const bool executionReady =
          candidate->PresentationEligibility() == VulkanRuntimePresentationEligibility::ELIGIBLE &&
          completed.hostTicket->presentation.has_value() &&
          m_host.IsPresentationActivationCurrent(*completed.hostTicket->presentation);
      const bool feedbackAuthorityAvailable =
          m_nextFeedbackProvenanceIdentity != std::numeric_limits<uint64_t>::max();
      const bool exactInitial = noPredecessorState && noConflictingTransition &&
                                exactPreparingTicket && exactRuntimeIdentity && exactRealization &&
                                exactNativeOwner && exactExecutionAndComposition && executionReady &&
                                feedbackAuthorityAvailable;
      if (exactInitial)
      {
        FirstPresentationAuthority authority;
        authority.provenance = FirstPresentationProvenance::INITIAL_NO_PREDECESSOR;
        authority.feedbackProvenanceIdentity = m_nextFeedbackProvenanceIdentity++;
        authority.hostTicket = *completed.hostTicket;
        authority.candidateRuntime = {candidate->OwnerInstanceIdentity(), candidate->Generation()};
        authority.candidateTarget = *targets.preparing;
        authority.initialRealization = *realization;
        authority.initialNativeTarget = wayland->Target().Identity();
        authority.initialCompositionPreparation = *compositionPreparation;
        if (authority.IsValid())
        {
          m_firstPresentationAuthorityClaimed = false;
          m_firstPresentationAttemptState = FirstPresentationAttemptState::READY;
          m_firstPresentationPromotionConsumed = false;
          m_firstPresentationFeedbackId = 0;
          m_pendingFirstPresentationOutcome.reset();
          m_pendingFirstPresentationAuthority = std::move(authority);
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGINFO,
              "VULKAN-RUNTIME-ACTIVATION phase=EXECUTION_CURRENT promotion=INITIAL_HELD "
              "feedbackProvenance={} candidateOwner={} candidateRuntime={} candidatePta={} "
              "drawable={} compositionPool={} predecessor=NONE",
              m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity,
              candidate->OwnerInstanceIdentity().value, candidate->Generation(),
              targets.preparing->generation.value, targets.preparing->identity.drawable.value,
              compositionPreparation->generation);
        }
      }
      // GUI_ONLY SDR after a stopped video is not a new display startup. PTA::active still
      // belongs to the retained SDR GUI or PQ VIDEO_GUI predecessor; requiring
      // INITIAL_NO_PREDECESSOR here leaves the menu rendering into a successor that the
      // presenter can never select.
      // Build a separate, exact same-surface authority without a video transition reservation.
      const bool supportedGuiSdrPredecessor =
          targets.active &&
          ((targets.active->identity.output.surfaceEncoding ==
                KODI::VIDEO::OutputSurfaceEncoding::SDR &&
            targets.active->identity.output.targetEncoding ==
                KODI::VIDEO::OutputEncoding::SDR_BT709) ||
           (targets.active->identity.output.surfaceEncoding ==
                KODI::VIDEO::OutputSurfaceEncoding::PQ &&
            targets.active->identity.output.targetEncoding ==
                KODI::VIDEO::OutputEncoding::PQ_BT2020));
      bool exactGuiSdrReplacement = false;
      if (!exactInitial && !m_pendingFirstPresentationAuthority && supportedGuiSdrPredecessor &&
          targets.preparing && !targets.retiring && m_retainedPredecessor &&
          m_nextFeedbackProvenanceIdentity != std::numeric_limits<uint64_t>::max() &&
          !m_activationTransaction && !m_stagedSuccessor &&
          completed.hostTicket->presentation &&
          completed.hostTicket->presentation->expectedActive == targets.active->generation &&
          !completed.hostTicket->presentation->reaffirmsActive &&
          completed.hostTicket->presentation->generation == targets.preparing->generation &&
          completed.hostTicket->presentation->identity == targets.preparing->identity &&
          targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
          targets.active->useAdmission ==
              KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.preparing->lifecycle ==
              KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
          targets.preparing->useAdmission ==
              KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.preparing->identity.output.surfaceEncoding ==
              KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          targets.preparing->identity.output.targetEncoding ==
              KODI::VIDEO::OutputEncoding::SDR_BT709 &&
          targets.active->identity.surface == targets.preparing->identity.surface &&
          targets.active->identity.drawable == targets.preparing->identity.drawable &&
          targets.active->generation != targets.preparing->generation &&
          completed.runtimeOutputRequest && completed.runtimeOutputRequest->IsValid() &&
          completed.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
          completed.runtimeOutputRequest->participants ==
              KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
          !completed.videoOutputPreparationIntent && !candidate->VideoGraph() &&
          !candidate->IsVideoFrameExpected() && !candidate->PqOutputContract() &&
          !candidate->OutputTransitionProvenance() &&
          candidate->OutputPolicy() &&
          candidate->OutputPolicy()->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          m_retainedPredecessor->OutputPolicy() &&
          m_retainedPredecessor->OutputPolicy()->encoding ==
              targets.active->identity.output.surfaceEncoding &&
          m_retainedPredecessor->OutputPresentationTargetGeneration() ==
              targets.active->generation.value &&
          m_retainedPredecessor->OutputPresentationTargetIdentity() == targets.active->identity &&
          m_retainedPredecessor->WaylandTarget() && wayland &&
          m_retainedPredecessor->WaylandTarget()->Target().IsReady() &&
          wayland->Target().IsReady() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain() ==
              wayland->SurfaceDomain() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain()->IsValid() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain()->SurfaceIdentity() ==
              targets.active->identity.surface && exactRuntimeIdentity && exactRealization &&
          exactNativeOwner && exactExecutionAndComposition && executionReady &&
          feedbackAuthorityAvailable)
      {
        const auto predecessorNative =
            m_retainedPredecessor->WaylandTarget()->Target().Identity();
        const auto successorNative = wayland->Target().Identity();
        FirstPresentationAuthority authority;
        authority.provenance = FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT;
        authority.feedbackProvenanceIdentity = m_nextFeedbackProvenanceIdentity;
        authority.hostTicket = *completed.hostTicket;
        authority.candidateRuntime = {candidate->OwnerInstanceIdentity(), candidate->Generation()};
        authority.candidateTarget = *targets.preparing;
        authority.predecessorTarget = *targets.active;
        authority.predecessorBacking = PredecessorBackingDisposition::PRESERVED;
        authority.preservedPredecessorBacking = PreservedPredecessorBackingEvidence{
            {m_retainedPredecessor->OwnerInstanceIdentity(), m_retainedPredecessor->Generation()},
            authority.candidateRuntime, predecessorNative, successorNative,
            targets.active->identity.surface, true};
        authority.initialRealization = *realization;
        authority.initialNativeTarget = successorNative;
        authority.initialCompositionPreparation = *compositionPreparation;
        if (authority.IsValid())
        {
          ++m_nextFeedbackProvenanceIdentity;
          m_firstPresentationAuthorityClaimed = false;
          m_firstPresentationAttemptState = FirstPresentationAttemptState::READY;
          m_firstPresentationPromotionConsumed = false;
          m_firstPresentationFeedbackId = 0;
          m_pendingFirstPresentationOutcome.reset();
          m_pendingFirstPresentationAuthority = std::move(authority);
          exactGuiSdrReplacement = true;
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGINFO,
              "VULKAN-RUNTIME-ACTIVATION phase=EXECUTION_CURRENT "
              "promotion=GUI_ONLY_SDR_REPLACEMENT_HELD feedbackProvenance={} "
              "predecessorOwner={} predecessorPta={} candidateOwner={} candidatePta={} ",
              m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity,
              m_retainedPredecessor->OwnerInstanceIdentity().value,
              targets.active->generation.value, candidate->OwnerInstanceIdentity().value,
              targets.preparing->generation.value);
        }
      }
      bool exactGuiGeometryReplacement = false;
      if (!exactInitial && !exactGuiSdrReplacement && !m_pendingFirstPresentationAuthority &&
          targets.active && targets.preparing && !targets.retiring && m_retainedPredecessor &&
          m_nextFeedbackProvenanceIdentity != std::numeric_limits<uint64_t>::max() &&
          !m_activationTransaction && !m_stagedSuccessor && !m_host.HasPendingOutputTransition() &&
          !completed.correlation && !completed.outputReservation.IsValid() &&
          !completed.runtimeOutputCandidateScope && !completed.videoOutputPreparationIntent &&
          completed.hostTicket->candidate == candidate && completed.hostTicket->presentation &&
          completed.hostTicket->presentation->expectedActive == targets.active->generation &&
          !completed.hostTicket->presentation->reaffirmsActive &&
          completed.hostTicket->presentation->generation == targets.preparing->generation &&
          completed.hostTicket->presentation->identity == targets.preparing->identity &&
          targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
          targets.active->useAdmission ==
              KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.preparing->lifecycle ==
              KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
          targets.preparing->useAdmission ==
              KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
          targets.active->identity.surface == targets.preparing->identity.surface &&
          targets.active->identity.drawable != targets.preparing->identity.drawable &&
          targets.active->generation != targets.preparing->generation &&
          completed.runtimeOutputRequest && completed.runtimeOutputRequest->IsValid() &&
          completed.runtimeOutputRequest->domain ==
              KODI::WINDOWING::RuntimeOutputDomain::SDR &&
          completed.runtimeOutputRequest->participants ==
              KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
          candidate->RuntimeOutputRequestProvenance() == completed.runtimeOutputRequest &&
          candidate->OutputTransform().IsValid() &&
          candidate->OutputTransform().runtimeOutputRequest == completed.runtimeOutputRequest &&
          candidate->OutputTransform().surfaceEncoding ==
              KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          candidate->OutputTransform().primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
          candidate->OutputTransform().transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
          candidate->OutputTransform().encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
          candidate->OutputTransform().inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
          !candidate->OutputTransform().videoProvenance &&
          !candidate->OutputTransform().nativeSdrVideoPreparation &&
          candidate->OutputPolicy() && candidate->OutputPolicy()->IsValid() &&
          candidate->OutputPolicy()->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          candidate->OutputPolicy()->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
          m_retainedPredecessor->OutputPolicy() &&
          m_retainedPredecessor->OutputPolicy()->IsValid() &&
          *candidate->OutputPolicy() == *m_retainedPredecessor->OutputPolicy() &&
          m_retainedPredecessor->OutputTransform().IsValid() &&
          m_retainedPredecessor->OutputTransform().surfaceEncoding ==
              KODI::VIDEO::OutputSurfaceEncoding::SDR &&
          m_retainedPredecessor->OutputTransform().primaries ==
              KODI::VIDEO::OutputColorPrimaries::BT709 &&
          m_retainedPredecessor->OutputTransform().transfer ==
              KODI::VIDEO::OutputColorTransfer::SDR &&
          m_retainedPredecessor->OutputTransform().encoding ==
              KODI::VIDEO::OutputEncoding::SDR_BT709 &&
          !m_retainedPredecessor->PqOutputContract() && !candidate->VideoGraph() &&
          !candidate->IsVideoFrameExpected() && !candidate->PqOutputContract() &&
          !candidate->OutputTransitionProvenance() &&
          m_retainedPredecessor->OutputPresentationTargetGeneration() ==
              targets.active->generation.value &&
          m_retainedPredecessor->OutputPresentationTargetIdentity() == targets.active->identity &&
          m_retainedPredecessor->WaylandTarget() && wayland &&
          m_retainedPredecessor->WaylandTarget()->Target().IsReady() &&
          wayland->Target().IsReady() && m_retainedPredecessor->WaylandTarget()->SurfaceDomain() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain() == wayland->SurfaceDomain() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain()->IsValid() &&
          m_retainedPredecessor->WaylandTarget()->SurfaceDomain()->SurfaceIdentity() ==
              targets.active->identity.surface && exactRuntimeIdentity && exactRealization &&
          exactNativeOwner && exactExecutionAndComposition && executionReady &&
          feedbackAuthorityAvailable && compositionPreparation &&
          compositionPreparation->workingDomain.mode ==
              VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
          candidate->OutputTransform().logicalComposition &&
          *candidate->OutputTransform().logicalComposition ==
              VulkanLogicalCompositionContract{
                  compositionPreparation->executionContext, compositionPreparation->extent,
                  VulkanGuiWorkingTargetContract::FORMAT,
                  VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true} &&
          !candidate->OutputTransform().inputTarget.IsValid() &&
          compositionPreparation->executionContext ==
              candidate->OutputTransform().inputExecutionContext &&
          composition->WorkingDomain().IsValid() &&
          composition->WorkingDomain().mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
          composition->WorkingDomain().policy ==
              KODI::VIDEO::OutputPolicyGenerationIdentity{
                  candidate->OutputPolicy()->authorityIdentity,
                  candidate->OutputPolicy()->generation} &&
          candidate->OutputTransform().range == targets.preparing->identity.output.range &&
          candidate->OutputTransform().surfaceEncoding ==
              targets.preparing->identity.output.surfaceEncoding &&
          candidate->OutputTransform().primaries == targets.preparing->identity.output.primaries &&
          candidate->OutputTransform().transfer == targets.preparing->identity.output.transfer &&
          candidate->OutputTransform().encoding == targets.preparing->identity.output.targetEncoding &&
          m_retainedPredecessor->OutputTransform().range == targets.active->identity.output.range &&
          m_retainedPredecessor->OutputTransform().surfaceEncoding ==
              targets.active->identity.output.surfaceEncoding &&
          m_retainedPredecessor->OutputTransform().primaries ==
              targets.active->identity.output.primaries &&
          m_retainedPredecessor->OutputTransform().transfer ==
              targets.active->identity.output.transfer &&
          m_retainedPredecessor->OutputTransform().encoding ==
              targets.active->identity.output.targetEncoding)
      {
        auto sameOutputIdentityWithActiveDrawable = targets.preparing->identity;
        sameOutputIdentityWithActiveDrawable.drawable = targets.active->identity.drawable;
        if (sameOutputIdentityWithActiveDrawable == targets.active->identity)
        {
          const auto predecessorNative =
              m_retainedPredecessor->WaylandTarget()->Target().Identity();
          const auto successorNative = wayland->Target().Identity();
          FirstPresentationAuthority authority;
          authority.provenance = FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT;
          authority.feedbackProvenanceIdentity = m_nextFeedbackProvenanceIdentity;
          authority.hostTicket = *completed.hostTicket;
          authority.candidateRuntime =
              {candidate->OwnerInstanceIdentity(), candidate->Generation()};
          authority.candidateTarget = *targets.preparing;
          authority.predecessorTarget = *targets.active;
          authority.predecessorBacking = PredecessorBackingDisposition::PRESERVED;
          authority.preservedPredecessorBacking = PreservedPredecessorBackingEvidence{
              {m_retainedPredecessor->OwnerInstanceIdentity(), m_retainedPredecessor->Generation()},
              authority.candidateRuntime, predecessorNative, successorNative,
              targets.active->identity.surface, true};
          authority.initialRealization = *realization;
          authority.initialNativeTarget = successorNative;
          authority.initialCompositionPreparation = *compositionPreparation;
          if (authority.IsValid())
          {
            ++m_nextFeedbackProvenanceIdentity;
            m_firstPresentationAuthorityClaimed = false;
            m_firstPresentationAttemptState = FirstPresentationAttemptState::READY;
            m_firstPresentationPromotionConsumed = false;
            m_firstPresentationFeedbackId = 0;
            m_pendingFirstPresentationOutcome.reset();
            m_pendingFirstPresentationAuthority = std::move(authority);
            exactGuiGeometryReplacement = true;
            KODI_VIDEO_DIAGNOSTIC_LOG(
                LOGINFO,
                "VULKAN-RUNTIME-ACTIVATION phase=EXECUTION_CURRENT "
                "promotion=GUI_ONLY_GEOMETRY_REPLACEMENT_HELD feedbackProvenance={} "
                "predecessorOwner={} predecessorPta={} predecessorDrawable={} "
                "candidateOwner={} candidatePta={} candidateDrawable={}",
                m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity,
                m_retainedPredecessor->OwnerInstanceIdentity().value,
                targets.active->generation.value, targets.active->identity.drawable.value,
                candidate->OwnerInstanceIdentity().value, targets.preparing->generation.value,
                targets.preparing->identity.drawable.value);
          }
        }
      }
      if (!exactInitial && !exactGuiSdrReplacement && !exactGuiGeometryReplacement)
      {
        // On the GUI_ONLY route there is intentionally no video-output coordinator
        // correlation. Expose the actual replacement proof boundaries; the generic
        // INITIAL_NO_PREDECESSOR message cannot distinguish a missing predecessor-use
        // closure from a stale PTA ticket, pending retirement or native-domain mismatch.
        const auto* const priorWayland =
            m_retainedPredecessor ? m_retainedPredecessor->WaylandTarget() : nullptr;
        const auto priorDomain = priorWayland ? priorWayland->SurfaceDomain() : nullptr;
        const auto successorDomain = wayland ? wayland->SurfaceDomain() : nullptr;
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-GUI-SDR-REPLACEMENT-CHECK candidateOwner={} predecessorPresent={} "
            "stagedPresent={} pendingAuthority={} activePresent={} preparingPresent={} "
            "retiringPresent={} activeUse={} preparingUse={} ticketPresent={} "
            "ticketExpectedActive={} ticketMatchesPreparing={} requestPresent={} "
            "requestSdrGui={} candidateGuiOnly={} predecessorSdr={} candidateSdr={} "
            "predecessorPtaMatch={} sameSurfaceDrawable={} priorNativeReady={} "
            "successorNativeReady={} sharedDomain={} domainSurfaceMatch={} "
            "runtimeExact={} realizationExact={} nativeExact={} compositionExact={} "
            "executionReady={} feedbackAvailable={}",
            candidate->OwnerInstanceIdentity().value, m_retainedPredecessor != nullptr,
            m_stagedSuccessor.has_value(), m_pendingFirstPresentationAuthority.has_value(),
            targets.active.has_value(), targets.preparing.has_value(), targets.retiring.has_value(),
            targets.active ? static_cast<int>(targets.active->useAdmission) : -1,
            targets.preparing ? static_cast<int>(targets.preparing->useAdmission) : -1,
            completed.hostTicket->presentation.has_value(),
            completed.hostTicket->presentation && targets.active &&
                completed.hostTicket->presentation->expectedActive == targets.active->generation,
            completed.hostTicket->presentation && targets.preparing &&
                completed.hostTicket->presentation->generation == targets.preparing->generation &&
                completed.hostTicket->presentation->identity == targets.preparing->identity,
            completed.runtimeOutputRequest.has_value(),
            completed.runtimeOutputRequest && completed.runtimeOutputRequest->IsValid() &&
                completed.runtimeOutputRequest->domain ==
                    KODI::WINDOWING::RuntimeOutputDomain::SDR &&
                completed.runtimeOutputRequest->participants ==
                    KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY,
            !completed.videoOutputPreparationIntent && !candidate->VideoGraph() &&
                !candidate->IsVideoFrameExpected() && !candidate->PqOutputContract() &&
                !candidate->OutputTransitionProvenance(),
            m_retainedPredecessor && m_retainedPredecessor->OutputPolicy() &&
                m_retainedPredecessor->OutputPolicy()->encoding ==
                    KODI::VIDEO::OutputSurfaceEncoding::SDR,
            candidate->OutputPolicy() &&
                candidate->OutputPolicy()->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR,
            targets.active && m_retainedPredecessor &&
                m_retainedPredecessor->OutputPresentationTargetGeneration() ==
                    targets.active->generation.value &&
                m_retainedPredecessor->OutputPresentationTargetIdentity() ==
                    targets.active->identity,
            targets.active && targets.preparing &&
                targets.active->identity.surface == targets.preparing->identity.surface &&
                targets.active->identity.drawable == targets.preparing->identity.drawable,
            priorWayland && priorWayland->Target().IsReady(),
            wayland && wayland->Target().IsReady(),
            priorDomain && successorDomain && priorDomain == successorDomain &&
                priorDomain->IsValid(),
            targets.active && priorDomain &&
                priorDomain->SurfaceIdentity() == targets.active->identity.surface,
            exactRuntimeIdentity, exactRealization, exactNativeOwner, exactExecutionAndComposition,
            executionReady, feedbackAuthorityAvailable);
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-RUNTIME-ACTIVATION phase=INITIAL_HELD result=UNAVAILABLE "
            "reason=INITIAL_NO_PREDECESSOR_PROOF_INCOMPLETE targetPresent={} activePresent={} "
            "retiringPresent={} realizationPresent={} nativeReady={} compositionReady={} "
            "noPredecessor={} noConflictingTransition={} exactPreparingTicket={} "
            "exactRuntimeIdentity={} exactRealization={} exactNativeOwner={} "
            "exactExecutionAndComposition={} executionReady={} feedbackAuthorityAvailable={} "
            "realizationGeometryGeneration={} ptaTargetGeneration={} candidateTargetGeneration={} "
            "nativeTargetGeneration={}",
            targets.preparing.has_value(), targets.active.has_value(), targets.retiring.has_value(),
            realization.has_value(), wayland && wayland->Target().IsReady(),
            compositionPreparation.has_value(), noPredecessorState, noConflictingTransition,
            exactPreparingTicket, exactRuntimeIdentity, exactRealization, exactNativeOwner,
            exactExecutionAndComposition, executionReady, feedbackAuthorityAvailable,
            realization ? realization->presentation.value : 0,
            targets.preparing ? targets.preparing->generation.value : 0,
            candidate->OutputPresentationTargetGeneration(),
            wayland ? wayland->Target().Identity().presentationGeneration : 0);
      }
    }
  }
  if (ReapRetainedPredecessor() ==
      VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED)
    return VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
  // The just-committed candidate is now the coherent execution runtime even if a newer desired
  // recipe arrived during its immutable transaction. Leave it ACTIVE here; the next ordinary
  // Progress() evaluates that desired state and chooses the appropriate successor path.
  return VulkanRuntimeGenerationProgress::CURRENT;
}

bool VulkanRuntimeGenerationController::IsPendingFirstPresentationAuthorityCurrent(
    const FirstPresentationAuthority& authority) const noexcept
{
  if (!m_pendingFirstPresentationAuthority || !authority.IsValid())
    return false;
  const auto& pendingAuthority = *m_pendingFirstPresentationAuthority;
  if (authority.provenance == FirstPresentationProvenance::INITIAL_NO_PREDECESSOR)
  {
    if (pendingAuthority.provenance != FirstPresentationProvenance::INITIAL_NO_PREDECESSOR ||
        pendingAuthority.feedbackProvenanceIdentity != authority.feedbackProvenanceIdentity ||
        pendingAuthority.hostTicket != authority.hostTicket ||
        pendingAuthority.candidateRuntime != authority.candidateRuntime ||
        pendingAuthority.candidateTarget.identity != authority.candidateTarget.identity ||
        pendingAuthority.candidateTarget.generation != authority.candidateTarget.generation ||
        pendingAuthority.initialRealization != authority.initialRealization ||
        pendingAuthority.initialNativeTarget != authority.initialNativeTarget ||
        pendingAuthority.initialCompositionPreparation != authority.initialCompositionPreparation ||
        !m_currentRuntime || !m_activeExecutionRecord || m_activationTransaction ||
        m_stagedSuccessor || m_currentRuntime->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
        m_currentRuntime->Generation() != authority.candidateRuntime.runtimeGeneration ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            authority.candidateTarget.generation.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() != authority.candidateTarget.identity ||
        !m_currentRuntime->RealizationKey() ||
        *m_currentRuntime->RealizationKey() != *authority.initialRealization ||
        !m_currentRuntime->WaylandTarget() ||
        !m_currentRuntime->WaylandTarget()->Target().IsReady() ||
        m_currentRuntime->WaylandTarget()->Target().Identity() != *authority.initialNativeTarget ||
        !m_currentRuntime->CompositionGraph())
      return false;
    const auto composition = m_currentRuntime->CompositionGraph()->ObserveLogicalPreparation();
    if (!composition || !composition->IsValid() ||
        *composition != *authority.initialCompositionPreparation)
      return false;
    const auto targetState = m_host.ObservePresentationTargets();
    if (targetState.active || targetState.retiring || !targetState.preparing ||
        targetState.preparing->identity != authority.candidateTarget.identity ||
        targetState.preparing->generation != authority.candidateTarget.generation ||
        targetState.preparing->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        targetState.preparing->useAdmission !=
            KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
        !m_host.IsPresentationActivationCurrent(*authority.hostTicket.presentation))
      return false;
    const auto controllerState = m_state.CurrentState();
    return (controllerState == VulkanRuntimeGenerationState::State::ACTIVE ||
            (controllerState == VulkanRuntimeGenerationState::State::QUIESCING &&
             m_state.ShutdownRequested())) &&
           m_executionAuthority->AcquireActive().Runtime() == m_currentRuntime.get();
  }
  if (authority.provenance == FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT)
  {
    const auto sameTarget = [](const KODI::VIDEO::PresentationTargetInstance& a,
                               const KODI::VIDEO::PresentationTargetInstance& b) {
      return a.identity == b.identity && a.generation == b.generation &&
             a.lifecycle == b.lifecycle && a.useAdmission == b.useAdmission;
    };
    if (pendingAuthority.provenance != FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT ||
        pendingAuthority.feedbackProvenanceIdentity != authority.feedbackProvenanceIdentity ||
        pendingAuthority.hostTicket != authority.hostTicket ||
        pendingAuthority.candidateRuntime != authority.candidateRuntime ||
        !sameTarget(pendingAuthority.candidateTarget, authority.candidateTarget) ||
        pendingAuthority.predecessorTarget.has_value() != authority.predecessorTarget.has_value() ||
        (pendingAuthority.predecessorTarget &&
         !sameTarget(*pendingAuthority.predecessorTarget, *authority.predecessorTarget)) ||
        pendingAuthority.predecessorBacking != authority.predecessorBacking ||
        pendingAuthority.preservedPredecessorBacking != authority.preservedPredecessorBacking ||
        pendingAuthority.initialRealization != authority.initialRealization ||
        pendingAuthority.initialNativeTarget != authority.initialNativeTarget ||
        pendingAuthority.initialCompositionPreparation != authority.initialCompositionPreparation ||
        !m_currentRuntime || !m_activeExecutionRecord || !m_retainedPredecessor ||
        m_activationTransaction || m_stagedSuccessor ||
        m_currentRuntime->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
        m_currentRuntime->Generation() != authority.candidateRuntime.runtimeGeneration ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            authority.candidateTarget.generation.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() != authority.candidateTarget.identity ||
        authority.preservedPredecessorBacking->predecessorRuntime !=
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                m_retainedPredecessor->OwnerInstanceIdentity(),
                m_retainedPredecessor->Generation()} ||
        m_retainedPredecessor->OutputPresentationTargetGeneration() !=
            authority.predecessorTarget->generation.value ||
        m_retainedPredecessor->OutputPresentationTargetIdentity() !=
            authority.predecessorTarget->identity ||
        !m_retainedPredecessor->OutputPolicy() ||
        m_retainedPredecessor->OutputPolicy()->encoding !=
            authority.predecessorTarget->identity.output.surfaceEncoding ||
        !m_host.IsPresentationActivationCurrent(*authority.hostTicket.presentation) ||
        !m_currentRuntime->RealizationKey() ||
        *m_currentRuntime->RealizationKey() != *authority.initialRealization ||
        !m_currentRuntime->WaylandTarget() ||
        !m_currentRuntime->WaylandTarget()->Target().IsReady() ||
        m_currentRuntime->WaylandTarget()->Target().Identity() != *authority.initialNativeTarget ||
        !m_retainedPredecessor->WaylandTarget() ||
        !m_retainedPredecessor->WaylandTarget()->Target().IsReady() ||
        m_retainedPredecessor->WaylandTarget()->Target().Identity() !=
            authority.preservedPredecessorBacking->predecessorNativeTarget ||
        !m_retainedPredecessor->WaylandTarget()->SurfaceDomain() ||
        m_retainedPredecessor->WaylandTarget()->SurfaceDomain() !=
            m_currentRuntime->WaylandTarget()->SurfaceDomain() ||
        !m_currentRuntime->CompositionGraph())
      return false;
    const auto composition = m_currentRuntime->CompositionGraph()->ObserveLogicalPreparation();
    const auto targets = m_host.ObservePresentationTargets();
    const auto controllerState = m_state.CurrentState();
    return composition && composition->IsValid() &&
           *composition == *authority.initialCompositionPreparation &&
           targets.active && sameTarget(*targets.active, *authority.predecessorTarget) &&
           targets.preparing && sameTarget(*targets.preparing, authority.candidateTarget) &&
           !targets.retiring &&
           (controllerState == VulkanRuntimeGenerationState::State::ACTIVE ||
            (controllerState == VulkanRuntimeGenerationState::State::QUIESCING &&
             m_state.ShutdownRequested())) &&
           m_executionAuthority->AcquireActive().Runtime() == m_currentRuntime.get();
  }
  if (authority.provenance == FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
  {
    const auto sameTarget = [](const KODI::VIDEO::PresentationTargetInstance& a,
                               const KODI::VIDEO::PresentationTargetInstance& b) {
      return a.identity == b.identity && a.generation == b.generation &&
             a.lifecycle == b.lifecycle && a.useAdmission == b.useAdmission;
    };
    if (pendingAuthority.provenance !=
            FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT ||
        pendingAuthority.feedbackProvenanceIdentity != authority.feedbackProvenanceIdentity ||
        pendingAuthority.hostTicket != authority.hostTicket ||
        pendingAuthority.candidateRuntime != authority.candidateRuntime ||
        !sameTarget(pendingAuthority.candidateTarget, authority.candidateTarget) ||
        pendingAuthority.predecessorTarget.has_value() != authority.predecessorTarget.has_value() ||
        (pendingAuthority.predecessorTarget &&
         !sameTarget(*pendingAuthority.predecessorTarget, *authority.predecessorTarget)) ||
        pendingAuthority.predecessorBacking != authority.predecessorBacking ||
        pendingAuthority.preservedPredecessorBacking != authority.preservedPredecessorBacking ||
        pendingAuthority.initialRealization != authority.initialRealization ||
        pendingAuthority.initialNativeTarget != authority.initialNativeTarget ||
        pendingAuthority.initialCompositionPreparation != authority.initialCompositionPreparation ||
        !m_currentRuntime || !m_activeExecutionRecord || !m_retainedPredecessor ||
        m_activationTransaction || m_stagedSuccessor || m_host.HasPendingOutputTransition() ||
        !authority.predecessorTarget || !authority.preservedPredecessorBacking ||
        m_currentRuntime->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
        m_currentRuntime->Generation() != authority.candidateRuntime.runtimeGeneration ||
        m_currentRuntime->OutputPresentationTargetGeneration() !=
            authority.candidateTarget.generation.value ||
        m_currentRuntime->OutputPresentationTargetIdentity() != authority.candidateTarget.identity ||
        m_retainedPredecessor->OutputPresentationTargetGeneration() !=
            authority.predecessorTarget->generation.value ||
        m_retainedPredecessor->OutputPresentationTargetIdentity() !=
            authority.predecessorTarget->identity ||
        authority.preservedPredecessorBacking->predecessorRuntime !=
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                m_retainedPredecessor->OwnerInstanceIdentity(),
                m_retainedPredecessor->Generation()} ||
        authority.preservedPredecessorBacking->successorRuntime != authority.candidateRuntime ||
        !m_host.IsPresentationActivationCurrent(*authority.hostTicket.presentation) ||
        !m_currentRuntime->RealizationKey() ||
        *m_currentRuntime->RealizationKey() != *authority.initialRealization ||
        !m_currentRuntime->WaylandTarget() || !m_currentRuntime->WaylandTarget()->Target().IsReady() ||
        m_currentRuntime->WaylandTarget()->Target().Identity() != *authority.initialNativeTarget ||
        !m_retainedPredecessor->WaylandTarget() ||
        !m_retainedPredecessor->WaylandTarget()->Target().IsReady() ||
        m_retainedPredecessor->WaylandTarget()->Target().Identity() !=
            authority.preservedPredecessorBacking->predecessorNativeTarget ||
        !m_retainedPredecessor->WaylandTarget()->SurfaceDomain() ||
        m_retainedPredecessor->WaylandTarget()->SurfaceDomain() !=
            m_currentRuntime->WaylandTarget()->SurfaceDomain() ||
        !m_currentRuntime->CompositionGraph())
      return false;

    const auto request = m_currentRuntime->RuntimeOutputRequestProvenance();
    const auto& transform = m_currentRuntime->OutputTransform();
    const auto& predecessorTransform = m_retainedPredecessor->OutputTransform();
    const auto& candidatePolicy = m_currentRuntime->OutputPolicy();
    const auto& predecessorPolicy = m_retainedPredecessor->OutputPolicy();
    const auto* compositionGraph = m_currentRuntime->CompositionGraph();
    const auto composition = compositionGraph->ObserveLogicalPreparation();
    const auto targets = m_host.ObservePresentationTargets();
    const auto controllerState = m_state.CurrentState();
    auto sameContractWithSuccessorDrawable = authority.predecessorTarget->identity;
    sameContractWithSuccessorDrawable.drawable = authority.candidateTarget.identity.drawable;
    return composition && composition->IsValid() && *composition ==
               *authority.initialCompositionPreparation &&
           composition->workingDomain.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
           transform.IsValid() && request && request->IsValid() &&
           request->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
           request->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
           transform.runtimeOutputRequest == request && transform.surfaceEncoding ==
               KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           transform.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
           transform.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
           transform.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
           transform.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
           !transform.videoProvenance && !transform.nativeSdrVideoPreparation &&
           transform.logicalComposition &&
           *transform.logicalComposition == VulkanLogicalCompositionContract{
               composition->executionContext, composition->extent,
               VulkanGuiWorkingTargetContract::FORMAT,
               VulkanCompositionWorkingMode::SDR_LINEAR_BT709, true, true} &&
           !transform.inputTarget.IsValid() &&
           transform.inputExecutionContext == composition->executionContext &&
           compositionGraph->WorkingDomain().IsValid() &&
           compositionGraph->WorkingDomain().mode ==
               VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
           candidatePolicy && candidatePolicy->IsValid() && predecessorPolicy &&
           predecessorPolicy->IsValid() && *candidatePolicy == *predecessorPolicy &&
           candidatePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           candidatePolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
           compositionGraph->WorkingDomain().policy ==
               KODI::VIDEO::OutputPolicyGenerationIdentity{candidatePolicy->authorityIdentity,
                                                            candidatePolicy->generation} &&
           transform.range == authority.candidateTarget.identity.output.range &&
           transform.surfaceEncoding == authority.candidateTarget.identity.output.surfaceEncoding &&
           transform.primaries == authority.candidateTarget.identity.output.primaries &&
           transform.transfer == authority.candidateTarget.identity.output.transfer &&
           transform.encoding == authority.candidateTarget.identity.output.targetEncoding &&
           predecessorTransform.IsValid() &&
           predecessorTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           predecessorTransform.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
           predecessorTransform.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
           predecessorTransform.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
           predecessorTransform.range == authority.predecessorTarget->identity.output.range &&
           !m_currentRuntime->VideoGraph() && !m_currentRuntime->IsVideoFrameExpected() &&
           !m_currentRuntime->PqOutputContract() &&
           !m_currentRuntime->OutputTransitionProvenance() &&
           sameContractWithSuccessorDrawable == authority.candidateTarget.identity &&
           targets.active && sameTarget(*targets.active, *authority.predecessorTarget) &&
           targets.preparing && sameTarget(*targets.preparing, authority.candidateTarget) &&
           !targets.retiring &&
           (controllerState == VulkanRuntimeGenerationState::State::ACTIVE ||
            (controllerState == VulkanRuntimeGenerationState::State::QUIESCING &&
             m_state.ShutdownRequested())) &&
           IsExactRetiredPredecessorProvenanceCurrent(authority) &&
           m_executionAuthority->AcquireActive().Runtime() == m_currentRuntime.get();
  }
  if (pendingAuthority.provenance != FirstPresentationProvenance::TRANSITION)
    return false;
  const auto controllerState = m_state.CurrentState();
  const bool activationStateCurrent =
      controllerState == VulkanRuntimeGenerationState::State::ACTIVE ||
      (controllerState == VulkanRuntimeGenerationState::State::QUIESCING &&
       m_state.ShutdownRequested());
  const auto& pending = *m_pendingFirstPresentationAuthority;
  const auto sameOwnerBinding = [](const KODI::VIDEO::OutputOwnerResourceBinding& left,
                                   const KODI::VIDEO::OutputOwnerResourceBinding& right) {
    return left.correlation == right.correlation && left.currentOwner == right.currentOwner &&
           left.kind == right.kind && left.requirement.state == right.requirement.state &&
           left.requirement.token == right.requirement.token &&
           left.ownerResourceGeneration == right.ownerResourceGeneration &&
           left.ownerInstanceIdentity == right.ownerInstanceIdentity &&
           left.creationOwnerInstanceIdentity == right.creationOwnerInstanceIdentity &&
           left.lifecycle == right.lifecycle;
  };
  const auto sameOwnerPromotion = [&](const auto& left, const auto& right) {
    if (left.correlation != right.correlation || left.activation != right.activation ||
        left.bindingRevision != right.bindingRevision || left.activate != right.activate ||
        left.transfer != right.transfer || left.retire != right.retire ||
        left.terminalize != right.terminalize ||
        left.successorOwnerInstanceIdentity != right.successorOwnerInstanceIdentity ||
        left.sealedBindings.size() != right.sealedBindings.size())
      return false;
    for (size_t index = 0; index < left.sealedBindings.size(); ++index)
    {
      if (left.sealedBindings[index].index != right.sealedBindings[index].index ||
          !sameOwnerBinding(left.sealedBindings[index].binding,
                            right.sealedBindings[index].binding))
        return false;
    }
    return true;
  };
  if (pending.feedbackProvenanceIdentity != authority.feedbackProvenanceIdentity ||
      pending.plan != authority.plan || pending.reservation.correlation != authority.reservation.correlation ||
      pending.reservation.coordinator != authority.reservation.coordinator ||
      !sameOwnerPromotion(pending.reservation.ownerBindings,
                          authority.reservation.ownerBindings) ||
      pending.hostTicket != authority.hostTicket || pending.candidateRuntime != authority.candidateRuntime ||
      pending.candidateTarget.identity != authority.candidateTarget.identity ||
      pending.candidateTarget.generation != authority.candidateTarget.generation ||
      pending.runtimeOutputCandidateScope != authority.runtimeOutputCandidateScope ||
      pending.videoOutputActivationAuthority != authority.videoOutputActivationAuthority ||
      pending.predecessorTarget.has_value() != authority.predecessorTarget.has_value() ||
      (pending.predecessorTarget &&
       (pending.predecessorTarget->identity != authority.predecessorTarget->identity ||
        pending.predecessorTarget->generation != authority.predecessorTarget->generation ||
        pending.predecessorTarget->useAdmission !=
            authority.predecessorTarget->useAdmission)) ||
      pending.predecessorBacking != authority.predecessorBacking ||
      pending.predecessorRetiredTarget != authority.predecessorRetiredTarget ||
      pending.preservedPredecessorBacking != authority.preservedPredecessorBacking ||
      !m_currentRuntime || !m_activeExecutionRecord ||
      !activationStateCurrent ||
      m_currentRuntime->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
      m_currentRuntime->Generation() != authority.candidateRuntime.runtimeGeneration ||
      m_currentRuntime->OutputPresentationTargetGeneration() !=
          authority.candidateTarget.generation.value ||
      m_currentRuntime->OutputPresentationTargetIdentity() != authority.candidateTarget.identity ||
      !m_host.IsPresentationActivationCurrent(*authority.hostTicket.presentation) ||
      !m_host.IsOutputActivationTransactionCurrent(authority.reservation) ||
      !IsExactRetiredPredecessorProvenanceCurrent(authority))
    return false;
  const auto active = m_executionAuthority->AcquireActive();
  return active.Runtime() == m_currentRuntime.get();
}

bool VulkanRuntimeGenerationController::IsPresentedFirstPresentationAuthorityCurrent(
    const FirstPresentationAuthority& authority) const noexcept
{
  return m_firstPresentationAuthorityClaimed && m_firstPresentationFeedbackId != 0 &&
         m_pendingFirstPresentationOutcome == FirstPresentationOutcome::PRESENTED &&
         (m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMITTED ||
          m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMISSION_UNCERTAIN) &&
         IsPendingFirstPresentationAuthorityCurrent(authority);
}

bool VulkanRuntimeGenerationController::IsExactRetiredPredecessorProvenanceCurrent(
    const FirstPresentationAuthority& authority) const noexcept
{
  const auto targets = m_host.ObservePresentationTargets();
  if (authority.provenance == FirstPresentationProvenance::INITIAL_NO_PREDECESSOR)
    return !targets.active && !targets.retiring && targets.preparing &&
           targets.preparing->identity == authority.candidateTarget.identity &&
           targets.preparing->generation == authority.candidateTarget.generation &&
           !m_retainedPredecessor && !authority.predecessorTarget &&
      authority.predecessorBacking == PredecessorBackingDisposition::NO_PREDECESSOR;
  if (authority.provenance == FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
  {
    if (!authority.IsValid() || !authority.predecessorTarget ||
        !authority.preservedPredecessorBacking || !targets.active || !targets.preparing ||
        targets.retiring || targets.active->identity != authority.predecessorTarget->identity ||
        targets.active->generation != authority.predecessorTarget->generation ||
        targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        targets.active->useAdmission != KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
        targets.preparing->identity != authority.candidateTarget.identity ||
        targets.preparing->generation != authority.candidateTarget.generation ||
        targets.preparing->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
        targets.preparing->useAdmission !=
            KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
        !m_currentRuntime || !m_activeExecutionRecord || !m_retainedPredecessor ||
        m_activationTransaction || m_stagedSuccessor || m_host.HasPendingOutputTransition() ||
        m_currentRuntime->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
        m_currentRuntime->Generation() != authority.candidateRuntime.runtimeGeneration ||
        m_retainedPredecessor->OutputPresentationTargetGeneration() !=
            authority.predecessorTarget->generation.value ||
        m_retainedPredecessor->OutputPresentationTargetIdentity() !=
            authority.predecessorTarget->identity ||
        authority.preservedPredecessorBacking->predecessorRuntime !=
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                m_retainedPredecessor->OwnerInstanceIdentity(),
                m_retainedPredecessor->Generation()} ||
        authority.preservedPredecessorBacking->successorRuntime !=
            authority.candidateRuntime ||
        !m_currentRuntime->WaylandTarget() || !m_retainedPredecessor->WaylandTarget())
      return false;

    const auto* const candidateWayland = m_currentRuntime->WaylandTarget();
    const auto* const predecessorWayland = m_retainedPredecessor->WaylandTarget();
    const auto candidateDomain = candidateWayland->SurfaceDomain();
    const auto predecessorDomain = predecessorWayland->SurfaceDomain();
    const auto candidatePolicy = m_currentRuntime->OutputPolicy();
    const auto predecessorPolicy = m_retainedPredecessor->OutputPolicy();
    auto sameOutputContractWithSuccessorDrawable = authority.predecessorTarget->identity;
    sameOutputContractWithSuccessorDrawable.drawable = authority.candidateTarget.identity.drawable;
    return m_host.IsPresentationActivationCurrent(*authority.hostTicket.presentation) &&
           m_currentRuntime->OutputPresentationTargetGeneration() ==
               authority.candidateTarget.generation.value &&
           m_currentRuntime->OutputPresentationTargetIdentity() ==
               authority.candidateTarget.identity &&
           sameOutputContractWithSuccessorDrawable == authority.candidateTarget.identity &&
           candidateWayland->Target().IsReady() && predecessorWayland->Target().IsReady() &&
           candidateWayland->Target().Identity() == *authority.initialNativeTarget &&
           predecessorWayland->Target().Identity() ==
               authority.preservedPredecessorBacking->predecessorNativeTarget &&
           candidateDomain && predecessorDomain && candidateDomain == predecessorDomain &&
           candidateDomain->IsValid() &&
           candidateDomain->SurfaceIdentity() == authority.predecessorTarget->identity.surface &&
           candidatePolicy && predecessorPolicy && candidatePolicy->IsValid() &&
           predecessorPolicy->IsValid() && *candidatePolicy == *predecessorPolicy &&
           candidatePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           candidatePolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
           m_executionAuthority->AcquireActive().Runtime() == m_currentRuntime.get();
  }
  if (!authority.predecessorTarget)
    return !targets.active && !m_retainedPredecessor &&
           authority.predecessorBacking == PredecessorBackingDisposition::NO_PREDECESSOR &&
           !authority.predecessorRetiredTarget && !authority.preservedPredecessorBacking &&
           !authority.plan.predecessorRuntimeIdentity &&
           !authority.plan.predecessorTargetUse;

  const auto& expected = *authority.predecessorTarget;
  if (!targets.active || targets.active->identity != expected.identity ||
      targets.active->generation != expected.generation ||
      targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
      targets.active->useAdmission != KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
      expected.useAdmission != KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
      !authority.plan.predecessorTargetUse ||
      *authority.plan.predecessorTargetUse !=
          KODI::VIDEO::PresentationTargetUseCorrelation{expected.generation, expected.identity} ||
      !authority.plan.predecessorRuntimeIdentity || !m_retainedPredecessor ||
      *authority.plan.predecessorRuntimeIdentity !=
          KODI::VIDEO::PhysicalActivationRuntimeIdentity{
              m_retainedPredecessor->OwnerInstanceIdentity(), m_retainedPredecessor->Generation()} ||
      m_retainedPredecessor->OutputPresentationTargetGeneration() != expected.generation.value ||
      m_retainedPredecessor->OutputPresentationTargetIdentity() != expected.identity)
    return false;

  const auto* wayland = m_retainedPredecessor->WaylandTarget();
  if (!wayland)
    return false;

  if (authority.predecessorBacking == PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED)
  {
    if (!authority.plan.destructiveActivationRequired ||
        authority.plan.expectedDisposition != KODI::VIDEO::PreviousSurfaceDisposition::DESTROYED ||
        wayland->Target().IsReady() || wayland->SurfaceDomain() ||
        !wayland->Target().Swapchain() || wayland->Target().Swapchain()->IsValid() ||
        !authority.predecessorRetiredTarget)
      return false;

    const auto& retired = *authority.predecessorRetiredTarget;
    return retired.IsValid() &&
           wayland->DestructivelyRetiredTargetIdentity() == authority.predecessorRetiredTarget &&
           retired.surface == expected.identity.surface &&
           retired.drawable == expected.identity.drawable &&
           retired.presentationGeneration == expected.generation.value;
  }

  if (authority.predecessorBacking != PredecessorBackingDisposition::PRESERVED ||
      authority.plan.destructiveActivationRequired ||
      authority.plan.expectedDisposition != KODI::VIDEO::PreviousSurfaceDisposition::PRESERVED ||
      authority.predecessorRetiredTarget || !authority.preservedPredecessorBacking ||
      !authority.preservedPredecessorBacking->IsValid() || !m_currentRuntime ||
      !m_currentRuntime->WaylandTarget())
    return false;

  const auto& evidence = *authority.preservedPredecessorBacking;
  const auto* successor = m_currentRuntime->WaylandTarget();
  const auto predecessorDomain = wayland->SurfaceDomain();
  const auto successorDomain = successor->SurfaceDomain();
  return evidence.predecessorRuntime ==
             KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                 m_retainedPredecessor->OwnerInstanceIdentity(), m_retainedPredecessor->Generation()} &&
         evidence.successorRuntime == KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                                          m_currentRuntime->OwnerInstanceIdentity(),
                                          m_currentRuntime->Generation()} &&
         wayland->Target().IsReady() && successor->Target().IsReady() && predecessorDomain &&
         successorDomain && predecessorDomain == successorDomain && predecessorDomain->IsValid() &&
         predecessorDomain->SurfaceIdentity() == evidence.sharedSurface &&
         predecessorDomain->SurfaceIdentity() == expected.identity.surface &&
         wayland->Target().Identity() == evidence.predecessorNativeTarget &&
         successor->Target().Identity() == evidence.successorNativeTarget &&
         evidence.predecessorNativeTarget.drawable == expected.identity.drawable &&
         evidence.predecessorNativeTarget.presentationGeneration == expected.generation.value &&
         evidence.successorNativeTarget.drawable == authority.candidateTarget.identity.drawable &&
         evidence.successorNativeTarget.presentationGeneration ==
             authority.candidateTarget.generation.value &&
         evidence.successorNativeTarget.swapchainGeneration !=
             evidence.predecessorNativeTarget.swapchainGeneration;
}

bool VulkanRuntimeGenerationController::RecordFirstPresentationFeedback(
    uint64_t feedbackId,
    uint64_t feedbackProvenanceIdentity,
    FirstPresentationOutcome outcome) noexcept
{
  if (!m_pendingFirstPresentationAuthority || feedbackId == 0 ||
      feedbackId != m_firstPresentationFeedbackId || feedbackProvenanceIdentity == 0 ||
      m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity !=
          feedbackProvenanceIdentity ||
      !m_firstPresentationAuthorityClaimed ||
      (m_firstPresentationAttemptState != FirstPresentationAttemptState::SUBMITTED &&
       m_firstPresentationAttemptState != FirstPresentationAttemptState::SUBMISSION_UNCERTAIN) ||
      m_pendingFirstPresentationOutcome ||
      !IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
    return false;
  m_pendingFirstPresentationOutcome = outcome;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-ACTIVATION phase=FEEDBACK feedbackProvenance={} result={} promotion=DEFERRED",
      feedbackProvenanceIdentity,
      outcome == FirstPresentationOutcome::PRESENTED ? "PRESENTED" : "DISCARDED");
  return true;
}

VulkanRuntimeGenerationProgress
VulkanRuntimeGenerationController::CommitPresentedFirstPresentation() noexcept
{
  if (!m_pendingFirstPresentationAuthority ||
      m_pendingFirstPresentationOutcome != FirstPresentationOutcome::PRESENTED ||
      m_firstPresentationPromotionConsumed || !m_firstPresentationAuthorityClaimed ||
      (m_firstPresentationAttemptState != FirstPresentationAttemptState::SUBMITTED &&
       m_firstPresentationAttemptState != FirstPresentationAttemptState::SUBMISSION_UNCERTAIN) ||
      !m_currentRuntime ||
      (m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE &&
       !(m_state.CurrentState() == VulkanRuntimeGenerationState::State::QUIESCING &&
         m_state.ShutdownRequested())) ||
      !IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "PHYSICAL_PROMOTION phase=VALIDATE result=REJECTED reason=STALE_PRESENTATION_AUTHORITY");
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  auto& authority = *m_pendingFirstPresentationAuthority;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_PROMOTION phase=VALIDATE feedbackProvenance={} request={} transition={} "
      "candidateOwner={} candidateRuntime={} candidatePta={} predecessorPta={} "
      "result=EXACT",
      authority.feedbackProvenanceIdentity, authority.plan.requestGeneration,
      authority.plan.correlation.transitionGeneration, authority.candidateRuntime.owner.value,
      authority.candidateRuntime.runtimeGeneration, authority.candidateTarget.generation.value,
      authority.predecessorTarget ? authority.predecessorTarget->generation.value : 0);

  bool committed = false;
  if (authority.provenance == FirstPresentationProvenance::INITIAL_NO_PREDECESSOR)
  {
    committed = authority.initialRealization && authority.initialNativeTarget &&
                authority.initialCompositionPreparation &&
                m_host.CommitPresentedInitialOutputActivation(
                    *m_currentRuntime, authority.hostTicket, *authority.initialRealization,
                    *authority.initialNativeTarget, *authority.initialCompositionPreparation);
  }
  else if (authority.provenance == FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT)
  {
    committed = m_retainedPredecessor && authority.predecessorTarget &&
                authority.initialRealization && authority.initialNativeTarget &&
                authority.initialCompositionPreparation && authority.preservedPredecessorBacking &&
                m_host.CommitPresentedGuiOnlySdrReplacement(
                    *m_currentRuntime, *m_retainedPredecessor, authority.hostTicket,
                    *authority.predecessorTarget, *authority.initialRealization,
                    authority.preservedPredecessorBacking->predecessorNativeTarget,
                    *authority.initialNativeTarget, *authority.initialCompositionPreparation);
  }
  else if (authority.provenance == FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
  {
    committed = m_retainedPredecessor && authority.predecessorTarget &&
                authority.initialRealization && authority.initialNativeTarget &&
                authority.initialCompositionPreparation && authority.preservedPredecessorBacking &&
                m_host.CommitPresentedGuiOnlyGeometryReplacement(
                    *m_currentRuntime, *m_retainedPredecessor, authority.hostTicket,
                    *authority.predecessorTarget, *authority.initialRealization,
                    authority.preservedPredecessorBacking->predecessorNativeTarget,
                    *authority.initialNativeTarget, *authority.initialCompositionPreparation);
  }
  else
  {
    committed = m_host.CommitPresentedOutputActivation(
        *m_currentRuntime, m_retainedPredecessor.get(), authority.reservation,
        authority.hostTicket, authority.runtimeOutputCandidateScope,
        authority.videoOutputActivationAuthority);
  }
  if (!committed)
  {
    // PRESENTED is already physical evidence. A failed exact commit is not recoverable by
    // selecting another candidate or retrying against current/latest state.
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGFATAL,
        "PHYSICAL_PROMOTION phase=COMMIT result=FAILED reason=SEALED_AUTHORITY_COMMIT_REJECTED");
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  // The predecessor may carry one exact, completed GUI content lease in its
  // quiescence certificate. Keep that content intact through candidate staging,
  // swapchain realization and native submission; only the matching consumed
  // PRESENTED transaction makes it obsolete. GPU-reader ownership was excluded
  // when the certificate was formed, and runtime retirement remains separately
  // blocked until this exact lease is released.
  if (m_retainedPredecessor && m_retainedPredecessor->LocalQuiescenceCertificate() &&
      m_retainedPredecessor->LocalQuiescenceCertificate()->retainedGuiContent &&
      !m_retainedPredecessor->ReleaseRetainedGuiContentAfterPresentedSuccessor())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGFATAL,
        "PHYSICAL_PROMOTION phase=PREDECESSOR_GUI_RELEASE result=FAILED "
        "reason=EXACT_RETAINED_CONTENT_NO_LONGER_MATCHES predecessorOwner={} "
        "predecessorRuntime={} successorOwner={} successorRuntime={}",
        m_retainedPredecessor->OwnerInstanceIdentity().value, m_retainedPredecessor->Generation(),
        m_currentRuntime->OwnerInstanceIdentity().value, m_currentRuntime->Generation());
    m_state.Fail();
    return VulkanRuntimeGenerationProgress::UNAVAILABLE;
  }

  m_firstPresentationPromotionConsumed = true;
  m_firstPresentationAttemptState = FirstPresentationAttemptState::PRESENTED;
  const auto identity = authority.feedbackProvenanceIdentity;
  const auto candidateGeneration = authority.candidateRuntime.runtimeGeneration;
  CLog::Log(LOGINFO,
            "VULKAN-GUI-PROGRESS phase=PRESENTED provenance={} candidateOwner={} "
            "candidateRuntimeGeneration={} presentationGeneration={} drawableGeneration={} "
            "next=PHYSICAL_PROMOTION",
            identity,
            authority.candidateRuntime.owner.value, candidateGeneration,
            authority.candidateTarget.generation.value,
            authority.candidateTarget.identity.drawable.value);
  m_pendingFirstPresentationAuthority.reset();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO, "PRESENTATION_ATTEMPT state=PRESENT_PENDING_TO_PRESENTED feedbackProvenance={}",
      identity);
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "FEEDBACK state=CONSUMED feedbackProvenance={}", identity);
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                            "PHYSICAL_PROMOTION phase=COMMIT result=COMPLETE feedbackProvenance={} "
                            "candidateRuntime={} feedback=CONSUMED predecessorTerminal=NO",
                            identity, candidateGeneration);
  return VulkanRuntimeGenerationProgress::CURRENT;
}

bool VulkanRuntimeGenerationController::MarkFirstPresentationSubmitted(
    uint64_t feedbackId,
    uint64_t feedbackProvenanceIdentity) noexcept
{
  if (!m_pendingFirstPresentationAuthority || feedbackId == 0 ||
      feedbackProvenanceIdentity == 0 ||
      m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity !=
          feedbackProvenanceIdentity ||
      !m_firstPresentationAuthorityClaimed ||
      (m_firstPresentationAttemptState != FirstPresentationAttemptState::READY &&
       m_firstPresentationAttemptState != FirstPresentationAttemptState::DISCARDED) ||
      !IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
    return false;
  m_firstPresentationFeedbackId = feedbackId;
  m_firstPresentationAttemptState = FirstPresentationAttemptState::SUBMITTED;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-ACTIVATION phase=PRESENT_PENDING feedbackProvenance={} promotion=DEFERRED",
      feedbackProvenanceIdentity);
  return true;
}

bool VulkanRuntimeGenerationController::MarkFirstPresentationSubmissionUncertain(
    uint64_t feedbackId,
    uint64_t feedbackProvenanceIdentity) noexcept
{
  if (!m_pendingFirstPresentationAuthority || feedbackId == 0 ||
      feedbackProvenanceIdentity == 0 ||
      m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity !=
          feedbackProvenanceIdentity ||
      !m_firstPresentationAuthorityClaimed ||
      (m_firstPresentationAttemptState != FirstPresentationAttemptState::READY &&
       m_firstPresentationAttemptState != FirstPresentationAttemptState::DISCARDED) ||
      !IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
    return false;
  m_firstPresentationFeedbackId = feedbackId;
  m_firstPresentationAttemptState = FirstPresentationAttemptState::SUBMISSION_UNCERTAIN;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "PRESENTATION_ATTEMPT state=NATIVE_OUTCOME_UNCERTAIN feedbackProvenance={} feedbackId={} "
      "physicalPromotion=DEFERRED",
      feedbackProvenanceIdentity, feedbackId);
  return true;
}

std::optional<VulkanRuntimeGenerationController::FirstPresentationAuthority>
VulkanRuntimeGenerationController::ClaimFirstPresentationAuthority(
    const FirstPresentationAuthority& authority) noexcept
{
  if (m_firstPresentationAuthorityClaimed ||
      !IsPendingFirstPresentationAuthorityCurrent(authority))
    return std::nullopt;
  m_firstPresentationAuthorityClaimed = true;
  return m_pendingFirstPresentationAuthority;
}

bool VulkanRuntimeGenerationController::RevokeUnsubmittedInitialFirstPresentation(
    const KODI::VIDEO::PresentationTargetActivationTicket& ticket) noexcept
{
  const char* rejectReason = nullptr;
  if (!ticket.IsValid())
    rejectReason = "INVALID_TICKET";
  else if (!m_pendingFirstPresentationAuthority)
    rejectReason = "NO_PENDING_AUTHORITY";
  else if (m_pendingFirstPresentationAuthority->provenance !=
           FirstPresentationProvenance::INITIAL_NO_PREDECESSOR)
    rejectReason = "NOT_INITIAL_PROVENANCE";
  else if (!m_pendingFirstPresentationAuthority->hostTicket.presentation ||
           *m_pendingFirstPresentationAuthority->hostTicket.presentation != ticket)
    rejectReason = "TICKET_MISMATCH";
  else if (m_firstPresentationFeedbackId != 0)
    rejectReason = "FEEDBACK_ALREADY_BOUND";
  else if (m_pendingFirstPresentationOutcome)
    rejectReason = "OUTCOME_ALREADY_ARRIVED";
  else if (m_firstPresentationAttemptState != FirstPresentationAttemptState::READY)
    rejectReason = "ATTEMPT_NOT_READY";
  else if (!IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
    rejectReason = "AUTHORITY_NOT_CURRENT";
  else if (!m_currentRuntime ||
           !m_currentRuntime->RevokeUnsubmittedPresentationForSupersededTarget(
               ticket.generation, ticket.identity))
    rejectReason = "RUNTIME_PRESENTATION_NOT_UNSUBMITTED";
  if (rejectReason)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-RUNTIME-ACTIVATION phase=INITIAL_SUPERSESSION result=REJECTED reason={} "
        "attemptState={} claimed={} feedbackId={} outcomePending={} pendingAuthority={}",
        rejectReason, static_cast<int>(m_firstPresentationAttemptState),
        m_firstPresentationAuthorityClaimed, m_firstPresentationFeedbackId,
        m_pendingFirstPresentationOutcome.has_value(),
        m_pendingFirstPresentationAuthority.has_value());
    return false;
  }

  const auto provenance = m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity;
  m_pendingFirstPresentationAuthority.reset();
  m_firstPresentationAttemptState = FirstPresentationAttemptState::ABANDONED;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-ACTIVATION phase=INITIAL_FIRST_PRESENT_REVOKED "
      "feedbackProvenance={} reason=EXACT_DRAWABLE_SUPERSESSION result=REVOKED",
      provenance);
  return true;
}

bool VulkanRuntimeGenerationController::RevokeUnsubmittedGeometryReplacementFirstPresentation(
    const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
    const KODI::VIDEO::PresentationTargetIdentity& successorIdentity) noexcept
{
  const char* rejectReason = nullptr;
  if (!ticket.IsValid() || !successorIdentity.IsValid())
    rejectReason = "INVALID_TICKET_OR_SUCCESSOR";
  else if (!m_pendingFirstPresentationAuthority ||
           m_pendingFirstPresentationAuthority->provenance !=
               FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
    rejectReason = "NO_GEOMETRY_AUTHORITY";
  else if (!m_pendingFirstPresentationAuthority->hostTicket.presentation ||
           *m_pendingFirstPresentationAuthority->hostTicket.presentation != ticket)
    rejectReason = "TICKET_MISMATCH";
  else if (m_firstPresentationFeedbackId != 0 || m_pendingFirstPresentationOutcome)
    rejectReason = "FEEDBACK_ALREADY_BOUND_OR_ARRIVED";
  else if (m_firstPresentationAttemptState != FirstPresentationAttemptState::READY &&
           m_firstPresentationAttemptState != FirstPresentationAttemptState::DISCARDED)
    rejectReason = "ATTEMPT_NOT_UNSUBMITTED";
  else if (!m_pendingFirstPresentationAuthority->candidateTarget.identity.IsValid())
    rejectReason = "CANDIDATE_IDENTITY_INVALID";
  else
  {
    auto expectedSuccessor = m_pendingFirstPresentationAuthority->candidateTarget.identity;
    expectedSuccessor.drawable = successorIdentity.drawable;
    if (successorIdentity.drawable ==
            m_pendingFirstPresentationAuthority->candidateTarget.identity.drawable ||
        expectedSuccessor != successorIdentity)
      rejectReason = "SUCCESSOR_IS_NOT_DRAWABLE_ONLY";
    else if (!IsPendingFirstPresentationAuthorityCurrent(*m_pendingFirstPresentationAuthority))
      rejectReason = "AUTHORITY_NOT_CURRENT";
    else if (m_discardedGeometrySuccessorRetirement)
      rejectReason = "GEOMETRY_RETIREMENT_ALREADY_PENDING";
    else if (!m_currentRuntime || !m_activeExecutionRecord ||
             m_activeExecutionRecord->Runtime() != m_currentRuntime.get() ||
             m_activeExecutionRecord->OwnerIdentity() !=
                 m_pendingFirstPresentationAuthority->candidateRuntime.owner ||
             m_activeExecutionRecord->RuntimeGeneration() !=
                 m_pendingFirstPresentationAuthority->candidateRuntime.runtimeGeneration ||
             KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                 m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()} !=
                 m_pendingFirstPresentationAuthority->candidateRuntime ||
             m_currentRuntime->OutputPresentationTargetGeneration() !=
                 m_pendingFirstPresentationAuthority->candidateTarget.generation.value ||
             m_currentRuntime->OutputPresentationTargetIdentity() !=
                 m_pendingFirstPresentationAuthority->candidateTarget.identity)
      rejectReason = "EXECUTION_SUCCESSOR_IDENTITY_MISMATCH";
    else if (!m_pendingFirstPresentationAuthority->predecessorTarget ||
             !m_pendingFirstPresentationAuthority->preservedPredecessorBacking ||
             !m_pendingFirstPresentationAuthority->preservedPredecessorBacking->IsValid() ||
             m_pendingFirstPresentationAuthority->preservedPredecessorBacking
                     ->predecessorNativeTarget.surface !=
                 m_pendingFirstPresentationAuthority->predecessorTarget->identity.surface ||
             m_pendingFirstPresentationAuthority->preservedPredecessorBacking
                     ->predecessorNativeTarget.drawable !=
                 m_pendingFirstPresentationAuthority->predecessorTarget->identity.drawable ||
             m_pendingFirstPresentationAuthority->preservedPredecessorBacking
                     ->predecessorNativeTarget.presentationGeneration !=
                 m_pendingFirstPresentationAuthority->predecessorTarget->generation.value)
      rejectReason = "PHYSICAL_PREDECESSOR_EVIDENCE_MISSING";
    else if (!m_retainedPredecessor || !m_retainedExecutionRecord ||
             m_retainedExecutionRecord->Runtime() != m_retainedPredecessor.get() ||
             m_pendingFirstPresentationAuthority->preservedPredecessorBacking->predecessorRuntime !=
                 KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                     m_retainedPredecessor->OwnerInstanceIdentity(),
                     m_retainedPredecessor->Generation()} ||
             m_retainedExecutionRecord->OwnerIdentity() != m_retainedPredecessor->OwnerInstanceIdentity() ||
             m_retainedExecutionRecord->RuntimeGeneration() != m_retainedPredecessor->Generation() ||
             m_retainedPredecessor->OutputPresentationTargetGeneration() !=
                 m_pendingFirstPresentationAuthority->predecessorTarget->generation.value ||
             m_retainedPredecessor->OutputPresentationTargetIdentity() !=
                 m_pendingFirstPresentationAuthority->predecessorTarget->identity ||
             !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor))
      rejectReason = "PHYSICAL_PREDECESSOR_NOT_RETAINED_BY_PTA";
    else if (!m_currentRuntime ||
             !m_currentRuntime->RevokeUnsubmittedPresentationForSupersededTarget(
                 ticket.generation, ticket.identity))
      rejectReason = "RUNTIME_PRESENTATION_NOT_UNSUBMITTED";
  }
  if (rejectReason)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-ACTIVATION phase=GEOMETRY_SUPERSESSION result=REJECTED reason={} "
        "attemptState={} claimed={} feedbackId={} outcomePending={} pendingAuthority={}",
        rejectReason, static_cast<int>(m_firstPresentationAttemptState),
        m_firstPresentationAuthorityClaimed, m_firstPresentationFeedbackId,
        m_pendingFirstPresentationOutcome.has_value(),
        m_pendingFirstPresentationAuthority.has_value());
    return false;
  }

  const auto provenance = m_pendingFirstPresentationAuthority->feedbackProvenanceIdentity;
  const auto& authority = *m_pendingFirstPresentationAuthority;
  m_discardedGeometrySuccessorRetirement = DiscardedGeometrySuccessorRetirement{
      authority.candidateRuntime,
      authority.candidateTarget.generation,
      authority.candidateTarget.identity,
      m_activeExecutionRecord,
      authority.preservedPredecessorBacking->predecessorRuntime,
      *authority.predecessorTarget,
      successorIdentity,
      {}, // GUI-only geometry retirement has no video-output correlation.
      false,
      std::nullopt,
      false};
  const auto oldDrawable = m_pendingFirstPresentationAuthority->candidateTarget.identity.drawable.value;
  const auto newDrawable = successorIdentity.drawable.value;
  m_pendingFirstPresentationAuthority.reset();
  m_firstPresentationAuthorityClaimed = false;
  m_firstPresentationAttemptState = FirstPresentationAttemptState::ABANDONED;
  m_firstPresentationFeedbackId = 0;
  m_pendingFirstPresentationOutcome.reset();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-ACTIVATION phase=GEOMETRY_SUPERSESSION result=REVOKED "
      "feedbackProvenance={} oldDrawable={} newDrawable={} physicalPredecessorPreserved=true",
      provenance, oldDrawable, newDrawable);
  return true;
}

bool VulkanRuntimeGenerationController::BeginUnsubmittedPqVideoGuiGeometrySupersession(
    const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
    const KODI::VIDEO::PresentationTargetIdentity& successorIdentity,
    bool exactDiscardedPresentationTerminal,
    bool releaseForFreshPreparation) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  const auto targets = m_host.ObservePresentationTargets();
  const auto* pending = m_pendingFirstPresentationAuthority
                            ? &*m_pendingFirstPresentationAuthority
                            : nullptr;
  const bool exactPqTransition = pending && pending->provenance ==
      FirstPresentationProvenance::TRANSITION && pending->videoOutputActivationAuthority &&
      pending->videoOutputActivationAuthority->IsValid() && pending->reservation.IsValid() &&
      pending->videoOutputActivationAuthority->candidatePreparation.correlation ==
          pending->reservation.correlation &&
      pending->videoOutputActivationAuthority->intent.desiredEncoding ==
          OutputEncoding::PQ_BT2020 &&
      pending->videoOutputActivationAuthority->intent.desiredMode == VideoOutputMode::HDR_PQ &&
      pending->reservation.correlation ==
          pending->videoOutputActivationAuthority->candidatePreparation.correlation;
  const bool terminalNativeSdr =
      pending && releaseForFreshPreparation &&
      pending->provenance == FirstPresentationProvenance::TRANSITION &&
      pending->videoOutputActivationAuthority &&
      pending->videoOutputActivationAuthority->IsValid() &&
      pending->reservation.IsValid() &&
      pending->videoOutputActivationAuthority->candidatePreparation.correlation ==
          pending->reservation.correlation &&
      pending->videoOutputActivationAuthority->intent.desiredEncoding ==
          OutputEncoding::SDR_BT709 &&
      pending->videoOutputActivationAuthority->intent.desiredMode == VideoOutputMode::SDR &&
      pending->predecessorBacking == PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED &&
      pending->plan.predecessorRuntimeIdentity &&
      m_host.IsTerminalVideoActivationWithdrawal(pending->reservation.correlation);

  const char* rejectReason = nullptr;
  if (!ticket.IsValid() || !ticket.expectedActive)
    rejectReason = "ACTIVATION_TICKET_INVALID";
  else if (m_state.CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
           m_state.ShutdownRequested())
    rejectReason = "GENERATION_STATE_NOT_CANCELLABLE";
  else if (!successorIdentity.IsValid())
    rejectReason = "SUCCESSOR_IDENTITY_INVALID";
  else if (!exactPqTransition && !terminalNativeSdr)
    rejectReason = "NOT_EXACT_PQ_VIDEO_GUI_TRANSITION";
  else if (pending->hostTicket.presentation != std::optional{ticket})
    rejectReason = "ACTIVATION_TICKET_MISMATCH";
  else if (m_firstPresentationAttemptState != FirstPresentationAttemptState::READY &&
           !(exactDiscardedPresentationTerminal &&
             m_firstPresentationAttemptState == FirstPresentationAttemptState::DISCARDED))
    rejectReason = "ATTEMPT_NOT_CANCELLABLE";
  else if (m_firstPresentationFeedbackId != 0 || m_pendingFirstPresentationOutcome)
    rejectReason = "FEEDBACK_ALREADY_BOUND_OR_ARRIVED";
  else if (!m_executionAuthority ||
           m_executionAuthority->AcquireActive().Runtime() != m_currentRuntime.get())
    rejectReason = "CANDIDATE_EXECUTION_AUTHORITY_MISMATCH";
  else if (m_discardedGeometrySuccessorRetirement)
    rejectReason = "GEOMETRY_RETIREMENT_ALREADY_PENDING";
  else if (!m_currentRuntime || !m_activeExecutionRecord || !m_retainedPredecessor ||
           !m_retainedExecutionRecord)
    rejectReason = "RUNTIME_OR_EXECUTION_RECORD_ABSENT";
  else if (!pending->predecessorTarget)
    rejectReason = "PHYSICAL_PREDECESSOR_TARGET_ABSENT";
  else if (terminalNativeSdr &&
           !IsExactRetiredPredecessorProvenanceCurrent(*pending))
    rejectReason = "TERMINAL_SDR_PREDECESSOR_DISPOSITION_STALE";
  else if (!terminalNativeSdr &&
           (!pending->preservedPredecessorBacking ||
            !pending->preservedPredecessorBacking->predecessorRuntime.IsValid()))
    rejectReason = "PHYSICAL_PREDECESSOR_BACKING_ABSENT";
  else if (pending->candidateTarget.generation != ticket.generation ||
           pending->candidateTarget.identity != ticket.identity)
    rejectReason = "CANDIDATE_TARGET_TICKET_MISMATCH";
  else if (!targets.active || !targets.preparing || targets.retiring)
    rejectReason = "PTA_SHAPE_NOT_ACTIVE_PREPARING";
  else if (targets.active->generation != *ticket.expectedActive ||
           targets.active->identity != pending->predecessorTarget->identity)
    rejectReason = "ACTIVE_PREDECESSOR_IDENTITY_MISMATCH";
  else if (targets.preparing->generation != ticket.generation ||
           targets.preparing->identity != ticket.identity)
    rejectReason = "PREPARING_CANDIDATE_IDENTITY_MISMATCH";
  else if (!pending->reservation.IsValid())
    rejectReason = "OUTPUT_RESERVATION_INVALID";
  else if (!m_host.IsPresentationActivationCurrent(ticket) ||
           !m_host.IsOutputActivationTransactionCurrent(pending->reservation))
    rejectReason = "CANDIDATE_ACTIVATION_RESERVATION_NOT_CURRENT";
  else if (pending->candidateRuntime != PhysicalActivationRuntimeIdentity{
               m_currentRuntime->OwnerInstanceIdentity(), m_currentRuntime->Generation()})
    rejectReason = "CANDIDATE_RUNTIME_IDENTITY_MISMATCH";
  // Cancellation is authorised by the admitted candidate, not the latest desired recipe.
  // The original preparation seal must still identify this exact target. A newer recipe
  // cannot confer execution authority or revoke the obligation to cancel the old candidate.
  else if (!m_currentRuntime->RuntimeOutputRequestProvenance() ||
           !m_currentRuntime->RuntimeOutputRequestProvenance()->IsValid() ||
           m_currentRuntime->RuntimeOutputRequestProvenance()->domain !=
               (terminalNativeSdr ? RuntimeOutputDomain::SDR : RuntimeOutputDomain::HDR) ||
           m_currentRuntime->RuntimeOutputRequestProvenance()->participants !=
               RuntimeOutputParticipants::VIDEO_GUI)
    rejectReason = "ADMITTED_RUNTIME_NOT_PQ_VIDEO_GUI";
  else if (pending->videoOutputActivationAuthority->intent.presentationTargetGeneration !=
               pending->candidateTarget.generation ||
           pending->videoOutputActivationAuthority->intent.presentationTargetIdentity !=
               pending->candidateTarget.identity)
    rejectReason = "SEALED_PQ_TARGET_MISMATCH";
  else if (m_currentRuntime->OutputTransitionProvenance() !=
           std::optional{pending->reservation.correlation})
    rejectReason = "CANDIDATE_CORRELATION_MISMATCH";
  else if (m_activeExecutionRecord->Runtime() != m_currentRuntime.get())
    rejectReason = "ACTIVE_EXECUTION_RECORD_RUNTIME_MISMATCH";
  else if (m_retainedExecutionRecord->Runtime() != m_retainedPredecessor.get() ||
           !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor))
    rejectReason = "PHYSICAL_PREDECESSOR_NOT_RETAINED";
  else if (!releaseForFreshPreparation &&
           (targets.active->identity.output != successorIdentity.output ||
            targets.active->identity.surface != successorIdentity.surface ||
            targets.active->identity.formatAlpha != successorIdentity.formatAlpha))
    rejectReason = "SUCCESSOR_CHANGES_NON_DRAWABLE_IDENTITY";
  else if (!releaseForFreshPreparation &&
           targets.active->identity.drawable == successorIdentity.drawable)
    rejectReason = "SUCCESSOR_DRAWABLE_NOT_NEW";
  else if (terminalNativeSdr
               ? !m_currentRuntime->RevokeTerminalSdrVideoPresentation(
                     pending->candidateTarget.generation, pending->candidateTarget.identity,
                     pending->videoOutputActivationAuthority->candidatePreparation.outputIdentity.target,
                     false)
               : !m_currentRuntime->CanRevokeUnsubmittedPresentationForSupersededTarget(
                     pending->candidateTarget.generation, pending->candidateTarget.identity))
    rejectReason = "CANDIDATE_HAS_SUBMISSION_OR_UNRETIRED_OUTPUT";

  if (rejectReason)
  {
    m_lastProgressFailureReason = rejectReason;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VULKAN-PQ-GEOMETRY-SUPERSESSION phase=CANCEL_PREFLIGHT result=DEFERRED "
        "reason={} attemptState={} candidateOwner={} runtimeGeneration={} ptaGeneration={} "
        "oldDrawable={} requestedDrawable={} executionLeases={} feedbackId={} "
        "pendingOutcome={} activePresent={} preparingPresent={} retiringPresent={}",
        rejectReason, static_cast<int>(m_firstPresentationAttemptState),
        pending ? pending->candidateRuntime.owner.value : 0,
        pending ? pending->candidateRuntime.runtimeGeneration : 0,
        pending ? pending->candidateTarget.generation.value : 0,
        pending ? pending->candidateTarget.identity.drawable.value : 0,
        successorIdentity.drawable.value,
        m_activeExecutionRecord ? m_activeExecutionRecord->OutstandingLeases() : 0,
        m_firstPresentationFeedbackId, m_pendingFirstPresentationOutcome.has_value(),
        targets.active.has_value(), targets.preparing.has_value(), targets.retiring.has_value());
    return false;
  }

  std::optional<KODI::VIDEO::RendererColorCapabilities> freshPlanningCapabilities;
  std::weak_ptr<VulkanRuntimeFoundation> freshPlanningFoundation;
  if (releaseForFreshPreparation && m_currentRuntime->FoundationDomain() &&
      m_currentRuntime->FoundationDomain() == m_retainedPredecessor->FoundationDomain())
  {
    const auto* graph = m_currentRuntime->VideoGraphForExecution();
    const auto valid = graph ? graph->RuntimeValidityToken() : nullptr;
    if (graph && valid && valid->load(std::memory_order_acquire))
    {
      freshPlanningCapabilities = DescribeVulkanGraphColorCapabilities(*graph);
      freshPlanningFoundation = m_currentRuntime->FoundationDomain();
    }
  }
  const auto authority = *pending->videoOutputActivationAuthority;
  const auto candidateRuntime = pending->candidateRuntime;
  const auto correlation = pending->reservation.correlation;
  if (!m_host.CancelUnsubmittedPqVideoGuiGeometryCandidate(
          *m_currentRuntime, authority, pending->reservation))
  {
    m_lastProgressFailureReason = "PQ_GEOMETRY_HOST_CANCELLATION_PENDING";
    return false;
  }
  const bool revoked = terminalNativeSdr
      ? m_currentRuntime->RevokeTerminalSdrVideoPresentation(
            pending->candidateTarget.generation, pending->candidateTarget.identity,
            authority.candidatePreparation.outputIdentity.target, true)
      : m_currentRuntime->RevokeUnsubmittedPresentationForSupersededTarget(
            pending->candidateTarget.generation, pending->candidateTarget.identity);
  if (!revoked)
  {
    m_lastProgressFailureReason = "PQ_GEOMETRY_RUNTIME_REVOCATION_FAILED_AFTER_HOST_CANCEL";
    m_state.Fail();
    return false;
  }
  if (!m_currentRuntime->BeginQuiesce())
  {
    m_lastProgressFailureReason = "PQ_GEOMETRY_RUNTIME_QUIESCE_REJECTED_AFTER_REVOCATION";
    m_state.Fail();
    return false;
  }
  const bool quiescing = releaseForFreshPreparation
      ? m_state.RequestReplacement()
      : m_state.Observe(successorIdentity.drawable.value) ==
            VulkanRuntimeGenerationState::Observation::QUIESCE_REQUIRED;
  if (!quiescing)
  {
    m_lastProgressFailureReason = "PQ_GEOMETRY_GENERATION_QUIESCE_REJECTED";
    m_state.Fail();
    return false;
  }

  const auto predecessorRuntime = terminalNativeSdr
      ? pending->plan.predecessorRuntimeIdentity.value_or(PhysicalActivationRuntimeIdentity{})
      : pending->preservedPredecessorBacking
            ? pending->preservedPredecessorBacking->predecessorRuntime
            : PhysicalActivationRuntimeIdentity{};
  if (!predecessorRuntime.IsValid())
  {
    m_lastProgressFailureReason = "PQ_GEOMETRY_PREDECESSOR_IDENTITY_ABSENT";
    m_state.Fail();
    return false;
  }
  m_discardedGeometrySuccessorRetirement = DiscardedGeometrySuccessorRetirement{
      pending->candidateRuntime,
      pending->candidateTarget.generation,
      pending->candidateTarget.identity,
      m_activeExecutionRecord,
      predecessorRuntime,
      *pending->predecessorTarget,
      successorIdentity,
      correlation,
      true,
      ticket,
      false,
      releaseForFreshPreparation,
      std::move(freshPlanningCapabilities),
      std::move(freshPlanningFoundation)};
  const auto owner = pending->candidateRuntime.owner;
  m_pendingFirstPresentationAuthority.reset();
  m_firstPresentationAuthorityClaimed = false;
  m_firstPresentationAttemptState = FirstPresentationAttemptState::ABANDONED;
  m_firstPresentationFeedbackId = 0;
  m_pendingFirstPresentationOutcome.reset();
  ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                     "ARMED_PQ_GEOMETRY_SUCCESSOR_CANCELLED");
  // Keep only the non-authorizing retirement handle captured above. The revoked record must not
  // remain visible through the controller's active-execution member while its old leases drain.
  m_activeExecutionRecord.reset();
  m_host.WakeApplicationOwnerForPqVideoGuiGeometrySupersession(candidateRuntime, correlation);
  const char* const attemptDisposition = exactDiscardedPresentationTerminal
                                             ? "DISCARDED_AND_GPU_WSI_TERMINAL"
                                             : "READY_PRE_SUBMIT";
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-PQ-GEOMETRY-SUPERSESSION phase=CANCELLED correlation={}:{} "
      "owner={} runtimeGeneration={} oldTarget={} oldDrawable={} requestedDrawable={} "
      "attemptDisposition={} nativeWsiOwnership=false",
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration, owner.value,
      candidateRuntime.runtimeGeneration,
      m_discardedGeometrySuccessorRetirement->executionTargetGeneration.value,
      m_discardedGeometrySuccessorRetirement->executionTargetIdentity.drawable.value,
      successorIdentity.drawable.value, attemptDisposition);
  return true;
}

bool VulkanRuntimeGenerationController::UpdatePendingPqVideoGuiGeometrySupersession(
    const KODI::VIDEO::PresentationTargetIdentity& successorIdentity) noexcept
{
  using namespace KODI::VIDEO;
  if (!m_discardedGeometrySuccessorRetirement ||
      !m_discardedGeometrySuccessorRetirement->videoGui ||
      m_discardedGeometrySuccessorRetirement->releaseForFreshPreparation ||
      !successorIdentity.IsValid())
    return false;
  const auto& active = m_discardedGeometrySuccessorRetirement->physicalPredecessorTarget.identity;
  if (successorIdentity.surface != active.surface || successorIdentity.output != active.output ||
      successorIdentity.formatAlpha != active.formatAlpha ||
      successorIdentity.drawable == active.drawable)
    return false;
  const auto observation = m_state.Observe(successorIdentity.drawable.value);
  if (observation == VulkanRuntimeGenerationState::Observation::REJECTED)
    return false;
  m_discardedGeometrySuccessorRetirement->initiallyRequestedSuccessor = successorIdentity;
  return true;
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
      (transaction.predecessorExecutionRecord &&
       (controller.m_activeExecutionRecord != transaction.executionRecord ||
        transaction.predecessorExecutionRecord->Runtime() !=
            controller.m_currentRuntime.get())) ||
      (transaction.correlation &&
       transaction.candidate->OutputTransitionProvenance() != transaction.correlation) ||
      (!transaction.initial &&
       (!controller.m_currentRuntime || !controller.m_currentRuntime->IsLocallyQuiescent() ||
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
    // This callback returns current authority from the existing Wayland owner;
    // it is not a cached preparation candidate and does not add a scheduler.
    const auto refreshGamescopeAuthority = [&controller, &transaction]() noexcept
        -> std::optional<VulkanGamescopePqAuthorityCandidate> {
      return controller.m_host.RefreshGamescopePqAuthorityForCommit(
          *transaction.candidate,
          transaction.initial ? nullptr : controller.m_currentRuntime.get(),
          !transaction.initial && transaction.outputPreparation.previousSurfaceDestroyed);
    };
    const auto presentation = transaction.candidate->CommitPresentation(
        transaction.initial ? nullptr : controller.m_currentRuntime.get(),
        !transaction.initial && transaction.outputPreparation.previousSurfaceDestroyed,
        refreshGamescopeAuthority);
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
  const bool drawableSuccessor =
      transaction.drawableGeneration != controller.m_state.AdmittedGeneration();
  if (!transaction.initial)
  {
    controller.m_retainedPredecessor = std::move(controller.m_currentRuntime);
    if (transaction.predecessorExecutionRecord)
      controller.m_retainedExecutionRecord =
          std::move(transaction.predecessorExecutionRecord);
    else
      controller.m_retainedExecutionRecord = std::move(controller.m_activeExecutionRecord);
  }
  controller.m_currentRuntime = std::move(transaction.candidate);
  controller.m_activeExecutionRecord = std::move(transaction.executionRecord);
  controller.m_state.CommitPublication(*transaction.runtimeTicket);
  controller.m_executionAuthority->PublishActiveAndClearCandidate(
      controller.m_activeExecutionRecord, "PHYSICAL_ACTIVATION_TRANSACTION_COMMITTED");
  if (drawableSuccessor)
  {
    CLog::Log(LOGINFO,
              "VULKAN_GEOMETRY_REREALIZE phase=SUCCESSOR_EXECUTION_CURRENT owner={} "
              "runtimeGeneration={} drawableGeneration={} runtimeState={} "
              "presentationAuthority=UNCHANGED",
              controller.m_currentRuntime->OwnerInstanceIdentity().value,
              controller.m_currentRuntime->Generation(),
              transaction.drawableGeneration,
              static_cast<int>(controller.m_currentRuntime->State()));
  }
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
  if (transaction.predecessorExecutionRecord &&
      m_activeExecutionRecord == transaction.executionRecord)
  {
    const bool predecessorCanResume =
        m_currentRuntime && transaction.predecessorExecutionRecord->Runtime() ==
                                m_currentRuntime.get() &&
        m_currentRuntime->IsActive() && m_currentRuntime->CanAcceptNewWork();
    if (predecessorCanResume &&
        m_executionAuthority->ReplaceActive(transaction.executionRecord,
                                             transaction.predecessorExecutionRecord,
                                             "ACTIVATION_CANCELLED_PREDECESSOR_RESUMED"))
      m_activeExecutionRecord = transaction.predecessorExecutionRecord;
    else
    {
      // Once predecessor admission has closed it cannot be represented as an executable
      // fallback. Revoke only the exact candidate route and fail closed.
      m_executionAuthority->ClearActive(transaction.executionRecord,
                                        "ACTIVATION_CANCELLED_PREDECESSOR_UNAVAILABLE");
      m_activeExecutionRecord.reset();
      m_state.Fail();
    }
  }
  m_executionAuthority->ClearCandidate(transaction.executionRecord,
                                       "ACTIVATION_TRANSACTION_CANCELLED");
  transaction.cancelledCandidateRetirementRequired =
      (transaction.executionRecord && transaction.executionRecord->OutstandingLeases() != 0) ||
      (transaction.candidate && !transaction.candidate->IsLocallyQuiescent());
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
  auto& runtime = *m_retainedPredecessor;
  const auto ownership = runtime.ObserveOutstandingOwnership();
  const bool requiredByPta = m_host.RuntimeRequiredByPresentationAuthority(runtime);
  const auto emitReap = [&](Progress progress, const char* result, const char* reason)
  {
    const bool candidateDescriptionTerminal =
        runtime.IsCandidateImageDescriptionRetirementTerminal();
    const bool resourcesTerminal = m_host.RetiredRuntimeResourcesTerminal(runtime);
    std::vector<uint64_t> key{
        runtime.OwnerInstanceIdentity().value,
        runtime.Generation(),
        runtime.OutputPresentationTargetGeneration(),
        runtime.OutputPresentationTargetIdentity().surface.generation,
        runtime.OutputPresentationTargetIdentity().drawable.value,
        requiredByPta,
        m_retainedExecutionRecord ? m_retainedExecutionRecord->OutstandingLeases() : 0,
        ownership.gui,
        ownership.composition,
        ownership.output,
        ownership.presentation,
        ownership.video,
        candidateDescriptionTerminal,
        runtime.IsLocallyQuiescent(), runtime.IsSharedFoundationQuiescent(),
        resourcesTerminal,
        static_cast<uint64_t>(progress)};
    for (const char* cursor = reason; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
    if (key == m_lastRetainedReapDiagnostic)
      return;
    m_lastRetainedReapDiagnostic = std::move(key);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-REAP owner={} runtimeGeneration={} ptaTarget={}/{}:{} "
        "requiredByPTA={} leases={} refs={}/{}/{}/{}/{} candidateDescriptionTerminal={} "
        "runtimeLifecycleState={} runtimeLocallyQuiescent={} foundationQuiescent={} "
        "ownerResourcesTerminal={} result={} reason={} progress={}",
        runtime.OwnerInstanceIdentity().value, runtime.Generation(),
        runtime.OutputPresentationTargetGeneration(),
        runtime.OutputPresentationTargetIdentity().surface.generation,
        runtime.OutputPresentationTargetIdentity().drawable.value, requiredByPta,
        m_retainedExecutionRecord ? m_retainedExecutionRecord->OutstandingLeases() : 0,
        ownership.gui, ownership.composition, ownership.output, ownership.presentation,
        ownership.video, candidateDescriptionTerminal, static_cast<int>(runtime.State()),
        runtime.IsLocallyQuiescent(), runtime.IsSharedFoundationQuiescent(), resourcesTerminal,
        result, reason, static_cast<int>(progress));
  };
  // Keep polling the retained predecessor's exact present release even while
  // PTA still owns it. This is polling, not an early-destruction permission.
  if (runtime.IsLocallyQuiescent() && runtime.HasOutstandingPresentationOwnership())
    static_cast<void>(runtime.ProgressQuiesce());
  // Runtime publication does not promote PresentationTargetAuthority. Keep the exact predecessor
  // bundle resolvable while its native target remains ACTIVE or RETIRING, before candidate-
  // description or output-resource retirement can release any of its physical backing.
  if (requiredByPta)
  {
    emitReap(Progress::PENDING, "RETAINED", "PRESENTATION_AUTHORITY");
    return Progress::PENDING;
  }
  // The successor-handoff certificate does not clear native WSI ownership.
  // Even without PTA ownership, retirement must await actual release.
  if (runtime.HasOutstandingPresentationOwnership())
  {
    emitReap(Progress::PENDING, "RETAINED", "NATIVE_PRESENT_RELEASE_PENDING");
    return Progress::PENDING;
  }
  if (m_retainedExecutionRecord && m_retainedExecutionRecord->OutstandingLeases() != 0)
  {
    emitReap(Progress::PENDING, "RETAINED", "EXECUTION_LEASES");
    return Progress::PENDING;
  }

  const auto progress =
      m_host.ProgressRetiredRuntimeResourcesWithStatus(runtime);
  if (progress != Progress::COMPLETE)
  {
    emitReap(progress, progress == Progress::FAILED ? "FAILED" : "RETAINED",
             "RESOURCE_RETIREMENT_PROGRESS");
    return progress;
  }
  if (!m_host.RetiredRuntimeResourcesTerminal(runtime))
  {
    emitReap(Progress::PENDING, "RETAINED", "OWNER_RESOURCES_NOT_TERMINAL");
    return Progress::PENDING;
  }
  if (!m_host.RetireSupersededRuntime(runtime))
  {
    emitReap(Progress::PENDING, "RETAINED", "RUNTIME_RETIRE_REJECTED");
    return Progress::PENDING;
  }

  emitReap(Progress::COMPLETE, "REAPED", "EXACT_RETIREMENT_COMPLETE");
  CLog::Log(LOGINFO,
            "VULKAN_GEOMETRY_REREALIZE phase=OBSOLETE_RUNTIME_TERMINAL owner={} "
            "runtimeGeneration={} ptaGeneration={} drawableGeneration={} "
            "retirement=EXACT_COMPLETE",
            runtime.OwnerInstanceIdentity().value, runtime.Generation(),
            runtime.OutputPresentationTargetGeneration(),
            runtime.OutputPresentationTargetIdentity().drawable.value);
  m_retainedExecutionRecord.reset();
  m_retainedPredecessor.reset();
  return Progress::COMPLETE;
}

bool VulkanRuntimeGenerationController::RetireActive() noexcept
{
  if (!m_currentRuntime ||
      (!m_currentRuntime->IsLocallyQuiescent() &&
       !(m_state.ShutdownRequested() && m_currentRuntime->IsFinalShutdownTerminal())) ||
      (m_activeExecutionRecord && m_activeExecutionRecord->OutstandingLeases() != 0) ||
      !m_host.Retire(*m_currentRuntime))
    return false;
  ClearActiveExecutionWithDiagnostic(m_host, m_executionAuthority, m_activeExecutionRecord,
                                     "ACTIVE_RUNTIME_RETIREMENT");
  m_host.Detach(*m_currentRuntime);
  m_currentRuntime.reset();
  m_activeExecutionRecord.reset();
  m_discardedGeometrySuccessorRetirement.reset();
  return true;
}
} // namespace KODI::RENDERING::VULKAN
