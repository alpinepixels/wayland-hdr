#include "VulkanRuntimeBundle.h"

#include "ServiceBroker.h"
#include "rendering/vulkan/wayland/VulkanGamescopePqActivation.h"
#include "VulkanFusedOutputPrimitive.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanVideoDiagnosticMode.h"
#include "VulkanVideoRenderer.h"
#include "VulkanWaylandFrameLifecycle.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "guilib/GUIWindowManager.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"

#include <cassert>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fmt/format.h>

namespace KODI::RENDERING::VULKAN
{
namespace
{
template<typename F>
struct FlightScopeExit
{
  F callback;
  ~FlightScopeExit() { callback(); }
};

template<typename F>
FlightScopeExit(F) -> FlightScopeExit<F>;

const char* RuntimeStateName(VulkanRuntimeState state) noexcept
{
  switch (state)
  {
    case VulkanRuntimeState::UNINITIALIZED: return "UNINITIALIZED";
    case VulkanRuntimeState::PREPARING: return "PREPARING";
    case VulkanRuntimeState::READY: return "READY";
    case VulkanRuntimeState::ACTIVE: return "ACTIVE";
    case VulkanRuntimeState::QUIESCING: return "QUIESCING";
    case VulkanRuntimeState::QUIESCENT: return "QUIESCENT";
    case VulkanRuntimeState::RETIRING: return "RETIRING";
    case VulkanRuntimeState::TERMINAL: return "TERMINAL";
  }
  return "UNKNOWN";
}

const char* RuntimeVideoGraphStatusName(VulkanRuntimeVideoGraphStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeVideoGraphStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeVideoGraphStatus::INVALID_INPUT: return "INVALID_INPUT";
    case VulkanRuntimeVideoGraphStatus::PRODUCER_FAILED: return "PRODUCER_FAILED";
  }
  return "UNKNOWN";
}

bool CandidateImageDescriptionIdentityMatches(
    const VulkanRuntimeBundle& runtime,
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionSnapshot& description)
{
  const auto& policy = runtime.OutputPolicy();
  const auto& realization = runtime.RealizationKey();
  const auto& identity = description.identity;
  return identity.IsValid() && policy && realization &&
         identity.runtimeCandidate == runtime.OwnerInstanceIdentity() &&
         identity.runtimeGeneration == runtime.Generation() &&
         identity.outputPolicy ==
             KODI::VIDEO::OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                         policy->generation} &&
         identity.surface == realization->surface && identity.drawable == realization->drawable;
}

// Linear SDR is a physical representation of the existing SDR policy. Its
// candidate description is independent of the logical presentation domain.
bool MatchesLinearSdrCandidateDescription(
    const VulkanRuntimeBundle& runtime,
    const VulkanOutputTransformContract& transform,
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionSnapshot& description)
{
  using namespace KODI::WINDOWING::WAYLAND;
  return transform.MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT) &&
         CandidateImageDescriptionIdentityMatches(runtime, description) &&
         description.parameters && description.parameters->IsLinearSdrDescription() &&
         description.parameters->MatchesLinearSdrReferenceWhite(transform.sdrReferenceWhiteNits) &&
         description.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
         description.preparedResourceGeneration != 0 && description.physicalCompletionCount == 0 &&
         (description.state == WaylandCandidateImageDescriptionState::PENDING ||
          description.state == WaylandCandidateImageDescriptionState::READY) &&
         description.attachmentState ==
             WaylandCandidateImageDescriptionAttachmentState::NOT_REQUESTED;
}

bool CandidateImageDescriptionRetirementIsTerminal(const VulkanRuntimeBundle& runtime)
{
  const auto& owner = runtime.CandidateImageDescription();
  if (!owner)
    return true;

  const auto description = owner->GetSnapshot();
  if (!CandidateImageDescriptionIdentityMatches(runtime, description))
    return false;

  const auto completion = owner->GetPhysicalCompletionRecord();
  if (!completion)
  {
    // NOT_REQUESTED and failed creation results have no accepted physical owner. A CREATED
    // preparation without its exact record is an ownership-accounting failure, not terminal.
    return description.createStatus !=
               KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationCreateStatus::CREATED &&
           description.preparedResourceGeneration == 0;
  }

  const auto physical = completion->GetSnapshot();
  return description.createStatus ==
             KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationCreateStatus::CREATED &&
         description.preparedResourceGeneration != 0 &&
         physical.preparedResourceGeneration == description.preparedResourceGeneration &&
         physical.complete && physical.completionCount == 1 &&
         physical.cleanupState == KODI::WINDOWING::WAYLAND::
                                     WaylandImageDescriptionPhysicalCleanupState::COMPLETE;
}

} // namespace

const char* VulkanRuntimeOutputRealizationStatusToString(
    VulkanRuntimeOutputRealizationStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeOutputRealizationStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeOutputRealizationStatus::INVALID_STATE: return "INVALID_STATE";
    case VulkanRuntimeOutputRealizationStatus::UNSUPPORTED_OUTPUT_INTENT:
      return "UNSUPPORTED_OUTPUT_INTENT";
    case VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT: return "INVALID_CONTRACT";
    case VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION:
      return "INVALID_PRESENTATION_GENERATION";
    case VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE:
      return "TARGET_PREPARATION_UNAVAILABLE";
    case VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED:
      return "WAYLAND_TARGET_FAILED";
    case VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED:
      return "OUTPUT_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PQ_GRAPH_FAILED: return "PQ_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED:
      return "PRESENTATION_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PQ_PRESENTATION_GRAPH_FAILED:
      return "PQ_PRESENTATION_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PRESENTATION_CONTRACT_UNAVAILABLE:
      return "PRESENTATION_CONTRACT_UNAVAILABLE";
  }
  return "UNKNOWN";
}

VulkanRuntimeBundle::~VulkanRuntimeBundle()
{
  // The presentation executors may retain read leases into the frame coordinator's
  // candidate-output publication. Destroy them while that publication is still alive;
  // member destruction would otherwise release the coordinator before NativeGraphSet.
  m_native.pqPresentation.reset();
  m_native.presentation.reset();
  if (m_native.video)
    m_native.video->Invalidate();
}

VulkanRuntimeCandidateImageDescriptionRetirementStatus
VulkanRuntimeBundle::ProgressCandidateImageDescriptionRetirement() noexcept
{
  using Status = VulkanRuntimeCandidateImageDescriptionRetirementStatus;
  try
  {
    const auto& owner = m_candidateImageDescription;
    if (!owner)
      return Status::NOT_REQUIRED;
    if (!CandidateImageDescriptionIdentityMatches(*this, owner->GetSnapshot()))
    {
      CLog::Log(LOGERROR, "F10-SHUTDOWN stage=DESCRIPTION_IDENTITY_MISMATCH owner={}",
                OwnerInstanceIdentity().value);
      return Status::IDENTITY_MISMATCH;
    }
    if (CandidateImageDescriptionRetirementIsTerminal(*this))
      return Status::COMPLETE;
    if (m_candidateImageDescriptionAdmissionClosed)
      return Status::OWNER_ADMISSION_CLOSED;

    const auto result = owner->MarkStale();
    const auto snapshot = owner->GetSnapshot();
    const auto completion = owner->GetPhysicalCompletionRecord();
    const auto physical = completion ? completion->GetSnapshot()
                                     : KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPhysicalCompletionSnapshot{};
    CLog::Log(LOGINFO,
              "F10-SHUTDOWN stage=DESCRIPTION_RETIRE owner={} result={} state={} attachment={} "
              "generation={} completion={} count={} cleanup={} submission={}",
              OwnerInstanceIdentity().value, static_cast<int>(result),
              static_cast<int>(snapshot.state), static_cast<int>(snapshot.attachmentState),
              snapshot.preparedResourceGeneration, physical.complete, physical.completionCount,
              static_cast<int>(physical.cleanupState), static_cast<int>(physical.ownerTaskSubmission));
    if (CandidateImageDescriptionRetirementIsTerminal(*this))
      return Status::COMPLETE;
    switch (result)
    {
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::ACCEPTED:
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::DUPLICATE:
        return Status::PENDING;
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE:
        return Status::OWNER_UNAVAILABLE;
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED:
        m_candidateImageDescriptionAdmissionClosed = true;
        return Status::OWNER_ADMISSION_CLOSED;
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::STALE:
      case KODI::WINDOWING::WAYLAND::WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK:
        return Status::RETIREMENT_FAILED;
    }
  }
  catch (...)
  {
    return Status::RETIREMENT_FAILED;
  }
  return Status::RETIREMENT_FAILED;
}

bool VulkanRuntimeBundle::IsCandidateImageDescriptionRetirementTerminal() const noexcept
{
  try
  {
    return CandidateImageDescriptionRetirementIsTerminal(*this);
  }
  catch (...)
  {
    return false;
  }
}

VulkanRuntimeCandidateImageDescriptionRetirementStatus
VulkanRuntimeBundle::ProgressFailedCandidateRetirement() noexcept
{
  using Status = VulkanRuntimeCandidateImageDescriptionRetirementStatus;

  // A runtime's latched local quiescence and its Foundation's live command-pool state are
  // separate authorities. Candidate retirement consumes the former; Foundation destruction
  // continues to require the latter.
  if (m_state != VulkanRuntimeState::RETIRING && m_state != VulkanRuntimeState::TERMINAL &&
      !IsLocallyQuiescent())
    return Status::PENDING;

  const auto ownerStatus = ProgressCandidateImageDescriptionRetirement();
  if (ownerStatus == Status::PENDING || ownerStatus == Status::OWNER_UNAVAILABLE ||
      ownerStatus == Status::OWNER_ADMISSION_CLOSED ||
      ownerStatus == Status::IDENTITY_MISMATCH || ownerStatus == Status::RETIREMENT_FAILED)
    return ownerStatus;
  if (ownerStatus != Status::NOT_REQUIRED && ownerStatus != Status::COMPLETE)
    return Status::RETIREMENT_FAILED;
  if (!IsCandidateImageDescriptionRetirementTerminal())
    return Status::RETIREMENT_FAILED;

  if (m_state == VulkanRuntimeState::TERMINAL)
    return IsFailedCandidateTerminal() ? Status::COMPLETE : Status::RETIREMENT_FAILED;

  if (m_state == VulkanRuntimeState::QUIESCENT && !BeginRetire())
    return Status::RETIREMENT_FAILED;
  if (m_state != VulkanRuntimeState::RETIRING || !FinishRetire())
    return Status::RETIREMENT_FAILED;

  return IsFailedCandidateTerminal() ? Status::COMPLETE : Status::RETIREMENT_FAILED;
}

bool VulkanRuntimeBundle::IsFailedCandidateTerminal() const noexcept
{
  return m_state == VulkanRuntimeState::TERMINAL &&
         IsCandidateImageDescriptionRetirementTerminal();
}

VIDEOPLAYER::RendererCreationContext VulkanRuntimeBundle::RendererContext() const noexcept
{
  auto* video = VideoGraphForExecution();
  if (!video)
    return {};
  return {video, video->RuntimeValidityToken(),
          m_executionAuthority.lock()};
}

void VulkanRuntimeBundle::PublishRendererContext(CRenderManager& renderManager) const noexcept
{
  renderManager.SetRendererCreationContext(RendererContext());
}

std::pair<VulkanRuntimeBundle::NativeCreateStatus, std::unique_ptr<VulkanRuntimeBundle>>
VulkanRuntimeBundle::CreateNative(NativeGraphSet graphSet)
{
  if (!graphSet.foundation || !graphSet.wayland || !graphSet.gui ||
      !graphSet.composition || (graphSet.presentation && !graphSet.output) ||
      (graphSet.pqOutput && (graphSet.output || graphSet.presentation)) ||
      (graphSet.pqPresentation &&
       (!graphSet.pqOutput || graphSet.output || graphSet.presentation)))
    return {NativeCreateStatus::INVALID_GRAPH, nullptr};
  const auto* foundation = graphSet.foundation.get();
  const auto identity = foundation->Device().ExecutionContext();
  if (graphSet.gui->ExecutionContext() != identity ||
      graphSet.composition->ExecutionContext() != identity ||
      !graphSet.wayland->SurfaceOwner() ||
      graphSet.wayland->SurfaceOwner()->ExecutionContext() != identity ||
      (graphSet.video && graphSet.video->ExecutionContext() != identity) ||
      (graphSet.output && graphSet.output->ExecutionContext() != identity) ||
      (graphSet.pqOutput && graphSet.output) ||
      (graphSet.presentation && graphSet.presentation->ExecutionContext() != identity) ||
      (graphSet.pqPresentation &&
       graphSet.pqPresentation->ExecutionContext() != identity))
  {
    return {NativeCreateStatus::IDENTITY_MISMATCH, nullptr};
  }
  auto bundle = std::unique_ptr<VulkanRuntimeBundle>(new VulkanRuntimeBundle);
  const auto ownerIdentity = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  if (!ownerIdentity)
    return {NativeCreateStatus::OWNER_IDENTITY_EXHAUSTED, nullptr};
  bundle->m_ownerInstanceIdentity = *ownerIdentity;
  // The render system's maximum texture size is the device's 2D image limit,
  // as CRenderSystemGL probes GL's. Without it the 2048 placeholder applies and
  // CTexture clamps every larger GUI texture (4K artwork, subtitle atlases).
  if (const uint32_t maxImageDimension = foundation->Device().MaxImageDimension2D();
      maxImageDimension != 0)
    bundle->m_capabilities.maxTextureSize = maxImageDimension;
  bundle->m_native = std::move(graphSet);
  const VulkanCommandOrigin commandOrigin{ownerIdentity->value, bundle->m_generation, identity,
                                          true};
  bundle->m_native.gui->SetCommandOrigin(commandOrigin);
  if (bundle->m_native.output)
    bundle->m_native.output->SetCommandOrigin(commandOrigin);
  if (bundle->m_native.pqOutput)
    bundle->m_native.pqOutput->SetCommandOrigin(commandOrigin);
  if (bundle->m_native.presentation)
    bundle->m_native.presentation->SetCommandOrigin(commandOrigin);
  if (bundle->m_native.pqPresentation)
    bundle->m_native.pqPresentation->SetCommandOrigin(commandOrigin);
  bundle->m_videoExecutionGraph.store(bundle->m_native.video.get(), std::memory_order_release);
  if (bundle->m_native.output && bundle->m_native.video)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.video, *bundle->m_native.composition,
        *bundle->m_native.output);
  else if (bundle->m_native.pqOutput && bundle->m_native.video)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.video, *bundle->m_native.composition,
        *bundle->m_native.pqOutput);
  else if (bundle->m_native.output)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition, *bundle->m_native.output);
  else if (bundle->m_native.pqOutput)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition, *bundle->m_native.pqOutput);
  else
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition);
  bundle->m_nativeReady = true;
  VulkanVideoRenderer::Register();
  bundle->m_state = bundle->m_native.output && bundle->m_native.presentation
                        ? VulkanRuntimeState::READY
                        : VulkanRuntimeState::PREPARING;
  return {NativeCreateStatus::SUCCESS, std::move(bundle)};
}

VulkanRuntimeBundle::VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept
  : m_capabilities(std::move(capabilities))
{
}

bool VulkanRuntimeBundle::MarkReady(VulkanRuntimeCapabilities capabilities) noexcept
{
  if (m_native.pqOutput ||
      (m_state != VulkanRuntimeState::UNINITIALIZED && m_state != VulkanRuntimeState::PREPARING) ||
      (m_activationPrepared && !m_outputPrepared))
    return false;
  m_capabilities = std::move(capabilities);
  m_state = VulkanRuntimeState::READY;
  return true;
}

bool VulkanRuntimeBundle::HasExactUnattachedLinearSdrDescription() const noexcept
{
  return m_candidateImageDescription &&
         MatchesLinearSdrCandidateDescription(*this, m_outputTransform,
                                              m_candidateImageDescription->GetSnapshot());
}

bool VulkanRuntimeBundle::Activate() noexcept
{
  if (m_state == VulkanRuntimeState::ACTIVE)
    return true;
  if (!PrepareActivation())
    return false;
  CommitPreparedActivation();
  return true;
}

bool VulkanRuntimeBundle::IsVideoOnlyDiagnosticActive() const noexcept
{
  return m_videoFrameExpected &&
         GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::VIDEO_ONLY;
}

bool VulkanRuntimeBundle::PrepareActivation() noexcept
{
  if (!IsPreparedForActivation() || m_activationPrepared)
    return false;
  m_activationPrepared = true;
  return true;
}

void VulkanRuntimeBundle::CommitPreparedActivation() noexcept
{
  assert(m_activationPrepared && m_state == VulkanRuntimeState::READY);
  if (!m_activationPrepared || m_state != VulkanRuntimeState::READY)
    return;
  m_activationPrepared = false;
  m_state = VulkanRuntimeState::ACTIVE;
  if (m_native.video)
    m_native.video->SetAcceptingNewWork(true);
}

void VulkanRuntimeBundle::CancelPreparedActivation() noexcept
{
  m_activationPrepared = false;
}

bool VulkanRuntimeBundle::BeginQuiesce() noexcept
{
  if (m_activationPrepared)
    return false;
  if (m_state == VulkanRuntimeState::QUIESCING || m_state == VulkanRuntimeState::QUIESCENT)
    return true;
  if (m_state != VulkanRuntimeState::ACTIVE && m_state != VulkanRuntimeState::READY &&
      !(m_state == VulkanRuntimeState::PREPARING && m_nativeReady))
    return false;
  if (m_frameCoordinator)
    static_cast<void>(m_frameCoordinator->CancelObservedFirstCandidateGuiOnlySdr());
  m_state = VulkanRuntimeState::QUIESCING;
  if (m_native.video)
    m_native.video->SetAcceptingNewWork(false);
  // Quiescence revokes unsubmitted PQ execution, including no-image retries and ordinary
  // acquires. Submitted work and exact native release ownership retain their own lifetimes.
  if (m_native.pqPresentation)
    static_cast<void>(m_native.pqPresentation->CancelPendingAcquire());
  // Release the SDR publication pin only when no native presentation transaction owns a read
  // lease.
  ReleaseCandidateFirstVideoSdrOutputPin();
  // Candidate-local graph leases and immutable command origins establish this runtime's drain.
  // Commands owned by another runtime may continue on the shared Foundation; whole-pool
  // quiescence remains required only by IsQuiescent() before destroying the Foundation itself.
  auto certificate = ObserveLocalQuiescenceCertificate();
  if (certificate &&
      (certificate->IsComplete() ||
       (m_physicalSuccessorGuiHandoffAuthorized && !m_finalShutdownGuiRetirementAuthorized &&
        certificate->IsCompleteForSuccessorHandoff())))
  {
    if (m_native.gui)
      m_native.gui->RecordOwnershipFlightEvents(m_ownerInstanceIdentity.value, m_generation,
                                               m_pendingPresentationGeneration);
    m_localQuiescenceCertificate = std::move(certificate);
    m_quiescenceReached = true;
    m_state = VulkanRuntimeState::QUIESCENT;
    ReleaseQuiescentCandidateVideoInputRetention();
  }
  return true;
}

bool VulkanRuntimeBundle::BeginQuiesceForPhysicalReplacement(
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity& predecessorRuntime,
    const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget) noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !predecessorRuntime.IsValid() ||
      predecessorRuntime.owner != m_ownerInstanceIdentity ||
      predecessorRuntime.runtimeGeneration != m_generation || !predecessorTarget.IsValid() ||
      predecessorTarget.targetGeneration.value != m_pendingPresentationGeneration ||
      predecessorTarget.targetIdentity != m_presentationTargetIdentity)
    return false;

  m_physicalSuccessorGuiHandoffAuthorized = true;
  if (BeginQuiesce())
    return true;
  m_physicalSuccessorGuiHandoffAuthorized = false;
  return false;
}

std::optional<VulkanRuntimeLocalQuiescenceCertificate>
VulkanRuntimeBundle::ObserveLocalQuiescenceCertificate() const noexcept
{
  VulkanRuntimeLocalQuiescenceCertificate certificate;
  certificate.nativeTrackingRequired = m_nativeReady;
  certificate.runtime = CommandOrigin();
  certificate.graphOwnership = ObserveOutstandingOwnership();
  // This exception is authorized only by BeginQuiesceForPhysicalReplacement(),
  // which validates the exact predecessor runtime and PTA target. It is not
  // available during ordinary quiescence or final shutdown. It preserves the
  // native present in graphOwnership for the retained-runtime retirement gate.
  if (m_state == VulkanRuntimeState::QUIESCING &&
      m_physicalSuccessorGuiHandoffAuthorized && !m_finalShutdownGuiRetirementAuthorized &&
      m_native.wayland && m_native.wayland->Target().IsReady() &&
      m_native.wayland->Target().Lifecycle() &&
      m_native.wayland->Target().Swapchain() &&
      m_native.wayland->Target().Lifecycle()->HasOnlyKnownQueuedPresentReleases() &&
      !(m_native.presentation && m_native.presentation->Coordinator().IsPending()) &&
      !(m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()))
  {
    const auto& native = m_native.wayland->Target().Identity();
    certificate.deferredNativePresentRelease =
        certificate.graphOwnership.presentation &&
        m_presentationTargetIdentity.IsValid() &&
        native.surface == m_presentationTargetIdentity.surface &&
        native.drawable == m_presentationTargetIdentity.drawable &&
        native.presentationGeneration == m_pendingPresentationGeneration &&
        native.swapchainGeneration == m_native.wayland->Target().Swapchain()->Generation();
  }
  if (m_native.gui && m_physicalSuccessorGuiHandoffAuthorized)
    certificate.retainedGuiContent = m_native.gui->ObserveRetainableCurrentContent(
        &certificate.retainedGuiQualification);
  if (m_nativeReady)
  {
    const auto* foundation = Foundation();
    if (!foundation)
      return std::nullopt;
    try
    {
      certificate.foundationCommands = foundation->ObserveShutdown();
    }
    catch (...)
    {
      return std::nullopt;
    }
  }
  return certificate;
}

bool VulkanRuntimeBundle::AuthorizeUnpresentedCandidateRetirement() noexcept
{
  if (m_state != VulkanRuntimeState::PREPARING || !m_nativeReady ||
      !m_presentationTargetIdentity.IsValid() ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()) ||
      (m_native.pqPresentation &&
       (m_native.pqPresentation->IsPending() ||
        m_native.pqPresentation->HasOutstandingOwnership())))
    return false;

  m_unpresentedCandidateRetirementAuthorized = true;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-CANDIDATE-RETIREMENT authorization=UNPRESENTED_GUI_DISCARD owner={} "
      "runtimeGeneration={} targetGeneration={} surfaceGeneration={} drawableGeneration={} "
      "presentationPending=false reason=CONTROLLER_HELD_FOR_CORRELATION",
      m_ownerInstanceIdentity.value, m_generation, m_pendingPresentationGeneration,
      m_presentationTargetIdentity.surface.generation, m_presentationTargetIdentity.drawable.value);
  return true;
}

bool VulkanRuntimeBundle::RevokeUnsubmittedPresentationForSupersededTarget(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept
{
  if (!CanRevokeUnsubmittedPresentationForSupersededTarget(generation, identity))
    return false;

  auto* wayland = m_native.wayland.get();
  auto* presentation = m_native.presentation.get();
  const VulkanWaylandPresentationTargetIdentity* nativeIdentity =
      wayland && wayland->Target().IsReady() ? &wayland->Target().Identity() : nullptr;
  const KODI::VIDEO::PhysicalActivationRuntimeIdentity runtimeIdentity{
      m_ownerInstanceIdentity, m_generation};
  const bool exactFirstCandidateOutputCanBeRetired =
      m_lastPresentedOutput && m_frameCoordinator &&
      m_frameCoordinator->CanCancelFirstCandidateGuiOnlySdrForSupersededTarget(
          runtimeIdentity, generation.value, identity, *m_lastPresentedOutput);
  const char* rejectReason =
      !generation.IsValid()                 ? "INVALID_PTA_GENERATION"
      : !identity.IsValid()                 ? "INVALID_TARGET_IDENTITY"
      : m_state != VulkanRuntimeState::ACTIVE ? "RUNTIME_NOT_ACTIVE"
      : !m_presentationTargetIdentity.IsValid() ? "RUNTIME_TARGET_IDENTITY_INVALID"
      : m_presentationTargetIdentity != identity ? "RUNTIME_TARGET_IDENTITY_MISMATCH"
      : OutputPresentationTargetGeneration() != generation.value ? "RUNTIME_TARGET_GENERATION_MISMATCH"
      : !wayland                              ? "WAYLAND_GRAPH_ABSENT"
      : !nativeIdentity                       ? "NATIVE_TARGET_NOT_READY"
      : nativeIdentity->presentationGeneration != generation.value
          ? "NATIVE_TARGET_GENERATION_MISMATCH"
      : nativeIdentity->surface != identity.surface ? "NATIVE_TARGET_SURFACE_MISMATCH"
      : nativeIdentity->drawable != identity.drawable ? "NATIVE_TARGET_DRAWABLE_MISMATCH"
      : (!presentation && !m_native.pqPresentation) ? "PRESENTATION_GRAPHS_ABSENT"
      : (presentation && presentation->Coordinator().IsPending()) ||
                (m_native.pqPresentation && m_native.pqPresentation->IsPending())
          ? "NATIVE_PRESENTATION_PENDING"
      : (wayland && wayland->HasOutstandingPresentationOwnership())
          ? "NATIVE_WSI_OWNERSHIP_OUTSTANDING"
      : (m_lastPresentedOutput && !exactFirstCandidateOutputCanBeRetired)
          ? "OUTPUT_ALREADY_PRESENTED"
      : m_unsubmittedPresentationRevoked      ? "ALREADY_REVOKED"
                                               : nullptr;
  if (rejectReason)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-PRESENTATION phase=INITIAL_SUPERSESSION_CHECK result=REJECTED "
        "reason={} runtimeOwner={} runtimeGeneration={} ptaGeneration={} runtimeState={} "
        "nativeTargetReady={} presentationPending={} outputPresented={} alreadyRevoked={}",
        rejectReason, m_ownerInstanceIdentity.value, m_generation, generation.value,
        static_cast<int>(m_state), nativeIdentity != nullptr,
        (presentation && presentation->Coordinator().IsPending()) ||
            (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()),
        m_lastPresentedOutput.has_value(), m_unsubmittedPresentationRevoked);
    return false;
  }

  // A discarded compositor callback does not release the WSI image. The guard above therefore
  // keeps this branch closed until the exact present-fence ownership has been observed. Once
  // released, retire only the candidate-scoped first-present publication that matches this
  // runtime, old drawable and exact last-presented output handle. Ordinary or otherwise
  // presented output remains protected by OUTPUT_ALREADY_PRESENTED.
  if (m_lastPresentedOutput)
  {
    const auto exactOutput = *m_lastPresentedOutput;
    if (!m_frameCoordinator ||
        !m_frameCoordinator->CancelFirstCandidateGuiOnlySdrForSupersededTarget(
            runtimeIdentity, generation.value, identity, exactOutput))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-PRESENTATION phase=INITIAL_SUPERSESSION_CHECK result=REJECTED "
          "reason=FIRST_CANDIDATE_OUTPUT_RETIREMENT_PENDING runtimeOwner={} "
          "runtimeGeneration={} ptaGeneration={} outputPoolGeneration={} outputSlot={} "
          "outputSlotGeneration={}",
          m_ownerInstanceIdentity.value, m_generation, generation.value, exactOutput.poolGeneration,
          exactOutput.slot, exactOutput.slotGeneration);
      return false;
    }
    m_lastPresentedOutput.reset();
  }

  if (m_frameCoordinator)
    static_cast<void>(m_frameCoordinator->CancelObservedFirstCandidateGuiOnlySdr());

  // A PQ first-candidate output is safe to release only while it remains in the retained
  // completed-output slot. CanRevoke... above excludes an executor, pending acquire and WSI
  // ownership. Retire this exact lease before the candidate runtime is quiesced.
  if (m_native.pqPresentation)
  {
    const auto cancellation = m_native.pqPresentation->CancelPendingAcquire();
    if (cancellation == VulkanRuntimePqPresentationGraphStatus::FAILED)
      return false;
    if (cancellation == VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE)
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-PRESENTATION phase=SUPERSEDE_CANCEL result=WAITING "
          "reason=EXACT_PRE_SUBMIT_ACQUIRE_OWNED owner={} runtimeGeneration={} "
          "ptaGeneration={} drawable={}",
          m_ownerInstanceIdentity.value, m_generation, generation.value, identity.drawable.value);
  }

  // A completed PQ image belongs to this exact candidate target. If the initial, still-
  // unsubmitted presentation is superseded by a new drawable, that image can no longer be the
  // first frame for the replacement target. Release only the publication proven to belong to
  // this runtime; a submitted WSI attempt was rejected above and remains protected.
  if (m_native.pqOutput)
  {
    const auto& publication = m_native.pqOutput->Publication().Current();
    if (publication &&
        (!publication->IsValid() || publication->candidate != m_ownerInstanceIdentity ||
         publication->runtimeGeneration != m_generation))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-RUNTIME-PRESENTATION phase=INITIAL_SUPERSESSION_CHECK result=REJECTED "
          "reason=PQ_OUTPUT_PUBLICATION_IDENTITY_MISMATCH runtimeOwner={} runtimeGeneration={}",
          m_ownerInstanceIdentity.value, m_generation);
      return false;
    }
    if (publication)
    {
      auto discarded = m_native.pqOutput->Publication().Take();
      if (!discarded ||
          discarded->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
      {
        if (discarded)
          static_cast<void>(m_native.pqOutput->Publication().Publish(std::move(*discarded)));
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-RUNTIME-PRESENTATION phase=INITIAL_SUPERSESSION_CHECK result=REJECTED "
            "reason=PQ_OUTPUT_TARGET_NOT_RETIRED runtimeOwner={} runtimeGeneration={}",
            m_ownerInstanceIdentity.value, m_generation);
        return false;
      }
    }
  }

  m_unsubmittedPresentationRevoked = true;
  // The candidate has lost the exact unsubmitted first-presentation authority. It no longer
  // carries GUI material forward as a physical successor; its own current GUI lease may drain
  // under the exact supersession retirement condition in ProgressQuiesce().
  m_physicalSuccessorGuiHandoffAuthorized = false;
  m_supersededTargetGeneration = generation;
  m_supersededTargetIdentity = identity;
  m_supersededGuiPoolGeneration = m_native.gui ? m_native.gui->Targets().PoolGeneration() : 0;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-PRESENTATION state=INITIAL_TARGET_SUPERSEDED owner={} runtime={} "
      "ptaGeneration={} drawable={} drainSubmission=SUPPRESSED",
      m_ownerInstanceIdentity.value, m_generation, generation.value, identity.drawable.value);
  return true;
}

bool VulkanRuntimeBundle::CanRevokeUnsubmittedPresentationForSupersededTarget(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept
{
  const auto* wayland = m_native.wayland.get();
  auto* presentation = m_native.presentation.get();
  const auto* nativeIdentity = wayland && wayland->Target().IsReady()
                                   ? &wayland->Target().Identity()
                                   : nullptr;
  const KODI::VIDEO::PhysicalActivationRuntimeIdentity runtimeIdentity{
      m_ownerInstanceIdentity, m_generation};
  const bool exactSdrFirstOutputCanRetire =
      m_lastPresentedOutput && m_frameCoordinator &&
      m_frameCoordinator->CanCancelFirstCandidateGuiOnlySdrForSupersededTarget(
          runtimeIdentity, generation.value, identity, *m_lastPresentedOutput);
  return generation.IsValid() && identity.IsValid() && m_state == VulkanRuntimeState::ACTIVE &&
         m_presentationTargetIdentity == identity &&
         OutputPresentationTargetGeneration() == generation.value && wayland && nativeIdentity &&
         nativeIdentity->presentationGeneration == generation.value &&
         nativeIdentity->surface == identity.surface && nativeIdentity->drawable == identity.drawable &&
         (presentation || m_native.pqPresentation) &&
         (!presentation || !presentation->Coordinator().IsPending()) &&
         (!m_native.pqPresentation ||
          m_native.pqPresentation->CanRetireUnsubmittedFirstCandidateVideoOutput()) &&
         (!wayland->HasOutstandingPresentationOwnership() ||
          (m_native.pqPresentation &&
           m_native.pqPresentation->CanRetireUnsubmittedFirstCandidateVideoOutput())) &&
         (!m_lastPresentedOutput || exactSdrFirstOutputCanRetire) &&
         !m_unsubmittedPresentationRevoked;
}

bool VulkanRuntimeBundle::ProgressDiscardedGuiGeometryPresentationRetirement(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  if (m_state != VulkanRuntimeState::ACTIVE || !generation.IsValid() || !identity.IsValid() ||
      identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      m_presentationTargetIdentity != identity ||
      OutputPresentationTargetGeneration() != generation.value ||
      !m_runtimeOutputRequestProvenance || !m_runtimeOutputRequestProvenance->IsValid() ||
      m_runtimeOutputRequestProvenance->domain != RuntimeOutputDomain::SDR ||
      m_runtimeOutputRequestProvenance->participants != RuntimeOutputParticipants::GUI_ONLY ||
      m_native.video || m_videoFrameExpected || !m_native.presentation || !m_native.wayland ||
      !m_native.wayland->Target().IsReady() || !m_frameCoordinator || !m_lastPresentedOutput ||
      m_native.wayland->Target().Identity().presentationGeneration != generation.value ||
      m_native.wayland->Target().Identity().surface != identity.surface ||
      m_native.wayland->Target().Identity().drawable != identity.drawable ||
      m_unsubmittedPresentationRevoked)
    return false;

  // Feedback terminality is not GPU or WSI terminality. A further GUI composition
  // may already be accepted on the discarded successor. Reconcile that finite work
  // without admitting another composition or submitting another native present.
  auto& presentation = m_native.presentation->Coordinator();
  if (presentation.IsPending())
    static_cast<void>(presentation.Reconcile(0));
  if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    static_cast<void>(m_frameCoordinator->ReconcileRevokedCandidate(0));
  const auto release = m_native.wayland->ProgressPresentedReleasesForQuiesce();
  return release == VulkanWaylandFrameStatus::SUCCESS &&
         !m_native.wayland->HasOutstandingPresentationOwnership() &&
         m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
         CanRevokeUnsubmittedPresentationForSupersededTarget(generation, identity);
}

bool VulkanRuntimeBundle::ProgressTerminalSdrVideoPresentationRetirement(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity,
    const VulkanOutputTargetHandle& output) noexcept
{
  using namespace KODI::VIDEO;
  if (m_state != VulkanRuntimeState::ACTIVE ||
      !generation.IsValid() || !identity.IsValid() || !output.IsValid() ||
      identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      m_presentationTargetIdentity != identity ||
      OutputPresentationTargetGeneration() != generation.value ||
      !m_native.presentation || !m_native.wayland ||
      !m_native.wayland->Target().IsReady() ||
      m_native.wayland->Target().Identity().presentationGeneration != generation.value ||
      m_native.wayland->Target().Identity().surface != identity.surface ||
      m_native.wayland->Target().Identity().drawable != identity.drawable ||
      (m_lastPresentedOutput && *m_lastPresentedOutput != output))
    return false;

  // A discarded compositor callback is neither GPU completion nor
  // native image release. Observe the existing owners independently.
  auto& presentation = m_native.presentation->Coordinator();
  if (presentation.IsPending())
    static_cast<void>(presentation.Reconcile(0));

  if (presentation.IsPending())
    return false;

  const auto release = m_native.wayland->ProgressPresentedReleasesForQuiesce();
  return release == VulkanWaylandFrameStatus::SUCCESS &&
         !m_native.wayland->HasOutstandingPresentationOwnership();
}

bool VulkanRuntimeBundle::RevokeTerminalSdrVideoPresentation(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity,
    const VulkanOutputTargetHandle& output,
    bool commit) noexcept
{
  using namespace KODI::VIDEO;
  if (m_state != VulkanRuntimeState::ACTIVE ||
      !generation.IsValid() || !identity.IsValid() || !output.IsValid() ||
      identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      m_presentationTargetIdentity != identity ||
      OutputPresentationTargetGeneration() != generation.value ||
      !m_native.output || !m_native.presentation || !m_native.wayland ||
      !m_native.wayland->Target().IsReady() ||
      m_native.wayland->Target().Identity().presentationGeneration != generation.value ||
      m_native.wayland->Target().Identity().surface != identity.surface ||
      m_native.wayland->Target().Identity().drawable != identity.drawable ||
      m_native.presentation->Coordinator().IsPending() ||
      m_native.wayland->HasOutstandingPresentationOwnership() ||
      (m_lastPresentedOutput && *m_lastPresentedOutput != output) ||
      m_unsubmittedPresentationRevoked)
    return false;

  if (!commit)
    return true;

  // Ordinary quiescence drains this exact video's publications and
  // retained input leases. Do not invoke GUI-only SDR cancellation.
  m_unsubmittedPresentationRevoked = true;
  m_physicalSuccessorGuiHandoffAuthorized = false;
  m_supersededTargetGeneration = generation;
  m_supersededTargetIdentity = identity;
  m_supersededGuiPoolGeneration =
      m_native.gui ? m_native.gui->Targets().PoolGeneration() : 0;

  ReleaseCandidateFirstVideoSdrOutputPin();
  m_lastPresentedOutput.reset();
  return true;
}

VulkanPqDiscardedPresentationRetirementStatus
VulkanRuntimeBundle::ProgressDiscardedPqPresentationForGeometrySupersession(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
    KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity retentionLease) noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !generation.IsValid() || !identity.IsValid() ||
      m_presentationTargetIdentity != identity || OutputPresentationTargetGeneration() != generation.value ||
      !m_native.wayland || !m_native.wayland->Target().IsReady() ||
      m_native.wayland->Target().Identity().presentationGeneration != generation.value ||
      m_native.wayland->Target().Identity().surface != identity.surface ||
      m_native.wayland->Target().Identity().drawable != identity.drawable ||
      !m_native.pqPresentation)
    return VulkanPqDiscardedPresentationRetirementStatus::STALE_IDENTITY;
  return m_native.pqPresentation->ProgressDiscardedFirstCandidateVideoOutputRetirement(
      output, workTicket, retentionLease);
}

