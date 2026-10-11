#include "VulkanRuntimeBundle.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "utils/VulkanDiagnosticControl.h"
#include "VulkanVideoRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/log.h"

#include <cassert>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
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
      return Status::IDENTITY_MISMATCH;
    if (CandidateImageDescriptionRetirementIsTerminal(*this))
      return Status::COMPLETE;
    if (m_candidateImageDescriptionAdmissionClosed)
      return Status::OWNER_ADMISSION_CLOSED;

    const auto result = owner->MarkStale();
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
  bundle->m_native = std::move(graphSet);
  const VulkanCommandOrigin commandOrigin{ownerIdentity->value, bundle->m_generation, identity,
                                          true};
  bundle->m_native.gui->SetCommandOrigin(commandOrigin);
  bundle->m_native.composition->SetCommandOrigin(commandOrigin);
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

bool VulkanRuntimeBundle::Activate() noexcept
{
  if (m_state == VulkanRuntimeState::ACTIVE)
    return true;
  if (!PrepareActivation())
    return false;
  CommitPreparedActivation();
  return true;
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
  m_state = VulkanRuntimeState::QUIESCING;
  if (m_native.video)
    m_native.video->SetAcceptingNewWork(false);
  // Candidate-local graph leases and immutable command origins establish this runtime's drain.
  // Commands owned by another runtime may continue on the shared Foundation; whole-pool
  // quiescence remains required only by IsQuiescent() before destroying the Foundation itself.
  auto certificate = ObserveLocalQuiescenceCertificate();
  if (certificate && certificate->IsComplete())
  {
    m_localQuiescenceCertificate = std::move(certificate);
    m_quiescenceReached = true;
    m_state = VulkanRuntimeState::QUIESCENT;
  }
  return true;
}