VulkanRuntimeOutstandingOwnership VulkanRuntimeBundle::ObserveOutstandingOwnership() const noexcept
{
  VulkanRuntimeOutstandingOwnership ownership;
  if (!m_nativeReady)
    return ownership;
  ownership.gui = m_native.gui && m_native.gui->HasOutstandingOwnership();
  ownership.composition = m_native.composition && m_native.composition->HasOutstandingOwnership();
  ownership.output = m_native.output && m_native.output->HasOutstandingOwnership();
  ownership.output = ownership.output ||
                     (m_native.pqOutput && m_native.pqOutput->HasOutstandingOwnership());
  ownership.presentation = m_native.presentation && m_native.presentation->Coordinator().IsPending();
  ownership.presentation = ownership.presentation ||
                          (m_native.pqPresentation &&
                           m_native.pqPresentation->HasOutstandingOwnership());
  ownership.presentation = ownership.presentation ||
                          (m_native.wayland &&
                           m_native.wayland->HasOutstandingPresentationOwnership());
  ownership.video = m_native.video && m_native.video->HasOutstandingOwnership();
  return ownership;
}

std::optional<VulkanCompletionToken> VulkanRuntimeBundle::ObservePendingSdrFrameCompletion()
    const noexcept
{
  if (!IsActive() || !m_nativeReady || PqOutputContract() || !m_native.composition ||
      !m_native.output)
    return std::nullopt;

  return m_frameCoordinator ? m_frameCoordinator->ObservePendingFrameExecutionCompletion()
                            : std::nullopt;
}

std::optional<VulkanGpuCompletionDependency>
VulkanRuntimeBundle::ObservePendingExecutionCompletion() const noexcept
{
  const auto* foundation = Foundation();
  if (!IsActive() || !m_nativeReady || !foundation)
    return std::nullopt;
  // A fused output has one accepted command, not a producer/encoder chain.
  // The command pool remains the authority for the earliest runtime completion.
  return foundation->Commands().ObservePendingRuntimeCompletion(CommandOrigin());
}

void VulkanRuntimeBundle::ReconcilePendingSdrPresentation(
    VulkanSdrWaylandPresentationCoordinator& presentation,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const auto presentationResult = presentation.Reconcile(diagnosticOpportunityIdentity);
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRESENTATION status={} pendingAfter={}",
            static_cast<int>(presentationResult.result), presentation.IsPending());
  if (!presentation.IsPending() && m_native.output &&
      m_native.output->Publication().Current())
  {
    const bool retired = m_native.output->Publication().Retire();
    if (retired)
      m_lastPresentedOutput.reset();
  }
  if (!presentation.IsPending() && m_frameCoordinator)
    m_frameCoordinator->ProgressFirstCandidateSdrCancellation();
}

bool VulkanRuntimeBundle::ReconcileSubmittedPqPresentation() noexcept
{
  if (!IsActive() || !m_nativeReady || m_videoGraphDetachPending || !m_pqOutputContract ||
      !m_native.pqPresentation || !m_native.pqPresentation->IsPending())
    return false;
  ReconcilePendingPqPresentation();
  return !m_native.pqPresentation->IsPending();
}

void VulkanRuntimeBundle::ReconcilePendingPqPresentation() noexcept
{
  const auto status = m_native.pqPresentation->Reconcile();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO, "VULKAN-FRAME-DISPATCH PQ_PRESENTATION_RECONCILE status={} pendingAfter={}",
      static_cast<int>(status), m_native.pqPresentation->IsPending());
}

std::optional<VulkanCompletionToken>
VulkanRuntimeBundle::ObserveSubmittedNativePresentationCopyCompletion() const noexcept
{
  if (!IsActive() || !m_nativeReady || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL)
    return std::nullopt;

  const auto* const sdr = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;
  const auto* const pq = m_native.pqPresentation.get();
  const auto sdrCopy = sdr && m_native.output && !m_pqOutputContract
                           ? sdr->ObserveSubmittedCopyCompletion() : std::nullopt;
  const auto* const dependentCopy = pq ? pq->PendingOutputCopy() : nullptr;
  const auto* const pqToken = m_pqOutputContract && pq &&
                                     (pq->SubmittedOutput() ||
                                      (dependentCopy && dependentCopy->nativeIssueAttempted)) &&
                                     !pq->IsWaitingForPresentRelease()
                                 ? pq->PendingCopyCompletionToken() : nullptr;
  const auto pqCopy = pqToken && pqToken->IsValid() ? std::optional{*pqToken} : std::nullopt;
  if (sdrCopy.has_value() == pqCopy.has_value())
    return std::nullopt;
  const auto token = sdrCopy ? sdrCopy : pqCopy;
  return token && token->IsValid() ? token : std::nullopt;
}

std::optional<VulkanCompletionToken> VulkanRuntimeBundle::ObserveSubmittedSdrCopyForExecutionCompletion(
    const VulkanCompletionToken& completion) const noexcept
{
  if (m_pqOutputContract || !completion.IsValid() || completion.presentationGeneration != 0)
    return std::nullopt;
  const auto copy = ObserveSubmittedNativePresentationCopyCompletion();
  if (!copy || copy->presentationGeneration == 0)
    return std::nullopt;

  // The command pool records the accepted marker before the WSI executor
  // decorates its copy with the swapchain generation. Project only that
  // decoration away when matching the GPU marker; retain the exact WSI token
  // for settlement. Never displace an earlier accepted runtime command.
  auto marker = *copy;
  marker.presentationGeneration = 0;
  if (marker != completion)
    return std::nullopt;
  const auto dependency = ObservePendingExecutionCompletion();
  return dependency && dependency->Token() == completion ? copy : std::nullopt;
}

std::optional<VulkanCompletionToken> VulkanRuntimeBundle::ObserveSubmittedPqCopyForExecutionCompletion(
    const VulkanCompletionToken& completion, bool requireIsolation) const noexcept
{
  if (!m_pqOutputContract || !completion.IsValid() || completion.presentationGeneration != 0)
    return std::nullopt;
  const auto copy = ObserveSubmittedNativePresentationCopyCompletion();
  if (!copy || !copy->presentationGeneration || copy->presentationGeneration != SwapchainGeneration())
    return std::nullopt;
  auto marker = *copy;
  marker.presentationGeneration = 0;
  const auto dependency = ObservePendingExecutionCompletion();
  if (marker != completion || !dependency || dependency->Token() != completion)
    return std::nullopt;
  if (requireIsolation)
  {
    const auto commands = ObserveRuntimeCommands();
    if (commands.runtimeOutstanding != 1 || commands.sameOwnerOtherGenerationOutstanding ||
        commands.unknownOutstanding || commands.otherRuntimeOutstanding)
      return std::nullopt;
  }
  return copy;
}

bool VulkanRuntimeBundle::CanDeferSubmittedSdrCopyCompletion(
    const VulkanCompletionToken& completion) const noexcept
{
  if (m_pqOutputContract || !m_videoFrameExpected || !HasPresentedVideoFrame() ||
      !PresentedVideoWorkTicket() || !m_frameCoordinator ||
      m_frameCoordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_frameCoordinator->HasQueuedVideoGuiTransaction() ||
      m_frameCoordinator->ObservePendingFrameExecutionCompletion() ||
      !HasCurrentOwnerVideoComposition())
    return false;

  return ObserveSubmittedSdrCopyForExecutionCompletion(completion).has_value();
}

std::optional<VulkanCompletionToken>
VulkanRuntimeBundle::ObserveSubmittedSdrCopyForDeferredSettlement() const noexcept
{
  const auto dependency = ObservePendingExecutionCompletion();
  if (!dependency || !CanDeferSubmittedSdrCopyCompletion(dependency->Token()))
    return std::nullopt;
  return ObserveSubmittedSdrCopyForExecutionCompletion(dependency->Token());
}

std::optional<VulkanCompletionToken>
VulkanRuntimeBundle::ObserveCompletedSubmittedSdrCopyForDeferredSettlement() const noexcept
{
  const auto copy = ObserveSubmittedSdrCopyForDeferredSettlement();
  const auto* const foundation = Foundation();
  const auto* const authority = foundation ? foundation->CompletionIfPresent() : nullptr;
  return copy && authority && authority->Poll(*copy) == VulkanCompletionPollStatus::COMPLETE
             ? copy : std::nullopt;
}

std::optional<VulkanCompletionToken> VulkanRuntimeBundle::ObserveOwnerPendingSdrOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  if (!IsActive() || !m_nativeReady || !m_videoFrameExpected || !m_native.video ||
      m_videoGraphDetachPending || m_unsubmittedPresentationRevoked || m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      !ticket.IsValid() || ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
      ticket.runtimeGeneration != m_generation ||
      ticket.presentationTargetGeneration != OutputPresentationTargetGeneration() ||
      ticket.presentationTargetIdentity != OutputPresentationTargetIdentity() ||
      !HasPresentedVideoFrameExact(ticket.source, ticket) || !m_frameCoordinator ||
      m_frameCoordinator->HasPendingVideoGraphAttachment() ||
      m_frameCoordinator->HasQueuedVideoGuiTransaction() || !m_native.output ||
      m_native.output->Publication().Current() || !m_native.presentation ||
      m_native.presentation->Coordinator().IsPending())
    return std::nullopt;
  const auto output = m_frameCoordinator->ObservePendingSdrOutputForTicket(ticket);
  const auto dependency = m_frameCoordinator->ObservePendingFusedExecutionDependency(ticket);
  if (!output || !dependency || dependency->Token() != *output ||
      !m_frameCoordinator->OwnsPendingFrameExecutionCompletion(*output))
    return std::nullopt;
  const auto commands = ObserveRuntimeCommands();
  if (commands.runtimeOutstanding == 0 ||
      commands.runtimeOutstanding > VulkanRuntimeFrameCoordinator::MAX_PENDING_FUSED_TRANSACTIONS ||
      commands.sameOwnerOtherGenerationOutstanding ||
      commands.unknownOutstanding || commands.otherRuntimeOutstanding)
    return std::nullopt;
  return output;
}

std::optional<VulkanCompletionToken> VulkanRuntimeBundle::ObserveOwnerPendingPqOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto rejected = [&](unsigned index, const char* reason) {
    static thread_local uint64_t counts[6]{};
    const auto count = ++counts[index];
    if ((count & (count - 1)) == 0)
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
          "G2-PENDING-RUNTIME reason={} count={} ticket={} exactFrame={} pqPublication={} graphPending={} acquirePending={} releasePending={} activePermit={} readyOutput={}",
          reason, count, ticket.identity.value, HasPresentedVideoFrameExact(ticket.source, ticket),
          m_native.pqOutput && m_native.pqOutput->Publication().Current().has_value(),
          m_native.pqPresentation && m_native.pqPresentation->IsPending(),
          m_native.pqPresentation && m_native.pqPresentation->HasPendingAcquire(),
          m_native.pqPresentation && m_native.pqPresentation->IsWaitingForPresentRelease(),
          m_native.pqPresentation && static_cast<bool>(m_native.pqPresentation->ActivePermit()),
          m_native.pqPresentation && static_cast<bool>(m_native.pqPresentation->ReadyOutput()));
    return std::optional<VulkanCompletionToken>{};
  };
  if (!IsActive() || !m_nativeReady || !m_videoFrameExpected || !m_native.video ||
      m_videoGraphDetachPending || m_unsubmittedPresentationRevoked || !m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      !ticket.IsValid() || ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
      ticket.runtimeGeneration != m_generation ||
      ticket.presentationTargetGeneration != OutputPresentationTargetGeneration() ||
      ticket.presentationTargetIdentity != OutputPresentationTargetIdentity() ||
      !HasPresentedVideoFrameExact(ticket.source, ticket) || !m_frameCoordinator ||
      !m_native.pqOutput || m_native.pqOutput->Publication().Current() ||
      !m_native.pqPresentation || m_native.pqPresentation->IsPending() ||
      m_native.pqPresentation->HasPendingAcquire() ||
      m_native.pqPresentation->IsWaitingForPresentRelease() ||
      m_native.pqPresentation->ActivePermit() || m_native.pqPresentation->ReadyOutput())
    return rejected(0, "runtime_or_graph_gate");
  const auto output = m_frameCoordinator->ObservePendingPqOutputForTicket(ticket);
  const auto dependency = m_frameCoordinator->ObservePendingFusedExecutionDependency(ticket);
  if (!output)
    return rejected(1, "exact_output_absent");
  if (!dependency)
    return rejected(3, "execution_dependency_absent");
  if (dependency->Token() != *output)
    return rejected(4, "execution_marker_mismatch");
  if (!m_frameCoordinator->OwnsPendingFrameExecutionCompletion(*output))
    return rejected(5, "execution_ownership_absent");

  // The ordinary fused transaction has one accepted GPU command. A separate
  // preparation or copy obligation must not be hidden by prospective release.
  const auto commands = ObserveRuntimeCommands();
  if (commands.runtimeOutstanding == 0 ||
      commands.runtimeOutstanding > VulkanRuntimeFrameCoordinator::MAX_PENDING_FUSED_TRANSACTIONS ||
      commands.sameOwnerOtherGenerationOutstanding ||
      commands.unknownOutstanding || commands.otherRuntimeOutstanding)
    return rejected(2, "command_ownership");
  return output;
}

std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
VulkanRuntimeBundle::ReserveOwnerPendingPqPresentationIdentity(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  const auto completion = ObserveOwnerPendingPqOutput(ticket);
  if (!completion || !m_frameCoordinator || !m_native.pqPresentation ||
      !m_native.pqPresentation->SupportsPendingOutputAcquire())
    return std::nullopt;
  const auto binding = m_frameCoordinator->ObservePendingVideoOutputRead(ticket);
  if (!binding || !binding->pq || binding->producer.Token() != *completion ||
      binding->outputTransformGeneration != m_outputTransformGeneration ||
      binding->realizationGeneration != m_realizationGeneration)
    return std::nullopt;
  return m_frameCoordinator->ReservePendingPqPresentationIdentity(*binding);
}

bool VulkanRuntimeBundle::ReconcileCompletedNativePresentationCopy(
    const VulkanCompletionToken& completion) noexcept
{
  // Only the same independently observable submitted copy may settle here.
  // A deferred acquire, cancelled request or contained issue is not a copy.
  if (!completion.IsValid() ||
      ObserveSubmittedNativePresentationCopyCompletion() != std::optional{completion})
    return false;
  const auto* const foundation = Foundation();
  const auto* const authority = foundation ? foundation->CompletionIfPresent() : nullptr;
  if (!authority || authority->Poll(completion) != VulkanCompletionPollStatus::COMPLETE)
    return false;

  // Copy settlement does not grant fresh presentation authority or WSI release.
  if (!m_pqOutputContract)
    ReconcilePendingSdrPresentation(m_native.presentation->Coordinator(), 0);
  else
    ReconcilePendingPqPresentation();
  return true;
}

bool VulkanRuntimeBundle::CanReconcileOwnerFramePresentation() const noexcept
{
  // The two output encodings own different presentation graphs. Do not require
  // the SDR graph for PQ, or mistake a native acquire/release obligation for
  // permission to advance ordinary frame execution.
  if (m_pqOutputContract)
    return m_native.pqPresentation && !m_native.presentation &&
           !m_native.pqPresentation->IsPending() &&
           !m_native.pqPresentation->IsWaitingForPresentRelease() &&
           !m_native.pqPresentation->HasSubmittedPresentationWork();
  return m_native.presentation && !m_native.pqPresentation &&
         !m_native.presentation->Coordinator().IsPending();
}

std::optional<VulkanRuntimeFrameCoordinatorStatus>
VulkanRuntimeBundle::ReconcileCompletedFrameExecution(
    const VulkanCompletionToken& completion, uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!IsActive() || !m_nativeReady || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked || !m_frameCoordinator ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL)
    return std::nullopt;

  const auto* foundation = Foundation();
  const auto* authority = foundation ? foundation->CompletionIfPresent() : nullptr;
  if (!m_frameCoordinator->OwnsPendingFrameExecutionCompletion(completion) || !authority ||
      authority->Poll(completion) != VulkanCompletionPollStatus::COMPLETE)
    return std::nullopt;

  // Reconcile the existing coordinator transaction only. In particular, a later GUI
  // or video demand does not authorize Advance or ProgressAccepted here.
  return m_frameCoordinator->Reconcile(diagnosticOpportunityIdentity);
}

std::optional<VulkanRuntimeFrameCoordinatorStatus>
VulkanRuntimeBundle::ReconcileCompletedSdrVideoForOwnerWait(
    const VulkanCompletionToken& completion,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!IsActive() || !m_nativeReady || !m_videoFrameExpected || !m_native.video ||
      m_videoGraphDetachPending || m_unsubmittedPresentationRevoked || m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      !m_frameCoordinator || !m_frameCoordinator->CanReconcileAcceptedSdrVideo(m_generation))
    return std::nullopt;

  return ReconcileCompletedFrameExecution(completion, diagnosticOpportunityIdentity);
}

VulkanOwnerFrameProgress VulkanRuntimeBundle::ProgressCompletedFrameForOwner(
    const VulkanCompletionToken& completion,
    std::optional<::VideoPictureIdentity> requiredSource) noexcept
{
  if (requiredSource && PresentedVideoSourceIdentity() != requiredSource)
    return VulkanOwnerFrameProgress::REJECTED;

  // Reconciliation of the one accepted fused transaction never admits downstream
  // rendering or grants an additional wait or native presentation authority.
  return ReconcileCompletedFrameExecution(completion)
             ? VulkanOwnerFrameProgress::RECONCILIATION_ATTEMPTED
             : VulkanOwnerFrameProgress::REJECTED;
}

bool VulkanRuntimeBundle::ReleaseRetainedGuiContentAfterPresentedSuccessor() noexcept
{
  if (m_state != VulkanRuntimeState::QUIESCENT || !m_localQuiescenceCertificate ||
      !m_localQuiescenceCertificate->retainedGuiContent || !m_native.gui)
    return false;

  const auto identity = *m_localQuiescenceCertificate->retainedGuiContent;
  const auto status = m_native.gui->ReleaseRetainedCurrentContent(identity);
  const bool released = status == VulkanGuiTargetPoolStatus::ACQUIRED &&
                        !m_native.gui->HasOutstandingOwnership();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      released ? LOGINFO : LOGERROR,
      "VULKAN-GUI-PHYSICAL-HANDOFF result={} owner={} runtimeGeneration={} "
      "poolGeneration={} slot={} slotGeneration={} targetGeneration={} "
      "contentGeneration={} imageGeneration={} consumerLease={} poolStatus={} "
      "reason=EXACT_SUCCESSOR_PRESENTED",
      released ? "RELEASED" : "REJECTED", m_ownerInstanceIdentity.value, m_generation,
      identity.content.target.poolGeneration, identity.content.target.slot,
      identity.content.target.slotGeneration, identity.content.target.targetGeneration,
      identity.content.contentGeneration, identity.content.imageGeneration,
      identity.consumerLeaseIdentity, static_cast<int>(status));
  return released;
}

std::vector<uint64_t> VulkanRuntimeBundle::ShutdownProgressSnapshot() const
{
  std::vector<uint64_t> snapshot;
  const auto add = [&snapshot](uint64_t value) { snapshot.emplace_back(value); };
  add(static_cast<uint64_t>(m_state));
  add(m_generation);
  const auto ownership = ObserveOutstandingOwnership();
  add(ownership.gui);
  add(ownership.composition);
  add(ownership.output);
  add(ownership.presentation);
  add(ownership.video);

  if (const auto* foundation = Foundation())
  {
    add(1);
    const auto commands = foundation->ObserveShutdown();
    add(static_cast<uint64_t>(commands.status));
    add(commands.obligations.size());
    for (const auto& obligation : commands.obligations)
    {
      add(obligation.slot);
      add(obligation.instance.value);
      add(static_cast<uint64_t>(obligation.state));
      add(static_cast<uint64_t>(obligation.action));
      add(static_cast<uint64_t>(obligation.failure.phase));
      add(static_cast<uint64_t>(obligation.failure.completionStatus));
      add(obligation.completion.timelineValue);
    }
  }
  else
    add(0);

  if (m_native.gui)
    add(static_cast<uint64_t>(m_native.gui->Frame().State()));
  if (m_native.video)
  {
    add(m_native.video->HasPendingSubmission());
    add(m_native.video->ProducerTransactionMayBeActive());
  }
  if (m_frameCoordinator)
    add(static_cast<uint64_t>(m_frameCoordinator->State()));
  if (m_native.composition)
  {
    // Preserve the existing fingerprint values for absent split-stage ownership.
    add(static_cast<uint64_t>(-1));
    add(false);
    add(0);
    add(false);
    add(m_native.composition->Publication().Current().has_value());
  }
  if (m_native.output)
  {
    add(static_cast<uint64_t>(m_native.output->NormalExecutorState()));
    add(m_native.output->HasNormalOutputLease());
    add(m_native.output->Publication().Current().has_value());
  }
  if (m_native.pqOutput)
  {
    add(static_cast<uint64_t>(m_native.pqOutput->NormalExecutorState()));
    add(m_native.pqOutput->HasNormalOutputLease());
    add(m_native.pqOutput->Publication().Current().has_value());
  }
  if (m_native.presentation)
    add(m_native.presentation->Coordinator().IsPending());
  if (m_native.pqPresentation)
  {
    add(m_native.pqPresentation->IsPending());
    add(m_native.pqPresentation->HasOutstandingOwnership());
  }
  if (m_native.wayland)
  {
    const auto& target = m_native.wayland->Target();
    add(target.IsReady());
    if (const auto* swapchain = target.Swapchain())
    {
      add(swapchain->Generation());
      add(swapchain->ImageCount());
    }
    if (const auto* lifecycle = target.Lifecycle())
    {
      const auto* swapchain = target.Swapchain();
      if (swapchain)
      {
        for (uint32_t index = 0; index < swapchain->ImageCount(); ++index)
          add(static_cast<uint64_t>(lifecycle->State(index)));
      }
    }
  }
  if (m_candidateImageDescription)
  {
    const auto description = m_candidateImageDescription->GetSnapshot();
    add(static_cast<uint64_t>(description.state));
    if (const auto completion = m_candidateImageDescription->GetPhysicalCompletionRecord())
    {
      const auto completionSnapshot = completion->GetSnapshot();
      add(completionSnapshot.retirementRequested);
      add(completionSnapshot.complete);
      add(completionSnapshot.completionCount);
    }
  }
  return snapshot;
}

void VulkanRuntimeBundle::ReleaseQuiescentCandidateVideoInputRetention() noexcept
{
  if (m_state != VulkanRuntimeState::QUIESCENT ||
      !m_localQuiescenceCertificate ||
      !m_localQuiescenceCertificate->IsComplete() ||
      (!m_unsubmittedPresentationRevoked &&
       !m_unpresentedCandidateRetirementAuthorized))
    return;

  bool released{};
  const auto releaseFromFrame =
      [&](std::optional<VulkanRuntimeFrameInput::VideoFrame>& frame)
  {
    if (frame &&
        frame->ReleaseCandidateInputRetentionForTerminalRuntime(
            m_ownerInstanceIdentity.value, m_generation,
            m_pendingPresentationGeneration, m_presentationTargetIdentity))
      released = true;
  };

  releaseFromFrame(m_candidateFirstVideoFrame);
  releaseFromFrame(m_presentedVideoFrame);

  if (m_frameCoordinator &&
      m_frameCoordinator->ReleaseTerminalCandidateVideoInputRetention(
          m_ownerInstanceIdentity.value, m_generation,
          m_pendingPresentationGeneration, m_presentationTargetIdentity))
    released = true;

  if (released)
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-CANDIDATE-INPUT-RETENTION result=RELEASED reason=TERMINAL_CANCEL "
        "owner={} runtimeGeneration={} targetGeneration={} drawable={}",
        m_ownerInstanceIdentity.value, m_generation, m_pendingPresentationGeneration,
        m_presentationTargetIdentity.drawable.value);
}

bool VulkanRuntimeBundle::ProgressQuiesce() noexcept
{
  if (m_state == VulkanRuntimeState::QUIESCENT)
  {
    // The successor may already execute, but the retained predecessor still
    // owns this present until its exact native release fence is acknowledged.
    if (m_native.wayland && m_native.wayland->Target().IsReady())
      static_cast<void>(m_native.wayland->ProgressPresentedReleasesForQuiesce());
    ReleaseQuiescentCandidateVideoInputRetention();
    return IsLocallyQuiescent();
  }
  if (m_state != VulkanRuntimeState::QUIESCING)
    return false;

  // The PQ mailbox is a single-consumer publication: anything taken by native presentation
  // already has a separate lease. Retire its exact unpresented output before reconciling a
  // pending fused transaction, even when an independent native acquire/release is outstanding.
  if (m_native.pqOutput)
    static_cast<void>(m_native.pqOutput->RetireUnpresentedCompletedOutputForQuiesce());

  ProgressNativeFrame(NativeFrameProgressMode::DRAIN);

  // Final shutdown can begin after RenderManager has revoked queued VIDEO_GUI work but before
  // the ordinary video-graph detach retry observes its GPU completion. Revisit that exact
  // transaction here as well: the detach helper reconciles accepted work, then releases only
  // its completed target/read leases after completion. A pending or contained operation remains
  // owned for a later quiescence pass.
  if (m_frameCoordinator)
    static_cast<void>(m_frameCoordinator->ProgressQueuedVideoGuiPreparationForDetach());

  if (m_native.wayland && m_native.wayland->Target().IsReady() &&
      (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()) &&
      (!m_native.pqPresentation || !m_native.pqPresentation->IsPending()) &&
      (!m_frameCoordinator || !m_frameCoordinator->HasDirectJoinedPreparation()))
  {
    auto& target = m_native.wayland->Target();
    static_cast<void>(target.Lifecycle()->RetireUnissuedDirectPreparation(*target.Swapchain()));
  }

  // A pending SDR presentation keeps its own publication read lease. Keep the transaction pin
  // until that consumer has completed or been cancelled; afterward the candidate is terminal
  // and the pin must not hold output-pool retirement open.
  if (!m_native.presentation || !m_native.presentation->Coordinator().IsPending())
  {
    ReleaseCandidateFirstVideoSdrOutputPin();
    // DRAIN can publish a completed SDR output during coordinator reconciliation,
    // after the earlier publication retirement check. No new native presentation
    // is admitted here. Retire the publication through its exact lease contract,
    // which refuses retirement while readers or GPU ownership remain.
    if (m_native.output && m_native.output->Publication().Current() &&
        m_native.output->Publication().Retire())
      m_lastPresentedOutput.reset();
  }
  if (m_native.pqPresentation)
    static_cast<void>(m_native.pqPresentation->RetireUnsubmittedFirstCandidateVideoOutput());

  const auto coordinatorState =
      m_frameCoordinator ? m_frameCoordinator->State()
                         : VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  const bool failedCoordinatorDrained =
      m_frameCoordinator &&
      (coordinatorState == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED ||
       coordinatorState == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED);
  // After all *accepted* GPU and native consumers are terminal, an unpresented
  // current GUI content lease is no longer usable on final shutdown. It otherwise
  // keeps the GUI graph non-quiescent and drives the controller into terminal
  // device-idle fallback despite every submitted command having completed.
  // Never perform this for ordinary drawable or physical-successor quiescence.
  const bool supersededUnsubmittedGuiRetirement =
      m_unsubmittedPresentationRevoked && !m_physicalSuccessorGuiHandoffAuthorized;
  if ((m_finalShutdownGuiRetirementAuthorized || supersededUnsubmittedGuiRetirement) &&
      !m_physicalSuccessorGuiHandoffAuthorized &&
      m_native.gui && m_frameCoordinator && Foundation() &&
      Foundation()->Commands().IsQuiescent() &&
      (coordinatorState == VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
       failedCoordinatorDrained))
  {
    const auto ownership = ObserveOutstandingOwnership();
    if (ownership.gui && !ownership.composition && !ownership.output &&
        !ownership.presentation && !ownership.video)
    {
      auto lease = m_native.gui->Frame().TakeCompletedLease();
      if (!lease)
        lease = m_native.gui->Targets().AcquireCurrentContentLease();
      if (lease && lease->IsValid())
      {
        const auto release = m_native.gui->Targets().ReleaseUnconsumed(*lease);
        if (release != VulkanGuiTargetPoolStatus::ACQUIRED)
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGWARNING,
              "VULKAN-GUI-RETIREMENT result=WAITING reason=LEASE_RELEASE_REJECTED "
              "owner={} runtimeGeneration={} status={}",
              m_ownerInstanceIdentity.value, m_generation, static_cast<int>(release));
      }
    }
  }
  if (m_native.wayland && m_native.wayland->Target().IsReady())
    static_cast<void>(m_native.wayland->ProgressPresentedReleasesForQuiesce());
  // Reconciliation may have published another exact completed output during DRAIN.
  // Its independent mailbox lease can retire without waiting for the presentation graph.
  if (m_state == VulkanRuntimeState::QUIESCING && m_native.pqOutput)
  {
    const bool retired = m_native.pqOutput->RetireUnpresentedCompletedOutputForQuiesce();
    if (retired)
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                "VULKAN-CANDIDATE-OUTPUT-QUIESCE owner={} runtimeGeneration={} "
                                "retiredUnpresentedCompletedOutput=true publicationCurrent=false "
                                "presentationOwnership={}",
                                m_ownerInstanceIdentity.value, m_generation,
                                m_native.pqPresentation &&
                                    m_native.pqPresentation->HasOutstandingOwnership());
  }
  auto certificate = ObserveLocalQuiescenceCertificate();
  if (!certificate)
  {
    const std::vector<uint64_t> diagnostic{m_ownerInstanceIdentity.value, m_generation, 1};
    if (diagnostic != m_lastQuiescenceProgressDiagnostic)
    {
      m_lastQuiescenceProgressDiagnostic = diagnostic;
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGWARNING,
          "VULKAN-RUNTIME-QUIESCE result=WAITING reason=FOUNDATION_OBSERVATION_UNAVAILABLE "
          "owner={} runtimeGeneration={}",
          m_ownerInstanceIdentity.value, m_generation);
    }
    return false;
  }

  if (!certificate->IsComplete() &&
      !(m_physicalSuccessorGuiHandoffAuthorized && !m_finalShutdownGuiRetirementAuthorized &&
        certificate->IsCompleteForSuccessorHandoff()))
  {
    const auto& graph = certificate->graphOwnership;
    const auto& commands = certificate->foundationCommands;
    std::size_t sameOwnerCommands = 0;
    std::size_t unknownCommands = 0;
    std::size_t unqualifiedForeignCommands = 0;
    std::size_t qualifiedForeignCommands = 0;
    const VulkanCommandShutdownObligation* firstBlockingCommand = nullptr;
    for (const auto& command : commands.obligations)
    {
      const auto& origin = command.origin;
      if (!origin.IsValid())
        ++unknownCommands;
      else if (origin.ownerIdentity == m_ownerInstanceIdentity.value)
        ++sameOwnerCommands;
      else if (!origin.runtimeLocalDependenciesQualified ||
               origin.executionContext != certificate->runtime.executionContext)
        ++unqualifiedForeignCommands;
      else
        ++qualifiedForeignCommands;

      if (!firstBlockingCommand &&
          (!origin.IsValid() || origin.ownerIdentity == m_ownerInstanceIdentity.value ||
           !origin.runtimeLocalDependenciesQualified ||
           origin.executionContext != certificate->runtime.executionContext))
        firstBlockingCommand = &command;
    }

    const char* reason = graph.gui            ? "GUI_GRAPH_OWNERSHIP"
                         : graph.composition ? "COMPOSITION_GRAPH_OWNERSHIP"
                         : graph.output      ? "OUTPUT_GRAPH_OWNERSHIP"
                         : graph.presentation ? "PRESENTATION_GRAPH_OWNERSHIP"
                         : graph.video        ? "VIDEO_GRAPH_OWNERSHIP"
                         : !commands.commandPoolAvailable ? "COMMAND_POOL_UNAVAILABLE"
                         : commands.status == VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE
                             ? "COMMAND_TERMINAL_FAILURE"
                         : unknownCommands ? "COMMAND_ORIGIN_UNKNOWN"
                         : sameOwnerCommands ? "RUNTIME_COMMAND_OUTSTANDING"
                         : unqualifiedForeignCommands ? "FOREIGN_COMMAND_DEPENDENCY_UNPROVEN"
                                                       : "QUIESCENCE_CERTIFICATE_INCOMPLETE";

    std::vector<uint64_t> diagnostic{
        m_ownerInstanceIdentity.value,
        m_generation,
        graph.gui,
        graph.composition,
        graph.output,
        graph.presentation,
        graph.video,
        static_cast<uint64_t>(commands.status),
        commands.commandPoolAvailable,
        commands.obligations.size(),
        sameOwnerCommands,
        unknownCommands,
        unqualifiedForeignCommands,
        qualifiedForeignCommands,
    };
    if (certificate->retainedGuiContent)
    {
      const auto& retained = *certificate->retainedGuiContent;
      diagnostic.insert(diagnostic.end(),
                        {1, retained.content.target.poolGeneration,
                         retained.content.target.slot,
                         retained.content.target.slotGeneration,
                         retained.content.contentGeneration,
                         retained.content.imageGeneration,
                         retained.consumerLeaseIdentity});
    }
    else
      diagnostic.push_back(0);
    const auto& retainedQualification = certificate->retainedGuiQualification;
    diagnostic.insert(diagnostic.end(),
                      {retainedQualification.evaluatedMask,
                       retainedQualification.passedMask,
                       retainedQualification.poolGeneration,
                       retainedQualification.slot,
                       retainedQualification.slotGeneration,
                       retainedQualification.targetGeneration,
                       retainedQualification.contentGeneration,
                       retainedQualification.imageGeneration,
                       retainedQualification.consumerLeaseIdentity,
                       retainedQualification.consumerCount,
                       retainedQualification.outstandingSlotCount});
    if (m_native.gui)
      m_native.gui->AppendOwnershipDiagnosticKey(diagnostic);
    if (firstBlockingCommand)
    {
      diagnostic.insert(diagnostic.end(),
                        {firstBlockingCommand->slot,
                         firstBlockingCommand->instance.value,
                         static_cast<uint64_t>(firstBlockingCommand->state),
                         static_cast<uint64_t>(firstBlockingCommand->action),
                         firstBlockingCommand->origin.ownerIdentity,
                         firstBlockingCommand->origin.runtimeGeneration,
                         firstBlockingCommand->origin.runtimeLocalDependenciesQualified,
                         firstBlockingCommand->completion.timelineValue,
                         static_cast<uint64_t>(firstBlockingCommand->failure.phase),
                         static_cast<uint64_t>(firstBlockingCommand->failure.submission)});
    }
    if (diagnostic != m_lastQuiescenceProgressDiagnostic)
    {
      m_lastQuiescenceProgressDiagnostic = diagnostic;
      auto* gui = m_native.gui.get();
      auto* composition = m_native.composition.get();
      auto* output = m_native.output.get();
      auto* pqOutput = m_native.pqOutput.get();
      auto* presentation = m_native.presentation.get();
      auto* pqPresentation = m_native.pqPresentation.get();
      if (gui)
      {
        gui->RecordOwnershipFlightEvents(m_ownerInstanceIdentity.value, m_generation,
                                         m_pendingPresentationGeneration);
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
            static_cast<uint16_t>(certificate->retainedGuiContent.has_value()), 255,
            {m_ownerInstanceIdentity.value, m_generation, m_pendingPresentationGeneration,
             retainedQualification.evaluatedMask, retainedQualification.passedMask,
             retainedQualification.poolGeneration, retainedQualification.slot,
             retainedQualification.slotGeneration, retainedQualification.targetGeneration,
             retainedQualification.contentGeneration, retainedQualification.consumerLeaseIdentity,
             (retainedQualification.consumerCount << 32) |
                 (retainedQualification.outstandingSlotCount & 0xffffffff)});
      }
      if (pqPresentation && pqPresentation->HasOutstandingOwnership())
        pqPresentation->RecordShutdownOwnership(m_ownerInstanceIdentity.value, m_generation);
      // Preparation is physical encoded-output work, not a composition intermediate.
      // Report the actual lane even when only output ownership blocks quiescence.
      const auto* fusedPreparation = pqOutput ? pqOutput->FusedPreparationExecutor()
                                             : (output ? &output->FusedPreparationExecutor()
                                                       : nullptr);
      if (fusedPreparation &&
          (fusedPreparation->State() != VulkanFusedOutputExecutorStatus::IDLE ||
           fusedPreparation->HasOutputLease() || fusedPreparation->HasCompletedResult()))
      {
        const auto& handle = fusedPreparation->OutputHandle();
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGINFO,
            "VULKAN-RUNTIME-QUIESCE-FUSED-PREPARATION owner={} runtimeGeneration={} pq={} "
            "state={} outputLease={} completed={} guiLease={} videoLease={} "
            "completion={} recording={} targetPool={} targetSlot={} targetSlotGeneration={} "
            "targetGeneration={} imageGeneration={}",
            m_ownerInstanceIdentity.value, m_generation, pqOutput != nullptr,
            static_cast<int>(fusedPreparation->State()), fusedPreparation->HasOutputLease(),
            fusedPreparation->HasCompletedResult(), fusedPreparation->HasGuiLease(),
            fusedPreparation->HasVideoLease(), fusedPreparation->PendingCompletionValue(),
            fusedPreparation->CommandRecordingIdentity(),
            handle.poolGeneration, handle.IsValid() ? static_cast<int64_t>(handle.slot) : -1,
            handle.slotGeneration, handle.targetGeneration, handle.imageGeneration);
      }
      // Historical split-stage fields below remain absent; logical ownership stays observable.
      if (graph.composition && composition)
      {
        const auto* coordinator = m_frameCoordinator.get();
        const auto* prepared = coordinator ? coordinator->PreparedVideoGuiOutput() : nullptr;
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGINFO,
            "VULKAN-RUNTIME-QUIESCE-COMPOSITION owner={} runtimeGeneration={} slots=[] "
            "executorState={} executorLease={} executorCompleted={} coordinatorState={} "
            "pendingTarget={} pendingTargetSlot={} pendingSdrSubmitted={} inputMode={} "
            "lastAcceptedMode={} retainedComposition={} retainedSlot={} retainedLease={} "
            "preparedTransaction={} preparedOutput={} preparedSlot={}",
            m_ownerInstanceIdentity.value, m_generation,
            -1,
            false, false,
            coordinator ? static_cast<int>(coordinator->State()) : -1, false,
            -1, false, // retired physical intermediate and split encoding
            coordinator ? static_cast<int>(coordinator->InputCompositionModeForDiagnostics()) : -1,
            coordinator ? static_cast<int>(coordinator->LastAcceptedCompositionMode()) : -1,
            false, -1, false, // retired physical intermediate publication
            coordinator && coordinator->HasQueuedVideoGuiTransaction(), prepared != nullptr,
            prepared ? static_cast<int64_t>(prepared->view.handle.slot) : -1);
      }
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGINFO,
          "VULKAN-RUNTIME-QUIESCE result=WAITING reason={} owner={} runtimeGeneration={} "
          "graphOwnership={}/{}/{}/{}/{} foundationStatus={} commandPoolAvailable={} "
          "commands={} sameOwner={} unknownOrigin={} foreignUnqualified={} foreignQualified={} "
          "firstCommandSlot={} firstCommandInstance={} firstCommandState={} firstCommandAction={} "
          "firstCommandOwner={} firstCommandGeneration={} firstCommandLocalDependencies={} "
          "firstCompletion={} guiState={} retainedGuiContent={} retainedGuiPool={} "
          "retainedGuiSlot={} retainedGuiSlotGeneration={} retainedGuiContentGeneration={} "
          "retainedGuiImageGeneration={} retainedGuiLease={} "
          "compositionState={} compositionLease={} "
          "compositionCompletion={} compositionPublication={} outputState={} outputLease={} "
          "outputPublication={} pqState={} pqPublication={} presentationPending={} "
          "pqPresentationOwnership={}",
          reason, m_ownerInstanceIdentity.value, m_generation, graph.gui, graph.composition,
          graph.output, graph.presentation, graph.video, static_cast<int>(commands.status),
          commands.commandPoolAvailable, commands.obligations.size(), sameOwnerCommands,
          unknownCommands, unqualifiedForeignCommands, qualifiedForeignCommands,
          firstBlockingCommand ? firstBlockingCommand->slot : UINT64_MAX,
          firstBlockingCommand ? firstBlockingCommand->instance.value : 0,
          firstBlockingCommand ? static_cast<int>(firstBlockingCommand->state) : -1,
          firstBlockingCommand ? static_cast<int>(firstBlockingCommand->action) : -1,
          firstBlockingCommand ? firstBlockingCommand->origin.ownerIdentity : 0,
          firstBlockingCommand ? firstBlockingCommand->origin.runtimeGeneration : 0,
          firstBlockingCommand ? firstBlockingCommand->origin.runtimeLocalDependenciesQualified
                               : false,
          firstBlockingCommand ? firstBlockingCommand->completion.timelineValue : 0,
          gui ? static_cast<int>(gui->Frame().State()) : -1,
          certificate->retainedGuiContent.has_value(),
          certificate->retainedGuiContent
              ? certificate->retainedGuiContent->content.target.poolGeneration
              : 0,
          certificate->retainedGuiContent ? certificate->retainedGuiContent->content.target.slot
                                          : 0,
          certificate->retainedGuiContent
              ? certificate->retainedGuiContent->content.target.slotGeneration
              : 0,
          certificate->retainedGuiContent
              ? certificate->retainedGuiContent->content.contentGeneration
              : 0,
          certificate->retainedGuiContent ? certificate->retainedGuiContent->content.imageGeneration
                                          : 0,
          certificate->retainedGuiContent ? certificate->retainedGuiContent->consumerLeaseIdentity
                                          : 0,
          -1,
          false,
          0,
          composition && composition->Publication().Current().has_value(),
          -1, // retired split SDR executor state
          false, // retired split SDR executor lease
          output && output->Publication().Current().has_value(),
          pqOutput ? static_cast<int>(pqOutput->NormalExecutorState()) : -1,
          pqOutput && pqOutput->Publication().Current().has_value(),
          presentation && presentation->Coordinator().IsPending(),
          pqPresentation && pqPresentation->HasOutstandingOwnership());
    }
    return false;
  }
  m_lastQuiescenceProgressDiagnostic.clear();
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGINFO,
      "VULKAN-RUNTIME-QUIESCE result=COMPLETE owner={} runtimeGeneration={} "
      "graphOwnership={}/{}/{}/{}/{} retainedGuiContent={} retainedGuiPool={} "
      "retainedGuiSlot={} retainedGuiSlotGeneration={} retainedGuiContentGeneration={} "
      "retainedGuiImageGeneration={} retainedGuiLease={} foundationCommands={}",
      m_ownerInstanceIdentity.value, m_generation, certificate->graphOwnership.gui,
      certificate->graphOwnership.composition, certificate->graphOwnership.output,
      certificate->graphOwnership.presentation, certificate->graphOwnership.video,
      certificate->retainedGuiContent.has_value(),
      certificate->retainedGuiContent
          ? certificate->retainedGuiContent->content.target.poolGeneration
          : 0,
      certificate->retainedGuiContent ? certificate->retainedGuiContent->content.target.slot : 0,
      certificate->retainedGuiContent
          ? certificate->retainedGuiContent->content.target.slotGeneration
          : 0,
      certificate->retainedGuiContent ? certificate->retainedGuiContent->content.contentGeneration
                                      : 0,
      certificate->retainedGuiContent ? certificate->retainedGuiContent->content.imageGeneration
                                      : 0,
      certificate->retainedGuiContent ? certificate->retainedGuiContent->consumerLeaseIdentity : 0,
      certificate->foundationCommands.obligations.size());
  if (m_native.gui)
    m_native.gui->RecordOwnershipFlightEvents(m_ownerInstanceIdentity.value, m_generation,
                                             m_pendingPresentationGeneration);
  m_localQuiescenceCertificate = std::move(certificate);
  m_quiescenceReached = true;
  m_state = VulkanRuntimeState::QUIESCENT;
  ReleaseQuiescentCandidateVideoInputRetention();
  return true;
}

VulkanWaylandPresentReleaseStatus
VulkanRuntimeBundle::WaitForFinalShutdownPresentationRelease() noexcept
{
  if (!m_native.wayland || !m_native.wayland->HasOutstandingPresentationOwnership())
    return VulkanWaylandPresentReleaseStatus::RELEASED;
  if (m_state != VulkanRuntimeState::QUIESCING && m_state != VulkanRuntimeState::QUIESCENT &&
      m_state != VulkanRuntimeState::RETIRING)
    return VulkanWaylandPresentReleaseStatus::QUERY_FAILED;

  const auto waited = m_native.wayland->WaitForPresentedReleasesForFinalShutdown();
  if (waited != VulkanWaylandPresentReleaseStatus::RELEASED)
    return waited;

  // A successful wait is only the exact WSI release witness. Let the lifecycle owner consume
  // that witness and commit PRESENT_RELEASED; it does not imply GPU completion or FREE reuse.
  const auto consumed = m_native.wayland->ProgressPresentedReleasesForQuiesce();
  if (consumed == VulkanWaylandFrameStatus::SUCCESS)
    return VulkanWaylandPresentReleaseStatus::RELEASED;
  if (consumed == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
    return VulkanWaylandPresentReleaseStatus::PENDING;
  if (consumed == VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED)
    return VulkanWaylandPresentReleaseStatus::UNSUPPORTED;
  return VulkanWaylandPresentReleaseStatus::QUERY_FAILED;
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::RealizeOutput(
    const OutputRealizationInput& input) noexcept
{
  if (input.intent.transfer == KODI::VIDEO::OutputColorTransfer::PQ)
  {
    VulkanRuntimeOutputRealizationResult result;
    result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_CONTRACT_UNAVAILABLE;
    return result;
  }
  auto result = PrepareOutput(input);
  if (!result.Succeeded())
    return result;
  return CommitPresentation(nullptr);
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::PrepareOutput(
    const OutputRealizationInput& input) noexcept
{
  VulkanRuntimeOutputRealizationResult result;
  auto* foundation = Foundation();
  if (!m_nativeReady || m_native.output || m_native.pqOutput || !foundation || !m_native.wayland ||
      !m_native.composition || m_state != VulkanRuntimeState::PREPARING)
    return result;
  if (!input.intent.IsValid())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (!m_outputPolicy ||
      input.intent.policy.authorityIdentity != m_outputPolicy->authorityIdentity ||
      input.intent.policy.generation != m_outputPolicy->generation)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (input.intent.transfer == KODI::VIDEO::OutputColorTransfer::HLG)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::UNSUPPORTED_OUTPUT_INTENT;
    return result;
  }
  if (input.intent.transfer == KODI::VIDEO::OutputColorTransfer::PQ)
  {
    const auto expectedIntent = m_outputPolicy->MakeRealizationIntent();
    const auto preparation = m_native.composition->ObserveLogicalPreparation();
    const bool linearHdr = input.hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR;
    if (linearHdr && (!input.candidateImageDescription || input.gamescopePqAuthority))
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      return result;
    }
    if (input.candidateImageDescription)
    {
      const auto description = input.candidateImageDescription->GetSnapshot();
      const auto& identity = description.identity;
      // The description must describe this runtime's own physical storage.
      if (!description.parameters || description.parameters->linearHdrBt2020 != linearHdr ||
          (linearHdr && !description.parameters->IsLinearHdrDescription()))
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
        return result;
      }
      const KODI::VIDEO::OutputPolicyGenerationIdentity policy{
          m_outputPolicy->authorityIdentity, m_outputPolicy->generation};
      if (!m_realizationKey || !identity.IsValid() ||
          description.state == KODI::WINDOWING::WAYLAND::
                                   WaylandCandidateImageDescriptionState::STALE ||
          identity.runtimeCandidate != m_ownerInstanceIdentity ||
          identity.runtimeGeneration != m_generation || identity.outputPolicy != policy ||
          identity.surface != m_realizationKey->surface ||
          identity.drawable.value != m_realizationKey->drawable.value)
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
        return result;
      }
    }
    if (!expectedIntent || input.intent != *expectedIntent || input.contract || !preparation ||
        !preparation->IsValid() || !m_outputEnvironment ||
        !m_outputEnvironment->HasAuthoritativeGuiFacts() ||
        !std::isfinite(*m_outputEnvironment->guiReferenceWhiteNits) ||
        input.intent.outputPrimaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
        preparation->workingDomain.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
        m_nextOutputPoolGeneration == 0 ||
        m_nextOutputPoolGeneration == std::numeric_limits<uint64_t>::max())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      return result;
    }

    VulkanRuntimePqOutputContract contract{
        input.intent, m_ownerInstanceIdentity, *preparation,
        VulkanHdrOutputFormat(input.hdrPixelTransfer), KODI::VIDEO::OutputColorRange::FULL,
        VulkanHdrOutputChannelDepth(input.hdrPixelTransfer),
        KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT, m_nextOutputPoolGeneration,
        input.hdrPixelTransfer};
    if (!contract.IsValid())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      return result;
    }

    const auto transform = ResolveVulkanGuiOnlyPqOutputTransformContract(
        contract, *m_outputEnvironment);
    if (!transform.IsValid())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      return result;
    }

    const auto* const surfaceOwner = m_native.wayland ? m_native.wayland->SurfaceOwner() : nullptr;
    if (input.presentationGeneration == 0 || !input.presentationTargetIdentity.IsValid() ||
        !m_realizationKey || !m_realizationKey->IsValid() || !surfaceOwner ||
        surfaceOwner->SurfaceIdentity() != input.presentationTargetIdentity.surface ||
        m_realizationKey->drawable != input.presentationTargetIdentity.drawable ||
        input.presentationTargetIdentity.output.surfaceEncoding !=
            KODI::VIDEO::OutputSurfaceEncoding::PQ ||
        input.presentationTargetIdentity.output.primaries !=
            KODI::VIDEO::OutputColorPrimaries::BT2020)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "PRESENTATION-CONDUCTOR pq-realization rejected reason=INVALID_EXACT_TARGET "
          "inputGeneration={} inputIdentityValid={} nativeTargetReady={} "
          "surfaceMatch={} drawableMatch={} pqProjection={} bt2020Projection={} "
          "inputSurface={} nativeSurface={} inputDrawable={} runtimeDrawable={}",
          input.presentationGeneration, input.presentationTargetIdentity.IsValid(),
          surfaceOwner != nullptr,
          surfaceOwner &&
              surfaceOwner->SurfaceIdentity() == input.presentationTargetIdentity.surface,
          m_realizationKey &&
              m_realizationKey->drawable == input.presentationTargetIdentity.drawable,
          input.presentationTargetIdentity.output.surfaceEncoding ==
              KODI::VIDEO::OutputSurfaceEncoding::PQ,
          input.presentationTargetIdentity.output.primaries ==
              KODI::VIDEO::OutputColorPrimaries::BT2020,
          input.presentationTargetIdentity.surface.generation,
          surfaceOwner ? surfaceOwner->SurfaceIdentity().generation : 0,
          input.presentationTargetIdentity.drawable.value,
          m_realizationKey ? m_realizationKey->drawable.value : 0);
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
      return result;
    }
    const uint64_t presentationGeneration = input.presentationGeneration;

    VulkanRuntimePqOutputGraphInput graphInput{
        foundation->Device(), foundation->Commands(), foundation->Completion(),
        *m_native.composition, m_ownerInstanceIdentity, m_generation,
        preparation->extent, contract.outputFormat,
        contract.outputPoolGeneration, input.outputPipelineApi, input.outputImageApi,
        input.outputOffscreenApi, input.pqOutputApi, input.descriptorApi};
    graphInput.guiPool = &m_native.gui->Targets();
    graphInput.fusedOutputApi = input.fusedOutputApi;
    if (input.pqOutputTargetCount != 0)
      graphInput.targetCount = input.pqOutputTargetCount;
    else if (GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::VIDEO_ONLY)
      graphInput.targetCount = 2;
    else
      graphInput.targetCount = 3;
    auto graphResult = VulkanRuntimePqOutputGraph::Create(graphInput);
    result.pqGraphStatus = graphResult.first;
    if (graphResult.first != VulkanRuntimePqOutputGraphStatus::SUCCESS || !graphResult.second)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::PQ_GRAPH_FAILED;
      return result;
    }
    const auto commandOrigin = CommandOrigin();
    graphResult.second->SetCommandOrigin(commandOrigin);

    // The ordinary Kodi-owned PQ path still prepares its own Wayland image
    // description. A named Gamescope PQ path instead requires current, runtime-
    // bound compositor/WSI authority and structurally valid signal metadata.
    // Neither path creates a swapchain or publishes physical presentation here.
    if (input.gamescopePqAuthority)
    {
      const auto& authority = *input.gamescopePqAuthority;
      const auto* const owner = m_native.wayland->SurfaceOwner();
      const bool exactTarget = owner && m_realizationKey &&
          authority.target.runtimeCandidate == m_ownerInstanceIdentity.value &&
          authority.target.runtimeGeneration == m_generation &&
          authority.target.surfaceIdentity == owner->SurfaceIdentity().generation &&
          authority.target.drawableGeneration == m_realizationKey->drawable.value &&
          authority.target.executionContext == foundation->Device().ExecutionContext();
      if (!exactTarget || input.candidateImageDescription ||
          !input.gamescopePqStaticMetadata || !input.gamescopePqSignalCertificate ||
          !input.gamescopePqSignalCertificate->Matches(
              authority, m_outputPolicy->authorityIdentity, m_outputPolicy->generation) ||
          !KODI::VIDEO::HasSameStaticHdrMetadata(
              input.gamescopePqSignalCertificate->signal.staticMetadata,
              *input.gamescopePqStaticMetadata) ||
          CheckGamescopePqPreparationHandoff(
              authority, m_native.wayland->SurfaceFacts(), authority.target,
              m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ,
              input.gamescopePqStaticMetadata->IsStructurallyValid()) !=
              VulkanGamescopePqHandoffCheck::READY_FOR_PREPARATION)
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
        return result;
      }
      result.waylandTargetStatus = m_native.wayland->PrepareGamescopePqPresentation(
          contract.range, contract.channelDepth, presentationGeneration, authority);
    }
    else
    {
      if (input.gamescopePqStaticMetadata || input.gamescopePqSignalCertificate)
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
        return result;
      }
      result.waylandTargetStatus = m_native.wayland->PreparePqPresentation(
          contract.range, contract.channelDepth, presentationGeneration,
          contract.hdrPixelTransfer);
    }
    if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
      return result;
    }

    VulkanRuntimePqPresentationGraphInput pqPresentationInput{
        *foundation, *m_native.wayland, *graphResult.second, input.presentationApi};
    auto pqPresentationResult = VulkanRuntimePqPresentationGraph::Create(pqPresentationInput);
    result.pqPresentationGraphStatus = pqPresentationResult.first;
    if (pqPresentationResult.first != VulkanRuntimePqPresentationGraphStatus::SUCCESS ||
        !pqPresentationResult.second)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::PQ_PRESENTATION_GRAPH_FAILED;
      return result;
    }
    pqPresentationResult.second->SetCommandOrigin(commandOrigin);

    if (!m_frameCoordinator || !m_frameCoordinator->AttachPqOutputGraph(*graphResult.second))
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
      return result;
    }

    // Snapshot the exact Gamescope-native transport on this owner thread.
    // VideoPlayer may borrow the published runtime but must never read live
    // WaylandTarget state, which can change during commit/revocation.
    if (input.gamescopePqAuthority)
    {
      const auto& authority = m_native.wayland->PreparedGamescopePqAuthority();
      const auto& representation = m_native.wayland->PreparedPqPresentationRepresentation();
      if (!authority || !representation ||
          CheckGamescopePqVideoSignalPreparation(
              *authority, m_native.wayland->SurfaceFacts(), input.gamescopePqAuthority->target,
              representation) != VulkanGamescopePqVideoSignalCheck::READY)
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
        return result;
      }
      m_preparedGamescopePqVideoSignal =
          VulkanGamescopePqPreparedVideoSignal{*authority, m_native.wayland->SurfaceFacts(),
                                              *representation};
    }

    m_native.pqOutput = std::move(graphResult.second);
    m_native.pqPresentation = std::move(pqPresentationResult.second);
    m_candidateImageDescription = input.candidateImageDescription;
    // Policy data, not VkHdrMetadataEXT and not permission to submit. C2 must
    // validate and convert it against the currently selected HDR output.
    m_preparedGamescopePqStaticMetadata = input.gamescopePqStaticMetadata;
    m_preparedGamescopePqSignalCertificate = input.gamescopePqSignalCertificate;
    m_pqOutputContract = std::move(contract);
    m_pendingPresentationGeneration = presentationGeneration;
    m_pendingPresentationApi = input.presentationApi;
    m_pendingOldSwapchain = input.oldSwapchain;
    m_pendingSwapchainGeneration = input.swapchainGeneration;
    m_outputTransform = *transform.contract;
    m_outputTransformGeneration = contract.outputPoolGeneration;
    m_presentationTargetIdentity = input.presentationTargetIdentity;
    ++m_nextOutputPoolGeneration;
    m_outputPrepared = true;
    result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
    return result;
  }
  const bool guiOnlySdrRequest =
      input.contract && input.runtimeOutputRequest && input.runtimeOutputRequest->IsValid() &&
      input.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      input.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      input.contract->runtimeOutputRequest == input.runtimeOutputRequest &&
      !input.contract->videoProvenance && !input.contract->nativeSdrVideoPreparation &&
      input.contract->IsValid() &&
      input.contract->surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      input.contract->primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
      input.contract->transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
      input.contract->encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      (input.contract->MatchesSdrOutputFormat(VK_FORMAT_B8G8R8A8_UNORM) ||
       input.contract->MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT)) &&
      input.contract->inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
      input.contract->targetFormat == KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
      !input.contract->minimumLuminanceNits && !input.contract->peakLuminanceNits &&
      input.contract->luminanceSource == KODI::VIDEO::HdrOutputLuminanceSource::NONE;
  const bool nativeSdrVideoRequest =
      input.contract && input.runtimeOutputRequest && input.runtimeOutputRequest->IsValid() &&
      input.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      input.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      input.contract->runtimeOutputRequest == input.runtimeOutputRequest &&
      input.contract->nativeSdrVideoPreparation &&
      input.contract->nativeSdrVideoPreparation->IsValid() && !input.contract->videoProvenance &&
      input.contract->IsValid() &&
      input.contract->surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      input.contract->primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
      input.contract->transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
      input.contract->encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      (input.contract->MatchesSdrOutputFormat(VK_FORMAT_B8G8R8A8_UNORM) ||
       input.contract->MatchesSdrOutputFormat(VK_FORMAT_R16G16B16A16_SFLOAT)) &&
      input.contract->inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
      input.contract->targetFormat == KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
      !input.contract->minimumLuminanceNits && !input.contract->peakLuminanceNits &&
      input.contract->luminanceSource == KODI::VIDEO::HdrOutputLuminanceSource::NONE;
  if (!input.contract || !input.contract->IsValid() ||
      (!input.contract->HasValidVideoProvenance() && !guiOnlySdrRequest &&
       !nativeSdrVideoRequest))
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  const auto& transform = *input.contract;
  const bool linearSdr = transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR;
  if (linearSdr &&
      ((!guiOnlySdrRequest && !nativeSdrVideoRequest) || !input.candidateImageDescription ||
       !MatchesLinearSdrCandidateDescription(
           *this, transform, input.candidateImageDescription->GetSnapshot())))
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  const auto expectedIntent = m_outputPolicy->MakeRealizationIntent(
      std::optional<float>{transform.sdrReferenceWhiteNits});
  if (!expectedIntent || input.intent != *expectedIntent ||
      input.intent.transfer != transform.transfer ||
      input.intent.outputPrimaries != transform.primaries)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (input.presentationGeneration == 0)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
    return result;
  }
  if (guiOnlySdrRequest)
  {
    const auto preparation = m_native.composition->ObserveLogicalPreparation();
    const auto* const surfaceOwner = m_native.wayland->SurfaceOwner();
    const auto& identity = input.presentationTargetIdentity;
    const bool exactSdrTarget =
        preparation && preparation->IsValid() &&
        preparation->workingDomain.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
        m_outputEnvironment && m_outputEnvironment->HasAuthoritativeGuiFacts() &&
        m_outputEnvironment->range && transform.range == *m_outputEnvironment->range &&
        m_outputEnvironment->guiReferenceWhiteNits &&
        transform.sdrReferenceWhiteNits == *m_outputEnvironment->guiReferenceWhiteNits &&
        identity.IsValid() && surfaceOwner &&
        surfaceOwner->SurfaceIdentity() == identity.surface && m_realizationKey &&
        m_realizationKey->surface == identity.surface &&
        m_realizationKey->drawable == identity.drawable &&
        identity.output.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
        identity.output.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
        identity.output.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
        identity.output.targetEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
        !m_native.video && (linearSdr || !input.candidateImageDescription);
    if (!exactSdrTarget)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
      return result;
    }
  }
  if (nativeSdrVideoRequest)
  {
    const auto& source = *transform.nativeSdrVideoPreparation;
    const auto* const surfaceOwner = m_native.wayland->SurfaceOwner();
    const auto& identity = input.presentationTargetIdentity;
    const bool exactSdrVideoTarget =
        m_native.video && source.IsValid() && m_outputPolicy &&
        source.outputPolicy ==
            KODI::VIDEO::OutputPolicyGenerationIdentity{m_outputPolicy->authorityIdentity,
                                                        m_outputPolicy->generation} &&
        source.presentationGeneration.value == input.presentationGeneration &&
        source.presentationIdentity == identity && identity.IsValid() && surfaceOwner &&
        surfaceOwner->SurfaceIdentity() == identity.surface && m_realizationKey &&
        m_realizationKey->surface == identity.surface &&
        m_realizationKey->drawable == identity.drawable &&
        identity.output.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
        identity.output.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
        identity.output.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
        identity.output.targetEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709;
    if (!exactSdrVideoTarget)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
      return result;
    }
  }
  if (!m_native.composition->ObserveLogicalPreparation())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE;
    return result;
  }
  result.waylandTargetStatus =
      m_native.wayland->PrepareOutput(transform, input.presentationGeneration);
  if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
    return result;
  }
  VulkanRuntimeSdrOutputGraphInput outputInput{
      *foundation, *m_native.composition, m_native.wayland->Realization(),
      VkExtent2D{static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Width()),
                 static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Height())},
      m_nextOutputPoolGeneration++, input.outputPipelineApi, input.outputImageApi,
      input.outputOffscreenApi, input.outputApi, input.descriptorApi};
  outputInput.targetCount = input.sdrOutputTargetCount;
  outputInput.fusedOutputApi = input.fusedOutputApi;
  auto outputResult = VulkanRuntimeSdrOutputGraph::Create(outputInput);
  result.outputGraphStatus = outputResult.first;
  if (outputResult.first != VulkanRuntimeSdrOutputGraphStatus::SUCCESS ||
      !outputResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED;
    return result;
  }
  auto output = std::move(outputResult.second);
  // Output graphs realized after CreateNative must receive the same immutable
  // runtime-local command origin as the initial GUI/composition graphs. Otherwise
  // final shutdown sees their submitted work as UNKNOWN and may release its
  // command slot before the SDR output executor reconciles completion.
  output->SetCommandOrigin(CommandOrigin());
  // SDR output realization can follow video graph attachment. Both fused
  // executors must inherit that exact provider before the graph is published.
  if (m_native.video &&
      (m_native.video->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
       !output->BindVideoProvider(*m_native.video)))
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
    return result;
  }
  m_native.output = std::move(output);
  if (linearSdr)
    m_candidateImageDescription = input.candidateImageDescription;
  m_pendingPresentationGeneration = input.presentationGeneration;
  m_pendingPresentationApi = input.presentationApi;
  m_pendingOldSwapchain = input.oldSwapchain;
  m_pendingSwapchainGeneration = input.swapchainGeneration;
  m_outputPrepared = true;
  m_frameCoordinator.reset();
  if (m_native.video)
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.video, *m_native.composition, *m_native.output);
  else
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.composition, *m_native.output);
  m_outputTransform = transform;
  m_outputTransformGeneration = transform.videoProvenance
                                    ? transform.videoProvenance->renderTargetAdapterGeneration
                                    : input.runtimeOutputRequest->generation;
  m_presentationTargetIdentity = input.presentationTargetIdentity;
  result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
  return result;
}

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::CommitPresentation(
    VulkanRuntimeBundle* predecessor,
    bool predecessorSurfaceDestructionAuthorized,
    const VulkanRuntimeWaylandTarget::GamescopePqAuthorityRefresh& refreshGamescopeAuthority) noexcept
{
  VulkanRuntimeOutputRealizationResult result;
  // Linear SDR realizes its swapchain exactly like conventional SDR. Its surface description is
  // not committed here: after realization the platform owner arms the runtime's existing
  // candidate-description activation, and the first linear present requires the exact
  // DESCRIPTION_MARSHALLED attachment (never an unset). Commit only while the runtime still owns
  // its exact prepared, unattached linear description.
  if (m_outputPrepared && m_outputTransform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR &&
      !HasExactUnattachedLinearSdrDescription())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_CONTRACT_UNAVAILABLE;
    return result;
  }
  m_presentationCommitEntered = true;
  auto* foundation = Foundation();
  const bool pqRoute = m_pqOutputContract.has_value();
  const bool outputGraphReady = pqRoute
                                    ? m_native.pqOutput && m_native.pqPresentation &&
                                          !m_native.output && !m_native.presentation
                                    : m_native.output && !m_native.pqOutput &&
                                          !m_native.pqPresentation && !m_native.presentation;
  if (!m_nativeReady || !m_outputPrepared || !outputGraphReady || !m_native.wayland ||
      !foundation || m_state != VulkanRuntimeState::PREPARING ||
      m_pendingPresentationGeneration == 0)
  {
    if (m_native.pqOutput && m_pqOutputContract)
      result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_CONTRACT_UNAVAILABLE;
    return result;
  }

  // The exact owner-side policy certificate controls whether HDR metadata is
  // submitted. Never infer OMIT from a blank metadata payload or a null pointer.
  // Neither branch grants presentation or weakens the live Gamescope WSI checks.
  const bool gamescopePq =
      pqRoute && m_native.wayland->PreparedGamescopePqAuthority().has_value();
  if (gamescopePq)
  {
    const auto& preparedAuthority = *m_native.wayland->PreparedGamescopePqAuthority();
    if (!m_outputPolicy || !m_preparedGamescopePqStaticMetadata ||
        !m_preparedGamescopePqSignalCertificate || !refreshGamescopeAuthority ||
        !m_preparedGamescopePqSignalCertificate->Matches(
            preparedAuthority, m_outputPolicy->authorityIdentity, m_outputPolicy->generation) ||
        !KODI::VIDEO::HasSameStaticHdrMetadata(
            m_preparedGamescopePqSignalCertificate->signal.staticMetadata,
            *m_preparedGamescopePqStaticMetadata))
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      result.waylandTargetStatus = VulkanRuntimeWaylandTargetStatus::HDR_METADATA_INVALID;
      return result;
    }
  }
  else if (m_preparedGamescopePqStaticMetadata || m_preparedGamescopePqSignalCertificate)
  {
    // Ordinary KWin PQ and SDR cannot consume Gamescope's policy certificate.
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }

  VkSwapchainKHR oldSwapchain = m_pendingOldSwapchain;
  uint64_t swapchainGeneration = m_pendingSwapchainGeneration;
  if (predecessor)
  {
    auto* oldWayland = predecessor->WaylandTarget();
    auto* candidateSurface = m_native.wayland->SurfaceOwner();
    if (!predecessor->IsLocallyQuiescent() || !oldWayland || !candidateSurface ||
        !candidateSurface->IsValid() ||
        !predecessor->FoundationDomain() || predecessor->FoundationDomain() != FoundationDomain())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
      return result;
    }

    if (oldWayland->Target().IsReady())
    {
      const bool sameSurfaceDomain =
          oldWayland->SurfaceDomain() == m_native.wayland->SurfaceDomain();
      if (sameSurfaceDomain)
      {
        if (oldWayland->Target().Identity().surface != candidateSurface->SurfaceIdentity() ||
            !oldWayland->Target().Swapchain() ||
            oldWayland->Target().Swapchain()->Swapchain() == VK_NULL_HANDLE ||
            oldWayland->Target().Identity().swapchainGeneration ==
                std::numeric_limits<uint64_t>::max())
        {
          result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
          return result;
        }
        oldSwapchain = oldWayland->Target().Swapchain()->Swapchain();
        swapchainGeneration = oldWayland->Target().Identity().swapchainGeneration + 1;
      }
      else if (oldWayland->Target().Identity().surface == candidateSurface->SurfaceIdentity())
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
        return result;
      }
      else if (oldSwapchain != VK_NULL_HANDLE)
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
        return result;
      }
    }
    else
    {
      // A destructive output transition has already retired the predecessor swapchain. Reuse
      // its exact identity only when the output-activation protocol confirms that retirement;
      // never pass the destroyed VkSwapchain handle into successor creation.
      const auto& retiredIdentity = oldWayland->DestructivelyRetiredTargetIdentity();
      if (!predecessorSurfaceDestructionAuthorized || !retiredIdentity ||
          !retiredIdentity->IsValid() || oldSwapchain != VK_NULL_HANDLE ||
          oldWayland->SurfaceDomain() || !oldWayland->Target().Swapchain() ||
          oldWayland->Target().Swapchain()->IsValid() ||
          retiredIdentity->executionContext != candidateSurface->ExecutionContext())
      {
        result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
        return result;
      }
      if (retiredIdentity->surface == candidateSurface->SurfaceIdentity())
      {
        if (retiredIdentity->swapchainGeneration == std::numeric_limits<uint64_t>::max())
        {
          result.status = VulkanRuntimeOutputRealizationStatus::INVALID_STATE;
          return result;
        }
        swapchainGeneration = retiredIdentity->swapchainGeneration + 1;
      }
    }
  }
  if (swapchainGeneration == 0)
    swapchainGeneration = 1;

  // This call is the irreversible presentation-generation boundary. From this point onward,
  // failure is fail-closed; the predecessor is never described as resumable.
  result.irreversiblePresentationAttemptStarted = true;
  if (gamescopePq)
  {
    // The WSI owner validates the sealed policy and the live Gamescope output
    // before AND after swapchain creation. Metadata is dispatched only when
    // the exact certificate says PRESERVE_EQUIVALENT_SOURCE.
    result.waylandTargetStatus = m_native.wayland->CommitGamescopePqPresentation(
        swapchainGeneration, refreshGamescopeAuthority,
        *m_preparedGamescopePqSignalCertificate, oldSwapchain);
  }
  else if (pqRoute)
    result.waylandTargetStatus =
        m_native.wayland->CommitPresentation(swapchainGeneration, oldSwapchain);
  else if (m_outputTransform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)
    result.waylandTargetStatus = m_native.wayland->RealizeLinearSdrOutput(
        m_outputTransform, m_pendingPresentationGeneration, swapchainGeneration, oldSwapchain);
  else
    result.waylandTargetStatus = m_native.wayland->RealizeOutput(
        m_outputTransform, m_pendingPresentationGeneration, swapchainGeneration, oldSwapchain);
  if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
    return result;
  }

  if (!pqRoute)
  {
    VulkanRuntimePresentationGraphInput presentationInput{
        *foundation, *m_native.wayland, *m_native.output, m_pendingPresentationApi};
    auto presentationResult = VulkanRuntimePresentationGraph::Create(presentationInput);
    result.presentationGraphStatus = presentationResult.first;
    if (presentationResult.first != VulkanRuntimePresentationGraphStatus::SUCCESS ||
        !presentationResult.second)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED;
      return result;
    }
    // This graph is also created after CreateNative; do not leave its submitted
    // presentation commands unqualified for runtime-owned completion/retirement.
    presentationResult.second->SetCommandOrigin(CommandOrigin());
    m_native.presentation = std::move(presentationResult.second);
  }
  m_realizationGeneration = m_native.wayland->Target().Identity().swapchainGeneration;
  // The candidate's pre-presentation SDR output proved exact execution before the commit. It is
  // not an output of the swapchain realized here; retire it so the realized route composes its
  // first presentable output normally instead of holding the single publication slot.
  if (!pqRoute && m_native.output && m_native.output->Publication().Current() &&
      m_native.output->Publication().Current()->realizationGeneration ==
          PRE_PRESENTATION_SDR_REALIZATION_GENERATION)
  {
    const bool retired = m_native.output->Publication().Retire();
    CLog::Log(retired ? LOGINFO : LOGWARNING,
              "VULKAN-SDR-PRE-PRESENTATION-OUTPUT result={} owner={} runtimeGeneration={} "
              "realizationGeneration={}",
              retired ? "RETIRED_AT_REALIZATION" : "RETIRE_DEFERRED",
              m_ownerInstanceIdentity.value, m_generation, m_realizationGeneration);
  }
  m_lastPresentedOutput.reset();
  m_state = VulkanRuntimeState::READY;
  m_pendingOldSwapchain = VK_NULL_HANDLE;
  m_pendingSwapchainGeneration = 0;
  result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
  return result;
}