std::optional<VulkanRuntimeLocalQuiescenceCertificate>
VulkanRuntimeBundle::ObserveLocalQuiescenceCertificate() const noexcept
{
  VulkanRuntimeLocalQuiescenceCertificate certificate;
  certificate.nativeTrackingRequired = m_nativeReady;
  certificate.runtime = CommandOrigin();
  certificate.graphOwnership = ObserveOutstandingOwnership();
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
  m_unpresentedCandidateGuiContentReleased = false;
  KODI_VULKAN_DIAGNOSTIC_LOG(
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
  auto* wayland = m_native.wayland.get();
  auto* presentation = m_native.presentation.get();
  const VulkanWaylandPresentationTargetIdentity* nativeIdentity =
      wayland && wayland->Target().IsReady() ? &wayland->Target().Identity() : nullptr;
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
                (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership())
          ? "NATIVE_PRESENTATION_PENDING"
      : m_lastPresentedOutput                ? "OUTPUT_ALREADY_PRESENTED"
      : m_unsubmittedPresentationRevoked      ? "ALREADY_REVOKED"
                                               : nullptr;
  if (rejectReason)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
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
      KODI_VULKAN_DIAGNOSTIC_LOG(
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
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-RUNTIME-PRESENTATION phase=INITIAL_SUPERSESSION_CHECK result=REJECTED "
            "reason=PQ_OUTPUT_TARGET_NOT_RETIRED runtimeOwner={} runtimeGeneration={}",
            m_ownerInstanceIdentity.value, m_generation);
        return false;
      }
    }
  }

  m_unsubmittedPresentationRevoked = true;
  m_supersededTargetGeneration = generation;
  m_supersededTargetIdentity = identity;
  m_supersededGuiPoolGeneration = m_native.gui ? m_native.gui->Targets().PoolGeneration() : 0;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-PRESENTATION state=INITIAL_TARGET_SUPERSEDED owner={} runtime={} "
      "ptaGeneration={} drawable={} drainSubmission=SUPPRESSED",
      m_ownerInstanceIdentity.value, m_generation, generation.value, identity.drawable.value);
  return true;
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
  ownership.video = m_native.video && m_native.video->HasOutstandingOwnership();
  return ownership;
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
    add(m_native.video->Producer().HasActiveTransaction());
  }
  if (m_frameCoordinator)
    add(static_cast<uint64_t>(m_frameCoordinator->State()));
  if (m_native.composition)
  {
    add(static_cast<uint64_t>(m_native.composition->Executor().State()));
    add(m_native.composition->Executor().HasPendingCompletionToken());
    add(m_native.composition->Executor().PendingCompletionValue());
    add(m_native.composition->Executor().HasOutputLease());
    add(m_native.composition->Publication().Current().has_value());
  }
  if (m_native.output)
  {
    add(static_cast<uint64_t>(m_native.output->Executor().State()));
    add(m_native.output->Executor().HasOutputLease());
    add(m_native.output->Publication().Current().has_value());
  }
  if (m_native.pqOutput)
  {
    add(static_cast<uint64_t>(m_native.pqOutput->Executor().State()));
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

bool VulkanRuntimeBundle::ProgressQuiesce() noexcept
{
  if (m_state == VulkanRuntimeState::QUIESCENT)
    return IsLocallyQuiescent();
  if (m_state != VulkanRuntimeState::QUIESCING)
    return false;

  ProgressNativeFrame(NativeFrameProgressMode::DRAIN);
  if (m_state == VulkanRuntimeState::QUIESCING && m_native.pqOutput &&
      m_native.pqPresentation && !m_native.pqPresentation->HasOutstandingOwnership())
  {
    const bool retired = m_native.pqOutput->RetireUnpresentedCompletedOutputForQuiesce();
    if (retired)
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-CANDIDATE-OUTPUT-QUIESCE owner={} runtimeGeneration={} "
          "retiredUnpresentedCompletedOutput=true publicationCurrent=false "
          "presentationOwnership=false",
          m_ownerInstanceIdentity.value, m_generation);
  }
  auto certificate = ObserveLocalQuiescenceCertificate();
  if (!certificate || !certificate->IsComplete())
    return false;
  m_localQuiescenceCertificate = std::move(certificate);
  m_quiescenceReached = true;
  m_state = VulkanRuntimeState::QUIESCENT;
  return true;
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
    const auto preparation = m_native.composition->ObserveTargetPreparation();
    if (input.candidateImageDescription)
    {
      const auto description = input.candidateImageDescription->GetSnapshot();
      const auto& identity = description.identity;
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
        preparation->mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
        m_nextOutputPoolGeneration == 0 ||
        m_nextOutputPoolGeneration == std::numeric_limits<uint64_t>::max())
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
      return result;
    }

    VulkanRuntimePqOutputContract contract{
        input.intent, m_ownerInstanceIdentity, *preparation,
        VK_FORMAT_A2B10G10R10_UNORM_PACK32, KODI::VIDEO::OutputColorRange::FULL,
        10, KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT,
        m_nextOutputPoolGeneration};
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
      KODI_VULKAN_DIAGNOSTIC_LOG(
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
        m_native.composition->Targets(), m_ownerInstanceIdentity, m_generation,
        preparation->extent, contract.outputFormat,
        contract.outputPoolGeneration, input.outputPipelineApi, input.outputImageApi,
        input.outputOffscreenApi, input.pqOutputApi, input.descriptorApi};
    auto graphResult = VulkanRuntimePqOutputGraph::Create(graphInput);
    result.pqGraphStatus = graphResult.first;
    if (graphResult.first != VulkanRuntimePqOutputGraphStatus::SUCCESS || !graphResult.second)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::PQ_GRAPH_FAILED;
      return result;
    }
    const auto commandOrigin = CommandOrigin();
    graphResult.second->SetCommandOrigin(commandOrigin);

    result.waylandTargetStatus = m_native.wayland->PreparePqPresentation(
        contract.range, contract.channelDepth, presentationGeneration);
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

    m_native.pqOutput = std::move(graphResult.second);
    m_native.pqPresentation = std::move(pqPresentationResult.second);
    m_candidateImageDescription = input.candidateImageDescription;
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
      !input.contract->videoProvenance && input.contract->IsValid() &&
      input.contract->surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      input.contract->primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
      input.contract->transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
      input.contract->encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      input.contract->channelDepth == 8 &&
      input.contract->inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
      input.contract->targetFormat == KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER &&
      !input.contract->minimumLuminanceNits && !input.contract->peakLuminanceNits &&
      input.contract->luminanceSource == KODI::VIDEO::HdrOutputLuminanceSource::NONE;
  if (!input.contract || !input.contract->IsValid() ||
      (!input.contract->HasValidVideoProvenance() && !guiOnlySdrRequest))
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  const auto& transform = *input.contract;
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
    const auto preparation = m_native.composition->ObserveTargetPreparation();
    const auto* const surfaceOwner = m_native.wayland->SurfaceOwner();
    const auto& identity = input.presentationTargetIdentity;
    const bool exactSdrTarget =
        preparation && preparation->IsValid() &&
        preparation->mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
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
        !m_native.video && !input.candidateImageDescription;
    if (!exactSdrTarget)
    {
      result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
      return result;
    }
  }
  if (!m_native.composition->ObserveTargetPreparation())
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
  auto outputResult = VulkanRuntimeSdrOutputGraph::Create(outputInput);
  result.outputGraphStatus = outputResult.first;
  if (outputResult.first != VulkanRuntimeSdrOutputGraphStatus::SUCCESS ||
      !outputResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED;
    return result;
  }
  auto output = std::move(outputResult.second);
  m_native.output = std::move(output);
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
    bool predecessorSurfaceDestructionAuthorized) noexcept
{
  m_presentationCommitEntered = true;
  VulkanRuntimeOutputRealizationResult result;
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
  result.waylandTargetStatus = pqRoute
                                   ? m_native.wayland->CommitPresentation(swapchainGeneration,
                                                                          oldSwapchain)
                                   : m_native.wayland->RealizeOutput(
                                         m_outputTransform, m_pendingPresentationGeneration,
                                         swapchainGeneration, oldSwapchain);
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
    m_native.presentation = std::move(presentationResult.second);
  }
  m_realizationGeneration = m_native.wayland->Target().Identity().swapchainGeneration;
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
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_CHECK runtimeGeneration={} state={} "
            "nativeReady={} videoAlreadyPresent={} foundationPresent={} guiPresent={} "
            "compositionPresent={} frameCoordinatorPresent={} frameCoordinatorState={} "
            "stateAllowsAttach={}",
            m_generation, RuntimeStateName(m_state),
            m_nativeReady, m_native.video != nullptr, foundation != nullptr, m_native.gui != nullptr,
            m_native.composition != nullptr, m_frameCoordinator != nullptr,
            m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
            stateAllowsAttach);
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
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED reason={}", reason);
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, reason};
  }
  VulkanRuntimeVideoGraphInput graphInput{*foundation, request, m_generation, m_outputPolicy};
  auto result = VulkanRuntimeVideoGraph::Create(graphInput);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=VIDEO_GRAPH_CREATE status={} graphPresent={}",
            RuntimeVideoGraphStatusName(result.first), result.second != nullptr);
  if (result.first != VulkanRuntimeVideoGraphStatus::SUCCESS || !result.second)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
              "reason=VIDEO_GRAPH_CREATE_FAILED graphStatus={}",
              RuntimeVideoGraphStatusName(result.first));
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "VIDEO_GRAPH_CREATE_FAILED"};
  }
  const auto graphIdentity = result.second->ExecutionContext();
  const auto foundationIdentity = foundation->Device().ExecutionContext();
  const bool identityMatches = graphIdentity == foundationIdentity;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=GRAPH_IDENTITY graphGeneration={} "
            "foundationGeneration={} matches={}",
            graphIdentity.contextGeneration, foundationIdentity.contextGeneration, identityMatches);
  if (!identityMatches)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status=REJECTED "
              "reason=EXECUTION_CONTEXT_MISMATCH");
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            "EXECUTION_CONTEXT_MISMATCH"};
  }
  if (m_frameCoordinator)
  {
    // Keep the existing coordinator: its composition executor may own a
    // pending GUI-only transaction that must continue to reconcile after the
    // video graph is attached. Replacing the coordinator would strand that
    // executor in PENDING and turn the next Execute() into INVALID_INPUT.
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_ENTER coordinatorPresent=1");
    const auto attachResult = m_frameCoordinator->AttachVideoGraph(*result.second, m_generation);
    if (!attachResult.IsAccepted())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=COORDINATOR_ATTACH_RESULT status=REJECTED "
                "reason={}", attachResult.reason);
      return attachResult;
    }
    m_native.video = std::move(result.second);
    m_videoExecutionGraph.store(m_native.video.get(), std::memory_order_release);
    m_native.video->SetPublicationSourceAuthority(
        m_presentedVideoFrame
            ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
            : std::nullopt);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT status={} reason={}",
              attachResult.disposition ==
                      VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE
                  ? "ACTIVE"
                  : "PENDING",
              attachResult.reason);
    return attachResult;
  }
  else
  {
    m_native.video = std::move(result.second);
    m_videoExecutionGraph.store(m_native.video.get(), std::memory_order_release);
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
      m_videoExecutionGraph.store(nullptr, std::memory_order_release);
      m_native.video.reset();
      m_frameCoordinator.reset();
      return attachResult;
    }
    return attachResult;
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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
  if (!m_native.video)
    return false;
  m_native.video->SetAcceptingNewWork(false);
  if (m_frameCoordinator && m_frameCoordinator->HasPendingVideoGraphAttachment())
  {
    if (!m_frameCoordinator->CancelPendingVideoGraph(*m_native.video) ||
        m_native.video->HasOutstandingOwnership())
      return false;
  }
  else if (!m_frameCoordinator || !m_frameCoordinator->DetachActiveVideoGraph(*m_native.video))
    return false;
  m_native.video->Invalidate();
  m_videoExecutionGraph.store(nullptr, std::memory_order_release);
  m_native.video.reset();
  return true;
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
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 reason=STALE_GEOMETRY_TARGET "
          "runtimeOwner={} runtimeGeneration={} frameTargetGeneration={} runtimeTargetGeneration={}",
          m_ownerInstanceIdentity.value, m_generation,
          videoFrame->geometry->targetGeneration.value, m_pendingPresentationGeneration);
      return false;
    }
  }
  else if (videoFrame)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_RESULT stored=0 "
              "reason=FRAME_WITHOUT_EXPECTATION expected=0 framePresent=1 "
              "oldExpected={} oldFramePresent={}",
              oldExpected, oldFramePresent);
    return false;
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
    const auto* const oldTarget = oldSource && m_native.video
                                      ? m_native.video->Producer().Publication().FindExact(*oldSource)
                                      : nullptr;
    const auto* const newTarget = videoFrame && m_native.video
                                      ? m_native.video->Producer().Publication().FindExact(
                                            videoFrame->source)
                                      : nullptr;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VULKAN-VIDEO-FRAME-SOURCE-CHANGE runtimeOwner={} runtimeGeneration={} "
        "old={}:{}:{} oldTicket={} oldT={} oldTGeneration={} new={}:{}:{} newTicket={} "
        "newT={} newTGeneration={} coordinatorState={} compositionState={} pqPublication={}:{}:{} "
        "pqTicket={}",
        m_ownerInstanceIdentity.value, m_generation, oldSource ? oldSource->epoch : 0,
        oldSource ? oldSource->sequence : 0, oldSource ? oldSource->timelineGeneration : 0,
        oldTicket ? oldTicket->identity.value : 0, oldTarget != nullptr,
        oldTarget ? oldTarget->targetGeneration : 0, videoFrame ? videoFrame->source.epoch : 0,
        videoFrame ? videoFrame->source.sequence : 0,
        videoFrame ? videoFrame->source.timelineGeneration : 0,
        videoFrame && videoFrame->workTicket ? videoFrame->workTicket->identity.value : 0,
        newTarget != nullptr, newTarget ? newTarget->targetGeneration : 0,
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
        m_native.composition ? static_cast<int>(m_native.composition->Executor().State()) : -1,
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

  m_videoFrameExpected = videoExpected;
  m_presentedVideoFrame = std::move(videoFrame);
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
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-FRAME-BRIDGE EXPECTATION old={} new={} reason={}",
              oldExpected, m_videoFrameExpected, reason);
  }
  if (!m_presentedVideoFrame)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE CLEAR reason={} previousFramePresent={} "
              "expectedBefore={} expectedAfter={}",
              reason, oldFramePresent, oldExpected, m_videoFrameExpected);
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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
  VideoGuiCompositionDiagnosticState state;
  state.phase = phase;
  state.operationResult = operationResult;
  state.coordinatorState = m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1;
  state.compositionExecutorState =
      m_native.composition ? static_cast<int>(m_native.composition->Executor().State()) : -1;
  state.outputExecutorState =
      m_native.pqOutput ? static_cast<int>(m_native.pqOutput->Executor().State()) : -1;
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
  CLog::Log(LOGINFO,
            "VIDEO_GUI_COMPOSITION phase={} schedulerSource={}:{}:{} compositionSource={}:{}:{} "
            "runtimeOwner={} runtimeGeneration={} "
            "executionGeneration={} ptaGeneration={} surface={} drawable={} "
            "compositionExecutorState={} coordinatorState={} compositionMode={} "
            "videoRenderTargetGeneration={} outputExecutorState={} outputCandidate={} "
            "outputRuntimeGeneration={} outputTargetGeneration={} outputSlotGeneration={} "
            "outputImageGeneration={} completionValue={} operationResult={} guiExecutorState={} "
            "guiContentDefined={}",
            phaseName, state.frameEpoch, state.frameSequence, state.frameTimeline,
            state.compositionEpoch, state.compositionSequence, state.compositionTimeline,
            m_ownerInstanceIdentity.value, m_generation,
            m_native.composition ? m_native.composition->ExecutionContext().contextGeneration : 0,
            m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
            m_presentationTargetIdentity.drawable.value, state.compositionExecutorState,
            state.coordinatorState,
            m_frameCoordinator ? static_cast<int>(m_frameCoordinator->LastAcceptedCompositionMode()) : -1,
            state.frameTargetGeneration, state.outputExecutorState,
            output ? output->candidate.value : 0, output ? output->runtimeGeneration : 0,
            state.outputTargetGeneration, state.outputSlotGeneration, state.outputImageIndex,
            state.completionValue, state.operationResult,
            m_native.gui ? static_cast<int>(m_native.gui->Frame().State()) : -1,
            m_guiInitialContentComplete);
  m_lastVideoGuiCompositionDiagnostic = state;
}