VulkanRuntimeVideoGraphAttachResult VulkanRuntimeBundle::AttachVideoGraph(
    const VulkanLibplaceboProducerBundleRequest& request) noexcept
{
  auto* foundation = Foundation();
  const bool stateAllowsAttach = m_state == VulkanRuntimeState::PREPARING ||
                                 m_state == VulkanRuntimeState::READY ||
                                 m_state == VulkanRuntimeState::ACTIVE;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_CHECK runtimeGeneration={} state={} "
      "nativeReady={} videoAlreadyPresent={} foundationPresent={} guiPresent={} "
      "compositionPresent={} frameCoordinatorPresent={} frameCoordinatorState={} "
      "stateAllowsAttach={}",
      m_generation, RuntimeStateName(m_state), m_nativeReady, m_native.video != nullptr,
      foundation != nullptr, m_native.gui != nullptr, m_native.composition != nullptr,
      m_frameCoordinator != nullptr,
      m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1, stateAllowsAttach);
  if (!m_nativeReady || m_native.video || !foundation || !m_native.gui ||
      !m_native.composition ||
      !stateAllowsAttach)
  {
    const char* reason = !m_nativeReady ? "NATIVE_NOT_READY" :
                         m_native.video ? "VIDEO_GRAPH_ALREADY_PRESENT" :
                         !foundation ? "FOUNDATION_MISSING" :
                         !m_native.gui ? "GUI_GRAPH_MISSING" :
                         !m_native.composition ? "COMPOSITION_GRAPH_MISSING" :
                                                 "RUNTIME_STATE_DISALLOWS_ATTACH";
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED reason={}",
        reason);
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, reason};
  }
  VulkanRuntimeVideoGraphInput graphInput{*foundation, request, m_generation, m_outputPolicy};
  auto result = VulkanRuntimeVideoGraph::Create(graphInput);
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO, "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status={} graphPresent={}",
      RuntimeVideoGraphStatusName(result.first), result.second != nullptr);
  if (result.first != VulkanRuntimeVideoGraphStatus::SUCCESS || !result.second)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
                              "reason=VIDEO_GRAPH_CREATE_FAILED graphStatus={}",
                              RuntimeVideoGraphStatusName(result.first));
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "VIDEO_GRAPH_CREATE_FAILED"};
  }
  const auto graphIdentity = result.second->ExecutionContext();
  const auto foundationIdentity = foundation->Device().ExecutionContext();
  const bool identityMatches = graphIdentity == foundationIdentity;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                            "VULKAN-VIDEO-PREPARE phase=GRAPH_IDENTITY graphGeneration={} "
                            "foundationGeneration={} matches={}",
                            graphIdentity.contextGeneration, foundationIdentity.contextGeneration,
                            identityMatches);
  if (!identityMatches)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
                              "reason=EXECUTION_CONTEXT_MISMATCH");
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            "EXECUTION_CONTEXT_MISMATCH"};
  }
  if (m_frameCoordinator)
  {
    // Keep the existing coordinator: its accepted fused GUI-only transaction
    // must reach the exact completion/publication boundary before the pending
    // video provider becomes active. Attachment does not replace that owner.
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_ENTER coordinatorPresent=1");
    const auto attachResult = m_frameCoordinator->AttachVideoGraph(*result.second, m_generation);
    if (!attachResult.IsAccepted())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_RESULT status=REJECTED "
          "reason={}",
          attachResult.reason);
      return attachResult;
    }
    {
      std::lock_guard lock(m_videoGraphStorageMutex);
      m_native.video = std::move(result.second);
      m_videoGraphDetachPending = false;
      m_videoExecutionGraph.store(m_native.video.get(), std::memory_order_release);
    }
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status={} reason={}",
        attachResult.disposition == VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE
            ? "ACTIVE"
            : "PENDING",
        attachResult.reason);
    return attachResult;
  }
  else
  {
    {
      std::lock_guard lock(m_videoGraphStorageMutex);
      m_native.video = std::move(result.second);
      m_videoGraphDetachPending = false;
      m_videoExecutionGraph.store(m_native.video.get(), std::memory_order_release);
    }
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
    if (m_native.output)
      m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
          *m_native.gui, *m_native.composition, *m_native.output);
    else
      m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
          *m_native.gui, *m_native.composition);
    const auto attachResult = m_frameCoordinator->AttachVideoGraph(*m_native.video, m_generation);
    if (!attachResult.IsAccepted())
    {
      m_native.video->Invalidate();
      {
        std::lock_guard lock(m_videoGraphStorageMutex);
        m_videoExecutionGraph.store(nullptr, std::memory_order_release);
        m_native.video.reset();
      }
      m_frameCoordinator.reset();
      return attachResult;
    }
    return attachResult;
  }
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=SUCCESS "
      "runtimeGeneration={} graphPresent=1 runtimeState={} coordinatorPresent={} "
      "coordinatorState={}",
      m_generation, RuntimeStateName(m_state), m_frameCoordinator != nullptr,
      m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1);
  return {VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE,
          "COORDINATOR_CREATED_WITH_VIDEO_GRAPH"};
}

bool VulkanRuntimeBundle::DetachVideoGraph() noexcept
{
  VulkanRuntimeVideoGraph* graph{};
  {
    std::lock_guard lock(m_videoGraphStorageMutex);
    graph = m_native.video.get();
    if (!graph)
      return false;
    // Close lifetime-pin acquisition before inspecting/detaching the unique_ptr. Existing scoped
    // admissions finish synchronously; the established owner retry calls this again afterwards.
    m_videoGraphDetachPending = true;
    if (m_videoGraphStoragePins != 0)
      return false;
  }
  graph->SetAcceptingNewWork(false);
  if (graph->CloseAndRetirePreparedResource() !=
      KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    return false;
  // The producer's exact libplacebo wrappers may retain host-side image-view
  // references after GPU completion. Keep the graph/coordinator owned until
  // each exact released texture reports destruction-ready.
  if (!graph->CanRetireBackend())
    return false;
  if (m_frameCoordinator && m_frameCoordinator->HasPendingVideoGraphAttachment())
  {
    if (!m_frameCoordinator->CancelPendingVideoGraph(*graph) || graph->HasOutstandingOwnership())
      return false;
  }
  else if (!m_frameCoordinator || !m_frameCoordinator->DetachActiveVideoGraph(*graph))
    return false;
  graph->Invalidate();
  {
    std::lock_guard lock(m_videoGraphStorageMutex);
    // Detachment is owner-thread serialized. The pending bit prevents any new scoped pin from
    // entering between the zero-count check and this reset.
    if (m_native.video.get() != graph || m_videoGraphStoragePins != 0)
      return false;
    m_videoExecutionGraph.store(nullptr, std::memory_order_release);
    m_native.video.reset();
  }
  return true;
}

VulkanRuntimeVideoGraph* VulkanRuntimeBundle::AcquireVideoGraphStoragePin(
    const VulkanRuntimeVideoGraph* expectedGraph) noexcept
{
  std::lock_guard lock(m_videoGraphStorageMutex);
  if (m_videoGraphDetachPending || !m_native.video ||
      m_videoGraphStoragePins == std::numeric_limits<size_t>::max())
    return nullptr;
  auto* const graph = m_native.video.get();
  if (expectedGraph && graph != expectedGraph)
    return nullptr;
  ++m_videoGraphStoragePins;
  return graph;
}

void VulkanRuntimeBundle::ReleaseVideoGraphStoragePin() noexcept
{
  std::lock_guard lock(m_videoGraphStorageMutex);
  assert(m_videoGraphStoragePins != 0);
  if (m_videoGraphStoragePins != 0)
    --m_videoGraphStoragePins;
}

bool VulkanRuntimeBundle::SetPresentedVideoFrame(
    bool videoExpected,
    std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame) noexcept
{
  const bool oldExpected = m_videoFrameExpected;
  const bool oldFramePresent = m_presentedVideoFrame.has_value();
  const auto oldSource = PresentedVideoSourceIdentity();
  const auto oldTicket = m_presentedVideoFrame ? m_presentedVideoFrame->workTicket : std::nullopt;
  if (videoExpected)
  {
    if (videoFrame &&
        (!videoFrame->IsValid() || videoFrame->runtimeGeneration != m_generation))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 reason=INVALID_FRAME "
          "expected={} framePresent={} oldExpected={} oldFramePresent={}",
          videoExpected, videoFrame.has_value(), oldExpected, oldFramePresent);
      return false;
    }
    if (videoFrame && videoFrame->geometry &&
        !KODI::VIDEO::MatchesPresentationTarget(*videoFrame->geometry,
                                               m_presentationTargetIdentity,
                                               {m_pendingPresentationGeneration}))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 reason=STALE_GEOMETRY_TARGET "
          "runtimeOwner={} runtimeGeneration={} frameTargetGeneration={} "
          "runtimeTargetGeneration={}",
          m_ownerInstanceIdentity.value, m_generation, videoFrame->geometry->targetGeneration.value,
          m_pendingPresentationGeneration);
      return false;
    }
    if (videoFrame && videoFrame->candidateAuthorization &&
        NeedsCandidateFirstVideoInputRetention() &&
        (!videoFrame->workTicket || !videoFrame->candidateInputRetentionLease ||
         !videoFrame->candidateInputRetentionLease->IsValid() ||
         !videoFrame->candidateInputRetentionLease->WorkTicket() ||
         *videoFrame->candidateInputRetentionLease->WorkTicket() != *videoFrame->workTicket))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 reason=CANDIDATE_INPUT_LEASE_INVALID "
          "owner={} runtimeGeneration={} source={}:{}:{}",
          m_ownerInstanceIdentity.value, m_generation, videoFrame->source.epoch,
          videoFrame->source.sequence, videoFrame->source.timelineGeneration);
      return false;
    }
  }
  else if (videoFrame)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 "
                              "reason=FRAME_WITHOUT_EXPECTATION expected=0 framePresent=1 "
                              "oldExpected={} oldFramePresent={}",
                              oldExpected, oldFramePresent);
    return false;
  }

  // A PREPARING VIDEO_GUI runtime must not let scheduler advancement (including a temporarily
  // unresolved exact target) replace or erase the first admitted candidate input. Keep the exact
  // frame/ticket/authorization pair until its matching completed output has been moved into
  // candidate-owned storage. Stop/flush paths clear it through the ordinary expectation change;
  // target/runtime supersession retires this candidate through the controller's existing owner.
  if (!videoExpected && !m_candidateFirstVideoOutputRetained)
    m_candidateFirstVideoFrame.reset();
  if (videoExpected && RequiresCandidateVideoExecution() &&
      !m_candidateFirstVideoOutputRetained)
  {
    if (!m_candidateFirstVideoFrame && videoFrame)
      m_candidateFirstVideoFrame = *videoFrame;
    if (m_candidateFirstVideoFrame)
      videoFrame = *m_candidateFirstVideoFrame;
  }

  const bool sourceChanged = oldSource !=
                             (videoFrame ? std::optional{videoFrame->source} : std::nullopt);
  if (sourceChanged)
  {
    const VulkanCompletedPqOutput* pqPublication{};
    if (m_native.pqOutput)
    {
      const auto& current = m_native.pqOutput->Publication().Current();
      if (current)
        pqPublication = &*current;
    }
    const auto oldTarget = oldSource && m_native.video && m_presentedVideoFrame
                               ? m_native.video->ObserveExactPublication(
                                     *oldSource, std::nullopt,
                                     m_presentedVideoFrame->rendererExecutionGeneration)
                               : std::nullopt;
    const auto newTarget = videoFrame && m_native.video
                               ? m_native.video->ObserveExactPublication(
                                     videoFrame->source, videoFrame->fieldOperation,
                                     videoFrame->rendererExecutionGeneration)
                               : std::nullopt;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VULKAN-VIDEO-FRAME-SOURCE-CHANGE runtimeOwner={} runtimeGeneration={} "
        "old={}:{}:{} oldTicket={} oldT={} oldTGeneration={} new={}:{}:{} newTicket={} "
        "newT={} newTGeneration={} coordinatorState={} compositionState={} pqPublication={}:{}:{} "
        "pqTicket={}",
        m_ownerInstanceIdentity.value, m_generation, oldSource ? oldSource->epoch : 0,
        oldSource ? oldSource->sequence : 0, oldSource ? oldSource->timelineGeneration : 0,
        oldTicket ? oldTicket->identity.value : 0, oldTarget.has_value(),
        oldTarget ? oldTarget->key.targetGeneration : 0, videoFrame ? videoFrame->source.epoch : 0,
        videoFrame ? videoFrame->source.sequence : 0,
        videoFrame ? videoFrame->source.timelineGeneration : 0,
        videoFrame && videoFrame->workTicket ? videoFrame->workTicket->identity.value : 0,
        newTarget.has_value(), newTarget ? newTarget->key.targetGeneration : 0,
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
        -1,
        pqPublication && pqPublication->videoSourceIdentity
            ? pqPublication->videoSourceIdentity->epoch
            : 0,
        pqPublication && pqPublication->videoSourceIdentity
            ? pqPublication->videoSourceIdentity->sequence
            : 0,
        pqPublication && pqPublication->videoSourceIdentity
            ? pqPublication->videoSourceIdentity->timelineGeneration
            : 0,
        pqPublication && pqPublication->workTicket ? pqPublication->workTicket->identity.value : 0);
  }

  // A change of participants is a new GUI presentation obligation even when the retained
  // content and output contract did not change. Video tickets remain wholly independent.
  if (m_frameCoordinator && m_videoFrameExpected != videoExpected)
    m_frameCoordinator->GuiPresentationDemand().Reset();
  m_videoFrameExpected = videoExpected;
  m_presentedVideoFrame = std::move(videoFrame);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto source = m_presentedVideoFrame
                            ? std::optional{m_presentedVideoFrame->source}
                            : std::nullopt;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::VIDEO_FRAME_INPUT_TRANSFER),
        {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
         m_ownerInstanceIdentity.value, m_generation, static_cast<uint64_t>(videoExpected),
         static_cast<uint64_t>(oldFramePresent), oldSource ? oldSource->epoch : 0,
         oldSource ? oldSource->sequence : 0, oldSource ? oldSource->timelineGeneration : 0,
         static_cast<uint64_t>(m_presentedVideoFrame.has_value()), source ? source->epoch : 0,
         source ? source->sequence : 0, source ? source->timelineGeneration : 0});
  }
  if (m_native.video)
  {
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
  }
  const char* reason = !videoExpected
                           ? "RENDERER_NOT_CONFIGURED"
                       : m_presentedVideoFrame
                           ? "CURRENT_PRESENTATION_PUBLISHED"
                           : "CURRENT_PRESENTATION_UNAVAILABLE";
  if (oldExpected != m_videoFrameExpected)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-FRAME-BRIDGE EXPECTATION old={} new={} reason={}",
                              oldExpected, m_videoFrameExpected, reason);
  }
  if (!m_presentedVideoFrame)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-VIDEO-FRAME-BRIDGE CLEAR reason={} previousFramePresent={} "
                              "expectedBefore={} expectedAfter={}",
                              reason, oldFramePresent, oldExpected, m_videoFrameExpected);
  }
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                            "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=1 expected={} "
                            "framePresent={} reason={}",
                            m_videoFrameExpected, m_presentedVideoFrame.has_value(), reason);
  return true;
}

bool VulkanRuntimeBundle::BeginFrame() noexcept
{
  return IsActive() && (!m_callbacks.begin || m_callbacks.begin(m_callbacks.context));
}

bool VulkanRuntimeBundle::EndFrame() noexcept
{
  return IsActive() && (!m_callbacks.end || m_callbacks.end(m_callbacks.context));
}

void VulkanRuntimeBundle::LogVideoGuiCompositionState(
    uint8_t phase, int operationResult, const VideoPictureIdentity* compositionSource) noexcept
{
  if (!KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VideoDiagnosticCategory::COMPOSITION, LOGDEBUG))
    return;

  VideoGuiCompositionDiagnosticState state;
  state.phase = phase;
  state.operationResult = operationResult;
  state.coordinatorState = m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1;
  state.compositionExecutorState =
      -1;
  state.outputExecutorState =
      -1 /* retired split PQ state */;
  if (m_presentedVideoFrame)
  {
    state.frameEpoch = m_presentedVideoFrame->source.epoch;
    state.frameSequence = m_presentedVideoFrame->source.sequence;
    state.frameTimeline = m_presentedVideoFrame->source.timelineGeneration;
    state.frameTargetGeneration = m_presentedVideoFrame->geometry
                                      ? m_presentedVideoFrame->geometry->targetGeneration.value
                                      : 0;
  }
  if (compositionSource)
  {
    state.compositionEpoch = compositionSource->epoch;
    state.compositionSequence = compositionSource->sequence;
    state.compositionTimeline = compositionSource->timelineGeneration;
  }
  const VulkanCompletedPqOutput* output{};
  if (m_native.pqOutput && m_native.pqOutput->Publication().Current())
    output = &*m_native.pqOutput->Publication().Current();
  else if (m_native.pqPresentation)
    output = m_native.pqPresentation->ReadyOutput();
  if (output)
  {
    state.outputTargetGeneration = output->view.handle.targetGeneration;
    state.outputSlotGeneration = output->view.handle.slotGeneration;
    state.outputImageIndex = output->view.handle.imageGeneration;
    state.completionValue = output->completion.timelineValue;
  }
  if (state == m_lastVideoGuiCompositionDiagnostic)
    return;

  static constexpr const char* phases[]{"SUBMITTED", "COMPLETE", "OUTPUT_ATTEMPTED", "CURRENT",
                                        "SUPERSEDED_BEFORE_PRESENT", "PRESENT_SELECTED",
                                        "NATIVE_PRESENT_RESULT"};
  const char* phaseName = phase < std::size(phases) ? phases[phase] : "UNKNOWN";
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::COMPOSITION, LOGINFO,
      "VIDEO_GUI_COMPOSITION phase={} schedulerSource={}:{}:{} compositionSource={}:{}:{} "
      "runtimeOwner={} runtimeGeneration={} "
      "executionGeneration={} ptaGeneration={} surface={} drawable={} "
      "compositionExecutorState={} coordinatorState={} compositionMode={} "
      "videoRenderTargetGeneration={} outputExecutorState={} outputCandidate={} "
      "outputRuntimeGeneration={} outputTargetGeneration={} outputSlotGeneration={} "
      "outputImageGeneration={} completionValue={} operationResult={} guiExecutorState={} "
      "guiContentDefined={}",
      phaseName, state.frameEpoch, state.frameSequence, state.frameTimeline, state.compositionEpoch,
      state.compositionSequence, state.compositionTimeline, m_ownerInstanceIdentity.value,
      m_generation,
      m_native.composition ? m_native.composition->ExecutionContext().contextGeneration : 0,
      m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
      m_presentationTargetIdentity.drawable.value, state.compositionExecutorState,
      state.coordinatorState,
      m_frameCoordinator ? static_cast<int>(m_frameCoordinator->LastAcceptedCompositionMode()) : -1,
      state.frameTargetGeneration, state.outputExecutorState, output ? output->candidate.value : 0,
      output ? output->runtimeGeneration : 0, state.outputTargetGeneration,
      state.outputSlotGeneration, state.outputImageIndex, state.completionValue,
      state.operationResult, m_native.gui ? static_cast<int>(m_native.gui->Frame().State()) : -1,
      m_guiInitialContentComplete);
  m_lastVideoGuiCompositionDiagnostic = state;
}

VulkanRuntimeFrameInput VulkanRuntimeBundle::MakeRuntimeFrameInput() const
{
  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  if (m_outputEnvironment && m_outputEnvironment->HasAuthoritativeGuiFacts())
    input.guiReferenceWhiteNits = m_outputEnvironment->guiReferenceWhiteNits;
  input.outputTransform = m_outputTransform;
  input.outputTransformGeneration = m_outputTransformGeneration;
  input.realizationGeneration = m_realizationGeneration;
  input.videoExpected = m_videoFrameExpected;
  input.videoFrame = m_presentedVideoFrame;
  return input;
}

bool VulkanRuntimeBundle::HasCurrentOwnerVideoComposition(
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& retainedQueued) const noexcept
{
  if (!IsActive() || !m_videoFrameExpected || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked || !m_frameCoordinator)
    return false;
  auto input = MakeRuntimeFrameInput();
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  return m_frameCoordinator->HasCurrentVideoGuiComposition(input, retainedQueued);
}

bool VulkanRuntimeBundle::ProgressOwnerVideoComposition(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    std::optional<::VideoPictureIdentity> requiredSource,
    bool selectedProgressiveSdrDependencyQualified,
    bool selectedContinuationOnly,
    bool exactFreshPqOnly) noexcept
{
  // Ordinary composition admission or the exact adopted PQ handoff, never native issue.
  // Candidate, detach, diagnostic and exceptional work retain their existing owners.
  if (!IsActive() || !m_nativeReady || !m_videoFrameExpected || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      !ticket.IsValid() || (requiredSource && *requiredSource != ticket.source) ||
      !HasPresentedVideoFrameExact(ticket.source, ticket) ||
      ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
      ticket.runtimeGeneration != m_generation ||
      ticket.presentationTargetIdentity != m_presentationTargetIdentity ||
      ticket.presentationTargetGeneration != m_pendingPresentationGeneration ||
      !m_native.gui || !m_native.video || !m_native.composition || !m_frameCoordinator ||
      !m_native.gui->Frame().HasDefinedContent() ||
      !m_native.gui->Frame().ObserveCurrentContent() ||
      !m_outputTransform.IsValid() || !m_outputTransformGeneration || !m_realizationGeneration ||
      m_frameCoordinator->HasPendingVideoGraphAttachment() ||
      m_frameCoordinator->HasQueuedVideoGuiTransaction())
    return false;

  const bool pq = m_pqOutputContract.has_value();
  auto input = MakeRuntimeFrameInput();
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.allowRejectedPqVideoRetirement = pq;
  const auto coordinatorState = m_frameCoordinator->State();
  // PresentRender can publish CURRENT after renderer-begin has already run.
  // Offer that exact source one ordinary composition start, never a GUI refresh,
  // producer reconciliation or native present. A single older accepted transaction
  // may coexist only through the existing bounded second-lane authority.
  if (exactFreshPqOnly)
  {
    const bool secondLane = coordinatorState == VulkanRuntimeFrameCoordinatorStatus::PENDING;
    if (!pq || selectedContinuationOnly || !requiredSource ||
        (!secondLane && coordinatorState != VulkanRuntimeFrameCoordinatorStatus::COMPLETE) ||
        !input.videoFrame || input.videoFrame->fieldOperation ||
        input.videoFrame->candidateAuthorization ||
        input.videoFrame->candidateInputRetentionLease ||
        input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
        !m_native.pqOutput || !m_native.pqOutput->HasExecutionCapacity(true) ||
        !m_native.pqPresentation || m_native.pqPresentation->IsWaitingForPresentRelease())
      return false;
    if (secondLane)
    {
      if (!m_frameCoordinator->CanAcceptFreshOwnerPqSecondTransaction(input))
      {
        if (KODI::UTILS::FlightRecorderIsEnabled())
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "G2-04J PQ_SECOND_LANE result=not_qualified ticket={} pending={}",
              ticket.identity.value, m_frameCoordinator->PendingFusedTransactionCount());
        return false;
      }
    }
    else if (!m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
      return false;

    const auto progressFresh = [&]() {
      if (!secondLane)
        return m_frameCoordinator->ProgressAccepted(input) ==
               VulkanRuntimeFrameCoordinatorStatus::PENDING;
      // PENDING alone can describe the older transaction. Count success only if
      // the previously unaccepted exact ticket now owns a valid fused dependency.
      const auto status = m_frameCoordinator->ProgressOwnerSelectedSecondTransaction(input);
      const auto dependency = m_frameCoordinator->ObservePendingFusedExecutionDependency(ticket);
      const bool submitted = status == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
                             dependency.has_value();
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "G2-04J PQ_SECOND_LANE result={} ticket={} pending={} status={} completion={}",
            submitted ? "submitted" : "no_new_submission", ticket.identity.value,
            m_frameCoordinator->PendingFusedTransactionCount(), static_cast<int>(status),
            dependency ? dependency->Token().timelineValue : 0);
      return submitted;
    };

    // A live permit is not by itself a conflict with a fresh offscreen writer.
    // Only overlap an already-issued native copy belonging to an earlier exact
    // source on this runtime/target. Unissued acquire, release, exceptional
    // ownership and same-source work keep the previous exclusion. The existing
    // output capacity check and coordinator acquire a distinct free output lease.
    const auto& permit = m_native.pqPresentation->ActivePermit();
    if (permit)
    {
      const auto* const wayland = WaylandTarget();
      const auto copy = ObserveSubmittedNativePresentationCopyCompletion();
      const bool independent = permit->IsValid() &&
          permit->runtimeOwnerIdentity == m_ownerInstanceIdentity.value &&
          permit->runtimeGeneration == m_generation &&
          permit->presentationTargetIdentity == m_presentationTargetIdentity &&
          permit->presentationTargetGeneration == m_pendingPresentationGeneration &&
          permit->source.epoch == ticket.source.epoch &&
          permit->source.timelineGeneration == ticket.source.timelineGeneration &&
          permit->source.sequence < ticket.source.sequence &&
          !permit->output.fieldOutputOperation && !permit->outputRetentionLeaseIdentity &&
          wayland && !wayland->PreparedGamescopePqAuthority() &&
          !PreparedGamescopePqSignalCertificate() &&
          m_native.pqPresentation->SupportsPendingOutputAcquire() &&
          !m_native.pqPresentation->HasPendingAcquire() &&
          !m_native.pqPresentation->PendingOutputOperationBusy() &&
          copy && copy->presentationGeneration == SwapchainGeneration();
      if (!independent)
      {
        if (KODI::UTILS::FlightRecorderIsEnabled())
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "G2-04C PQ_OVERLAP result=permit_not_independent ticket={} priorTicket={} copy={}",
              ticket.identity.value, permit->workTicketIdentity.value,
              copy ? copy->timelineValue : 0);
        return false;
      }
      // The permit and copy remain graph-owned. No WSI issue, completion wait,
      // scheduler release or GUI change is authorised by this admission.
      const auto priorTicket = permit->workTicketIdentity.value;
      const bool submitted = progressFresh();
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "G2-04C PQ_OVERLAP result={} ticket={} priorTicket={} copy={}",
            submitted ? "submitted" : "not_submitted",
            ticket.identity.value, priorTicket, copy->timelineValue);
      return submitted;
    }
    return progressFresh();
  }
  const bool hasPendingAdmission =
      coordinatorState == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      m_frameCoordinator->CanAcceptTransactionInput(input);
  if (selectedContinuationOnly && pq && !hasPendingAdmission)
  {
    // Preserve the read-only PQ recognition path when no fused transaction is pending. With
    // one accepted transaction, the exact selected source may use the bounded second lane below.
    if (coordinatorState != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || !requiredSource ||
        !m_native.pqOutput || !m_native.pqPresentation ||
        m_native.pqPresentation->IsPending() || m_native.pqPresentation->HasPendingAcquire() ||
        m_native.pqPresentation->ActivePermit() ||
        m_native.pqPresentation->IsWaitingForPresentRelease())
      return false;
    const auto& publication = m_native.pqOutput->Publication().Current();
    const auto* const ready = m_native.pqPresentation->ReadyOutput();
    if (!publication || (ready && ready != &*publication) || !input.videoFrame ||
        input.videoFrame->fieldOperation || input.videoFrame->candidateAuthorization ||
        input.videoFrame->candidateInputRetentionLease)
      return false;
    return m_frameCoordinator->HasAdoptedVideoPqOutput(input);
  }
  if (coordinatorState != VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      !hasPendingAdmission)
    return false;
  // A presentation reader owns the current publication independently of fused execution. Admit
  // another exact source only when both a normal lane and a distinct output lease are available;
  // the publication mailbox remains single-current and will serialize completed results.
  const bool sourceBearingVideo = input.videoExpected && input.videoFrame &&
                                 input.videoFrame->IsValid();
  if (pq ? (!m_native.pqOutput || !m_native.pqOutput->HasExecutionCapacity(sourceBearingVideo) ||
            !m_native.pqPresentation)
         : (!m_native.output || !m_native.output->AvailableNormalLane() ||
            !m_native.output->Targets().HasFreeTarget() || !m_native.presentation))
    return false;
  if (hasPendingAdmission)
  {
    if (selectedProgressiveSdrDependencyQualified && !pq && input.videoFrame &&
        !input.videoFrame->fieldOperation && !input.videoFrame->candidateAuthorization &&
        !input.videoFrame->candidateInputRetentionLease &&
        input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR)
      input.selectedSdrDependencyContinuation = ticket;
    return m_frameCoordinator->ProgressOwnerSelectedSecondTransaction(input) ==
           VulkanRuntimeFrameCoordinatorStatus::PENDING;
  }
  // An exact selected-source continuation cannot fall through to current-source GUI
  // refresh or exceptional input admission. The ordinary owner entry is unchanged.
  if (selectedContinuationOnly &&
      (!requiredSource || !selectedProgressiveSdrDependencyQualified || pq || !input.videoFrame ||
       input.videoFrame->fieldOperation || input.videoFrame->candidateAuthorization ||
       input.videoFrame->candidateInputRetentionLease ||
       input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
       !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input)))
    return false;
  // Capacity or a wake is not composition demand. The coordinator already owns the
  // source and GUI-content witnesses; do not acquire leases for an unchanged tuple.
  if (m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
  {
    if (selectedProgressiveSdrDependencyQualified && !pq && input.videoFrame &&
        !input.videoFrame->fieldOperation && !input.videoFrame->candidateAuthorization &&
        !input.videoFrame->candidateInputRetentionLease &&
        input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR)
      input.selectedSdrDependencyContinuation = ticket;
    return m_frameCoordinator->ProgressAccepted(input) ==
           VulkanRuntimeFrameCoordinatorStatus::PENDING;
  }
  if (m_frameCoordinator->HasEligibleCurrentGuiRefresh(input))
    return m_frameCoordinator->ProgressCurrentGuiRefresh(input) ==
           VulkanRuntimeFrameCoordinatorStatus::PENDING;
  return false;
}

bool VulkanRuntimeBundle::ProgressNativeFrameWork(
    VulkanNativeProgressOrigin origin,
    uint64_t diagnosticOpportunityIdentity,
    NativeVideoAdmissionObservation* admission) noexcept
{
  return ProgressNativeFrameWork(NativeFrameProgressMode::NORMAL, origin,
                                 diagnosticOpportunityIdentity, admission);
}

std::optional<VulkanRuntimeFrameCoordinatorStatus>
VulkanRuntimeBundle::ReconcilePendingGuiOnlySdrForPresentRender(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !IsActive() || m_videoFrameExpected ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      m_pqOutputContract || m_outputTransform.surfaceEncoding !=
                                KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_native.output || !m_native.composition || !m_frameCoordinator ||
      !m_frameCoordinator->HasPendingGuiOnlySdr())
    return std::nullopt;

  // Reconcile exactly the accepted transaction once. The coordinator uses its existing
  // nonblocking completion queries and owns publication/lease transitions. It cannot acquire
  // a WSI image or issue native presentation from this call.
  return m_frameCoordinator->Reconcile(diagnosticOpportunityIdentity);
}

std::optional<VulkanRuntimeFrameCoordinatorStatus>
VulkanRuntimeBundle::ReconcilePendingGuiOnlyPqForPresentRender(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const bool fusedOutputPending = m_native.pqOutput &&
      (m_native.pqOutput->HasNormalOutputLease() ||
       m_native.pqOutput->HasNormalCompletedResult());
  if (!IsActive() || !m_nativeReady || m_videoFrameExpected || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      !m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      !m_native.gui || !m_native.gui->Frame().HasDefinedContent() || !m_native.pqOutput ||
      !m_native.pqPresentation || m_native.pqPresentation->IsPending() ||
      m_native.pqPresentation->HasOutstandingOwnership() || !m_frameCoordinator ||
      !m_frameCoordinator->HasPendingGuiOnlyPq() ||
      m_native.pqOutput->Publication().HasCurrent() ||
      !m_native.pqOutput->HasPublicationCapacity() ||
      !fusedOutputPending)
    return std::nullopt;

  // The coordinator owns the accepted fused output execution and its exact reconciliation.
  // The caller owns the physical target qualification and retains all native issue authority.
  const auto status = m_frameCoordinator->Reconcile(diagnosticOpportunityIdentity);
  const auto& publication = m_native.pqOutput->Publication().Current();
  if (KODI::UTILS::FlightRecorderIsEnabled() && publication && publication->IsValid() &&
      !publication->videoSourceIdentity)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                  PUBLICATION_OWNER_TRANSITION),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(NativeFrameProgressMode::NORMAL),
         static_cast<uint64_t>(VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ),
         m_ownerInstanceIdentity.value, m_generation, publication->publicationGeneration,
         publication->view.handle.poolGeneration, publication->view.handle.slot,
         publication->view.handle.slotGeneration, publication->view.handle.targetGeneration,
         publication->view.handle.imageGeneration, publication->completion.timelineValue});
  }
  return status;
}

std::optional<VulkanRuntimeFrameCoordinatorStatus>
VulkanRuntimeBundle::ObserveFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !IsActive() || !binding.IsValid() ||
      binding.runtime.owner != m_ownerInstanceIdentity ||
      binding.runtime.runtimeGeneration != m_generation ||
      binding.target.generation.value != m_pendingPresentationGeneration ||
      binding.target.identity != m_presentationTargetIdentity || m_videoFrameExpected ||
      m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_frameCoordinator || !m_native.output || !m_native.composition ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()))
    return std::nullopt;

  // A pre-first-present candidate can have an unread completed GUI publication from an older
  // GUI snapshot occupying its one-slot SDR mailbox while the exact current snapshot is still
  // GPU-pending. The candidate has no native presentation authority yet, and the publication
  // owner confirms there are no readers and that the output contract is unchanged before it
  // retires that superseded result. Never discard an output with different metadata, a source,
  // an outstanding reader, or a matching GUI snapshot.
  if (m_frameCoordinator->RetireSupersededFirstCandidateGuiOnlySdrPublication(binding))
    m_lastPresentedOutput.reset();
  if (!m_frameCoordinator->CanObserveFirstCandidateGuiOnlySdr(binding))
    return std::nullopt;

  return m_frameCoordinator->ObserveFirstCandidateGuiOnlySdr(
      binding, diagnosticOpportunityIdentity);
}

bool VulkanRuntimeBundle::CanAdoptPublishedFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) const noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !IsActive() || !binding.IsValid() ||
      binding.runtime.owner != m_ownerInstanceIdentity ||
      binding.runtime.runtimeGeneration != m_generation ||
      binding.target.generation.value != m_pendingPresentationGeneration ||
      binding.target.identity != m_presentationTargetIdentity || m_videoFrameExpected ||
      m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_frameCoordinator || !m_native.output || !m_native.composition ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()))
    return false;
  return m_frameCoordinator->CanAdoptPublishedFirstCandidateGuiOnlySdr(binding);
}

bool VulkanRuntimeBundle::IsFirstCandidateGuiOnlySdrOutputReady(
    const VulkanFirstCandidateSdrBinding& binding) const noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !IsActive() || !binding.IsValid() ||
      binding.runtime.owner != m_ownerInstanceIdentity ||
      binding.runtime.runtimeGeneration != m_generation ||
      binding.target.generation.value != m_pendingPresentationGeneration ||
      binding.target.identity != m_presentationTargetIdentity || m_videoFrameExpected ||
      m_pqOutputContract ||
      m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_frameCoordinator || !m_native.output || !m_native.composition)
    return false;
  return m_frameCoordinator->IsFirstCandidateGuiOnlySdrOutputReady(binding);
}

bool VulkanRuntimeBundle::AdoptPublishedFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  return CanAdoptPublishedFirstCandidateGuiOnlySdr(binding) &&
         m_frameCoordinator->AdoptPublishedFirstCandidateGuiOnlySdr(binding);
}

bool VulkanRuntimeBundle::CancelFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  if (!binding.IsValid() || binding.runtime.owner != m_ownerInstanceIdentity ||
      binding.runtime.runtimeGeneration != m_generation || !m_frameCoordinator)
    return false;
  return m_frameCoordinator->CancelFirstCandidateGuiOnlySdr(binding);
}

void VulkanRuntimeBundle::ProgressNativeVideoGraphDetach() noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE || !m_native.video)
    return;

  // Graph detachment is the exact owner event that revokes source-bearing output still held in
  // the coordinator ledger. Its accepted commands retain their GPU and source leases until the
  // exact completion allows their unpublished targets to retire.
  if (m_frameCoordinator &&
      !m_frameCoordinator->RevokePendingVideoTransactionsForDetach(*m_native.video))
    return;

  // A queued VIDEO_GUI preparation belongs to the exact producer/ticket that is being detached.
  // Once RenderManager has revoked that authority, its immutable transaction must still be
  // reconciled through GPU completion and its leases released before the graph can detach. This
  // path intentionally needs no RenderManager pointer: detachment itself is the revocation edge.
  if (m_frameCoordinator &&
      m_frameCoordinator->ProgressQueuedVideoGuiPreparationForDetach() !=
          VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return;

  ProgressNativeFrameWork(NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN,
                          VulkanNativeProgressOrigin::VIDEO_GRAPH_DETACH);
}

bool VulkanRuntimeBundle::ProgressNativeFrameWork(
    NativeFrameProgressMode mode,
    VulkanNativeProgressOrigin origin,
    uint64_t diagnosticOpportunityIdentity,
    NativeVideoAdmissionObservation* admission) noexcept
{
  if (admission)
    *admission = {};
  if (m_frameCoordinator)
    m_frameCoordinator->ProgressFirstCandidateSdrCancellation();
  struct PqPublicationIdentity
  {
    VulkanOutputTargetHandle handle;
    uint64_t publicationGeneration{};
  };
  const auto currentPqPublication = [this]() -> std::optional<PqPublicationIdentity> {
    if (!m_native.pqOutput || !m_native.pqOutput->Publication().Current())
      return std::nullopt;
    const auto& publication = *m_native.pqOutput->Publication().Current();
    return PqPublicationIdentity{publication.view.handle, publication.publicationGeneration};
  };
  const auto pqPublicationAtEntry = currentPqPublication();
  const auto sdrPublicationAtEntry =
      m_native.output && m_native.output->Publication().Current()
          ? std::optional{m_native.output->Publication().Current()->view.handle}
          : std::nullopt;
  const bool progressFlightEnabled = KODI::UTILS::FlightRecorderIsEnabled();
  auto progressSource = progressFlightEnabled && m_frameCoordinator
                            ? m_frameCoordinator->InputVideoSourceForDiagnostics()
                            : std::nullopt;
  auto progressTicket = progressFlightEnabled && m_frameCoordinator
                            ? m_frameCoordinator->InputVideoWorkTicketForDiagnostics()
                            : std::nullopt;
  if (progressFlightEnabled && !progressSource && m_presentedVideoFrame)
  {
    progressSource = m_presentedVideoFrame->source;
    progressTicket = m_presentedVideoFrame->workTicket;
  }
  const int progressEntryCoordinatorState =
      progressFlightEnabled && m_frameCoordinator
          ? static_cast<int>(m_frameCoordinator->State()) : -1;
  const int progressEntryCompositionState =
      -1;
  const int progressEntryPqState = -1; // retired split PQ executor
  const int progressEntryGuiState =
      progressFlightEnabled && m_native.gui
          ? static_cast<int>(m_native.gui->Frame().State()) : -1;
  const int progressEntryOutputState = -1; // retired split SDR executor
  const int progressEntryPresentationPending =
      progressFlightEnabled && m_native.presentation
          ? static_cast<int>(m_native.presentation->Coordinator().IsPending()) : -1;
  if (progressFlightEnabled)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        1, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                     RUNTIME_PROGRESS_OWNER_ENTRY),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(mode),
         static_cast<uint64_t>(origin), m_ownerInstanceIdentity.value, m_generation,
         static_cast<uint64_t>(m_state) + 1,
         static_cast<uint64_t>(progressEntryCoordinatorState + 1),
         static_cast<uint64_t>(progressEntryGuiState + 1),
         static_cast<uint64_t>(progressEntryCompositionState + 1),
         static_cast<uint64_t>(progressEntryPqState + 1),
         static_cast<uint64_t>(progressEntryOutputState + 1),
         static_cast<uint64_t>(progressEntryPresentationPending + 1)});
  }
  KODI::UTILS::FlightDiagnosticSpan progressSpan(
      KODI::UTILS::FlightGuiPathReason::PROGRESS_NATIVE_FRAME_WORK,
      {progressSource ? progressSource->epoch : 0,
       progressSource ? progressSource->sequence : 0,
       progressSource ? progressSource->timelineGeneration : 0,
       progressTicket ? progressTicket->identity.authorityGeneration : 0,
       progressTicket ? progressTicket->identity.value : 0, m_generation,
       static_cast<uint64_t>(mode), static_cast<uint64_t>(origin),
       static_cast<uint64_t>(progressEntryCoordinatorState + 1)});
  uint64_t progressFlags{};
  int progressResult = -1;
  int progressReconcileResult = -1;
  int progressStartResult = -1;
  const auto recordProgressFlight = [&]() noexcept {
    if (!progressFlightEnabled)
      return;
    const auto pqPublicationAtExit = currentPqPublication();
    const auto* const publishedPq =
        m_native.pqOutput && m_native.pqOutput->Publication().Current()
            ? &*m_native.pqOutput->Publication().Current()
            : nullptr;
    const bool sourceLessGuiPublicationTransition =
        pqPublicationAtExit && publishedPq && publishedPq->IsValid() &&
        !publishedPq->videoSourceIdentity &&
        (!pqPublicationAtEntry ||
         pqPublicationAtEntry->handle != pqPublicationAtExit->handle ||
         pqPublicationAtEntry->publicationGeneration !=
             pqPublicationAtExit->publicationGeneration);
    if (sourceLessGuiPublicationTransition)
    {
      // The PQ graph's publication is the authoritative handoff. Keep the progress origin and
      // its opportunity identity separate: renderer-begin, candidate and drain work do not
      // acquire a fabricated PresentRender identity. Native presentation remains exclusively
      // with WinSystem's existing exact-target-qualified presenter.
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                    PUBLICATION_OWNER_TRANSITION),
          {diagnosticOpportunityIdentity, static_cast<uint64_t>(mode),
           static_cast<uint64_t>(origin), m_ownerInstanceIdentity.value, m_generation,
           publishedPq->publicationGeneration, publishedPq->view.handle.poolGeneration,
           publishedPq->view.handle.slot, publishedPq->view.handle.slotGeneration,
           publishedPq->view.handle.targetGeneration, publishedPq->view.handle.imageGeneration,
           publishedPq->completion.timelineValue});
    }
    const int coordinatorExit =
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1;
    const int compositionExit =
        -1;
    const int pqExit = -1; // retired split PQ executor
    const int guiExit = m_native.gui ? static_cast<int>(m_native.gui->Frame().State()) : -1;
    const int outputExit = -1; // retired split SDR executor
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(progressResult + 1),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  RUNTIME_PROGRESS_OWNER_STOP),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(mode),
         static_cast<uint64_t>(origin), m_ownerInstanceIdentity.value, m_generation,
         static_cast<uint64_t>(progressEntryCoordinatorState + 1),
         static_cast<uint64_t>(coordinatorExit + 1),
         static_cast<uint64_t>(progressEntryGuiState + 1),
         static_cast<uint64_t>(guiExit + 1),
         static_cast<uint64_t>(progressEntryCompositionState + 1),
         static_cast<uint64_t>(compositionExit + 1),
         static_cast<uint64_t>(progressReconcileResult + 1) |
             (static_cast<uint64_t>(progressStartResult + 1) << 16U) |
             (static_cast<uint64_t>(progressEntryPqState + 1) << 32U) |
             (static_cast<uint64_t>(pqExit + 1) << 40U) |
             (static_cast<uint64_t>(progressEntryOutputState + 1) << 48U) |
             (static_cast<uint64_t>(outputExit + 1) << 56U)});
    if (!progressSource || !progressSource->IsPresentationAdmissible())
      return;
    uint64_t flags = progressFlags;
    if ((flags & (uint64_t{1} << 0)) &&
        coordinatorExit == static_cast<int>(VulkanRuntimeFrameCoordinatorStatus::COMPLETE) &&
        m_native.pqOutput && m_native.pqOutput->HasExecutionCapacity(true) &&
        (m_videoFrameExpected || !m_native.pqOutput->Publication().HasCurrent()) &&
        (IsVideoOnlyDiagnosticActive() ||
         (m_native.gui && m_native.gui->Frame().HasDefinedContent())) &&
        m_videoFrameExpected && m_presentedVideoFrame && m_presentedVideoFrame->IsValid() &&
        m_realizationGeneration != 0)
      flags |= uint64_t{1} << 10;
    if (m_native.pqOutput)
    {
      if (m_native.pqOutput->Publication().HasCurrent())
        flags |= uint64_t{1} << 7;
      if (m_native.pqOutput->HasNormalOutputLease())
        flags |= uint64_t{1} << 8;
      if (m_native.pqOutput->HasNormalCompletedResult())
        flags |= uint64_t{1} << 9;
    }
    flags |= static_cast<uint64_t>(progressEntryCompositionState & 0xf) << 17;
    flags |= static_cast<uint64_t>(compositionExit & 0xf) << 21;
    flags |= static_cast<uint64_t>(progressEntryGuiState & 0xf) << 25;
    flags |= static_cast<uint64_t>((m_native.gui ? static_cast<int>(m_native.gui->Frame().State()) : -1) &
                                   0xf)
             << 29;
    flags |= static_cast<uint64_t>(progressEntryPqState & 0xf) << 33;
    flags |= static_cast<uint64_t>(pqExit & 0xf) << 37;
    flags |= static_cast<uint64_t>(m_frameCoordinator
                                       ? m_frameCoordinator->LastCompositionDecisionForDiagnostics() & 0xff
                                       : 0)
             << 41;
    flags |= static_cast<uint64_t>((progressReconcileResult + 1) & 0x7f) << 49;
    flags |= static_cast<uint64_t>((progressStartResult + 1) & 0xf) << 57;
    // Keep every owner opportunity while the recorder is enabled. Repeated identical
    // states are important evidence for distinguishing no call from a blocked call.
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(progressResult < 0 ? 0 : progressResult),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::RUNTIME_PROGRESS_CALL),
        {progressSource->epoch, progressSource->sequence, progressSource->timelineGeneration,
         progressTicket ? progressTicket->identity.authorityGeneration : 0,
         progressTicket ? progressTicket->identity.value : 0, m_ownerInstanceIdentity.value,
         m_generation, static_cast<uint64_t>(mode) |
                           (static_cast<uint64_t>(origin) << 16),
         static_cast<uint64_t>(progressEntryCoordinatorState + 1),
         static_cast<uint64_t>(coordinatorExit + 1), flags,
         static_cast<uint64_t>(progressResult + 1)});
    progressSpan.SetResult(static_cast<uint16_t>(progressResult + 1));
    progressSpan.SetFact(8, flags);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(progressResult + 1),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::PROGRESS_NATIVE_FRAME_WORK),
        {progressSpan.Identity(), 0, progressSource->epoch, progressSource->sequence,
         progressSource->timelineGeneration,
         progressTicket ? progressTicket->identity.authorityGeneration : 0,
         progressTicket ? progressTicket->identity.value : 0, m_ownerInstanceIdentity.value,
         m_generation, static_cast<uint64_t>(mode), static_cast<uint64_t>(origin), flags});
  };
  FlightScopeExit progressFlightScope{recordProgressFlight};

  if (m_frameCoordinator && m_native.video &&
      m_frameCoordinator->HasPendingVideoGraphAttachment() &&
      m_frameCoordinator->PendingVideoGraphRuntimeGeneration() != m_generation)
  {
    const uint64_t requestedGeneration =
        m_frameCoordinator->PendingVideoGraphRuntimeGeneration();
    if (m_frameCoordinator->CancelPendingVideoGraph(*m_native.video))
    {
      m_native.video->Invalidate();
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGWARNING,
          "VULKAN-VIDEO-ATTACH state=CANCELLED reason=RUNTIME_GENERATION_CHANGED "
          "requestedGeneration={} currentGeneration={}",
          requestedGeneration, m_generation);
    }
  }
  const auto coordinatorState = m_frameCoordinator
                                    ? static_cast<int>(m_frameCoordinator->State())
                                    : -1;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_BEGIN mode={} runtimeState={} active={} "
      "gui={} coordinator={} coordinatorState={} videoPending={} videoActive={} "
      "presentationPending={}",
      static_cast<int>(mode), static_cast<int>(m_state), IsActive(), m_native.gui != nullptr,
      m_frameCoordinator != nullptr, coordinatorState,
      m_native.video && m_native.video->HasPendingSubmission(),
      m_native.video && m_native.video->ProducerTransactionMayBeActive(),
      m_native.presentation && m_native.presentation->Coordinator().IsPending());
  if (Foundation())
    Foundation()->Retirement().Poll();
  const bool candidateExecution = mode == NativeFrameProgressMode::CANDIDATE_EXECUTION;
  const bool candidateExecutionStateOpen =
      m_state == VulkanRuntimeState::PREPARING ||
      (m_state == VulkanRuntimeState::READY && m_candidateFirstVideoFrame.has_value());
  const bool candidateExecutionOutputReady = RequiresCandidateVideoExecution();
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING) ||
      (mode == NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN && !IsActive()) ||
      mode == NativeFrameProgressMode::PRESENTATION_OWNER ||
      (candidateExecution &&
       (!candidateExecutionStateOpen || !m_native.video ||
        !candidateExecutionOutputReady)) ||
      !m_native.gui || !m_frameCoordinator)
  {
    if (progressFlightEnabled)
    {
      uint64_t failed{};
      const auto fail = [&failed](unsigned bit, bool value) {
        if (value)
          failed |= uint64_t{1} << bit;
      };
      fail(0, mode == NativeFrameProgressMode::NORMAL && !IsActive());
      fail(1, mode == NativeFrameProgressMode::DRAIN &&
                  m_state != VulkanRuntimeState::QUIESCING);
      fail(2, mode == NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN && !IsActive());
      fail(3, mode == NativeFrameProgressMode::PRESENTATION_OWNER);
      fail(4, candidateExecution && !candidateExecutionStateOpen);
      fail(5, candidateExecution && !m_native.video);
      fail(6, candidateExecution && !candidateExecutionOutputReady);
      fail(7, candidateExecution &&
                  m_outputPolicy &&
                  m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
                  !HasQualifiedPrePresentationSdrVideoOutput());
      fail(8, !m_native.gui);
      fail(9, !m_frameCoordinator);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(failed),
          static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                    RUNTIME_PROGRESS_INITIAL_SKIP),
          {diagnosticOpportunityIdentity, static_cast<uint64_t>(mode),
           static_cast<uint64_t>(origin), static_cast<uint64_t>(m_state) + 1,
           static_cast<uint64_t>(IsActive()), failed,
           static_cast<uint64_t>(m_native.gui != nullptr),
           static_cast<uint64_t>(m_frameCoordinator != nullptr),
           static_cast<uint64_t>(m_native.video != nullptr),
           static_cast<uint64_t>(m_native.pqOutput != nullptr),
           static_cast<uint64_t>(m_native.pqPresentation != nullptr),
           static_cast<uint64_t>(progressEntryCoordinatorState + 1)});
    }
    if (progressFlightEnabled)
      progressResult = -2; // exact skip predicates are in the owner-entry snapshot and gate below
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_SKIPPED mode={} runtimeState={} active={} "
        "gui={} coordinator={}",
        static_cast<int>(mode), static_cast<int>(m_state), IsActive(), m_native.gui != nullptr,
        m_frameCoordinator != nullptr);
    return false;
  }

  const auto videoDiagnosticMode = GetVulkanVideoDiagnosticMode();
  // The qualified candidate execution route establishes video participation before the
  // frame bridge has published a picture. A temporarily absent playback observation must
  // not admit a source-less composition into this VIDEO_GUI successor's output graph.
  // Keep the bridge's actual expectation and exact frame/ticket validation independent.
  const bool participantVideoExpected = candidateExecution || m_videoFrameExpected;
  const bool videoOnly = participantVideoExpected &&
                         videoDiagnosticMode == VulkanVideoDiagnosticMode::VIDEO_ONLY;
  if (!m_videoDiagnosticModeRecorded)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        videoDiagnosticMode == VulkanVideoDiagnosticMode::VIDEO_ONLY ? 2 : 1, 0,
        {m_generation, m_ownerInstanceIdentity.value,
         static_cast<uint64_t>(videoDiagnosticMode)});
    m_videoDiagnosticModeRecorded = true;
  }
  // Quiescence withdraws native issue authority. Drain a submitted copy or advance the
  // exact cancellation before GUI work can return early. In particular, a refused or
  // pending cancellation must never enter ordinary Reconcile(), which can resume an
  // acquire and submit another native present.
  if (mode == NativeFrameProgressMode::DRAIN && m_native.pqPresentation)
  {
    if (m_native.pqPresentation->HasSubmittedPresentationWork())
      static_cast<void>(m_native.pqPresentation->Reconcile());
    else
      static_cast<void>(m_native.pqPresentation->CancelPendingAcquire());
  }
  // Poll is lifetime reconciliation, not new GUI rendering. Keep draining any GUI work
  // admitted before the VIDEO_ONLY boundary so its completion/read leases cannot be stranded.
  const auto guiPoll = m_native.gui->Frame().Poll();
  const int guiPollStatus = static_cast<int>(guiPoll);
  if (progressFlightEnabled)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(guiPollStatus),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  RUNTIME_PROGRESS_GUI_POLL),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(progressEntryGuiState + 1),
         static_cast<uint64_t>(m_native.gui->Frame().State()) + 1,
         static_cast<uint64_t>(guiPoll),
         static_cast<uint64_t>(m_native.gui->Frame().HasDefinedContent()),
         m_frameCoordinator ? static_cast<uint64_t>(m_frameCoordinator->State()) + 1 : 0,
         0,
         0,
         0,
         0, // retired split SDR executor
         static_cast<uint64_t>(m_native.output &&
                               m_native.output->Publication().Current().has_value()),
         static_cast<uint64_t>(m_native.presentation &&
                               m_native.presentation->Coordinator().IsPending())});
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH GUI_PROGRESS status={}", guiPollStatus);

  auto input = MakeRuntimeFrameInput();
  input.videoExpected = participantVideoExpected;
  input.allowRejectedPqVideoRetirement =
      mode == NativeFrameProgressMode::NORMAL && IsActive() && m_native.pqOutput &&
      !m_videoGraphDetachPending && !m_unsubmittedPresentationRevoked &&
      GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::NORMAL;
  // A correlated candidate's T is immutable. Do not admit a later picture and replace the
  // first composed output while the exact T output is still in flight. Existing accepted GPU
  // work and its leases continue to reconcile normally; only NEW composition admission is
  // suppressed. Unlike the previous v4 gate, this never compares two moving publications.
  if (mode == NativeFrameProgressMode::CANDIDATE_EXECUTION &&
      !CanAdmitCandidateVideoSourceAfterSealing(
          m_sealedFirstCandidateCompositionSource,
          input.videoFrame ? std::optional{input.videoFrame->source} : std::nullopt))
    input.videoFrame.reset();
  if (mode == NativeFrameProgressMode::CANDIDATE_EXECUTION && m_realizationGeneration == 0)
    input.realizationGeneration = OutputRealizationGenerationForExecution();
  input.compositionMode = !input.videoExpected ? VulkanCompositionMode::GUI_ONLY
                          : videoOnly ? VulkanCompositionMode::VIDEO_ONLY
                                      : VulkanCompositionMode::VIDEO_GUI;
  if (mode == NativeFrameProgressMode::NORMAL && IsActive() && !input.videoExpected &&
      m_native.wayland && m_native.wayland->Target().IsReady())
    input.ordinaryGuiDemandTarget = m_native.wayland->Target().Identity();

  auto* const gui = CServiceBroker::GetGUI();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (gui && winSystem)
  {
    const int activeWindow = gui->GetWindowManager().GetActiveWindow();
    const bool fullscreenVideo = winSystem->GetGfxContext().IsFullScreenVideo();
    if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
            KODI::UTILS::VulkanBackgroundVideoTraceSite::RUNTIME_INPUT, activeWindow,
            fullscreenVideo))
    {
      const auto& frame = input.videoFrame;
      CLog::Log(LOGDEBUG,
                "VULKAN-BACKGROUND-VIDEO stage=RUNTIME_INPUT owner={} runtimeGeneration={} "
                "window={} fullscreenVideo={} videoExpected={} compositionMode={} "
                "videoInputAvailable={} frame={}:{}:{} ticket={} guiContentAvailable={} "
                "frameCoordinatorState={}",
                m_ownerInstanceIdentity.value, m_generation, activeWindow, fullscreenVideo,
                input.videoExpected, static_cast<int>(input.compositionMode), frame.has_value(),
                frame ? frame->source.epoch : 0, frame ? frame->source.sequence : 0,
                frame ? frame->source.timelineGeneration : 0,
                frame && frame->workTicket ? frame->workTicket->identity.value : 0,
                m_native.gui && m_native.gui->Frame().HasCurrentContent(),
                m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1);
    }
  }

  if (progressFlightEnabled && progressEntryCoordinatorState !=
          static_cast<int>(VulkanRuntimeFrameCoordinatorStatus::PENDING) &&
      input.videoFrame)
  {
    progressSource = input.videoFrame->source;
    progressTicket = input.videoFrame->workTicket;
  }
  if (progressFlightEnabled && progressEntryCoordinatorState ==
      static_cast<int>(VulkanRuntimeFrameCoordinatorStatus::PENDING))
    progressFlags |= uint64_t{1} << 0;

  const bool noPresentationInFlight =
      (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()) &&
      (!m_native.pqPresentation || !m_native.pqPresentation->HasOutstandingOwnership());
  const bool retiringUnpresentedCandidate =
      mode == NativeFrameProgressMode::DRAIN && m_unpresentedCandidateRetirementAuthorized;
  // A revoked selection cannot admit a consumer. Retire the bridge's exact
  // completed lease even if the last selected video input was never consumed.
  if (retiringUnpresentedCandidate && noPresentationInFlight &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_native.gui->Frame().HasUnconsumedCompletedLease())
  {
    VulkanGuiTargetSlotIdentity releasedIdentity;
    const auto status =
        m_native.gui->Frame().ReleaseUnpresentedContentLease(releasedIdentity);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? LOGINFO : LOGWARNING,
        "VULKAN-GUI-PROGRESS phase=ABANDONED_VIDEO_CANDIDATE_GUI_LEASE result={} "
        "owner={} runtimeGeneration={} drawableGeneration={} poolGeneration={} "
        "targetGeneration={} slot={} slotGeneration={} executionGeneration={} "
        "coordinatorState={} "
        "videoInputUnconsumed={} presentationInFlight=false poolStatus={}",
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? "RELEASED" : "WAITING",
        m_ownerInstanceIdentity.value, m_generation, m_presentationTargetIdentity.drawable.value,
        releasedIdentity.poolGeneration, releasedIdentity.targetGeneration, releasedIdentity.slot,
        releasedIdentity.slotGeneration, releasedIdentity.executionContext.contextGeneration,
        static_cast<int>(m_frameCoordinator->State()),
        m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input), static_cast<int>(status));
    if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
      return false;
  }

  // A canceled, never-presented GUI-only candidate can own a completed GUI lease even after
  // every GPU command has completed. There is no presentation consumer for that exact content:
  // its Wayland target was never made ready. Retire the unconsumed lease instead of feeding it
  // into a fresh composition while draining, which would create new work and prevent quiescence.
  if (mode == NativeFrameProgressMode::DRAIN && !m_unsubmittedPresentationRevoked &&
      !m_videoFrameExpected && m_frameCoordinator->State() ==
                                   VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_native.wayland && !m_native.wayland->Target().IsReady() && noPresentationInFlight &&
      m_native.gui->Frame().HasUnconsumedCompletedLease())
  {
    auto lease = m_native.gui->Frame().TakeCompletedLease();
    const auto identity = lease ? lease->Identity() : VulkanGuiTargetSlotIdentity{};
    const auto status = lease ? m_native.gui->Targets().ReleaseUnconsumed(*lease)
                              : VulkanGuiTargetPoolStatus::INVALID_LEASE;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? LOGINFO : LOGWARNING,
        "VULKAN-GUI-PROGRESS phase=UNPRESENTABLE_CANDIDATE_LEASE_RETIRE result={} "
        "owner={} runtimeGeneration={} targetGeneration={} drawableGeneration={} "
        "poolGeneration={} slot={} slotGeneration={} executionGeneration={} poolStatus={}",
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? "RELEASED" : "PENDING",
        m_ownerInstanceIdentity.value, m_generation, identity.targetGeneration,
        m_presentationTargetIdentity.drawable.value, identity.poolGeneration, identity.slot,
        identity.slotGeneration, identity.executionContext.contextGeneration,
        static_cast<int>(status));
    return false;
  }

  if (m_unsubmittedPresentationRevoked)
  {
    const auto* const realization = m_realizationKey ? &*m_realizationKey : nullptr;
    const bool exactObsoleteRuntime =
        m_state == VulkanRuntimeState::QUIESCING && m_supersededTargetGeneration &&
        m_supersededTargetIdentity &&
        *m_supersededTargetGeneration ==
            KODI::VIDEO::PresentationTargetGeneration{m_pendingPresentationGeneration} &&
        *m_supersededTargetIdentity == m_presentationTargetIdentity && realization &&
        realization->drawable == m_supersededTargetIdentity->drawable && m_native.gui &&
        m_supersededGuiPoolGeneration != 0 &&
        m_native.gui->Targets().PoolGeneration() == m_supersededGuiPoolGeneration;
    if (!exactObsoleteRuntime)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-GUI-PROGRESS phase=OBSOLETE_RUNTIME_GATE result=REJECTED "
          "reason=SUPERSESSION_IDENTITY_MISMATCH owner={} runtimeGeneration={} "
          "runtimeState={} ptaGeneration={} drawableGeneration={} guiPoolGeneration={}",
          m_ownerInstanceIdentity.value, m_generation, RuntimeStateName(m_state),
          m_pendingPresentationGeneration, m_presentationTargetIdentity.drawable.value,
          m_native.gui ? m_native.gui->Targets().PoolGeneration() : 0);
      return false;
    }

    if (!m_obsoleteCompletionDrainedLogged && m_native.gui->Frame().HasDefinedContent())
    {
      CLog::Log(LOGINFO,
                "VULKAN-GUI-PROGRESS phase=OBSOLETE_COMPLETION_DRAINED owner={} "
                "runtimeGeneration={} ptaGeneration={} drawableGeneration={} "
                "guiPoolGeneration={} pollStatus={} contentPresentationCurrent=false",
                m_ownerInstanceIdentity.value, m_generation,
                m_supersededTargetGeneration->value,
                m_supersededTargetIdentity->drawable.value, m_supersededGuiPoolGeneration,
                guiPollStatus);
      m_obsoleteCompletionDrainedLogged = true;
    }

    // A previously submitted composition may still own the GUI slot. Reconcile and discard that
    // exact transaction first; only then can an unconsumed GUI_COMPLETE lease be retired.
    // Neither result is eligible for PQ output or presentation after drawable supersession.
    if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
      static_cast<void>(m_frameCoordinator->Reconcile(diagnosticOpportunityIdentity));
    // Completion may leave a GUI_COMPLETE slot marked as current content. That content is
    // deliberately unusable after drawable supersession, but its pool lease still counts as
    // outstanding runtime ownership. Acquire and release that exact unconsumed lease so drain
    // can prove quiescence without composing or presenting the stale image.
    if (m_obsoleteCompletionDrainedLogged && !m_obsoleteGuiContentReleased)
    {
      auto obsoleteGuiContent = m_native.gui->Frame().TakeCompletedLease();
      if (!obsoleteGuiContent)
        obsoleteGuiContent = m_native.gui->Targets().AcquireCurrentContentLease();
      if (!obsoleteGuiContent ||
          m_native.gui->Targets().ReleaseUnconsumed(*obsoleteGuiContent) !=
              VulkanGuiTargetPoolStatus::ACQUIRED)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-GUI-PROGRESS phase=OBSOLETE_GUI_CONTENT_RELEASE result=PENDING "
            "reason=EXACT_UNCONSUMED_LEASE_UNAVAILABLE owner={} runtimeGeneration={} "
            "ptaGeneration={} drawableGeneration={} guiPoolGeneration={}",
            m_ownerInstanceIdentity.value, m_generation, m_supersededTargetGeneration->value,
            m_supersededTargetIdentity->drawable.value, m_supersededGuiPoolGeneration);
        return false;
      }
      m_obsoleteGuiContentReleased = true;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-PROGRESS phase=OBSOLETE_GUI_CONTENT_RELEASE result=RELEASED "
          "owner={} runtimeGeneration={} ptaGeneration={} drawableGeneration={} "
          "guiPoolGeneration={} contentPresentationCurrent=false",
          m_ownerInstanceIdentity.value, m_generation, m_supersededTargetGeneration->value,
          m_supersededTargetIdentity->drawable.value, m_supersededGuiPoolGeneration);
    }

    if (m_native.pqOutput)
    {
      const auto& publication = m_native.pqOutput->Publication().Current();
      if (publication)
      {
        if (!publication->IsValid() || publication->candidate != m_ownerInstanceIdentity ||
            publication->runtimeGeneration != m_generation ||
            publication->executionContext != m_native.pqOutput->ExecutionContext())
        {
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGERROR,
              "VULKAN-GUI-PROGRESS phase=OBSOLETE_OUTPUT_RETIRE result=REJECTED "
              "reason=PUBLICATION_IDENTITY_MISMATCH owner={} runtimeGeneration={}",
              m_ownerInstanceIdentity.value, m_generation);
          return false;
        }
        auto obsoleteOutput = m_native.pqOutput->Publication().Take();
        if (!obsoleteOutput ||
            obsoleteOutput->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
        {
          if (obsoleteOutput)
            static_cast<void>(m_native.pqOutput->Publication().Publish(std::move(*obsoleteOutput)));
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGWARNING,
              "VULKAN-GUI-PROGRESS phase=OBSOLETE_OUTPUT_RETIRE result=PENDING "
              "reason=EXACT_OUTPUT_LEASE_NOT_RETIRED owner={} runtimeGeneration={}",
              m_ownerInstanceIdentity.value, m_generation);
          return false;
        }
      }
    }
    if (m_native.output && m_native.output->Publication().Current() &&
        (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()))
      static_cast<void>(m_native.output->Publication().Retire());

    if (!m_obsoleteCompositionSuppressedLogged)
    {
      CLog::Log(LOGINFO,
                "VULKAN-GUI-PROGRESS phase=OBSOLETE_COMPOSITION_SUPPRESSED owner={} "
                "runtimeGeneration={} runtimeState={} ptaGeneration={} drawableGeneration={} "
                "guiPoolGeneration={} coordinatorState={} pqPublicationCurrent={} "
                "next=EXACT_RUNTIME_RETIREMENT",
                m_ownerInstanceIdentity.value, m_generation, RuntimeStateName(m_state),
                m_supersededTargetGeneration->value,
                m_supersededTargetIdentity->drawable.value, m_supersededGuiPoolGeneration,
                static_cast<int>(m_frameCoordinator->State()),
                m_native.pqOutput && m_native.pqOutput->Publication().HasCurrent());
      m_obsoleteCompositionSuppressedLogged = true;
    }
    return false;
  }

  // Every usable runtime GUI graph must have one defined target before composition
  // can acquire GUI input. This uses a normal pool slot and completion token; it
  // does not present or mutate physical presentation authority.
  if (!videoOnly && !m_native.gui->Frame().HasDefinedContent())
  {
    m_guiInitialContentComplete = false;
    if (!m_guiInitialContentRequiredLogged)
    {
      CLog::Log(LOGINFO,
                "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_REQUIRED owner={} runtimeGeneration={} "
                "executionGeneration={} runtimeState={} guiExecutorState={} videoExpected={} "
                "coordinatorState={} ptaTargetGeneration={} drawableGeneration={} "
                "next=INITIAL_GUI_POOL_TRANSACTION",
                m_ownerInstanceIdentity.value, m_generation,
                m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
                static_cast<int>(m_native.gui->Frame().State()), input.videoExpected,
                m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                m_pendingPresentationGeneration, m_presentationTargetIdentity.drawable.value);
      m_guiInitialContentRequiredLogged = true;
    }
    const auto executorState = m_native.gui->Frame().State();
    if (mode == NativeFrameProgressMode::DRAIN)
    {
      const char* const reason = m_unpresentedCandidateRetirementAuthorized
                                     ? "UNPRESENTED_CANDIDATE_RETIRING"
                                     : "QUIESCING_DRAIN_NO_NEW_WORK";
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                "VULKAN-GUI-PROGRESS phase=INITIAL_MATERIALIZATION_SUPPRESSED "
                                "reason={} owner={} runtimeGeneration={} "
                                "executorState={} guiContentDefined=false",
                                reason, m_ownerInstanceIdentity.value, m_generation,
                                static_cast<int>(executorState));
      // Continue through completion/reconciliation below: an already-admitted transaction may
      // still need those owner paths even while GUI content is temporarily undefined. The
      // coordinator's DRAIN gate prevents starting fresh work without a concrete accepted input.
    }
    else
    {
      const auto status = m_native.gui->Frame().MaterializeInitialContent();
      if (status == VulkanGuiFrameStatus::SUCCESS)
      {
        m_guiInitialContentLastWait = -1;
        CLog::Log(LOGINFO,
                  "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_SUBMITTED owner={} "
                  "runtimeGeneration={} executionGeneration={} runtimeState={} executorState={} "
                  "videoExpected={} coordinatorState={} drawableGeneration={} "
                  "next=GUI_COMPLETION",
                  m_ownerInstanceIdentity.value, m_generation,
                  m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
                  static_cast<int>(m_native.gui->Frame().State()), input.videoExpected,
                  m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                  m_presentationTargetIdentity.drawable.value);
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_SUBMITTED owner={} "
            "runtimeGeneration={} executionGeneration={} runtimeState={} executorState={} "
            "participantVideoExpected={} effectiveComposition=NONE coordinatorState={} "
            "ptaTargetGeneration={} surfaceGeneration={} drawableGeneration={} "
            "next=GUI_COMPLETION",
            m_ownerInstanceIdentity.value, m_generation,
            m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
            static_cast<int>(m_native.gui->Frame().State()), input.videoExpected,
            m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
            m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
            m_presentationTargetIdentity.drawable.value);
      }
      else
      {
        const int waitKey = static_cast<int>(executorState) * 32 + static_cast<int>(status);
        if (waitKey != m_guiInitialContentLastWait)
        {
          CLog::Log(LOGINFO,
                    "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_PENDING owner={} "
                    "runtimeGeneration={} executorState={} result={} videoExpected={} "
                    "coordinatorState={} drawableGeneration={} "
                    "next=GUI_TARGET_OR_COMPLETION_EVENT",
                    m_ownerInstanceIdentity.value, m_generation, static_cast<int>(executorState),
                    static_cast<int>(status), input.videoExpected,
                    m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                    m_presentationTargetIdentity.drawable.value);
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGINFO,
              "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_WAIT owner={} runtimeGeneration={} "
              "executionGeneration={} runtimeState={} executorState={} result={} "
              "participantVideoExpected={} coordinatorState={} ptaTargetGeneration={} "
              "surfaceGeneration={} drawableGeneration={} next=GUI_TARGET_OR_COMPLETION_EVENT",
              m_ownerInstanceIdentity.value, m_generation,
              m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
              static_cast<int>(executorState), static_cast<int>(status), input.videoExpected,
              m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
              m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
              m_presentationTargetIdentity.drawable.value);
          m_guiInitialContentLastWait = waitKey;
        }
      }
      if (status != VulkanGuiFrameStatus::NO_WORK)
        return false;
    }
  }
  else if (!videoOnly && !m_guiInitialContentComplete)
  {
    m_guiInitialContentComplete = true;
    m_guiInitialContentLastWait = -1;
    m_guiInitialContentRequiredLogged = false;
    CLog::Log(LOGINFO,
              "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_COMPLETE owner={} runtimeGeneration={} "
              "executionGeneration={} guiContent=DEFINED coordinatorState={} "
              "drawableGeneration={} next=GUI_ONLY_OR_VIDEO_GUI_COMPOSITION",
              m_ownerInstanceIdentity.value, m_generation,
              m_native.gui->ExecutionContext().contextGeneration,
              m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
              m_presentationTargetIdentity.drawable.value);
    CLog::Log(LOGINFO,
              "VULKAN-GUI-PROGRESS phase=GUI_CONTENT_CURRENT owner={} runtimeGeneration={} "
              "drawableGeneration={} source=INITIAL_POOL_CONTENT",
              m_ownerInstanceIdentity.value, m_generation,
              m_presentationTargetIdentity.drawable.value);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-PROGRESS phase=INITIAL_CONTENT_COMPLETE owner={} runtimeGeneration={} "
        "executionGeneration={} runtimeState={} executorState={} guiContent=DEFINED "
        "participantVideoExpected={} coordinatorState={} ptaTargetGeneration={} "
        "surfaceGeneration={} drawableGeneration={} next=COMPOSITION",
        m_ownerInstanceIdentity.value, m_generation,
        m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
        static_cast<int>(m_native.gui->Frame().State()), input.videoExpected,
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
        m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
        m_presentationTargetIdentity.drawable.value);
  }

  if (candidateExecution && m_native.video && !m_candidateVideoExecutionReady)
  {
    m_candidateVideoExecutionReady = true;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} readiness=READY "
        "reason={} presentation=UNCHANGED",
        m_ownerInstanceIdentity.value, m_generation,
        videoOnly ? "VIDEO_ONLY_GUI_BYPASS" : "GUI_TARGET_CONTENT_COMPLETE");
  }

  // Producer completion is a runtime-graph authority, not renderer-instance
  // bookkeeping. Drive it before composition so a completed video target can
  // become the exact input for the next composition transaction.
  if (m_native.video &&
      origin != VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI)
  {
    const auto producerBeforePending = m_native.video->HasPendingSubmission();
    const auto producerBeforeActive = m_native.video->ProducerTransactionMayBeActive();
    const auto producerResult = m_native.video->ReconcilePendingSubmission();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRODUCER beforePending={} beforeActive={} "
        "status={} pending={} completed={} contained={} afterPending={} afterActive={}",
        producerBeforePending, producerBeforeActive, static_cast<int>(producerResult.status),
        producerResult.pending, producerResult.completed, producerResult.contained,
        m_native.video->HasPendingSubmission(), m_native.video->ProducerTransactionMayBeActive());
  }

  if (mode != NativeFrameProgressMode::DRAIN && m_native.pqPresentation &&
      m_native.pqPresentation->IsPending())
    ReconcilePendingPqPresentation();
  // Reconcile PQ completion before checking whether a completed GUI_ONLY publication can yield
  // its mailbox slot to an already-qualified video-composition input. Otherwise the just-reconciled
  // publication is invisible to this check until the next owner loop. Retirement remains exact
  // and lease-guarded; this only orders the existing reconciliation and handoff in one pass.
  const bool outputOwnerCanRetireGuiOnlyForVideo =
      (mode == NativeFrameProgressMode::NORMAL && IsActive()) ||
      (mode == NativeFrameProgressMode::CANDIDATE_EXECUTION &&
       m_state == VulkanRuntimeState::PREPARING);
  if (outputOwnerCanRetireGuiOnlyForVideo && m_native.video &&
      m_native.composition && (m_native.pqOutput || m_native.output) &&
      input.videoExpected && input.videoFrame &&
      input.videoFrame->IsValid() &&
      IsVideoCompositionMode(input.compositionMode) &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
  {
    const auto exactTarget = m_native.video->ObserveExactPublication(
        input.videoFrame->source, input.videoFrame->fieldOperation,
        input.videoFrame->rendererExecutionGeneration);
    const auto& geometry = *input.videoFrame->geometry;
    const bool exactTargetReady =
        exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->key.executionContext == m_native.composition->ExecutionContext() &&
        exactTarget->extent.width == geometry.compositionResourceExtent.width &&
        exactTarget->extent.height == geometry.compositionResourceExtent.height &&
        exactTarget->key.targetGeneration == geometry.compositionResourceIdentity.targetGeneration &&
        exactTarget->key.imageGeneration == geometry.compositionResourceIdentity.imageGeneration &&
        exactTarget->IsCurrentFor(
            m_native.composition->ExecutionContext(), input.videoFrame->source,
            input.videoFrame->fieldOperation, exactTarget->key.targetGeneration,
            exactTarget->key.imageGeneration);
    const bool guiOnlyOutputPendingRetirement =
        m_native.pqOutput
            ? m_native.pqOutput->Publication().Current() &&
                  !m_native.pqOutput->Publication().Current()->videoSourceIdentity
            : m_native.output->Publication().Current() &&
                  !m_native.output->Publication().Current()->videoSourceIdentity;
    const bool retiredGuiOnlyOutput = exactTargetReady && guiOnlyOutputPendingRetirement &&
        (m_native.pqOutput
             ? m_native.pqOutput->RetireCompletedGuiOnlyOutputForVideoComposition()
             : m_native.output->Publication().Retire());
    if (retiredGuiOnlyOutput)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
          "VULKAN-VIDEO-GUI-OUTPUT-SUPERSESSION result=RETIRED "
          "reason=EXACT_VIDEO_COMPOSITION_INPUT_READY runtimeOwner={} runtimeGeneration={} "
          "source={}:{}:{}",
          m_ownerInstanceIdentity.value, m_generation, input.videoFrame->source.epoch,
          input.videoFrame->source.sequence, input.videoFrame->source.timelineGeneration);
    }
  }

  // A staged VIDEO_GUI candidate must not turn an absent exact candidate frame into a
  // GUI_ONLY PQ composition. Keep the candidate's output slot available for the frame whose
  // completed target will be published by the next owner-thread frame bridge update. If an
  // earlier GUI_ONLY result already occupies that slot, retire only that exact candidate-local
  // result after an exact, newly available VIDEO_GUI input has been resolved.
  if (candidateExecution && input.videoExpected && input.videoFrame &&
      input.videoFrame->IsValid() && m_native.video && m_native.composition &&
      (m_native.pqOutput || m_native.output) &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
  {
    const auto exactTarget = m_native.video->ObserveExactPublication(
        input.videoFrame->source, input.videoFrame->fieldOperation,
        input.videoFrame->rendererExecutionGeneration);
    const auto& geometry = *input.videoFrame->geometry;
    const bool exactTargetReady = exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->key.executionContext == m_native.composition->ExecutionContext() &&
        exactTarget->extent.width == geometry.compositionResourceExtent.width &&
        exactTarget->extent.height == geometry.compositionResourceExtent.height &&
        exactTarget->key.targetGeneration == geometry.compositionResourceIdentity.targetGeneration &&
        exactTarget->key.imageGeneration == geometry.compositionResourceIdentity.imageGeneration &&
        exactTarget->IsCurrentFor(
            m_native.composition->ExecutionContext(), input.videoFrame->source,
            input.videoFrame->fieldOperation, exactTarget->key.targetGeneration,
            exactTarget->key.imageGeneration);
    const bool guiOnlyOutputPendingRetirement =
        m_native.pqOutput
            ? m_native.pqOutput->Publication().Current() &&
                  !m_native.pqOutput->Publication().Current()->videoSourceIdentity
            : m_native.output->Publication().Current() &&
                  !m_native.output->Publication().Current()->videoSourceIdentity;
    if (exactTargetReady && guiOnlyOutputPendingRetirement)
    {
      if (m_native.pqOutput)
        static_cast<void>(m_native.pqOutput->RetireCompletedGuiOnlyOutputForVideoComposition());
      else
        static_cast<void>(m_native.output->Publication().Retire());
    }
  }

  // The candidate's first completed output in its exact VIDEO_GUI domain is the execution-
  // readiness boundary. Stop candidate-side frame admission here; presentation remains owned by
  // the predecessor until the generation controller enters its existing activation transaction.
  const auto* const completedPqOutput =
      m_native.pqOutput && m_native.pqOutput->Publication().Current()
          ? &*m_native.pqOutput->Publication().Current()
          : nullptr;
  const auto* const completedSdrOutput =
      m_native.output && m_native.output->Publication().Current()
          ? &*m_native.output->Publication().Current()
          : nullptr;
  const auto* const completedVideoSource =
      completedPqOutput ? (completedPqOutput->videoSourceIdentity
                               ? &*completedPqOutput->videoSourceIdentity
                               : nullptr)
                        : completedSdrOutput && completedSdrOutput->videoSourceIdentity
                              ? &*completedSdrOutput->videoSourceIdentity
                              : nullptr;
  const bool candidateVideoOutputComplete =
      !m_native.video ||
      (IsVideoCompositionMode(m_frameCoordinator->LastAcceptedCompositionMode()) &&
       completedVideoSource);
  const bool candidateOutputQualified =
      m_outputPolicy &&
      (m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ
           ? HasCompletedVideoPqOutputForPresentation()
           : m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
                 HasCompletedVideoSdrOutputForPresentation());
  if (candidateExecution && candidateVideoOutputComplete &&
      candidateOutputQualified)
  {
    LogVideoGuiCompositionState(3);
    const auto targetGeneration = completedPqOutput
                                      ? completedPqOutput->view.handle.targetGeneration
                                      : completedSdrOutput->view.handle.targetGeneration;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} "
        "readiness=VIDEO_OUTPUT_COMPLETE "
        "outputKind={} compositionMode={} videoExpected={} videoSource={}:{}:{} "
        "outputDomain={} targetGeneration={} presentation=UNCHANGED",
        m_ownerInstanceIdentity.value, m_generation,
        completedVideoSource ? (m_frameCoordinator->LastAcceptedCompositionMode() ==
                                        VulkanCompositionMode::VIDEO_ONLY
                                    ? "VIDEO_ONLY"
                                    : "VIDEO_GUI")
                             : "GUI_ONLY",
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->LastAcceptedCompositionMode())
                           : -1,
        m_videoFrameExpected, completedVideoSource ? completedVideoSource->epoch : 0,
        completedVideoSource ? completedVideoSource->sequence : 0,
        completedVideoSource ? completedVideoSource->timelineGeneration : 0,
        m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ ? "PQ" : "SDR",
        targetGeneration);
    return false;
  }

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;
  if (presentation && presentation->IsPending())
    ReconcilePendingSdrPresentation(*presentation, diagnosticOpportunityIdentity);

  // Direct preparation owns its native image until the shared executor accepts it
  // or the preparation lane releases it. Do not start a competing copy/GUI output.
  if (m_frameCoordinator->HasDirectJoinedPreparation())
    return false;

  // A completed SDR publication that has no accepted presentation request is still a runtime
  // output-pool obligation. In DRAIN, retire only its existing publication/lease; do not turn it
  // into a new Wayland submission. The publication's retirement contract preserves outstanding
  // GPU and reader ownership when it is not yet releasable.
  if (mode == NativeFrameProgressMode::DRAIN && m_native.output &&
      m_native.output->Publication().Current() &&
      (!presentation || !presentation->IsPending()))
  {
    if (m_native.output->Publication().Retire())
      m_lastPresentedOutput.reset();
  }
  // Reconcile an accepted coordinator transaction regardless of mode. Once it
  // reaches COMPLETE, however, DRAIN may start another composition only when a
  // concrete pre-quiesce input remains unconsumed: a completed GUI lease or a
  // new exact VIDEO_GUI input identity. Reacquiring retained GUI content alone
  // would manufacture another frame after the finite accepted work set ended.
  const auto drainCoordinatorState = m_frameCoordinator->State();
  const bool coordinatorWasPending =
      drainCoordinatorState == VulkanRuntimeFrameCoordinatorStatus::PENDING;
  bool coordinatorCompletedDuringReconcile{};
  if (coordinatorWasPending)
  {
    if (progressFlightEnabled)
      progressFlags |= uint64_t{1} << 1;
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=RECONCILE "
                              "stateBefore={} executorState={} tokenValid={} tokenValue={}",
                              static_cast<int>(m_frameCoordinator->State()),
                              -1,
                              false,
                              uint64_t{0});
    const auto status = retiringUnpresentedCandidate
                            ? m_frameCoordinator->ReconcileRevokedCandidate(
                                  diagnosticOpportunityIdentity)
                            : m_frameCoordinator->Reconcile(diagnosticOpportunityIdentity);
    coordinatorCompletedDuringReconcile =
        m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
    if (progressFlightEnabled)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(status),
          static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                    RUNTIME_PROGRESS_COORDINATOR_RECONCILE),
          {diagnosticOpportunityIdentity,
           static_cast<uint64_t>(VulkanRuntimeFrameCoordinatorStatus::PENDING),
           static_cast<uint64_t>(status),
           static_cast<uint64_t>(progressEntryCompositionState + 1),
           0,
           0,
           0,
           static_cast<uint64_t>(m_frameCoordinator->State()),
           0 /* retired split PQ state */,
           static_cast<uint64_t>(m_native.pqOutput &&
                                 m_native.pqOutput->Publication().HasCurrent()),
           static_cast<uint64_t>(coordinatorCompletedDuringReconcile),
           0});
      progressResult = static_cast<int>(status);
      progressReconcileResult = static_cast<int>(status);
      if (status == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
        progressFlags |= uint64_t{1} << 2;
      if (status == VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE)
        progressFlags |= uint64_t{1} << 4;
    }
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_RECONCILE status={}",
                              static_cast<int>(status));
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR result=RECONCILE "
        "status={} stateAfter={} executorStateAfter={} tokenValidAfter={} tokenValueAfter={}",
        static_cast<int>(status), static_cast<int>(m_frameCoordinator->State()),
        -1,
        false,
        uint64_t{0});
  }

  // The frame coordinator owns the composition lease until it reconciles the
  // dependent PQ transaction. Only after that exact transition may a completed
  // publication whose exact RenderManager disposition is permanently
  // ineligible be retired and its capacity admitted to the next source.
  const auto* const publishedPq = m_native.pqOutput && m_native.pqOutput->Publication().Current()
                                      ? &*m_native.pqOutput->Publication().Current()
                                      : nullptr;
  const bool exactPqDisposition =
      publishedPq && publishedPq->workTicket && m_videoPresentationOutputDisposition &&
      m_videoPresentationOutputDisposition->state ==
          KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
  if (mode == NativeFrameProgressMode::NORMAL && IsActive() && m_native.pqOutput &&
      exactPqDisposition &&
      m_native.pqOutput->RetireCompletedVideoOutputForDisposition(
          *m_videoPresentationOutputDisposition))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
        "VULKAN-PQ-OUTPUT-SUPERSESSION result=RETIRED reason=RENDERMANAGER_DISPOSITION "
        "eligibilityReason={} runtimeOwner={} runtimeGeneration={} outputSource={}:{}:{} "
        "ticket={} publication={} slotGeneration={}",
        static_cast<int>(m_videoPresentationOutputDisposition->reason),
        m_ownerInstanceIdentity.value, m_generation,
        m_videoPresentationOutputDisposition->output.source.epoch,
        m_videoPresentationOutputDisposition->output.source.sequence,
        m_videoPresentationOutputDisposition->output.source.timelineGeneration,
        m_videoPresentationOutputDisposition->workTicket.identity.value,
        m_videoPresentationOutputDisposition->output.publicationGeneration,
        m_videoPresentationOutputDisposition->output.slotGeneration);
  }

  // An output or composition that becomes complete during this pass may
  // require exact retirement on the next pass. Never admit a new consumer.
  if (retiringUnpresentedCandidate)
    return false;

  // An accepted composition can be withdrawn before native issue. After all existing graph
  // owners have reconciled, a CLAIMED obligation with no remaining work can be retried. A
  // submitted obligation awaiting exact feedback is deliberately not released by this test.
  if (input.ordinaryGuiDemandTarget &&
      m_frameCoordinator->GuiPresentationDemand().CurrentState() ==
          VulkanGuiPresentationDemand::State::CLAIMED &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      (!m_native.output || !m_native.output->HasOutstandingOwnership()) &&
      (!m_native.pqOutput || !m_native.pqOutput->HasOutstandingOwnership()) &&
      (!presentation || !presentation->IsPending()) &&
      (!m_native.pqPresentation || !m_native.pqPresentation->HasOutstandingOwnership()))
    m_frameCoordinator->GuiPresentationDemand().ReleaseUnissued();

  // Quiescence may finish the downstream output stage for an exact GUI image that was already
  // materialized before BeginQuiesce. Keep that bounded continuation available only while no
  // presentation transaction still owns the acquired Wayland images; a second fused lane must
  // not start another output behind a physically outstanding predecessor.
  const bool drainConsumesAcceptedGuiLease =
      mode == NativeFrameProgressMode::DRAIN && m_native.gui &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      !m_videoFrameExpected && !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input) &&
      m_native.gui->Frame().HasUnconsumedCompletedLease() &&
      (!m_native.output || !m_native.output->HasOutstandingOwnership()) &&
      (!m_native.pqOutput || !m_native.pqOutput->HasOutstandingOwnership()) &&
      (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()) &&
      (!m_native.pqPresentation || !m_native.pqPresentation->HasOutstandingOwnership()) &&
      (!m_native.wayland || !m_native.wayland->HasOutstandingPresentationOwnership());
  if (mode != NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN &&
      (mode != NativeFrameProgressMode::DRAIN || drainConsumesAcceptedGuiLease) &&
      (!coordinatorWasPending ||
       (coordinatorCompletedDuringReconcile && mode == NativeFrameProgressMode::NORMAL &&
        IsActive() &&
        ((origin == VulkanNativeProgressOrigin::RENDERER_BEGIN && !m_videoFrameExpected &&
          m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::GUI_ONLY) ||
         (origin == VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_T &&
          IsVideoOnlyDiagnosticActive())))) &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
  {
    const bool outputExecutionEligible =
        m_native.pqOutput && IsVideoCompositionMode(input.compositionMode) &&
                input.videoExpected && input.videoFrame && input.videoFrame->IsValid()
            ? m_native.pqOutput->HasExecutionCapacity(true)
            : (m_native.pqOutput
                   ? m_native.pqOutput->CanAcceptComposition()
                   : (m_native.output && m_native.output->AvailableNormalLane() &&
                      m_native.output->Targets().HasFreeTarget()));
    if (progressFlightEnabled)
    {
      progressFlags |= uint64_t{1} << 5;
      if (outputExecutionEligible)
        progressFlags |= uint64_t{1} << 6;
      else if (m_native.pqOutput)
      {
        const bool sourceBearing = IsVideoCompositionMode(input.compositionMode) &&
                                   input.videoExpected && input.videoFrame &&
                                   input.videoFrame->IsValid();
        const auto blocker = m_native.pqOutput->AdmissionBlockerForDiagnostics(sourceBearing);
        progressFlags |= static_cast<uint64_t>(blocker) << 14;
        if (m_native.pqOutput->Publication().HasCurrent())
          progressFlags |= uint64_t{1} << 7;
        if (m_native.pqOutput->HasNormalOutputLease())
          progressFlags |= uint64_t{1} << 8;
        if (m_native.pqOutput->HasNormalCompletedResult())
          progressFlags |= uint64_t{1} << 9;
      }
    }
    if (!outputExecutionEligible)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH FUSED_FRAME_ADMISSION blocked=1 pq={} outputLaneAvailable={} "
          "outputTargetFree={} publicationCurrent={}",
          m_native.pqOutput != nullptr,
          m_native.output && m_native.output->AvailableNormalLane().has_value(),
          m_native.output && m_native.output->Targets().HasFreeTarget(),
          m_native.pqOutput && m_native.pqOutput->Publication().HasCurrent());
    }
    else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
             (mode == NativeFrameProgressMode::DRAIN ||
              mode == NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN) &&
             !m_native.gui->Frame().HasUnconsumedCompletedLease() &&
             !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=STOP_DRAIN "
          "reason=ACCEPTED_WORK_EXHAUSTED state={} completedGuiLease=0 "
          "unconsumedVideoInput=0",
          static_cast<int>(m_frameCoordinator->State()));
    }
    else if (mode == NativeFrameProgressMode::NORMAL && !input.videoExpected &&
             ((presentation && presentation->OwnsNativeGuiSubmission()) ||
              (m_native.pqPresentation && m_native.pqPresentation->OwnsNativeGuiSubmission()) ||
              (m_nativeGuiAdmissionScope && HasReadyNativeGuiDemand())))
    {
      // The target-qualified native owner consumes the retained content directly.
      // No output-pool image or speculative WSI acquisition from renderer-begin.
    }
    else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=PROGRESS_ACCEPTED "
          "stateBefore={}",
          static_cast<int>(m_frameCoordinator->State()));
      // Only the ACTIVE normal owner may admit a same-source GUI refresh. Keep
      // source changes, candidate execution and drain on the existing video-input
      // path; neither this check nor the refresh issues a native presentation.
      const bool currentGuiRefresh =
          mode == NativeFrameProgressMode::NORMAL && IsActive() &&
          origin == VulkanNativeProgressOrigin::RENDERER_BEGIN &&
          m_native.pqOutput && !videoOnly &&
          !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input) &&
          m_frameCoordinator->HasEligibleCurrentGuiRefresh(input);
      VulkanVideoAdmissionObservation startAdmission;
      auto* const observation = admission ? &startAdmission : nullptr;
      const auto status =
          currentGuiRefresh
              ? m_frameCoordinator->ProgressCurrentGuiRefresh(
                    input, diagnosticOpportunityIdentity, observation)
              : m_frameCoordinator->ProgressAccepted(input, diagnosticOpportunityIdentity,
                                                     observation);
      if (admission && startAdmission.rejection != VulkanVideoAdmissionRejection::NONE)
      {
        *admission = {m_ownerInstanceIdentity.value, m_generation, origin,
                      diagnosticOpportunityIdentity, std::move(startAdmission)};
      }
      if (progressFlightEnabled)
      {
        progressFlags |= uint64_t{1} << 11;
        progressResult = static_cast<int>(status);
        progressStartResult = static_cast<int>(status);
        if (status == VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE)
          progressFlags |= uint64_t{1} << 12;
      }
      if (status == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
          IsVideoCompositionMode(m_frameCoordinator->LastAcceptedCompositionMode()))
      {
        const auto compositionSource = m_frameCoordinator->InputVideoSourceForDiagnostics();
        LogVideoGuiCompositionState(0, 0,
                                   compositionSource ? &*compositionSource : nullptr);
      }
      if (status == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
          m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::GUI_ONLY &&
          !m_guiOnlyCompositionSubmittedLogged)
      {
        CLog::Log(LOGINFO,
                  "VULKAN-GUI-PROGRESS phase=GUI_ONLY_COMPOSITION_SUBMITTED owner={} "
                  "runtimeGeneration={} executionGeneration={} drawableGeneration={} "
                  "compositionState={} next=PQ_OUTPUT",
                  m_ownerInstanceIdentity.value, m_generation,
                  m_native.composition->ExecutionContext().contextGeneration,
                  m_presentationTargetIdentity.drawable.value,
                  -1);
        m_guiOnlyCompositionSubmittedLogged = true;
      }
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_PROGRESS status={}",
                                static_cast<int>(status));
    }
  }
  else if (m_frameCoordinator->State() ==
           VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                              "VULKAN-FRAME-DISPATCH COORDINATOR_GATE state=COMPOSITION_FAILED "
                              "startAllowed=0 reconcileAllowed=0 reason=STATUS6_STICKY_STATE "
                              "videoGraph={} outputGraph={} videoExpected={} hasVideoFrame={}",
                              m_native.video != nullptr, m_native.output != nullptr,
                              m_videoFrameExpected, m_presentedVideoFrame.has_value());
  }
  else
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=NONE state={}",
        static_cast<int>(m_frameCoordinator->State()));
  }

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_END runtimeState={} coordinatorState={} "
      "videoPending={} videoActive={} presentationPending={}",
      static_cast<int>(m_state), static_cast<int>(m_frameCoordinator->State()),
      m_native.video && m_native.video->HasPendingSubmission(),
      m_native.video && m_native.video->ProducerTransactionMayBeActive(),
      m_native.presentation && m_native.presentation->Coordinator().IsPending());

  // Publication is work progression, not permission to issue WSI work. In particular,
  // RENDERER_BEGIN has not established the Wayland callback/feedback association. Leave
  // the exact publication for the target-qualified PresentRender opportunity; do not acquire
  // an image or issue a second, feedback-less native transaction here.
  const auto* const sdrPublication =
      m_native.output && m_native.output->Publication().Current()
          ? &*m_native.output->Publication().Current()
          : nullptr;
  const bool publicationChangedDuringProgress =
      sdrPublication &&
      (!sdrPublicationAtEntry || *sdrPublicationAtEntry != sdrPublication->view.handle);
  uint16_t continuationGate{};
  if (publicationChangedDuringProgress)
  {
    if (mode != NativeFrameProgressMode::NORMAL || !IsActive() ||
        origin != VulkanNativeProgressOrigin::RENDERER_BEGIN)
      continuationGate = 1; // not the active renderer's normal owner-loop progression
    else if (m_pqOutputContract)
      continuationGate = 2; // preserve all PQ presentation behavior
    else if (m_videoFrameExpected || !m_frameCoordinator ||
             m_frameCoordinator->LastAcceptedCompositionMode() !=
                 VulkanCompositionMode::GUI_ONLY || sdrPublication->videoSourceIdentity)
      continuationGate = 3; // not exact source-less GUI_ONLY output
    else if (!sdrPublication->IsValid())
      continuationGate = 4;
    else if (!m_native.presentation || !m_native.output || !m_native.wayland || !Foundation() ||
             !m_native.wayland->Target().IsReady())
      continuationGate = 5; // existing presentation prerequisites absent
    else if (m_native.presentation->Coordinator().IsPending())
      continuationGate = 6; // existing request owns the presentation coordinator
    else if (m_lastPresentedOutput && *m_lastPresentedOutput == sdrPublication->view.handle)
      continuationGate = 7; // exactly this publication was already presented
    else
      continuationGate = 8; // publication ready; await target-qualified presentation admission
    if (continuationGate != 0 && KODI::UTILS::FlightRecorderIsEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::DEFER, continuationGate,
          static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::
                                    SAME_OWNER_PRESENT_CONTINUATION),
          {diagnosticOpportunityIdentity, static_cast<uint64_t>(origin),
           m_ownerInstanceIdentity.value, m_generation,
           sdrPublication->view.handle.poolGeneration, sdrPublication->view.handle.slot,
           sdrPublication->view.handle.slotGeneration,
           sdrPublication->view.handle.targetGeneration,
           sdrPublication->view.handle.imageGeneration,
           static_cast<uint64_t>(m_native.presentation &&
                                m_native.presentation->Coordinator().IsPending()),
           static_cast<uint64_t>(m_lastPresentedOutput &&
                                *m_lastPresentedOutput == sdrPublication->view.handle),
           static_cast<uint64_t>(continuationGate)});
    }
  }
  return false; // work progression never initiates an SDR presentation attempt
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeBundle::ProgressGuiOnlyCompositionAfterPqTake(
    const VulkanOutputTargetHandle& submittedHandle,
    uint64_t publicationGeneration,
    uint64_t presentationGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& target,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // This is deliberately a one-shot, non-polling continuation. The successful native-submit
  // result and the presentation executor's exact retained output prove which publication was
  // consumed. Recheck the runtime-local identities and let the existing coordinator and PQ
  // admission contracts decide whether a new GUI_ONLY transaction can start.
  const auto* const presentedOutput =
      m_native.pqPresentation ? m_native.pqPresentation->SubmittedOutput() : nullptr;
  uint16_t blocker = 0;
  if (m_state != VulkanRuntimeState::ACTIVE || !IsActive())
    blocker = 1;
  else if (m_videoFrameExpected || !m_frameCoordinator ||
           m_frameCoordinator->LastAcceptedCompositionMode() != VulkanCompositionMode::GUI_ONLY)
    blocker = 2;
  else if (!m_native.gui || !m_native.pqOutput || !m_native.pqPresentation || !m_native.wayland)
    blocker = 3;
  else if (target != m_presentationTargetIdentity ||
           presentationGeneration != m_pendingPresentationGeneration ||
           !m_native.wayland->Target().IsReady() ||
           m_native.wayland->Target().Identity().presentationGeneration != presentationGeneration ||
           m_native.wayland->Target().Identity().surface != target.surface ||
           m_native.wayland->Target().Identity().drawable != target.drawable)
    blocker = 4;
  else if (!presentedOutput || !presentedOutput->IsValid() ||
           presentedOutput->videoSourceIdentity || presentedOutput->workTicket ||
           presentedOutput->candidate != m_ownerInstanceIdentity ||
           presentedOutput->runtimeGeneration != m_generation ||
           presentedOutput->executionContext != m_native.pqOutput->ExecutionContext() ||
           presentedOutput->view.handle != submittedHandle ||
           presentedOutput->publicationGeneration != publicationGeneration)
    blocker = 5;
  else if (m_native.pqOutput->Publication().HasCurrent())
    blocker = 6;
  else if (m_frameCoordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    blocker = 7;
  else if (!m_native.gui->Frame().HasDefinedContent())
    blocker = 8;
  else if (!m_outputTransform.IsValid() || m_outputTransformGeneration == 0 ||
           m_realizationGeneration == 0)
    blocker = 9;
  else if (!m_native.pqOutput->CanAcceptComposition())
    blocker = 10;

  if (blocker != 0)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::DEFER, blocker, 16,
          {diagnosticOpportunityIdentity, m_ownerInstanceIdentity.value, m_generation,
           publicationGeneration, submittedHandle.poolGeneration, submittedHandle.slot,
           submittedHandle.slotGeneration, submittedHandle.targetGeneration,
           static_cast<uint64_t>(m_frameCoordinator ? m_frameCoordinator->State()
                                                    : VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT),
           static_cast<uint64_t>(m_native.pqOutput &&
                                m_native.pqOutput->Publication().HasCurrent()),
           static_cast<uint64_t>(m_native.pqOutput &&
                                m_native.pqOutput->CanAcceptComposition()),
           presentedOutput ? presentedOutput->publicationGeneration : 0});
    return m_frameCoordinator ? m_frameCoordinator->State()
                              : VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }

  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  if (m_outputEnvironment && m_outputEnvironment->HasAuthoritativeGuiFacts())
    input.guiReferenceWhiteNits = m_outputEnvironment->guiReferenceWhiteNits;
  input.outputTransform = m_outputTransform;
  input.outputTransformGeneration = m_outputTransformGeneration;
  input.realizationGeneration = m_realizationGeneration;
  input.videoExpected = false;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  input.ordinaryGuiDemandTarget = m_native.wayland->Target().Identity();

  // Capacity released by the PQ take is not demand. The same coordinator authority used by
  // ordinary SDR/renderer progression decides whether new GUI content actually needs work.
  const auto status = m_frameCoordinator->ProgressAccepted(input, diagnosticOpportunityIdentity);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        status == VulkanRuntimeFrameCoordinatorStatus::PENDING
            ? KODI::UTILS::FlightEvent::STATE
            : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(status), 16,
        {diagnosticOpportunityIdentity, m_ownerInstanceIdentity.value, m_generation,
         publicationGeneration, submittedHandle.poolGeneration, submittedHandle.slot,
         submittedHandle.slotGeneration, submittedHandle.targetGeneration,
         static_cast<uint64_t>(VulkanRuntimeFrameCoordinatorStatus::COMPLETE),
         static_cast<uint64_t>(m_frameCoordinator->State()),
         static_cast<uint64_t>(m_native.pqPresentation->IsPending()),
         static_cast<uint64_t>(m_native.pqOutput->CanAcceptComposition())});
  return status;
}