void VulkanRuntimeBundle::ProgressNativeFrameWork() noexcept
{
  ProgressNativeFrameWork(NativeFrameProgressMode::NORMAL);
}

void VulkanRuntimeBundle::ProgressNativeVideoGraphDetach() noexcept
{
  if (m_state == VulkanRuntimeState::ACTIVE && m_native.video)
    ProgressNativeFrameWork(NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN);
}

void VulkanRuntimeBundle::ProgressNativeFrameWork(NativeFrameProgressMode mode) noexcept
{
  if (m_frameCoordinator && m_native.video &&
      m_frameCoordinator->HasPendingVideoGraphAttachment() &&
      m_frameCoordinator->PendingVideoGraphRuntimeGeneration() != m_generation)
  {
    const uint64_t requestedGeneration =
        m_frameCoordinator->PendingVideoGraphRuntimeGeneration();
    if (m_frameCoordinator->CancelPendingVideoGraph(*m_native.video))
    {
      m_native.video->Invalidate();
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGWARNING,
                "VULKAN-VIDEO-ATTACH state=CANCELLED reason=RUNTIME_GENERATION_CHANGED "
                "requestedGeneration={} currentGeneration={}",
                requestedGeneration, m_generation);
    }
  }
  const auto coordinatorState = m_frameCoordinator
                                    ? static_cast<int>(m_frameCoordinator->State())
                                    : -1;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_BEGIN mode={} runtimeState={} active={} "
            "gui={} coordinator={} coordinatorState={} videoPending={} videoActive={} "
            "presentationPending={}",
            static_cast<int>(mode), static_cast<int>(m_state), IsActive(), m_native.gui != nullptr,
            m_frameCoordinator != nullptr, coordinatorState,
            m_native.video && m_native.video->HasPendingSubmission(),
            m_native.video && m_native.video->Producer().HasActiveTransaction(),
            m_native.presentation && m_native.presentation->Coordinator().IsPending());
  if (Foundation())
    Foundation()->Retirement().Poll();
  const bool candidateExecution = mode == NativeFrameProgressMode::CANDIDATE_EXECUTION;
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING) ||
      (mode == NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN && !IsActive()) ||
      mode == NativeFrameProgressMode::PRESENTATION_OWNER ||
      (candidateExecution &&
       (m_state != VulkanRuntimeState::PREPARING || !m_native.video || !m_native.pqOutput ||
        !m_native.pqPresentation)) ||
      !m_native.gui || !m_frameCoordinator)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_SKIPPED mode={} runtimeState={} active={} "
              "gui={} coordinator={}",
              static_cast<int>(mode), static_cast<int>(m_state), IsActive(),
              m_native.gui != nullptr, m_frameCoordinator != nullptr);
    return;
  }

  const auto guiPoll = m_native.gui->Frame().Poll();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH GUI_PROGRESS status={}",
                             static_cast<int>(guiPoll));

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
  input.compositionMode = m_videoFrameExpected ? VulkanCompositionMode::VIDEO_GUI
                                                : VulkanCompositionMode::GUI_ONLY;

  // Retire only when RenderManager's exact scheduler disposition says this
  // publication has permanently lost its presentation opportunity. Scheduler
  // currentness alone is insufficient: a near-due current frame may have been
  // retained as PRESENT_PAST with a lawful presentation opportunity.
  const auto* const publishedPq =
      m_native.pqOutput && m_native.pqOutput->Publication().Current()
          ? &*m_native.pqOutput->Publication().Current()
          : nullptr;
  const bool exactPqDisposition = publishedPq && publishedPq->workTicket &&
      m_videoPresentationOutputDisposition &&
      m_videoPresentationOutputDisposition->state ==
          KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
  if (mode == NativeFrameProgressMode::NORMAL && IsActive() && m_native.pqOutput &&
      exactPqDisposition && m_native.pqOutput->RetireCompletedVideoOutputForDisposition(
          *m_videoPresentationOutputDisposition))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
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

  const bool noPresentationInFlight =
      (!m_native.presentation || !m_native.presentation->Coordinator().IsPending()) &&
      (!m_native.pqPresentation || !m_native.pqPresentation->HasOutstandingOwnership());
  if (mode == NativeFrameProgressMode::DRAIN &&
      m_unpresentedCandidateRetirementAuthorized && noPresentationInFlight &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE &&
      m_native.composition)
  {
    // Take only the exact completed composition still owned by this candidate's frame
    // coordinator. It has not been published to an output/presentation consumer; the pool's
    // COMPLETE state proves its GPU command finished, and the move-only lease proves this is
    // the sole unconsumed owner. Never abandon the lease: that would contain the slot rather
    // than make it safely reusable.
    auto completed = m_frameCoordinator->TakeCompletedComposition();
    const auto preparation = m_native.composition->ObserveTargetPreparation();
    const bool exactCompletedCandidateTarget =
        completed && preparation && preparation->IsValid() && completed->lease.IsValid() &&
        completed->executionContext == m_native.composition->ExecutionContext() &&
        completed->lease.Identity() == completed->view.identity &&
        completed->lease.Identity().poolGeneration == preparation->poolGeneration &&
        completed->lease.Identity().executionContext == m_native.composition->ExecutionContext() &&
        (!completed->videoSourceIdentity ||
         completed->videoSourceIdentity->IsPresentationAdmissible());
    if (!exactCompletedCandidateTarget)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGWARNING,
          "VULKAN-GUI-PROGRESS phase=UNPRESENTED_COMPOSITION_RETIRE result=BLOCKED "
          "reason=EXACT_COMPLETED_CANDIDATE_TARGET_UNAVAILABLE owner={} runtimeGeneration={}",
          m_ownerInstanceIdentity.value, m_generation);
      return;
    }

    const auto targetIdentity = completed->lease.Identity();
    const auto released = completed->lease.ReleaseCompleted();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        released == VulkanCompositionTargetPoolStatus::ACQUIRED ? LOGINFO : LOGWARNING,
        "VULKAN-GUI-PROGRESS phase=UNPRESENTED_COMPOSITION_RETIRE result={} owner={} "
        "runtimeGeneration={} poolGeneration={} targetGeneration={} slot={} "
        "executionContextGeneration={} gpuComplete=true consumerPublished=false "
        "poolStatus={}",
        released == VulkanCompositionTargetPoolStatus::ACQUIRED ? "RELEASED" : "BLOCKED",
        m_ownerInstanceIdentity.value, m_generation, targetIdentity.poolGeneration,
        targetIdentity.targetGeneration, targetIdentity.slot,
        targetIdentity.executionContext.contextGeneration, static_cast<int>(released));
    return;
  }

  if (mode == NativeFrameProgressMode::DRAIN &&
      m_unpresentedCandidateRetirementAuthorized &&
      !m_unpresentedCandidateGuiContentReleased &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input) && noPresentationInFlight &&
      m_native.gui->Frame().HasDefinedContent())
  {
    VulkanGuiTargetSlotIdentity releasedIdentity;
    const auto status =
        m_native.gui->Frame().ReleaseUnpresentedContentLease(releasedIdentity);
    KODI_VULKAN_DIAGNOSTIC_LOG(
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? LOGINFO : LOGWARNING,
        "VULKAN-GUI-PROGRESS phase=ABANDONED_VIDEO_CANDIDATE_GUI_LEASE result={} "
        "owner={} runtimeGeneration={} drawableGeneration={} poolGeneration={} "
        "targetGeneration={} slot={} slotGeneration={} executionGeneration={} "
        "coordinatorState={} "
        "videoInputUnconsumed=false presentationInFlight=false poolStatus={}",
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? "RELEASED" : "WAITING",
        m_ownerInstanceIdentity.value, m_generation, m_presentationTargetIdentity.drawable.value,
        releasedIdentity.poolGeneration, releasedIdentity.targetGeneration, releasedIdentity.slot,
        releasedIdentity.slotGeneration, releasedIdentity.executionContext.contextGeneration,
        static_cast<int>(m_frameCoordinator->State()), static_cast<int>(status));
    if (status != VulkanGuiTargetPoolStatus::ACQUIRED)
      return;
    m_unpresentedCandidateGuiContentReleased = true;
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
    KODI_VULKAN_DIAGNOSTIC_LOG(
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? LOGINFO : LOGWARNING,
        "VULKAN-GUI-PROGRESS phase=UNPRESENTABLE_CANDIDATE_LEASE_RETIRE result={} "
        "owner={} runtimeGeneration={} targetGeneration={} drawableGeneration={} "
        "poolGeneration={} slot={} slotGeneration={} executionGeneration={} poolStatus={}",
        status == VulkanGuiTargetPoolStatus::ACQUIRED ? "RELEASED" : "PENDING",
        m_ownerInstanceIdentity.value, m_generation, identity.targetGeneration,
        m_presentationTargetIdentity.drawable.value, identity.poolGeneration, identity.slot,
        identity.slotGeneration, identity.executionContext.contextGeneration,
        static_cast<int>(status));
    return;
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
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-GUI-PROGRESS phase=OBSOLETE_RUNTIME_GATE result=REJECTED "
          "reason=SUPERSESSION_IDENTITY_MISMATCH owner={} runtimeGeneration={} "
          "runtimeState={} ptaGeneration={} drawableGeneration={} guiPoolGeneration={}",
          m_ownerInstanceIdentity.value, m_generation, RuntimeStateName(m_state),
          m_pendingPresentationGeneration, m_presentationTargetIdentity.drawable.value,
          m_native.gui ? m_native.gui->Targets().PoolGeneration() : 0);
      return;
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
                static_cast<int>(guiPoll));
      m_obsoleteCompletionDrainedLogged = true;
    }

    // A previously submitted composition may still own the GUI slot. Reconcile and discard that
    // exact transaction first; only then can an unconsumed GUI_COMPLETE lease be retired.
    // Neither result is eligible for PQ output or presentation after drawable supersession.
    if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
      static_cast<void>(m_frameCoordinator->Reconcile());
    if (m_frameCoordinator->State() ==
        VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
    {
      auto obsoleteComposition = m_frameCoordinator->TakeCompletedComposition();
      if (!obsoleteComposition)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-GUI-PROGRESS phase=OBSOLETE_COMPOSITION_DRAIN result=REJECTED "
            "reason=COMPLETED_TARGET_UNAVAILABLE owner={} runtimeGeneration={}",
            m_ownerInstanceIdentity.value, m_generation);
      }
      // The returned exact target/lease is intentionally destroyed here.
    }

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
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-GUI-PROGRESS phase=OBSOLETE_GUI_CONTENT_RELEASE result=PENDING "
            "reason=EXACT_UNCONSUMED_LEASE_UNAVAILABLE owner={} runtimeGeneration={} "
            "ptaGeneration={} drawableGeneration={} guiPoolGeneration={}",
            m_ownerInstanceIdentity.value, m_generation, m_supersededTargetGeneration->value,
            m_supersededTargetIdentity->drawable.value, m_supersededGuiPoolGeneration);
        return;
      }
      m_obsoleteGuiContentReleased = true;
      KODI_VULKAN_DIAGNOSTIC_LOG(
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
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGERROR,
              "VULKAN-GUI-PROGRESS phase=OBSOLETE_OUTPUT_RETIRE result=REJECTED "
              "reason=PUBLICATION_IDENTITY_MISMATCH owner={} runtimeGeneration={}",
              m_ownerInstanceIdentity.value, m_generation);
          return;
        }
        auto obsoleteOutput = m_native.pqOutput->Publication().Take();
        if (!obsoleteOutput ||
            obsoleteOutput->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
        {
          if (obsoleteOutput)
            static_cast<void>(m_native.pqOutput->Publication().Publish(std::move(*obsoleteOutput)));
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGWARNING,
              "VULKAN-GUI-PROGRESS phase=OBSOLETE_OUTPUT_RETIRE result=PENDING "
              "reason=EXACT_OUTPUT_LEASE_NOT_RETIRED owner={} runtimeGeneration={}",
              m_ownerInstanceIdentity.value, m_generation);
          return;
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
    return;
  }

  // Every usable runtime GUI graph must have one defined target before composition
  // can acquire GUI input. This uses a normal pool slot and completion token; it
  // does not present or mutate physical presentation authority.
  if (!m_native.gui->Frame().HasDefinedContent())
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
                static_cast<int>(m_native.gui->Frame().State()), m_videoFrameExpected,
                m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                m_pendingPresentationGeneration, m_presentationTargetIdentity.drawable.value);
      m_guiInitialContentRequiredLogged = true;
    }
    const auto executorState = m_native.gui->Frame().State();
    if (mode == NativeFrameProgressMode::DRAIN &&
        m_unpresentedCandidateRetirementAuthorized)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-PROGRESS phase=INITIAL_MATERIALIZATION_SUPPRESSED "
          "reason=UNPRESENTED_CANDIDATE_RETIRING owner={} runtimeGeneration={} "
          "executorState={} guiContentDefined=false",
          m_ownerInstanceIdentity.value, m_generation, static_cast<int>(executorState));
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
                  static_cast<int>(m_native.gui->Frame().State()), m_videoFrameExpected,
                  m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                  m_presentationTargetIdentity.drawable.value);
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_SUBMITTED owner={} "
            "runtimeGeneration={} executionGeneration={} runtimeState={} executorState={} "
            "participantVideoExpected={} effectiveComposition=NONE coordinatorState={} "
            "ptaTargetGeneration={} surfaceGeneration={} drawableGeneration={} "
            "next=GUI_COMPLETION",
            m_ownerInstanceIdentity.value, m_generation,
            m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
            static_cast<int>(m_native.gui->Frame().State()), m_videoFrameExpected,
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
                    static_cast<int>(status), m_videoFrameExpected,
                    m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
                    m_presentationTargetIdentity.drawable.value);
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGINFO,
              "VULKAN-GUI-PROGRESS phase=MATERIALIZATION_WAIT owner={} runtimeGeneration={} "
              "executionGeneration={} runtimeState={} executorState={} result={} "
              "participantVideoExpected={} coordinatorState={} ptaTargetGeneration={} "
              "surfaceGeneration={} drawableGeneration={} next=GUI_TARGET_OR_COMPLETION_EVENT",
              m_ownerInstanceIdentity.value, m_generation,
              m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
              static_cast<int>(executorState), static_cast<int>(status), m_videoFrameExpected,
              m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
              m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
              m_presentationTargetIdentity.drawable.value);
          m_guiInitialContentLastWait = waitKey;
        }
      }
      if (status != VulkanGuiFrameStatus::NO_WORK)
        return;
    }
  }
  else if (!m_guiInitialContentComplete)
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
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-PROGRESS phase=INITIAL_CONTENT_COMPLETE owner={} runtimeGeneration={} "
        "executionGeneration={} runtimeState={} executorState={} guiContent=DEFINED "
        "participantVideoExpected={} coordinatorState={} ptaTargetGeneration={} "
        "surfaceGeneration={} drawableGeneration={} next=COMPOSITION",
        m_ownerInstanceIdentity.value, m_generation,
        m_native.gui->ExecutionContext().contextGeneration, RuntimeStateName(m_state),
        static_cast<int>(m_native.gui->Frame().State()), m_videoFrameExpected,
        m_frameCoordinator ? static_cast<int>(m_frameCoordinator->State()) : -1,
        m_pendingPresentationGeneration, m_presentationTargetIdentity.surface.generation,
        m_presentationTargetIdentity.drawable.value);
  }

  if (candidateExecution && m_native.video && !m_candidateVideoExecutionReady)
  {
    m_candidateVideoExecutionReady = true;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} readiness=READY "
        "reason=GUI_TARGET_CONTENT_COMPLETE presentation=UNCHANGED",
        m_ownerInstanceIdentity.value, m_generation);
  }

  // Producer completion is a runtime-graph authority, not renderer-instance
  // bookkeeping. Drive it before composition so a completed video target can
  // become the exact input for the next composition transaction.
  if (m_native.video)
  {
    const auto producerBeforePending = m_native.video->HasPendingSubmission();
    const auto producerBeforeActive = m_native.video->Producer().HasActiveTransaction();
    const auto producerResult = m_native.video->ReconcilePendingSubmission();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRODUCER beforePending={} beforeActive={} "
              "status={} pending={} completed={} contained={} afterPending={} afterActive={}",
              producerBeforePending, producerBeforeActive,
              static_cast<int>(producerResult.status), producerResult.pending,
              producerResult.completed, producerResult.contained,
              m_native.video->HasPendingSubmission(),
              m_native.video->Producer().HasActiveTransaction());
  }

  if (m_native.pqPresentation && m_native.pqPresentation->IsPending())
  {
    const auto status = m_native.pqPresentation->Reconcile();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-FRAME-DISPATCH PQ_PRESENTATION_RECONCILE status={} pendingAfter={}",
        static_cast<int>(status), m_native.pqPresentation->IsPending());
  }
  if (m_native.pqOutput &&
      m_native.pqOutput->Executor().State() == VulkanPqOutputExecutorStatus::PENDING)
  {
    const auto status = m_native.pqOutput->Reconcile();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                               "VULKAN-FRAME-DISPATCH PQ_OUTPUT_RECONCILE status={} published={}",
                               static_cast<int>(status),
                               m_native.pqOutput->Publication().HasCurrent());
  }

  // Reconcile PQ completion before checking whether a completed GUI_ONLY publication can yield
  // its mailbox slot to an already-qualified VIDEO_GUI input. Otherwise the just-reconciled
  // publication is invisible to this check until the next owner loop. Retirement remains exact
  // and lease-guarded; this only orders the existing reconciliation and handoff in one pass.
  const bool outputOwnerCanRetireGuiOnlyForVideo =
      (mode == NativeFrameProgressMode::NORMAL && IsActive()) ||
      (mode == NativeFrameProgressMode::CANDIDATE_EXECUTION &&
       m_state == VulkanRuntimeState::PREPARING);
  if (outputOwnerCanRetireGuiOnlyForVideo && m_native.video &&
      m_native.composition && m_native.pqOutput && input.videoExpected && input.videoFrame &&
      input.videoFrame->IsValid() &&
      input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
       (m_frameCoordinator->State() ==
            VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE &&
        m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::GUI_ONLY)) &&
      (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE
           ? m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input)
           : true))
  {
    const auto* const exactTarget =
        m_native.video->Producer().Publication().FindExact(input.videoFrame->source);
    const auto& geometry = *input.videoFrame->geometry;
    const bool exactTargetReady = exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->executionContext == m_native.composition->ExecutionContext() &&
        exactTarget->extent.width == geometry.compositionResourceExtent.width &&
        exactTarget->extent.height == geometry.compositionResourceExtent.height &&
        exactTarget->targetGeneration == geometry.compositionResourceIdentity.targetGeneration &&
        exactTarget->imageGeneration == geometry.compositionResourceIdentity.imageGeneration &&
        exactTarget->IsCurrentFor(m_native.composition->ExecutionContext(),
                                  input.videoFrame->source, exactTarget->targetGeneration,
                                  exactTarget->imageGeneration);
    const auto* const published = m_native.pqOutput->Publication().Current()
                                      ? &*m_native.pqOutput->Publication().Current()
                                      : nullptr;
    if (exactTargetReady && published && !published->videoSourceIdentity &&
        m_native.pqOutput->RetireCompletedGuiOnlyOutputForVideoComposition())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "VULKAN-PQ-OUTPUT-SUPERSESSION result=RETIRED "
          "reason=EXACT_VIDEO_GUI_INPUT_READY runtimeOwner={} runtimeGeneration={} "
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
      m_native.pqOutput &&
      m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
  {
    const auto* const exactTarget =
        m_native.video->Producer().Publication().FindExact(input.videoFrame->source);
    const auto& geometry = *input.videoFrame->geometry;
    const bool exactTargetReady = exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->executionContext == m_native.composition->ExecutionContext() &&
        exactTarget->extent.width == geometry.compositionResourceExtent.width &&
        exactTarget->extent.height == geometry.compositionResourceExtent.height &&
        exactTarget->targetGeneration == geometry.compositionResourceIdentity.targetGeneration &&
        exactTarget->imageGeneration == geometry.compositionResourceIdentity.imageGeneration &&
        exactTarget->IsCurrentFor(m_native.composition->ExecutionContext(),
                                  input.videoFrame->source, exactTarget->targetGeneration,
                                  exactTarget->imageGeneration);
    const auto& currentOutput = m_native.pqOutput->Publication().Current();
    if (exactTargetReady && currentOutput && !currentOutput->videoSourceIdentity)
      static_cast<void>(m_native.pqOutput->RetireCompletedGuiOnlyOutputForVideoComposition());
  }

  // The candidate's first completed PQ publication is the execution-readiness boundary.
  // Stop candidate-side frame admission here; presentation remains owned by the predecessor
  // until the generation controller enters its existing presentation activation transaction.
  const auto* const completedPqOutput =
      m_native.pqOutput && m_native.pqOutput->Publication().Current()
          ? &*m_native.pqOutput->Publication().Current()
          : nullptr;
  const bool candidateVideoOutputComplete =
      !m_native.video ||
      (m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::VIDEO_GUI &&
       completedPqOutput && completedPqOutput->videoSourceIdentity.has_value());
  if (candidateExecution && candidateVideoOutputComplete &&
      HasCompletedPqOutputForPresentation())
  {
    LogVideoGuiCompositionState(3);
    const auto* const videoSource = completedPqOutput
                                        ? completedPqOutput->videoSourceIdentity
                                                  ? &*completedPqOutput->videoSourceIdentity
                                                  : nullptr
                                        : nullptr;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-EXECUTION candidate={} runtimeGeneration={} readiness=PQ_OUTPUT_COMPLETE "
        "outputKind={} compositionMode={} videoExpected={} videoSource={}:{}:{} "
        "outputCandidate={} outputRuntime={} targetGeneration={} presentation=UNCHANGED",
        m_ownerInstanceIdentity.value, m_generation,
        videoSource ? "VIDEO_GUI" : "GUI_ONLY",
        m_frameCoordinator
            ? static_cast<int>(m_frameCoordinator->LastAcceptedCompositionMode())
            : -1,
        m_videoFrameExpected, videoSource ? videoSource->epoch : 0,
        videoSource ? videoSource->sequence : 0,
        videoSource ? videoSource->timelineGeneration : 0,
        completedPqOutput ? completedPqOutput->candidate.value : 0,
        completedPqOutput ? completedPqOutput->runtimeGeneration : 0,
        completedPqOutput ? completedPqOutput->view.handle.targetGeneration : 0);
    return;
  }

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;
  if (presentation && presentation->IsPending())
  {
    const auto presentationResult = presentation->Reconcile();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_PRESENTATION status={} pendingAfter={}",
              static_cast<int>(presentationResult.result), presentation->IsPending());
    if (!presentation->IsPending() && m_native.output &&
        m_native.output->Publication().Current())
    {
      const bool retired = m_native.output->Publication().Retire();
      if (retired)
        m_lastPresentedOutput.reset();
    }
  }

  // Reconcile an accepted coordinator transaction regardless of mode. Once it
  // reaches COMPLETE, however, DRAIN may start another composition only when a
  // concrete pre-quiesce input remains unconsumed: a completed GUI lease or a
  // new exact VIDEO_GUI input identity. Reacquiring retained GUI content alone
  // would manufacture another frame after the finite accepted work set ended.
  if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=RECONCILE "
              "stateBefore={} executorState={} tokenValid={} tokenValue={}",
              static_cast<int>(m_frameCoordinator->State()),
              static_cast<int>(m_native.composition->Executor().State()),
              m_native.composition->Executor().HasPendingCompletionToken(),
              m_native.composition->Executor().PendingCompletionValue());
    const auto status = m_frameCoordinator->Reconcile();
    if (status == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
      LogVideoGuiCompositionState(1);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_RECONCILE status={}",
              static_cast<int>(status));
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR result=RECONCILE "
              "status={} stateAfter={} executorStateAfter={} tokenValidAfter={} tokenValueAfter={}",
              static_cast<int>(status), static_cast<int>(m_frameCoordinator->State()),
              static_cast<int>(m_native.composition->Executor().State()),
              m_native.composition->Executor().HasPendingCompletionToken(),
              m_native.composition->Executor().PendingCompletionValue());
  }
  else if (m_frameCoordinator->State() ==
          VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE &&
      m_native.pqOutput)
  {
    if (!m_native.pqOutput->CanAcceptComposition())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH PQ_OUTPUT_WAIT reason=TARGET_OR_PUBLICATION_OWNED "
          "compositionRetained=1 outputState={} publicationCurrent={}",
          static_cast<int>(m_native.pqOutput->Executor().State()),
          m_native.pqOutput->Publication().HasCurrent());
    }
    else
    {
      auto completed = m_frameCoordinator->TakeCompletedComposition();
      if (!completed)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR, "VULKAN-FRAME-DISPATCH PQ_OUTPUT_FAILED predicate=TAKE_COMPOSITION");
      }
      else
      {
        const auto compositionSource = completed->videoSourceIdentity;
        const auto status = m_native.pqOutput->ExecuteComposition(
            std::move(*completed), m_outputTransform, m_outputTransformGeneration);
        LogVideoGuiCompositionState(2, static_cast<int>(status),
                                   compositionSource ? &*compositionSource : nullptr);
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-FRAME-DISPATCH PQ_OUTPUT_EXECUTE status={} outputState={} "
            "sourceRetained={}",
            static_cast<int>(status), static_cast<int>(m_native.pqOutput->Executor().State()),
            m_native.pqOutput->Executor().HasOutputLease());
      }
    }
  }
  else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
           m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
  {
    if (m_native.pqOutput && !m_native.pqOutput->CanAcceptComposition())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH PQ_FRAME_ADMISSION blocked=1 outputState={} publicationCurrent={}",
          static_cast<int>(m_native.pqOutput->Executor().State()),
          m_native.pqOutput->Publication().HasCurrent());
    }
    else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
             (mode == NativeFrameProgressMode::DRAIN ||
              mode == NativeFrameProgressMode::VIDEO_GRAPH_DETACH_DRAIN) &&
             !m_native.gui->Frame().HasUnconsumedCompletedLease() &&
             !m_frameCoordinator->HasUnconsumedAcceptedVideoInput(input))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=STOP_DRAIN "
          "reason=ACCEPTED_WORK_EXHAUSTED state={} completedGuiLease=0 "
          "unconsumedVideoInput=0",
          static_cast<int>(m_frameCoordinator->State()));
    }
    else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=PROGRESS_ACCEPTED "
          "stateBefore={}",
          static_cast<int>(m_frameCoordinator->State()));
      const auto status = m_frameCoordinator->ProgressAccepted(input);
      if (status == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
          m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::VIDEO_GUI)
        LogVideoGuiCompositionState(0);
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
                  static_cast<int>(m_native.composition->Executor().State()));
        m_guiOnlyCompositionSubmittedLogged = true;
      }
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_PROGRESS status={}",
          static_cast<int>(status));
    }
  }
  else if (m_frameCoordinator->State() ==
           VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH COORDINATOR_GATE state=COMPOSITION_FAILED "
              "startAllowed=0 reconcileAllowed=0 reason=STATUS6_STICKY_STATE "
              "videoGraph={} outputGraph={} videoExpected={} hasVideoFrame={}",
              m_native.video != nullptr, m_native.output != nullptr, m_videoFrameExpected,
              m_presentedVideoFrame.has_value());
  }
  else
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_COORDINATOR action=NONE state={}",
              static_cast<int>(m_frameCoordinator->State()));
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH NATIVE_PROGRESS_END runtimeState={} coordinatorState={} "
            "videoPending={} videoActive={} presentationPending={}",
            static_cast<int>(m_state), static_cast<int>(m_frameCoordinator->State()),
            m_native.video && m_native.video->HasPendingSubmission(),
            m_native.video && m_native.video->Producer().HasActiveTransaction(),
            m_native.presentation && m_native.presentation->Coordinator().IsPending());
}

void VulkanRuntimeBundle::ProgressCandidateVideoExecution() noexcept
{
  ProgressNativeFrameWork(NativeFrameProgressMode::CANDIDATE_EXECUTION);
}

bool VulkanRuntimeBundle::HasCompletedPqOutputForPresentation() const noexcept
{
  if (!m_native.pqOutput || !m_native.pqPresentation || !m_outputTransform.IsValid() ||
      m_outputTransformGeneration == 0 || !m_outputPolicy ||
      m_outputPolicy->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      !m_frameCoordinator ||
      m_frameCoordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_native.pqOutput->Executor().State() != VulkanPqOutputExecutorStatus::COMPLETE ||
      m_native.pqOutput->Executor().HasOutputLease() ||
      m_native.pqOutput->Executor().HasCompletedResult())
    return false;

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
  if (!HasCompletedPqOutputForPresentation() || !m_frameCoordinator || !m_native.video ||
      m_frameCoordinator->LastAcceptedCompositionMode() != VulkanCompositionMode::VIDEO_GUI)
    return false;

  const auto& current = m_native.pqOutput->Publication().Current();
  return current && current->videoSourceIdentity &&
         current->videoSourceIdentity->IsPresentationAdmissible();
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
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks) noexcept
{
  if (!generation.IsValid() || !identity.IsValid() ||
      m_presentationTargetIdentity != identity || !m_native.wayland ||
      !m_native.wayland->Target().IsReady())
    return {};

  const auto& nativeTarget = m_native.wayland->Target().Identity();
  if (nativeTarget.presentationGeneration != generation.value ||
      nativeTarget.surface != identity.surface || nativeTarget.drawable != identity.drawable)
    return {};

  return PresentCompletedNativeFrame(NativeFrameProgressMode::PRESENTATION_OWNER,
                                     presentationFeedbackId, std::move(permit), permitCallbacks);
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult
VulkanRuntimeBundle::PresentCompletedNativeFrame(
    NativeFrameProgressMode mode,
    uint64_t presentationFeedbackId,
    std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks) noexcept
{
  VulkanNativeFrameProgressResult result;
  if (m_unsubmittedPresentationRevoked)
    return result;
  const bool presentationOwnerState =
      m_state == VulkanRuntimeState::ACTIVE || m_state == VulkanRuntimeState::QUIESCING ||
      m_state == VulkanRuntimeState::QUIESCENT;
  if ((mode == NativeFrameProgressMode::NORMAL && !IsActive()) ||
      (mode == NativeFrameProgressMode::DRAIN && m_state != VulkanRuntimeState::QUIESCING) ||
      (mode == NativeFrameProgressMode::PRESENTATION_OWNER && !presentationOwnerState))
    return result;

  if (m_pqOutputContract)
  {
    if (!m_native.pqOutput || !m_native.pqPresentation || !m_native.wayland)
      return result;
    LogVideoGuiCompositionState(5);
    const auto status = m_native.pqPresentation->PresentCompletedOutput(
        0, 0, std::move(permit), permitCallbacks);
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
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH PQ_PRESENTATION_SUBMIT status={} outputPublished={} "
        "presentationPending={} targetReady={}",
        static_cast<int>(status), m_native.pqOutput->Publication().HasCurrent(),
        m_native.pqPresentation->IsPending(), m_native.wayland->Target().IsReady());
    if (status == VulkanRuntimePqPresentationGraphStatus::SUBMITTED)
      result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
    else if (status == VulkanRuntimePqPresentationGraphStatus::FAILED)
      result.presentation = VulkanNativePresentationDisposition::FAILED;
    return result;
  }

  auto* presentation = m_native.presentation ? &m_native.presentation->Coordinator() : nullptr;

  if (!m_native.presentation || !m_native.output || !m_native.wayland ||
      !m_native.output->Publication().Current())
    return result;

  if (!presentation || presentation->IsPending())
    return result;

  const auto& output = *m_native.output->Publication().Current();
  if (m_lastPresentedOutput && *m_lastPresentedOutput == output.view.handle)
    return result;

  const auto& targetIdentity = m_native.wayland->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &m_native.output->Publication();
  request.targetIdentity = m_presentationTargetIdentity;
  request.targetGeneration = {targetIdentity.presentationGeneration};
  request.geometry = m_native.wayland->Geometry();
  request.surfaceIdentity = targetIdentity.surface;
  request.drawableGeneration = targetIdentity.drawable;
  request.realization = m_native.wayland->Realization();
  const auto* foundation = Foundation();
  if (!foundation)
    return result;
  request.executionContext = foundation->Device().ExecutionContext();
  request.realizationGeneration = m_realizationGeneration;
  request.semaphoreIndex = 0;
  const auto receipt = presentation->Present(request);
  if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
      receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
  {
    const char* presentResult = receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL
                                    ? "SUBOPTIMAL"
                                    : "PRESENTED";
    if (m_frameCoordinator &&
        m_frameCoordinator->LastAcceptedCompositionMode() == VulkanCompositionMode::VIDEO_GUI)
    {
      const auto* const swapchain = m_native.wayland->Target().Swapchain();
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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
                output.view.handle.imageGeneration,
                output.view.handle.poolGeneration, output.view.handle.slot,
                output.view.handle.slotGeneration, output.outputTransformGeneration,
                output.realizationGeneration, output.view.extent.width,
                output.view.extent.height, static_cast<int>(output.view.layout),
                output.view.handle.executionContext.physicalDevice.value,
                output.view.handle.executionContext.contextGeneration,
                targetIdentity.presentationGeneration, targetIdentity.surface.generation,
                targetIdentity.drawable.value, targetIdentity.swapchainGeneration,
                swapchain ? static_cast<int>(swapchain->Format())
                          : static_cast<int>(VK_FORMAT_UNDEFINED),
                receipt.imageIndex, receipt.imageGeneration, receipt.nativeSubmitAttempted,
                static_cast<int>(receipt.nativeSubmitResult), presentResult,
                presentationFeedbackId != 0);
    }
    m_lastPresentedOutput = output.view.handle;
    result.presentation = VulkanNativePresentationDisposition::SUBMITTED;
  }
  else if (receipt.result != VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
           receipt.result != VulkanSdrWaylandPresentationResult::COMPLETION_PENDING)
  {
    result.presentation = VulkanNativePresentationDisposition::FAILED;
  }
  return result;
}