bool VulkanRuntimeBundle::CanSealFirstCandidateCompositionSource(
    const VideoPictureIdentity& source) const noexcept
{
  return m_state == VulkanRuntimeState::PREPARING && source.IsPresentationAdmissible() &&
         m_native.video && m_frameCoordinator &&
         m_frameCoordinator->HasAcceptedVideoCompositionSource(source) &&
         (!m_sealedFirstCandidateCompositionSource ||
          *m_sealedFirstCandidateCompositionSource == source);
}

bool VulkanRuntimeBundle::SealFirstCandidateCompositionSource(
    const VideoPictureIdentity& source) noexcept
{
  if (!CanSealFirstCandidateCompositionSource(source))
    return false;
  m_sealedFirstCandidateCompositionSource = source;
  return true;
}

void VulkanRuntimeBundle::ProgressCandidateVideoExecution() noexcept
{
  if (m_candidateFirstVideoOutputRetained && (m_native.output || m_native.pqOutput))
    return; // The exact first candidate output is sealed until its native transaction resolves.
  ProgressNativeFrameWork(NativeFrameProgressMode::CANDIDATE_EXECUTION,
                          VulkanNativeProgressOrigin::CANDIDATE_EXECUTION);
  RetainCandidateFirstVideoOutput();
}

void VulkanRuntimeBundle::RetainCandidateFirstVideoOutput() noexcept
{
  if (!RequiresCandidateVideoExecution() || m_candidateFirstVideoOutputRetained ||
      !m_candidateFirstVideoFrame || !m_candidateFirstVideoFrame->workTicket)
    return;

  const auto firstSource = m_candidateFirstVideoFrame->source;
  const auto firstWorkTicket = *m_candidateFirstVideoFrame->workTicket;
  bool retained{};
  if (m_native.pqPresentation)
  {
    retained = m_native.pqPresentation->RetainFirstCandidateVideoOutput(
        firstSource, firstWorkTicket);
  }
  else if (m_native.output)
  {
    const auto& current = m_native.output->Publication().Current();
    // A pre-presentation SDR target is only an execution qualification witness. CommitPresentation
    // replaces that realization, so keep the exact decoded picture and wait for its recomposed,
    // realized output. Pin the authoritative publication only after it names the actual candidate
    // swapchain realization; the present executor later acquires its own read lease from the same
    // publication before this transaction pin is released.
    if (current && current->IsValid() &&
        current->videoSourceIdentity == std::optional{firstSource} &&
        current->workTicket == firstWorkTicket && m_realizationGeneration != 0 &&
        current->realizationGeneration == m_realizationGeneration &&
        current->realizationGeneration != PRE_PRESENTATION_SDR_REALIZATION_GENERATION)
    {
      m_candidateFirstVideoSdrOutputReadLease.emplace();
      retained = m_native.output->Publication().AcquireRead(
          *m_candidateFirstVideoSdrOutputReadLease);
      if (retained)
        m_candidateFirstVideoSdrOutput = &*current;
      else
      {
        m_candidateFirstVideoSdrOutputReadLease.reset();
        m_candidateFirstVideoSdrOutput = nullptr;
      }
    }
  }

  if (!retained)
    return;

  m_candidateFirstVideoOutputRetained = true;
  // PQ still needs the exact RenderManager candidate-input lease when the host binds the
  // completed output to its presentation-retention lease. Release both together at that seal.
  // SDR's existing output read pin already takes over its target ownership here.
  if (!m_native.pqPresentation)
    m_candidateFirstVideoFrame.reset();
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::VIDEO_FRAME_INPUT_TRANSFER),
        {m_ownerInstanceIdentity.value, m_generation, firstSource.epoch,
         firstSource.sequence, firstSource.timelineGeneration,
         firstWorkTicket.identity.value,
         m_native.pqPresentation && m_native.pqPresentation->ReadyOutput()
             ? m_native.pqPresentation->ReadyOutput()->view.handle.targetGeneration
             : m_native.output && m_native.output->Publication().Current()
                   ? m_native.output->Publication().Current()->view.handle.targetGeneration
                   : 0});
}

bool VulkanRuntimeBundle::ReleaseCandidateFirstVideoInputRetentionLease(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseIdentity identity) noexcept
{
  if (!m_candidateFirstVideoFrame || !m_candidateFirstVideoFrame->workTicket ||
      *m_candidateFirstVideoFrame->workTicket != ticket ||
      !m_candidateFirstVideoFrame->candidateInputRetentionLease ||
      m_candidateFirstVideoFrame->candidateInputRetentionLease->Identity() != identity ||
      !m_candidateFirstVideoOutputRetained)
    return false;

  m_candidateFirstVideoFrame->candidateInputRetentionLease.reset();
  if (m_presentedVideoFrame && m_presentedVideoFrame->workTicket == std::optional{ticket} &&
      m_presentedVideoFrame->candidateInputRetentionLease &&
      m_presentedVideoFrame->candidateInputRetentionLease->Identity() == identity)
    m_presentedVideoFrame->candidateInputRetentionLease.reset();
  if (m_frameCoordinator)
    static_cast<void>(m_frameCoordinator->ReleaseCandidateVideoInputRetentionLease(ticket,
                                                                                    identity));
  m_candidateFirstVideoFrame.reset();
  return true;
}

void VulkanRuntimeBundle::ReleaseCandidateFirstVideoSdrOutputPin() noexcept
{
  if (m_candidateFirstVideoSdrOutputReadLease &&
      m_candidateFirstVideoSdrOutputReadLease->IsValid() && m_native.presentation &&
      m_native.presentation->Coordinator().IsPending())
    return;
  m_candidateFirstVideoSdrOutput = nullptr;
  m_candidateFirstVideoSdrOutputReadLease.reset();
}

void VulkanRuntimeBundle::LogPrePresentationSdrVideoOutputBlocker(
    uint64_t recipeRevision,
    uint64_t stagedRecipeRevision,
    bool stale,
    bool executionPublished) const noexcept
{
  const auto* const wayland = m_native.wayland.get();
  const auto* const output = m_native.output.get();
  const auto* const composition = m_native.composition.get();
  const auto* const owner = wayland ? wayland->SurfaceOwner() : nullptr;
  const auto* const preparation = m_outputTransform.nativeSdrVideoPreparation
                                     ? &*m_outputTransform.nativeSdrVideoPreparation
                                     : nullptr;
  const auto* const request = m_outputTransform.runtimeOutputRequest
                                  ? &*m_outputTransform.runtimeOutputRequest
                                  : nullptr;
  const auto* const waylandRealization = wayland ? &wayland->Realization() : nullptr;
  const auto* const outputRealization = output ? &output->Realization() : nullptr;
  const auto* const waylandGeometry = wayland ? &wayland->Geometry() : nullptr;
  const auto* const surfaceFacts = wayland ? &wayland->SurfaceFacts() : nullptr;
  const auto* const formatContract =
      wayland && wayland->PresentationFormatContract()
          ? &*wayland->PresentationFormatContract()
          : nullptr;
  const auto& wid = waylandRealization ? waylandRealization->generations
                                       : KODI::VIDEO::VideoOutputContractGenerations{};
  const auto& oid = outputRealization ? outputRealization->generations
                                      : KODI::VIDEO::VideoOutputContractGenerations{};
  const auto& prepIdentity = m_presentationTargetIdentity;
  const auto& key = m_realizationKey;
  const auto& policy = m_outputPolicy;
  const auto& environment = m_outputEnvironment;
  const auto& outputEncoding = m_outputTransform;
  const int waylandFormat = waylandRealization ? static_cast<int>(waylandRealization->format) : -1;
  const int outputFormat = outputRealization ? static_cast<int>(outputRealization->format) : -1;
  const int waylandColorSpace =
      waylandRealization ? static_cast<int>(waylandRealization->colorSpace) : -1;
  const int outputColorSpace =
      outputRealization ? static_cast<int>(outputRealization->colorSpace) : -1;
  const int formatContractValid = formatContract && waylandRealization
                                      ? formatContract->IsValidFor(waylandRealization->format,
                                                                   waylandRealization->colorSpace)
                                      : 0;

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-CANDIDATE-EXECUTION-GATE result=SKIPPED controllerCurrent=true "
      "firstFailure={} candidateOwner={} runtimeGeneration={} state={} stale={} "
      "recipeRevision={}/{} executionPublished={} nativeReady={} outputPrepared={} "
      "graphs(video,sdrOutput,composition,wayland,waylandCore)={}/{}/{}/{}/{} "
      "physicalTargetReady={} presentationGraph={} presentationCommitEntered={} "
      "policy(present,valid,encoding,primaries,authority,generation)={}/{}/{}/{}/{}/{} "
      "environment(present,valid,authoritative,display,settings)={}/{}/{}/{}/{} "
      "request(present,valid,generation,domain,participants)={}/{}/{}/{}/{} "
      "prep(present,valid,source,intent,policy,generation,surface,drawable)={}/{}/{}:{}:{}/"
      "{}:{}/{}/{}/{} candidateTarget(generation,surface,drawable)={}/{}/{} "
      "key(present,valid,surface,presentation,drawable)={}/{}/{}/{}/{} "
      "surfaceOwner(present,generation)={}/{} geometry(valid,surfaceGeneration,drawable)={}/{}/{} "
      "surfaceFacts(valid,generation)={}/{} "
      "realizations(format,colorSpace,encoding,primaries,transfer)="
      "{},{},{},{},{} vs {},{},{},{},{} realizationPolicyGeneration(renderer,display,settings)="
      "{}/{}/{} vs {}/{}/{} realizationAdapterGeneration(surface,metadata,metadataResource,"
      "renderTarget,execution,gui,guiResource)={}/{}/{}/{}/{}/{}/{} vs {}/{}/{}/{}/{}/{}/{} "
      "transform(encoding,primaries,transfer)={}/{}/{} executionContextsMatch={} "
      "formatContract(present,validForRealization)={}/{}",
      PrePresentationSdrVideoOutputBlocker(), m_ownerInstanceIdentity.value, m_generation,
      static_cast<int>(m_state), stale, stagedRecipeRevision, recipeRevision, executionPublished,
      m_nativeReady, m_outputPrepared, static_cast<bool>(m_native.video),
      static_cast<bool>(m_native.output), static_cast<bool>(m_native.composition),
      static_cast<bool>(wayland), wayland && wayland->IsCoreReady(),
      wayland && wayland->Target().IsReady(), static_cast<bool>(m_native.presentation),
      m_presentationCommitEntered, static_cast<bool>(policy), policy && policy->IsValid(),
      policy ? static_cast<int>(policy->encoding) : -1,
      policy ? static_cast<int>(policy->outputPrimaries) : -1,
      policy ? policy->authorityIdentity : 0, policy ? policy->generation : 0,
      static_cast<bool>(environment), environment && environment->Identity().IsValid(),
      environment && environment->HasAuthoritativeGuiFacts(),
      environment ? environment->displayGeneration : 0,
      environment ? environment->settingsGeneration : 0, static_cast<bool>(request),
      request && request->IsValid(), request ? request->generation : 0,
      request ? static_cast<int>(request->domain) : -1,
      request ? static_cast<int>(request->participants) : -1, preparation != nullptr,
      preparation && preparation->IsValid(), preparation ? preparation->source.epoch : 0,
      preparation ? preparation->source.sequence : 0,
      preparation ? preparation->source.timelineGeneration : 0,
      preparation ? preparation->intentGeneration : 0,
      preparation ? preparation->outputPolicy.authorityIdentity : 0,
      preparation ? preparation->outputPolicy.generation : 0,
      preparation ? preparation->presentationGeneration.value : 0,
      preparation ? preparation->presentationIdentity.surface.generation : 0,
      preparation ? preparation->presentationIdentity.drawable.value : 0,
      prepIdentity.surface.generation, prepIdentity.drawable.value, key.has_value(),
      key && key->IsValid(), key ? key->surface.generation : 0, key ? key->presentation.value : 0,
      key ? key->drawable.value : 0, owner != nullptr, owner ? owner->SurfaceGeneration() : 0,
      waylandGeometry && waylandGeometry->IsValid(),
      waylandGeometry && waylandGeometry->generation ? waylandGeometry->generation->value : 0,
      waylandGeometry && waylandGeometry->drawableGeneration
          ? waylandGeometry->drawableGeneration->value
          : 0,
      surfaceFacts && surfaceFacts->IsValid(), surfaceFacts ? surfaceFacts->generation : 0,
      waylandFormat, waylandColorSpace,
      waylandRealization ? static_cast<int>(waylandRealization->surfaceEncoding) : -1,
      waylandRealization ? static_cast<int>(waylandRealization->primaries) : -1,
      waylandRealization ? static_cast<int>(waylandRealization->transfer) : -1, outputFormat,
      outputColorSpace,
      outputRealization ? static_cast<int>(outputRealization->surfaceEncoding) : -1,
      outputRealization ? static_cast<int>(outputRealization->primaries) : -1,
      outputRealization ? static_cast<int>(outputRealization->transfer) : -1,
      wid.policyRendererGeneration, wid.policyDisplayGeneration, wid.policySettingsGeneration,
      oid.policyRendererGeneration, oid.policyDisplayGeneration, oid.policySettingsGeneration,
      wid.surfaceAdapterGeneration, wid.metadataAdapterGeneration,
      wid.metadataPreparedResourceGeneration, wid.renderTargetAdapterGeneration,
      wid.executionContextGeneration, wid.guiAdapterGeneration, wid.guiPreparedResourceGeneration,
      oid.surfaceAdapterGeneration, oid.metadataAdapterGeneration,
      oid.metadataPreparedResourceGeneration, oid.renderTargetAdapterGeneration,
      oid.executionContextGeneration, oid.guiAdapterGeneration, oid.guiPreparedResourceGeneration,
      static_cast<int>(outputEncoding.encoding), static_cast<int>(outputEncoding.primaries),
      static_cast<int>(outputEncoding.transfer),
      output && composition && output->ExecutionContext() == composition->ExecutionContext(),
      formatContract != nullptr, formatContractValid);
}

bool VulkanRuntimeBundle::HasCompletedPqOutputForPresentation() const noexcept
{
  if (!m_native.pqOutput || !m_native.pqPresentation || !m_outputTransform.IsValid() ||
      m_outputTransformGeneration == 0 || !m_outputPolicy ||
      m_outputPolicy->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return false;

  if (const auto* retained = m_native.pqPresentation->RetainedFirstCandidateVideoOutput())
    return retained->IsValid() && retained->candidate == m_ownerInstanceIdentity &&
           retained->runtimeGeneration == m_generation &&
           retained->executionContext == m_native.pqOutput->ExecutionContext() &&
           retained->outputTransformGeneration == m_outputTransformGeneration &&
           retained->transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           retained->primaries == KODI::VIDEO::OutputColorPrimaries::BT2020;

  const auto& publication = m_native.pqOutput->Publication();
  const auto& current = publication.Current();
  return current && current->IsValid() &&
         current->candidate == m_ownerInstanceIdentity &&
         current->runtimeGeneration == m_generation &&
         current->executionContext == m_native.pqOutput->ExecutionContext() &&
         current->outputTransformGeneration == m_outputTransformGeneration &&
         current->transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
         current->primaries == KODI::VIDEO::OutputColorPrimaries::BT2020;
}

bool VulkanRuntimeBundle::HasCompletedVideoPqOutputForPresentation() const noexcept
{
  if (!HasCompletedPqOutputForPresentation() || !m_native.video)
    return false;

  const auto* output = m_native.pqPresentation->RetainedFirstCandidateVideoOutput();
  if (!output && m_native.pqOutput->Publication().Current())
    output = &*m_native.pqOutput->Publication().Current();
  return output && output->videoSourceIdentity && output->workTicket &&
         output->workTicket->IsValid() && output->workTicket->source == *output->videoSourceIdentity &&
         output->videoSourceIdentity->IsPresentationAdmissible();
}

bool VulkanRuntimeBundle::HasCompletedSdrOutputForPresentation() const noexcept
{
  if (!m_native.output || !m_outputTransform.IsValid() || m_outputTransformGeneration == 0 ||
      !m_outputPolicy || m_outputPolicy->encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      m_outputPolicy->outputPrimaries != KODI::VIDEO::OutputColorPrimaries::BT709)
    return false;

  const auto& realization = m_native.output->Realization();
  const auto* current = CandidateFirstVideoSdrOutput();
  if (!current && m_native.output->Publication().Current())
    current = &*m_native.output->Publication().Current();
  return current && current->IsValid() &&
         current->executionContext == m_native.output->ExecutionContext() &&
         current->realizationGeneration == OutputRealizationGenerationForExecution() &&
         current->outputTransformGeneration == m_outputTransformGeneration &&
         current->realizationGeneration != 0 &&
         realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
         realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
         realization.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
         m_outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
         m_outputTransform.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
         m_outputTransform.transfer == KODI::VIDEO::OutputColorTransfer::SDR;
}

bool VulkanRuntimeBundle::HasCompletedVideoSdrOutputForPresentation() const noexcept
{
  if (!HasCompletedSdrOutputForPresentation() || !m_native.video)
    return false;

  const auto* current = CompletedVideoSdrOutputForPresentation();
  return current && current->videoSourceIdentity && current->workTicket &&
         current->workTicket->IsValid() && current->workTicket->source == *current->videoSourceIdentity &&
         current->videoSourceIdentity->IsPresentationAdmissible();
}

std::optional<VulkanHeldVideoOutputIdentity> VulkanRuntimeBundle::ObserveOwnerSdrVideoOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  // The first-candidate pin and accepted native copy remain with their existing owners.
  // Observe only the ordinary, not-yet-submitted publication for this exact work ticket.
  if (!IsActive() || !IsVideoFrameExpected() || !ticket.IsValid() ||
      ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
      ticket.runtimeGeneration != m_generation ||
      ticket.presentationTargetGeneration != OutputPresentationTargetGeneration() ||
      ticket.presentationTargetIdentity != OutputPresentationTargetIdentity() ||
      CandidateFirstVideoSdrOutput() || !HasCompletedVideoSdrOutputForPresentation() ||
      !m_native.presentation || m_native.presentation->Coordinator().IsPending() ||
      m_frameCoordinator->HasPendingVideoGraphAttachment() ||
      m_frameCoordinator->HasQueuedVideoGuiTransaction())
    return std::nullopt;

  const auto& output = m_native.output->Publication().Current();
  if (!output || output->workTicket != std::optional{ticket} ||
      output->videoSourceIdentity != std::optional{ticket.source} ||
      output->executionContext.contextGeneration != ticket.executionContextGeneration ||
      (m_lastPresentedOutput && *m_lastPresentedOutput == output->view.handle))
    return std::nullopt;
  return ObserveHeldVideoOutput(&*output);
}

const VulkanCompletedSdrOutput*
VulkanRuntimeBundle::CompletedVideoSdrOutputForPresentation() const noexcept
{
  if (const auto* retained = CandidateFirstVideoSdrOutput())
    return retained->videoSourceIdentity &&
                   retained->videoSourceIdentity->IsPresentationAdmissible()
               ? retained
               : nullptr;
  if (!m_native.output)
    return nullptr;
  const auto& current = m_native.output->Publication().Current();
  return current && current->videoSourceIdentity &&
                 current->videoSourceIdentity->IsPresentationAdmissible()
             ? &*current
             : nullptr;
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedNativeFrame(uint64_t presentationFeedbackId) noexcept
{
  return PresentCompletedNativeFrame(NativeFrameProgressMode::NORMAL, presentationFeedbackId);
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedOutputForPresentationTarget(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity,
    uint64_t presentationFeedbackId,
    std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks,
    uint64_t diagnosticOpportunityIdentity,
    const VulkanFirstCandidateSdrBinding* firstCandidateSdrBinding,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforePqNativePresent,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
    bool ordinaryGuiPresentation,
    bool nativeGuiPresentation) noexcept
{
  const auto recordTargetGate = [this, generation, identity, presentationFeedbackId,
                                 diagnosticOpportunityIdentity](
                                    uint16_t gate) noexcept {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    const auto* const output = m_native.pqPresentation
                                  ? m_native.pqPresentation->ReadyOutput()
                                  : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        gate, 120,
        {m_ownerInstanceIdentity.value, m_generation, generation.value,
         identity.surface.generation, identity.drawable.value,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration
                                               : 0,
         presentationFeedbackId,
         m_native.wayland && m_native.wayland->Target().IsReady()
             ? m_native.wayland->Target().Identity().swapchainGeneration : 0,
         output ? output->view.handle.targetGeneration : 0,
         diagnosticOpportunityIdentity});
    const auto* const native = m_native.wayland && m_native.wayland->Target().IsReady()
                                   ? &m_native.wayland->Target().Identity() : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        gate, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                        PRESENT_TARGET_PREFLIGHT_DETAIL),
        {diagnosticOpportunityIdentity, gate, generation.value,
         native ? native->presentationGeneration : 0, identity.surface.generation,
         native ? native->surface.generation : 0, identity.drawable.value,
         native ? native->drawable.value : 0, m_ownerInstanceIdentity.value, m_generation,
         native ? native->swapchainGeneration : 0,
         output ? output->view.handle.targetGeneration : 0});
  };
  if (!generation.IsValid())
  {
    recordTargetGate(1);
    return {};
  }
  if (!identity.IsValid())
  {
    recordTargetGate(2);
    return {};
  }
  if (m_presentationTargetIdentity != identity)
  {
    recordTargetGate(3);
    return {};
  }
  if (!m_native.wayland)
  {
    recordTargetGate(4);
    return {};
  }
  if (!m_native.wayland->Target().IsReady())
  {
    recordTargetGate(5);
    return {};
  }

  const auto& nativeTarget = m_native.wayland->Target().Identity();
  if (nativeTarget.presentationGeneration != generation.value)
  {
    recordTargetGate(6);
    return {};
  }
  if (nativeTarget.surface != identity.surface)
  {
    recordTargetGate(7);
    return {};
  }
  if (nativeTarget.drawable != identity.drawable)
  {
    recordTargetGate(8);
    return {};
  }

  recordTargetGate(9); // exact logical/native target preflight passed; owner dispatch follows

  VulkanCompletedSdrOutputPublication* candidateSdrPublication{};
  if (firstCandidateSdrBinding)
  {
    if (presentationFeedbackId == 0 || !m_frameCoordinator ||
        firstCandidateSdrBinding->runtime.owner != m_ownerInstanceIdentity ||
        firstCandidateSdrBinding->runtime.runtimeGeneration != m_generation ||
        firstCandidateSdrBinding->target.generation != generation ||
        firstCandidateSdrBinding->target.identity != identity ||
        !(candidateSdrPublication =
              m_frameCoordinator->FirstCandidateSdrPublication(*firstCandidateSdrBinding)))
    {
      recordTargetGate(10);
      return {};
    }
  }

  if (ordinaryGuiPresentation && nativeGuiPresentation && !permit &&
      !firstCandidateSdrBinding && HasReadyNativeGuiDemand())
    return PresentOrdinaryNativeGui(presentationFeedbackId, diagnosticOpportunityIdentity,
                                    beforeNativePresent, feedbackOwner);

  // Bind only the publication that this exact target-qualified presenter is about to hand
  // to its executor. Never look up a mutable "latest GUI" at deferred native issue time.
  VulkanWaylandNativeFeedbackOwner ordinaryOwner;
  const VulkanWaylandNativeFeedbackOwner* owner = &feedbackOwner;
  if (ordinaryGuiPresentation && IsActive() && !m_videoFrameExpected && !permit &&
      !firstCandidateSdrBinding && m_frameCoordinator)
  {
    const auto bind = [&](const auto& output, uint64_t publicationGeneration,
                          uint64_t realizationGeneration)
    {
      if (!output.IsValid() || output.videoSourceIdentity || output.workTicket ||
          !output.guiContentIdentity)
        return;
      const VulkanGuiPresentationDemandIdentity demand{
          *output.guiContentIdentity, nativeTarget, output.outputTransformGeneration,
          realizationGeneration};
      if (!output.logicalComposition)
        return;
      const auto composition = *output.logicalComposition;
      const auto outputHandle = output.view.handle;
      if (!m_frameCoordinator->GuiPresentationDemand().MatchesClaim(demand, composition))
        return;
      ordinaryOwner = feedbackOwner;
      ordinaryOwner.beginIssue =
          [this, prior = feedbackOwner.beginIssue, demand, composition, outputHandle,
           publicationGeneration, presentationFeedbackId](
              const VulkanWaylandPresentOperationIdentity& operation, bool& feedbackCreated)
          {
            if (prior && !prior(operation, feedbackCreated))
              return false;
            if (m_frameCoordinator && (presentationFeedbackId == 0 || feedbackCreated))
              static_cast<void>(m_frameCoordinator->GuiPresentationDemand().BeginIssue(
                  demand, composition, outputHandle, publicationGeneration,
                  presentationFeedbackId, operation));
            // Superseded GUI demand never revokes an already accepted native/resource owner.
            return true;
          };
      ordinaryOwner.finishAttempt =
          [this, prior = feedbackOwner.finishAttempt, demand, composition, outputHandle,
           publicationGeneration](const VulkanWaylandPresentOperationIdentity& attempted,
                                  const VulkanWaylandPresentOperation& receipt)
          {
            if (m_frameCoordinator)
              static_cast<void>(m_frameCoordinator->GuiPresentationDemand().FinishIssue(
                  demand, composition, outputHandle, publicationGeneration, attempted, receipt));
            if (prior)
              prior(attempted, receipt);
          };
      owner = &ordinaryOwner;
    };
    if (m_pqOutputContract && m_native.pqPresentation)
    {
      if (const auto* output = m_native.pqPresentation->ReadyOutput())
        bind(*output, output->publicationGeneration, m_realizationGeneration);
    }
    else if (m_native.output && m_native.output->Publication().Current())
    {
      const auto& output = *m_native.output->Publication().Current();
      bind(output, 0, output.realizationGeneration);
    }
  }
  return PresentCompletedNativeFrame(NativeFrameProgressMode::PRESENTATION_OWNER,
                                     presentationFeedbackId, std::move(permit), permitCallbacks,
                                     diagnosticOpportunityIdentity, candidateSdrPublication,
                                     beforeNativePresent, beforePqNativePresent, *owner);
}

bool VulkanRuntimeBundle::CanRouteNativeGui() const noexcept
{
  // Launch configuration, read once (getenv walks the environment every pass).
  static const bool requested = [] {
    const char* value = std::getenv("KODI_VULKAN_F15_DIRECT_GUI");
    return value && std::string_view{value} == "1";
  }();
  if (!requested || m_nativeGuiRouteDisabled ||
      !IsActive() || !m_nativeReady || m_videoFrameExpected || m_videoGraphDetachPending ||
      m_unsubmittedPresentationRevoked || !m_native.gui || !m_native.composition ||
      !m_native.wayland || !m_native.wayland->Target().IsReady() || !m_frameCoordinator ||
      !m_candidateImageDescription ||
      GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      m_frameCoordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_frameCoordinator->LastAcceptedCompositionMode() != VulkanCompositionMode::GUI_ONLY ||
      m_frameCoordinator->HasQueuedVideoGuiTransaction() ||
      m_frameCoordinator->HasPendingVideoGraphAttachment() ||
      !m_native.gui->Frame().MaterializationComplete() ||
      !m_native.gui->Targets().HasQualifiedGuiOnlyContent())
    return false;

  const bool pq = m_pqOutputContract.has_value();
  if (pq)
  {
    // A native PQ transform has no SDR runtime-request field. The bundle's
    // exact application request classifies the GUI-only runtime instead.
    if (!m_runtimeOutputRequestProvenance ||
        m_runtimeOutputRequestProvenance->participants !=
            KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
        m_outputTransform.runtimeOutputRequest || m_outputTransform.videoProvenance ||
        !m_outputTransform.nativePqPolicy || !m_native.pqOutput || !m_native.pqPresentation ||
        !m_native.pqPresentation->CanAcceptDirect() ||
        !m_native.pqOutput->MatchesNativeGuiSource(m_native.gui->Targets(),
                                                  *m_outputTransform.nativePqPolicy))
      return false;
  }
  else if (!m_native.output || !m_native.presentation ||
           !m_outputTransform.runtimeOutputRequest ||
           m_outputTransform.runtimeOutputRequest->participants !=
               KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
           !m_native.output->NormalExecutionIdle() || m_native.output->HasOutstandingOwnership())
    return false;

  const auto& target = m_native.wayland->Target();
  const auto& swapchain = *target.Swapchain();
  const auto& realization = m_native.wayland->Realization();
  const auto& pipeline = pq ? m_native.pqOutput->GuiOnlyFusedPipeline()
                            : m_native.output->GuiOnlyFusedPipeline();
  const auto content = m_native.gui->Frame().ObserveCurrentContent();
  const auto description = m_candidateImageDescription->GetSnapshot();
  VulkanFusedOutputRecordRequest encodingRequest;
  encodingRequest.compositionMode = VulkanCompositionMode::GUI_ONLY;
  encodingRequest.workingMode = m_native.composition->WorkingDomain().mode;
  encodingRequest.transform = m_outputTransform;
  const auto encoding = ResolveVulkanNativeGuiOutputEncoding(swapchain.PresentationContract(),
      swapchain.Format(), swapchain.ColorSpace(), encodingRequest);
  const bool common = content && target.Identity().IsValid() && m_outputTransformGeneration != 0 &&
         target.Identity().executionContext == m_native.composition->ExecutionContext() &&
         target.Identity().swapchainGeneration == m_realizationGeneration &&
         target.Identity().presentationGeneration == OutputPresentationTargetGeneration() &&
         target.Identity().surface == m_presentationTargetIdentity.surface &&
         target.Identity().drawable == m_presentationTargetIdentity.drawable &&
         swapchain.HostObservableAcquireEnabled() && swapchain.AcquiredImageReleaseEnabled() &&
         !swapchain.HasActiveDirectWrappers() &&
         swapchain.PresentationContract().requiredImageUsage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE &&
         pipeline.pipeline && pipeline.pipeline->IsValid() && encoding &&
         pipeline.encoding == *encoding &&
         CandidateImageDescriptionIdentityMatches(*this, description);
  if (!common)
    return false;
  if (pq)
  {
    using namespace KODI::WINDOWING::WAYLAND;
    const auto& contract = swapchain.PresentationContract();
    return description.identity.outputPolicy == *m_outputTransform.nativePqPolicy &&
           description.state == WaylandCandidateImageDescriptionState::READY &&
           description.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
           description.attachmentState == WaylandCandidateImageDescriptionAttachmentState::MARSHALLED &&
           description.preparedResourceGeneration != 0 && description.physicalCompletionCount == 0 &&
           description.parameters && description.parameters->encoding == contract.surfaceEncoding &&
           description.parameters->primaries == contract.primaries &&
           description.parameters->transfer == contract.transfer &&
           description.parameters->range == contract.range &&
           !description.parameters->linearSdrReferenceWhiteNits &&
           (contract.signal == VulkanWaylandPresentationSignal::HDR_LINEAR
                ? description.parameters->IsLinearHdrDescription()
                : !description.parameters->linearHdrBt2020 &&
                      description.parameters->staticMetadata.IsStructurallyValid()) &&
           m_outputEnvironment && m_outputEnvironment->HasAuthoritativeGuiFacts() &&
           m_outputEnvironment->guiReferenceWhiteNits == m_outputTransform.sdrReferenceWhiteNits;
  }
  return m_native.output->Realization().format == swapchain.Format() &&
         MatchesVulkanLinearSdrPresentationDescription(realization, swapchain.Format(),
             swapchain.Format(), m_outputTransform.sdrReferenceWhiteNits,
             m_presentationTargetIdentity, std::nullopt, description);
}

bool VulkanRuntimeBundle::HasReadyNativeGuiDemand() const noexcept
{
  if (!CanRouteNativeGui() ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()))
    return false;
  const auto content = m_native.gui->Frame().ObserveCurrentContent();
  return content && !m_frameCoordinator->GuiPresentationDemand().Covers(
      {*content, m_native.wayland->Target().Identity(), m_outputTransformGeneration,
       m_realizationGeneration});
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult VulkanRuntimeBundle::PresentOrdinaryNativeGui(
    uint64_t feedbackId, uint64_t diagnosticOpportunityIdentity,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner) noexcept
{
  VulkanNativeFrameProgressResult result;
  if (!HasReadyNativeGuiDemand() || !beforeNativePresent ||
      (feedbackId != 0 && !feedbackOwner.beginIssue))
    return result;
  auto& target = m_native.wayland->Target();
  auto& swapchain = *target.Swapchain();
  auto& lifecycle = *target.Lifecycle();
  const bool pq = m_pqOutputContract.has_value();
  if (pq && !feedbackId)
    return result;
  auto& pool = m_native.gui->Targets();
  auto& tracker = m_frameCoordinator->GuiPresentationDemand();
  const auto input = MakeRuntimeFrameInput();
  const auto working = m_native.composition->WorkingDomain();
  const VulkanLogicalCompositionContract logical{m_native.composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, working.mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto transform = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{logical}
             ? std::optional{input.outputTransform} : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform, logical);
  const auto fallback = [&](const char* reason) {
    m_nativeGuiRouteDisabled = true;
    CLog::Log(LOGWARNING, "VULKAN-F15-GUI-DIRECT phase=FALLBACK reason={}", reason);
    return result;
  };
  if (!working.IsValid() || !transform ||
      (pq ? working.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
                !transform->MatchesHdrOutputFormat(swapchain.Format())
          : working.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
                !transform->MatchesSdrOutputFormat(swapchain.Format())))
    return fallback("TRANSFORM");

  VulkanWaylandAcquiredImage acquired;
  const auto acquire = lifecycle.AcquireForDirectPreparation(swapchain, acquired);
  using Acquire = VulkanWaylandFrameStatus;
  if (acquire == Acquire::NOT_READY || acquire == Acquire::TIMEOUT ||
      acquire == Acquire::ACQUIRE_PENDING || acquire == Acquire::PRESENT_RELEASE_PENDING)
  {
    result.presentation = VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK;
    return result;
  }
  if (acquire != Acquire::SUCCESS && acquire != Acquire::SUBOPTIMAL)
    return fallback("ACQUIRE");
  if (lifecycle.ResolveNativeColorAttachment(swapchain, acquired) == VK_NULL_HANDLE)
    return fallback("ATTACHMENT");

  auto lease = m_native.gui->Frame().AcquireCurrentLease();
  if (!lease || !lease->IsValid())
    return fallback("GUI_LEASE");
  const auto releaseLease = [&]() {
    if (lease->IsValid())
      static_cast<void>(pool.ReleaseUnconsumed(*lease));
  };
  const auto content = pool.CurrentContentIdentity();
  const auto view = lease->View();
  if (!content || !view.IsValid() || lease->Identity() != content->target ||
      view.ContentGeneration() != content->contentGeneration ||
      view.ImageGeneration() != content->imageGeneration)
  {
    releaseLease();
    return fallback("GUI_CONTENT");
  }
  auto descriptor = m_native.composition->CreateDescriptorSet({VK_NULL_HANDLE,
      view.ImageView(), VK_IMAGE_LAYOUT_UNDEFINED, view.Layout(), VulkanCompositionMode::GUI_ONLY});
  if (!descriptor)
  {
    releaseLease();
    return fallback("DESCRIPTOR");
  }
  const VulkanGuiPresentationDemandIdentity demand{*content, target.Identity(),
      input.outputTransformGeneration, input.realizationGeneration};
  if (!tracker.Accept(demand, logical))
  {
    releaseLease();
    return fallback("GUI_DEMAND");
  }
  VulkanFusedOutputRecordRequest draw;
  draw.compositionMode = VulkanCompositionMode::GUI_ONLY;
  draw.workingMode = working.mode;
  draw.gui = {view.Image(), view.ImageView(), view.Format(), view.Extent(), view.Layout(),
      view.Usage(), view.Identity().targetGeneration, view.ImageGeneration(), input.guiColor,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha, logical.executionContext,
      view.SignalEnvelope()};
  draw.descriptors = descriptor->Binding();
  draw.guiReferenceWhiteNits = input.guiReferenceWhiteNits;
  draw.transform = *transform;
  if (pq)
  {
    auto& graph = *m_native.pqPresentation;
    const auto owner = tracker.BindNativeFeedbackOwner(feedbackOwner, demand, logical,
                                                       acquired, feedbackId);
    const auto status = graph.PresentNativeGui(acquired, pool, *lease, *content,
        m_native.pqOutput->GuiOnlyFusedPipeline(), descriptor, draw,
        m_candidateImageDescription, feedbackId, owner, beforeNativePresent,
        &result.nativePresentOperation);
    if (status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED)
      result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
    else if (graph.IsPending())
      result.presentation = VulkanNativePresentationDisposition::FAILED;
    else
    {
      releaseLease();
      tracker.ReleaseUnissued();
      return fallback("PQ_PRE_ISSUE");
    }
    tracker.ReleaseUnissued();
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
        "VULKAN-F15-GUI-DIRECT phase=NATIVE content={} swapchain={} index={} serial={} feedback={} result={} domain=PQ",
        content->contentGeneration, acquired.swapchainGeneration, acquired.index,
        acquired.acquireSerial, feedbackId, static_cast<int>(status));
    return result;
  }
  auto& presenter = m_native.presentation->Coordinator();
  const auto& native = target.Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.targetIdentity = m_presentationTargetIdentity;
  request.targetGeneration = {native.presentationGeneration};
  request.geometry = m_native.wayland->Geometry();
  request.surfaceIdentity = native.surface;
  request.drawableGeneration = native.drawable;
  request.realization = m_native.wayland->Realization();
  request.executionContext = logical.executionContext;
  request.realizationGeneration = input.realizationGeneration;
  request.diagnosticOpportunityIdentity = diagnosticOpportunityIdentity;
  request.presentationFeedbackId = feedbackId;
  request.beforeNativePresent = beforeNativePresent;
  request.linearDescription = m_candidateImageDescription;
  request.feedbackOwner = tracker.BindNativeFeedbackOwner(feedbackOwner, demand, logical,
                                                          acquired, feedbackId);
  const auto receipt = presenter.PresentNativeGui(request, acquired, pool, *lease, *content,
      m_native.output->GuiOnlyFusedPipeline(), descriptor, draw);
  const bool submitted = receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
                         receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL;
  result.nativePresentOperation = receipt.nativePresentOperation;
  if (submitted)
    result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
  else if (presenter.IsPending())
    result.presentation = VulkanNativePresentationDisposition::FAILED;
  else
  {
    releaseLease();
    tracker.ReleaseUnissued();
    return fallback("PRE_ISSUE");
  }
  // The native owner retains GPU resources through exact completion. Never release
  // or retry through the copy route when the disposition is uncertain.
  tracker.ReleaseUnissued();
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
      "VULKAN-F15-GUI-DIRECT phase=NATIVE content={} swapchain={} index={} serial={} feedback={} result={}",
      content->contentGeneration, acquired.swapchainGeneration, acquired.index,
      acquired.acquireSerial, feedbackId, static_cast<int>(receipt.result));
  return result;
}

bool VulkanRuntimeBundle::IsCurrentOrdinaryGuiDemandSettled() const noexcept
{
  if (!IsActive() || m_videoFrameExpected || !m_frameCoordinator || !m_native.gui ||
      !m_native.wayland || !m_native.wayland->Target().IsReady())
    return false;
  const auto content = m_native.gui->Frame().ObserveCurrentContent();
  return content && m_frameCoordinator->GuiPresentationDemand().IsSettled(
      {*content, m_native.wayland->Target().Identity(), m_outputTransformGeneration,
       m_realizationGeneration});
}