VulkanRuntimeBundle::VulkanNativeFrameProgressResult VulkanRuntimeBundle::ProgressNativeFrame(
    NativeFrameProgressMode mode) noexcept
{
  if (mode != NativeFrameProgressMode::DRAIN || m_state != VulkanRuntimeState::QUIESCING)
    return {};
  ProgressNativeFrameWork(NativeFrameProgressMode::DRAIN);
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
  ++m_generation;
  const auto commandOrigin = CommandOrigin();
  if (m_native.gui)
    m_native.gui->SetCommandOrigin(commandOrigin);
  if (m_native.composition)
    m_native.composition->SetCommandOrigin(commandOrigin);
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

bool VulkanRuntimeBundle::ReleaseRetiredOutputTarget() noexcept
{
  if (!m_nativeReady ||
      (m_state != VulkanRuntimeState::QUIESCENT && m_state != VulkanRuntimeState::RETIRING))
    return false;
  if (!m_native.output && !m_native.pqOutput)
    return true;
  if ((m_native.output && m_native.output->HasOutstandingOwnership()) ||
      (m_native.pqOutput && m_native.pqOutput->HasOutstandingOwnership()) ||
      (m_native.presentation && m_native.presentation->Coordinator().IsPending()) ||
      (m_native.pqPresentation && m_native.pqPresentation->HasOutstandingOwnership()))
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

  // Drop borrowers first. Their destructors may contain submitted work, but the exact terminal
  // authority proves the device can no longer access any generation-local resource. Such cleanup
  // is deliberately terminal-only and never changes command-pool slot or normal quiescence state.
  m_frameCoordinator.reset();
  m_native.pqPresentation.reset();
  m_native.presentation.reset();
  if (m_native.wayland && !DestroyWaylandTargetForFinalShutdown(authority))
    return false;
  m_native.wayland.reset();
  m_native.pqOutput.reset();
  m_native.output.reset();
  m_pqOutputContract.reset();
  m_native.composition.reset();
  m_videoExecutionGraph.store(nullptr, std::memory_order_release);
  m_native.video.reset();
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
  // Generation-local resources may retire after this runtime's latched quiesce proof. The
  // Foundation/device remains separately guarded by its own live command-pool quiescence.
  if (m_nativeReady && !IsLocallyQuiescent())
    return false;
  if (!m_nativeReady && m_state != VulkanRuntimeState::ACTIVE &&
      m_state != VulkanRuntimeState::READY && m_state != VulkanRuntimeState::QUIESCENT)
    return false;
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