bool VulkanRuntimeBundle::ObserveOrdinaryGuiPresentationFeedback(
    uint64_t feedbackId, const KODI::WINDOWING::PresentationSurfaceIdentity& surface,
    bool presented) noexcept
{
  return m_frameCoordinator &&
         m_frameCoordinator->GuiPresentationDemand().ObserveFeedback(feedbackId, surface,
                                                                      presented);
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedNativeFrame(
    NativeFrameProgressMode mode,
    uint64_t presentationFeedbackId,
    std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks,
    uint64_t diagnosticOpportunityIdentity,
    VulkanCompletedSdrOutputPublication* candidateSdrPublication,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforePqNativePresent,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner) noexcept
{
  VulkanNativeFrameProgressResult result;
  const auto recordOwnerGate = [this, mode, presentationFeedbackId,
                                diagnosticOpportunityIdentity](uint16_t gate) noexcept {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    const auto* const output = m_native.pqPresentation
                                  ? m_native.pqPresentation->ReadyOutput()
                                  : nullptr;
    const auto& target = m_native.wayland && m_native.wayland->Target().IsReady()
                             ? m_native.wayland->Target().Identity()
                             : VulkanWaylandPresentationTargetIdentity{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, gate,
        119,
        {diagnosticOpportunityIdentity, m_ownerInstanceIdentity.value, m_generation,
         static_cast<uint64_t>(mode), target.presentationGeneration,
         target.swapchainGeneration,
         output ? output->outputTransformGeneration : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration
                                               : 0,
         presentationFeedbackId, gate});
  };
  if (m_unsubmittedPresentationRevoked)
  {
    if (mode == NativeFrameProgressMode::PRESENTATION_OWNER)
      recordOwnerGate(1);
    return result;
  }
  const bool presentationOwnerState =
      m_state == VulkanRuntimeState::ACTIVE || m_state == VulkanRuntimeState::QUIESCING ||
      m_state == VulkanRuntimeState::QUIESCENT;
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING) ||
      (mode == NativeFrameProgressMode::PRESENTATION_OWNER && !presentationOwnerState))
  {
    if (mode == NativeFrameProgressMode::PRESENTATION_OWNER)
      recordOwnerGate(2); // runtime state does not admit presentation-owner progression
    return result;
  }

  if (m_pqOutputContract)
  {
    if (!m_native.pqOutput || !m_native.pqPresentation || !m_native.wayland)
    {
      if (mode == NativeFrameProgressMode::PRESENTATION_OWNER)
        recordOwnerGate(3); // required PQ/WSI graph absent
      return result;
    }
    // DRAIN already reconciled submitted work or progressed exact acquire cancellation
    // in ProgressNativeFrameWork. Never re-enter native issue on this route.
    if (mode == NativeFrameProgressMode::DRAIN)
    {
      recordOwnerGate(4);
      return result;
    }
    // A direct preparation has no pool publication. Preserve the exact native
    // owner boundary and never fall through to a competing copy request.
    if (m_frameCoordinator && m_frameCoordinator->HasDirectJoinedPreparation())
    {
      const auto ready = m_frameCoordinator->ObserveReadyDirectJoinedOutput();
      auto& graph = *m_native.pqPresentation;
      if (!ready || mode != NativeFrameProgressMode::PRESENTATION_OWNER || !IsActive() ||
          !m_videoFrameExpected || permit || !presentationFeedbackId ||
          !feedbackOwner.beginIssue || !permitCallbacks.reserveIssue ||
          !m_outputTransform.nativePqPolicy.has_value() || !m_candidateImageDescription ||
          !m_native.wayland->Target().IsReady() || !graph.CanAcceptDirect())
        return result;
      const auto& native = m_native.wayland->Target().Identity();
      if (ready->outputTransformGeneration != m_outputTransformGeneration ||
          ready->realizationGeneration != m_realizationGeneration ||
          ready->ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
          ready->ticket.runtimeGeneration != m_generation ||
          ready->ticket.presentationTargetGeneration != native.presentationGeneration ||
          ready->ticket.presentationTargetIdentity != m_presentationTargetIdentity)
      {
        m_frameCoordinator->FinishDirectJoinedPresentation(false);
        return result;
      }
      const auto& beforeDirect = beforePqNativePresent ? beforePqNativePresent : beforeNativePresent;
      if (!beforeDirect)
        return result;
      const auto status = graph.PresentDirect(ready->acquired, ready->dependency, ready->ticket,
          ready->outputTransformGeneration, m_candidateImageDescription, permitCallbacks,
          presentationFeedbackId, feedbackOwner, beforeDirect, &result.nativePresentOperation,
          ready->qualifiedRpuRenderInputAttached);
      const bool submitted = status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED;
      m_frameCoordinator->FinishDirectJoinedPresentation(submitted || graph.IsPending());
      result.presentation = submitted ? VulkanNativePresentationDisposition::SUBMITTED
                                      : VulkanNativePresentationDisposition::FAILED;
      if (submitted)
        result.submittedVideoWorkTicket = ready->ticket;
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
          "VULKAN-F15-DIRECT phase=NATIVE ticket={} swapchain={} index={} serial={} feedback={} result={} domain=PQ",
          ready->ticket.identity.value, ready->acquired.swapchainGeneration, ready->acquired.index,
          ready->acquired.acquireSerial, presentationFeedbackId, static_cast<int>(status));
      return result;
    }
    // A reserved pending identity is not a completed publication. Only the exact
    // ordinary ACTIVE presentation-owner permit may enter the dependent path.
    auto& pqGraph = *m_native.pqPresentation;
    const auto& pendingAcquire = pqGraph.PendingOutputAcquirePermit();
    const bool resumePendingAcquire = permit && pendingAcquire == permit;
    const bool reservedPendingOutput = permit && !pendingAcquire &&
        !pqGraph.IsPending() &&
        m_native.pqOutput->Publication().ReservedIdentity() == std::optional{permit->output};
    if (resumePendingAcquire || reservedPendingOutput)
    {
      if (pqGraph.PendingOutputOperationBusy())
        return result;
      const auto cancelUnsubmitted = [&]() noexcept
      {
        if (pqGraph.PendingOutputAcquirePermit() == permit)
          static_cast<void>(pqGraph.CancelPendingAcquire());
        else if (permitCallbacks.context && permitCallbacks.cancelIssue)
          permitCallbacks.cancelIssue(permitCallbacks.context, *permit);
        result.presentation = VulkanNativePresentationDisposition::FAILED;
      };
      const auto binding = m_frameCoordinator
          ? m_frameCoordinator->ObservePendingVideoOutputRead(permit->workTicket) : std::nullopt;
      if (mode != NativeFrameProgressMode::PRESENTATION_OWNER || !IsActive() ||
          !m_nativeReady || !m_videoFrameExpected || !m_native.video || m_videoGraphDetachPending ||
          GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
          !permit->IsValid() || permit->feedbackId != presentationFeedbackId ||
          permit->outputRetentionLeaseIdentity || permit->output.fieldOutputOperation ||
          permit->runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
          permit->runtimeGeneration != m_generation ||
          permit->presentationTargetGeneration != OutputPresentationTargetGeneration() ||
          permit->presentationTargetIdentity != OutputPresentationTargetIdentity() ||
          !HasPresentedVideoFrameExact(permit->source, permit->workTicket) ||
          !binding || !binding->pq ||
          binding->outputTransformGeneration != m_outputTransformGeneration ||
          binding->realizationGeneration != m_realizationGeneration ||
          m_native.pqOutput->Publication().ReservedIdentity() != std::optional{permit->output})
      {
        // If the producer completed while the acquire was deferred, retain the
        // real completed publication and explicitly retire the old acquire/permit.
        cancelUnsubmitted();
        return result;
      }
      VulkanWaylandAcquiredImage acquired;
      const auto acquire = pqGraph.AcquirePendingOutputImage(
          *m_frameCoordinator, *binding, *permit, permitCallbacks, acquired);
      if (acquire != VulkanWaylandFrameStatus::SUCCESS)
      {
        if (acquired.IsValid() &&
            (acquire == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
             acquire == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING))
          return result; // same permit and acquired image remain graph-owned
        cancelUnsubmitted();
        if (acquire == VulkanWaylandFrameStatus::NOT_READY ||
            acquire == VulkanWaylandFrameStatus::TIMEOUT)
          result.presentation = VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK;
        return result;
      }
      const auto copy = pqGraph.SubmitPendingOutputCopy(
          *m_frameCoordinator, *binding, *permit, permitCallbacks, acquired);
      if (copy != VulkanPendingPqNativeCopyStatus::SUBMITTED)
      {
        // A rejected recording can release the acquire. Containment cannot;
        // cancel only the unissued scheduler permit, not the accepted GPU owner.
        cancelUnsubmitted();
        return result;
      }
      VulkanWaylandPresentOperation operation;
      const auto issue = pqGraph.IssuePendingOutputCopy(
          *permit, permitCallbacks, acquired, operation, feedbackOwner, beforePqNativePresent);
      if (operation.identity.IsValid())
        result.nativePresentOperation = operation;
      if (issue == VulkanWaylandPresentationStatus::SUCCESS &&
          operation.identity.IsValid() &&
          operation.enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED)
      {
        result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
        result.submittedVideoWorkTicket = permit->workTicket;
        result.submittedPqPublicationGeneration = permit->output.publicationGeneration;
        result.submittedPqOutputHandle = binding->handle;
      }
      else
      {
        // The graph retains the copy and WSI image; no second native attempt.
        if (permitCallbacks.context && permitCallbacks.cancelIssue)
          permitCallbacks.cancelIssue(permitCallbacks.context, *permit);
        result.presentation = VulkanNativePresentationDisposition::FAILED;
      }
      return result;
    }
    LogVideoGuiCompositionState(5);
    const auto* const outputBeforePresentation = m_native.pqPresentation->ReadyOutput();
    const auto outputSourceBeforePresentation =
        outputBeforePresentation ? outputBeforePresentation->videoSourceIdentity : std::nullopt;
    const auto outputTargetGenerationBeforePresentation =
        outputBeforePresentation ? outputBeforePresentation->view.handle.targetGeneration : 0;
    const auto outputCompletionBeforePresentation =
        outputBeforePresentation ? outputBeforePresentation->completion.timelineValue : 0;
    // PQ video issue requires its exact permit, including an accepted acquire continuation.
    const auto submittedVideoTicket = permit ? std::optional{permit->workTicket} : std::nullopt;
    const auto status = m_native.pqPresentation->PresentCompletedOutput(
        0, 0, std::move(permit), permitCallbacks, presentationFeedbackId,
        &result.nativePresentOperation, beforePqNativePresent, feedbackOwner);
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED
              ? KODI::UTILS::FlightEvent::SUBMIT
              : status == VulkanRuntimePqPresentationGraphStatus::FAILED
                    ? KODI::UTILS::FlightEvent::REJECT
                    : KODI::UTILS::FlightEvent::DEFER,
          static_cast<uint16_t>(status), 119,
          {m_ownerInstanceIdentity.value, m_generation,
           outputSourceBeforePresentation ? outputSourceBeforePresentation->epoch : 0,
           outputSourceBeforePresentation ? outputSourceBeforePresentation->sequence : 0,
           outputSourceBeforePresentation ? outputSourceBeforePresentation->timelineGeneration : 0,
           outputTargetGenerationBeforePresentation,
           m_native.wayland->Target().Identity().presentationGeneration,
           m_native.wayland->Target().Identity().swapchainGeneration, presentationFeedbackId,
           static_cast<uint64_t>(mode),
           outputCompletionBeforePresentation, 1});
    }
    LogVideoGuiCompositionState(6, static_cast<int>(status));
    if (status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED &&
        !m_nativePresentationSubmittedLogged)
    {
      const auto& target = m_native.wayland->Target().Identity();
      CLog::Log(LOGINFO,
                "VULKAN-GUI-PROGRESS phase=NATIVE_PRESENT_SUBMITTED owner={} "
                "runtimeGeneration={} executionGeneration={} presentationGeneration={} "
                "surfaceGeneration={} drawableGeneration={} swapchainGeneration={} "
                "next=WAYLAND_PRESENTATION_FEEDBACK",
                m_ownerInstanceIdentity.value, m_generation,
                m_native.pqPresentation->ExecutionContext().contextGeneration,
                target.presentationGeneration, target.surface.generation, target.drawable.value,
                target.swapchainGeneration);
      m_nativePresentationSubmittedLogged = true;
    }
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH PQ_PRESENTATION_SUBMIT status={} outputPublished={} "
        "presentationPending={} targetReady={}",
        static_cast<int>(status), m_native.pqOutput->Publication().HasCurrent(),
        m_native.pqPresentation->IsPending(), m_native.wayland->Target().IsReady());
    if (status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED)
    {
      result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
      const auto* submitted = m_native.pqPresentation->SubmittedOutput();
      if (submitted && submittedVideoTicket && submitted->workTicket == submittedVideoTicket &&
          submitted->videoSourceIdentity == std::optional{submittedVideoTicket->source})
        result.submittedVideoWorkTicket = submittedVideoTicket;
      if (submitted && submitted->joinedProducer && submitted->workTicket && m_frameCoordinator)
      {
        m_frameCoordinator->NoteJoinedNativeSubmission(*submitted);
        KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
            "VULKAN-G3-PRESENTATION submitted=true ticket={} target={} feedback={}",
            submitted->workTicket->identity.value, submitted->view.handle.targetGeneration,
            presentationFeedbackId);
      }
      result.submittedSourceLessPqOutput =
          outputBeforePresentation && !outputSourceBeforePresentation;
      if (outputBeforePresentation)
      {
        result.submittedPqPublicationGeneration =
            outputBeforePresentation->publicationGeneration;
        result.submittedPqOutputHandle = outputBeforePresentation->view.handle;
        if (KODI::UTILS::FlightRecorderIsEnabled())
        {
          const auto gui = outputBeforePresentation->guiContentIdentity.value_or(
              VulkanGuiCurrentContentIdentity{});
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
              KODI::UTILS::FlightEvent::SUBMIT, 1,
              static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputLifecycleReason::PQ_NATIVE_ATTEMPT),
              {outputBeforePresentation->publicationGeneration,
               outputBeforePresentation->view.handle.poolGeneration,
               outputBeforePresentation->view.handle.slot,
               outputBeforePresentation->view.handle.slotGeneration,
               outputBeforePresentation->view.handle.targetGeneration,
               outputBeforePresentation->view.handle.imageGeneration, presentationFeedbackId,
               gui.target.poolGeneration, gui.target.slot, gui.target.slotGeneration,
               gui.target.targetGeneration, gui.contentGeneration});
        }
      }
    }
    else if (status == VulkanRuntimePqPresentationGraphStatus::FAILED)
      result.presentation = VulkanNativePresentationDisposition::FAILED;
    else if (status == VulkanRuntimePqPresentationGraphStatus::NO_IMAGE_AVAILABLE)
      result.presentation = VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK;
    return result;
  }

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;
  auto* const sdrPublication = candidateSdrPublication
                                   ? candidateSdrPublication
                                   : m_native.output ? &m_native.output->Publication() : nullptr;

  if (m_frameCoordinator && m_frameCoordinator->HasDirectJoinedPreparation())
  {
    const auto ready = m_frameCoordinator->ObserveReadyDirectJoinedOutput();
    if (!ready || mode != NativeFrameProgressMode::PRESENTATION_OWNER || !IsActive() ||
        !m_videoFrameExpected || candidateSdrPublication || !presentationFeedbackId ||
        !beforeNativePresent || !feedbackOwner.beginIssue || !permitCallbacks.reserveIssue ||
        !presentation || presentation->IsPending() || !m_native.wayland || !Foundation())
      return result;
    const auto& native = m_native.wayland->Target().Identity();
    if (ready->outputTransformGeneration != m_outputTransformGeneration ||
        ready->realizationGeneration != m_realizationGeneration ||
        ready->ticket.runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
        ready->ticket.runtimeGeneration != m_generation ||
        ready->ticket.presentationTargetGeneration != native.presentationGeneration ||
        ready->ticket.presentationTargetIdentity != m_presentationTargetIdentity)
    {
      m_frameCoordinator->FinishDirectJoinedPresentation(false);
      return result;
    }
    VulkanSdrWaylandPresentationRequest request;
    request.targetIdentity = m_presentationTargetIdentity;
    request.targetGeneration = {native.presentationGeneration};
    request.geometry = m_native.wayland->Geometry();
    request.surfaceIdentity = native.surface;
    request.drawableGeneration = native.drawable;
    request.realization = m_native.wayland->Realization();
    request.executionContext = Foundation()->Device().ExecutionContext();
    request.realizationGeneration = m_realizationGeneration;
    request.diagnosticOpportunityIdentity = diagnosticOpportunityIdentity;
    request.presentationFeedbackId = presentationFeedbackId;
    request.beforeNativePresent = beforeNativePresent;
    request.feedbackOwner = feedbackOwner;
    request.videoPermitCallbacks = permitCallbacks;
    request.linearDescription = m_candidateImageDescription;
    const auto receipt = presentation->PresentDirect(request, ready->acquired, ready->dependency,
        ready->ticket, ready->outputTransformGeneration);
    const bool submitted = receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
                           receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL;
    m_frameCoordinator->FinishDirectJoinedPresentation(submitted || presentation->IsPending());
    result.nativePresentOperation = receipt.nativePresentOperation;
    result.presentation = submitted ? VulkanNativePresentationDisposition::SUBMITTED
                                    : VulkanNativePresentationDisposition::FAILED;
    if (submitted)
      result.submittedVideoWorkTicket = ready->ticket;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
        "VULKAN-F15-DIRECT phase=NATIVE ticket={} swapchain={} index={} serial={} feedback={} result={}",
        ready->ticket.identity.value, ready->acquired.swapchainGeneration, ready->acquired.index,
        ready->acquired.acquireSerial, presentationFeedbackId, static_cast<int>(receipt.result));
    return result;
  }

  const auto recordSdrDecision = [this, diagnosticOpportunityIdentity, presentationFeedbackId,
                                  mode, presentation](uint16_t reason,
                                                       const VulkanCompletedSdrOutput* output,
                                                       bool alreadyPresented) noexcept {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        reason, 300,
        {diagnosticOpportunityIdentity,
         static_cast<uint64_t>(m_state),
         static_cast<uint64_t>(mode),
         presentationFeedbackId,
         output ? output->outputTransformGeneration : 0,
         output ? output->view.handle.poolGeneration : 0,
         output ? output->view.handle.slot : 0,
         output ? output->view.handle.slotGeneration : 0,
         output ? output->view.handle.targetGeneration : 0,
         output ? output->view.handle.imageGeneration : 0,
         alreadyPresented,
         static_cast<uint64_t>(presentation && presentation->IsPending())});
    const auto handle = output ? output->view.handle : VulkanOutputTargetHandle{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::STATE, reason,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::PRESENT_DECISION),
        {diagnosticOpportunityIdentity, reason, m_ownerInstanceIdentity.value, m_generation,
         handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         handle.imageGeneration, output ? output->outputTransformGeneration : 0,
         m_lastPresentedOutput ? m_lastPresentedOutput->targetGeneration : 0,
         static_cast<uint64_t>(presentation && presentation->IsPending())});
    if (!output)
      return;
    const auto recordHandle = [this, diagnosticOpportunityIdentity,
                               outputTransformGeneration = output->outputTransformGeneration](
                                  const VulkanOutputTargetHandle& handle,
                                  uint16_t handleRole) noexcept {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SELECT,
          handleRole, 301,
          {diagnosticOpportunityIdentity, outputTransformGeneration, handle.poolGeneration,
           handle.slot, handle.slotGeneration, handle.targetGeneration,
           handle.imageGeneration, handle.executionContext.contextGeneration, 0, 0, 0, 0});
    };
    recordHandle(output->view.handle, 1); // current publication handle
    if (m_lastPresentedOutput)
      recordHandle(*m_lastPresentedOutput, 2); // last-presented handle; role is explicit
  };

  if (!m_native.presentation)
  {
    recordSdrDecision(1, nullptr, false);
    return result;
  }
  if (!sdrPublication)
  {
    recordSdrDecision(2, nullptr, false);
    return result;
  }
  if (!m_native.wayland)
  {
    recordSdrDecision(3, sdrPublication->Current() ? &*sdrPublication->Current() : nullptr,
                      false);
    return result;
  }
  if (!sdrPublication || !sdrPublication->Current())
  {
    recordSdrDecision(4, nullptr, false);
    return result;
  }

  if (!presentation)
  {
    recordSdrDecision(5, &*sdrPublication->Current(), false);
    return result;
  }
  if (presentation->IsPending())
  {
    recordSdrDecision(6, &*sdrPublication->Current(), false);
    return result;
  }

  if (mode == NativeFrameProgressMode::DRAIN)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH PRESENTATION_SUPPRESSED mode=DRAIN "
                                       "reason=NO_ACCEPTED_SDR_PRESENTATION_REQUEST");
    recordSdrDecision(7, &*sdrPublication->Current(), false);
    return result;
  }

  const auto& output = *sdrPublication->Current();
  if (!candidateSdrPublication && m_lastPresentedOutput &&
      *m_lastPresentedOutput == output.view.handle)
  {
    recordSdrDecision(8, &output, true);
    return result;
  }
  recordSdrDecision(9, &output, false); // Dispatch to the generic SDR coordinator.

  const auto& targetIdentity = m_native.wayland->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = sdrPublication;
  request.targetIdentity = m_presentationTargetIdentity;
  request.targetGeneration = {targetIdentity.presentationGeneration};
  request.geometry = m_native.wayland->Geometry();
  request.surfaceIdentity = targetIdentity.surface;
  request.drawableGeneration = targetIdentity.drawable;
  request.realization = m_native.wayland->Realization();
  const auto* foundation = Foundation();
  if (!foundation)
  {
    recordSdrDecision(10, &output, false);
    return result;
  }
  request.executionContext = foundation->Device().ExecutionContext();
  request.realizationGeneration = m_realizationGeneration;
  request.semaphoreIndex = 0;
  request.diagnosticOpportunityIdentity = diagnosticOpportunityIdentity;
  request.presentationFeedbackId = presentationFeedbackId;
  request.beforeNativePresent = beforeNativePresent;
  request.feedbackOwner = feedbackOwner;
  // Bind the runtime's existing description owner on every linear present. The coordinator
  // validates it at request admission and again at native issue; no candidate is created here.
  if (request.realization.IsLinearSdrStorage())
    request.linearDescription = m_candidateImageDescription;
  if (!candidateSdrPublication && IsActive() && presentationFeedbackId != 0 &&
      permitCallbacks.reserveIssue && output.workTicket && !output.fieldOutputOperation)
  {
    request.videoPermitOutput = MakeSdrVideoPresentationOutputIdentity(output);
    if (!request.videoPermitOutput ||
        output.workTicket->runtimeOwnerIdentity != m_ownerInstanceIdentity.value ||
        output.workTicket->runtimeGeneration != m_generation ||
        output.workTicket->presentationTargetGeneration != targetIdentity.presentationGeneration ||
        output.workTicket->presentationTargetIdentity != m_presentationTargetIdentity)
      return result;
    request.videoPermitCallbacks = permitCallbacks;
  }
  const auto sdrOutputHandle = output.view.handle;
  const auto sdrOutputTransformGeneration = output.outputTransformGeneration;
  const auto submittedVideoTicket = output.videoSourceIdentity && output.workTicket &&
                                            output.workTicket->source == *output.videoSourceIdentity
                                        ? output.workTicket
                                        : std::nullopt;
  const auto receipt = presentation->Present(request);
  result.nativePresentOperation = receipt.nativePresentOperation;
  if ((receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
       receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL) &&
      presentation->HasSourceReadLease())
  {
    // The presentation executor now owns a separate read lease on this exact publication and
    // retains it through GPU completion. Transfer the transaction pin only after that handoff.
    m_candidateFirstVideoSdrOutput = nullptr;
    m_candidateFirstVideoSdrOutputReadLease.reset();
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        receipt.nativeSubmitAttempted ? KODI::UTILS::FlightEvent::SUBMIT
                                      : KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(receipt.result),
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::OWNER_RETURN),
        {diagnosticOpportunityIdentity, m_ownerInstanceIdentity.value, m_generation,
         sdrOutputHandle.poolGeneration, sdrOutputHandle.slot,
         sdrOutputHandle.slotGeneration, sdrOutputHandle.targetGeneration,
         sdrOutputHandle.imageGeneration, sdrOutputTransformGeneration,
         static_cast<uint64_t>(receipt.nativeSubmitAttempted),
         static_cast<uint64_t>(receipt.nativeSubmitResult), presentationFeedbackId});
  if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
      receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto gui = output.guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::SUBMIT, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputLifecycleReason::SDR_NATIVE_ATTEMPT),
          {output.completion.timelineValue, output.view.handle.poolGeneration,
           output.view.handle.slot, output.view.handle.slotGeneration,
           output.view.handle.targetGeneration, output.view.handle.imageGeneration,
           presentationFeedbackId, gui.target.poolGeneration, gui.target.slot,
           gui.target.slotGeneration, gui.target.targetGeneration, gui.contentGeneration});
    }
    const char* presentResult = receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL
                                    ? "SUBOPTIMAL"
                                    : "PRESENTED";
    if (m_frameCoordinator &&
        IsVideoCompositionMode(m_frameCoordinator->LastAcceptedCompositionMode()))
    {
      const auto* const swapchain = m_native.wayland->Target().Swapchain();
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-NATIVE-PRESENT phase=SUBMIT presentationFeedbackId={} "
          "outputTargetGeneration={} "
          "outputImageGeneration={} outputPoolGeneration={} outputSlot={} "
          "outputSlotGeneration={} outputPublicationGeneration={} "
          "outputRealizationGeneration={} outputExtent={}x{} outputLayout={} "
          "executionPhysicalDevice={} executionContextGeneration={} "
          "presentationTargetGeneration={} surfaceGeneration={} drawableGeneration={} "
          "swapchainGeneration={} swapchainVkFormat={} acquiredImageIndex={} "
          "acquiredImageGeneration={} "
          "commandSubmitAttempted={} commandSubmitVkResult={} queuePresentResult={} "
          "feedbackAvailable={} result=SUBMITTED",
          presentationFeedbackId, output.view.handle.targetGeneration,
          output.view.handle.imageGeneration, output.view.handle.poolGeneration,
          output.view.handle.slot, output.view.handle.slotGeneration,
          output.outputTransformGeneration, output.realizationGeneration, output.view.extent.width,
          output.view.extent.height, static_cast<int>(output.view.layout),
          output.view.handle.executionContext.physicalDevice.value,
          output.view.handle.executionContext.contextGeneration,
          targetIdentity.presentationGeneration, targetIdentity.surface.generation,
          targetIdentity.drawable.value, targetIdentity.swapchainGeneration,
          swapchain ? static_cast<int>(swapchain->Format()) : static_cast<int>(VK_FORMAT_UNDEFINED),
          receipt.imageIndex, receipt.imageGeneration, receipt.nativeSubmitAttempted,
          static_cast<int>(receipt.nativeSubmitResult), presentResult, presentationFeedbackId != 0);
    }
    m_lastPresentedOutput = output.view.handle;
    if (output.joinedProducer && output.workTicket && m_frameCoordinator)
    {
      m_frameCoordinator->NoteJoinedNativeSubmission(output);
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
          "VULKAN-G3-PRESENTATION submitted=true ticket={} target={} feedback={}",
          output.workTicket->identity.value, output.view.handle.targetGeneration,
          presentationFeedbackId);
    }
    result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
    result.submittedVideoWorkTicket = submittedVideoTicket;
  }
  else if (receipt.result != VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
           receipt.result != VulkanSdrWaylandPresentationResult::COMPLETION_PENDING)
  {
    result.presentation = VulkanNativePresentationDisposition::FAILED;
  }
  else if (receipt.result == VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
           (receipt.diagnosticBlocker == VulkanSdrPresentationBlocker::ACQUIRE_NOT_READY ||
            receipt.diagnosticBlocker == VulkanSdrPresentationBlocker::ACQUIRE_TIMEOUT))
  {
    result.presentation = VulkanNativePresentationDisposition::WAITING_FOR_FRAME_CALLBACK;
  }
  return result;
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult VulkanRuntimeBundle::ProgressNativeFrame(
    NativeFrameProgressMode mode) noexcept
{
  if (mode != NativeFrameProgressMode::DRAIN || m_state != VulkanRuntimeState::QUIESCING)
    return {};
  ProgressNativeFrameWork(NativeFrameProgressMode::DRAIN,
                          VulkanNativeProgressOrigin::QUIESCE_DRAIN);
  if (!m_unsubmittedPresentationRevoked)
    return PresentCompletedNativeFrame(NativeFrameProgressMode::DRAIN);

  // This exact initial target was authoritatively superseded before native submission. Continue
  // draining its accepted GPU work, but do not let the cleanup path present that stale target.
  // Retire an unconsumed completed SDR publication directly once no presentation is in flight.
  if (m_native.output && m_native.output->Publication().Current() &&
      (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()))
    static_cast<void>(m_native.output->Publication().Retire());
  return {};
}

void VulkanRuntimeBundle::Present(bool rendered, bool videoLayer) noexcept
{
  if (IsActive() && m_callbacks.present)
    m_callbacks.present(m_callbacks.context, rendered, videoLayer);
}

bool VulkanRuntimeBundle::Reset(int width, int height) noexcept
{
  if (!IsActive() || width <= 0 || height <= 0 ||
      (m_callbacks.reset && !m_callbacks.reset(m_callbacks.context, width, height)))
    return false;
  if (m_frameCoordinator)
    static_cast<void>(m_frameCoordinator->CancelObservedFirstCandidateGuiOnlySdr());
  ++m_generation;
  const auto commandOrigin = CommandOrigin();
  if (m_native.gui)
    m_native.gui->SetCommandOrigin(commandOrigin);
  if (m_native.output)
    m_native.output->SetCommandOrigin(commandOrigin);
  if (m_native.pqOutput)
    m_native.pqOutput->SetCommandOrigin(commandOrigin);
  if (m_native.presentation)
    m_native.presentation->SetCommandOrigin(commandOrigin);
  if (m_native.pqPresentation)
    m_native.pqPresentation->SetCommandOrigin(commandOrigin);
  return true;
}

bool VulkanRuntimeBundle::ReleaseRetiredOutputTarget(bool waitForFinalShutdown) noexcept
{
  if (!m_nativeReady ||
      (m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING))
    return false;
  ReleaseCandidateFirstVideoSdrOutputPin();
  if (m_native.pqPresentation &&
      !m_native.pqPresentation->RetireUnsubmittedFirstCandidateVideoOutput())
    return false;
  if (!m_native.output && !m_native.pqOutput)
    return true;
  if ((m_native.output && m_native.output->HasOutstandingOwnership()) ||
      (m_native.pqOutput && m_native.pqOutput->HasOutstandingOwnership()) ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()) ||
      (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()))
    return false;

  // A permanently retiring output graph can now own native-held libplacebo wrappers.
  // Retain the graph while exact per-image host destruction readiness is pending.
  if ((m_native.output &&
       !m_native.output->Targets().PrepareForLibplaceboRetirement(waitForFinalShutdown)) ||
      (m_native.pqOutput &&
       !m_native.pqOutput->Targets().PrepareForLibplaceboRetirement(waitForFinalShutdown)))
    return false;

  // The frame coordinator and presentation graph borrow the persistent output graph. Tear
  // those dependents down first; the remaining pool/image lifetime then ends at graph reset.
  m_frameCoordinator.reset();
  m_native.pqPresentation.reset();
  m_native.presentation.reset();
  m_native.output.reset();
  m_native.pqOutput.reset();
  m_pqOutputContract.reset();
  return true;
}

bool VulkanRuntimeBundle::ReleaseRetiredWaylandTarget() noexcept
{
  if (!m_nativeReady || !m_native.wayland ||
      (m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING) ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()) ||
      (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()))
    return false;
  m_native.pqPresentation.reset();
  if (!m_native.wayland->Target().IsReady())
    return true;

  // No frame work may use these borrowed targets after quiescence. Keep the Vulkan target's
  // CanDestroy/FREE-image guard as the authority for native swapchain/surface release.
  m_frameCoordinator.reset();
  m_native.presentation.reset();
  return m_native.wayland->DestroyForDestructiveActivation();
}

bool VulkanRuntimeBundle::DestroyWaylandTargetForFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!m_nativeReady || !m_native.wayland || !Foundation() ||
      (m_state != VulkanRuntimeState::QUIESCING &&
       m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING) ||
      !authority.IsValid() || authority.Device() != Foundation()->Device().Get() ||
      authority.ExecutionContext() != Foundation()->Device().ExecutionContext())
    return false;
  if ((m_native.presentation && m_native.presentation->Coordinator().IsPending()) ||
      (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()))
    return false;
  if (m_native.wayland->DestroyForFinalShutdown(authority) !=
      VulkanWaylandPresentationShutdownStatus::DESTROYED)
    return false;
  return true;
}

bool VulkanRuntimeBundle::FinalizeForTerminalShutdown(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!m_native.foundation || !authority.IsValid() ||
      authority.Device() != m_native.foundation->Device().Get() ||
      authority.ExecutionContext() != m_native.foundation->Device().ExecutionContext() ||
      m_state == VulkanRuntimeState::ACTIVE || m_state == VulkanRuntimeState::UNINITIALIZED ||
      m_state == VulkanRuntimeState::TERMINAL || m_activationPrepared ||
      !IsCandidateImageDescriptionRetirementTerminal())
    return false;

  // Terminal teardown may reset the graph without going through normal detach. Refuse the
  // teardown before touching any borrower while an admission/submission scope still pins it.
  {
    std::lock_guard lock(m_videoGraphStorageMutex);
    m_videoGraphDetachPending = true;
    if (m_videoGraphStoragePins != 0)
      return false;
  }
  if (authority.Disposition() == VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN &&
      m_native.video && !m_native.video->AbandonLibplaceboImagesForDeviceLoss(authority))
    return false;
  if (m_native.video && !m_native.video->CanRetireBackend())
    return false;

  // Drop borrowers first. Their destructors may contain submitted work, but the exact terminal
  // authority proves the device can no longer access any generation-local resource. Such cleanup
  // is deliberately terminal-only and never changes command-pool slot or normal quiescence state.
  m_frameCoordinator.reset();
  m_native.pqPresentation.reset();
  m_native.presentation.reset();
  if (m_native.wayland && !DestroyWaylandTargetForFinalShutdown(authority))
    return false;
  m_native.wayland.reset();
  if (m_native.gui)
    m_native.gui->PrepareForTerminalTeardown(authority.Disposition());
  // Deferred GUI-frame retirements can hold texture leases whose descriptor-set owner is the
  // GUI graph. Resolve those children before destroying that graph's descriptor pool. Device-idle
  // authority permits normal RAII destruction; device-loss authority contains the native handles.
  if (!m_native.foundation->PrepareRetirementForTerminalTeardown(authority))
    return false;
  m_native.pqOutput.reset();
  m_native.output.reset();
  m_pqOutputContract.reset();
  m_native.composition.reset();
  {
    std::lock_guard lock(m_videoGraphStorageMutex);
    if (m_videoGraphStoragePins != 0)
      return false;
    m_videoExecutionGraph.store(nullptr, std::memory_order_release);
    m_native.video.reset();
  }
  m_native.gui.reset();
  m_nativeReady = false;
  m_finalShutdownTerminal = true;
  m_state = VulkanRuntimeState::TERMINAL;
  return true;
}

bool VulkanRuntimeBundle::BeginRetire() noexcept
{
  if (m_activationPrepared || m_state == VulkanRuntimeState::RETIRING ||
      m_state == VulkanRuntimeState::TERMINAL)
    return false;
  if (m_native.video &&
      m_native.video->CloseAndRetirePreparedResource() !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    return false;
  // Generation-local resources may retire after this runtime's latched quiesce proof. The
  // Foundation/device remains separately guarded by its own live command-pool quiescence.
  if (m_nativeReady && (!IsLocallyQuiescent() || !ObserveOutstandingOwnership().Empty()))
    return false;
  if (!m_nativeReady && m_state != VulkanRuntimeState::ACTIVE &&
      m_state != VulkanRuntimeState::READY && m_state != VulkanRuntimeState::QUIESCENT)
    return false;
  if (m_native.video)
  {
    // Once retirement is eligible, stop new graph work before observing exact
    // wrapper host readiness. A busy pl_tex keeps the runtime owner intact for
    // its next normal retirement progression; it cannot reopen admission.
    m_native.video->SetAcceptingNewWork(false);
    if (!m_native.video->CanRetireBackend())
      return false;
  }
  m_state = VulkanRuntimeState::RETIRING;
  if (m_native.video)
    m_native.video->Invalidate();
  return true;
}

bool VulkanRuntimeBundle::FinishRetire() noexcept
{
  if (m_state != VulkanRuntimeState::RETIRING)
    return false;
  m_state = VulkanRuntimeState::TERMINAL;
  return true;
}

} // namespace KODI::RENDERING::VULKAN
