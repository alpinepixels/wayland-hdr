#include "WinSystemWaylandVulkan.h"
#include "utils/VulkanDiagnosticControl.h"

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPresentationPolicy.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "ServiceBroker.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "WinEventsWayland.h"
#include "utils/log.h"
#include "utils/FlightRecorder.h"
#include "utils/StringUtils.h"
#include "windowing/WindowSystemFactory.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <thread>
#include <utility>
#include <string_view>

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
bool HasSameVideoPictureIdentity(const ::VideoPictureIdentity& left,
                                 const ::VideoPictureIdentity& right) noexcept
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> MakeVideoOutputIdentity(
    const VulkanCompletedPqOutput& output) noexcept
{
  if (!output.videoSourceIdentity || !output.workTicket || !output.IsValid())
    return std::nullopt;
  const auto& handle = output.view.handle;
  KODI::VIDEO::VideoPresentationOutputIdentity identity{
      output.workTicket->identity,
      *output.videoSourceIdentity,
      output.publicationGeneration,
      handle.poolGeneration,
      static_cast<uint64_t>(handle.slot),
      handle.slotGeneration,
      handle.targetGeneration,
      handle.imageGeneration,
      handle.executionContext.contextGeneration,
      output.candidate.value,
      output.runtimeGeneration};
  return identity.IsValid() ? std::optional{identity} : std::nullopt;
}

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

const char* RuntimeControllerStateName(VulkanRuntimeGenerationState::State state) noexcept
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

std::optional<VulkanNativeRuntimeAdmissionFacts> BuildNativeCoreAdmissionFacts(
    const WaylandNativeSurfaceSnapshot& snapshot,
    uint64_t guiTargetGeneration,
    uint64_t guiPoolGeneration,
    uint64_t compositionPoolGeneration)
{
  if (!snapshot.IsValid() || !snapshot.geometry.drawableGeneration)
    return std::nullopt;
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.instanceApi = SystemVulkanNativeApi();
  facts.foundation.deviceApi = SystemVulkanDeviceNativeApi();
  facts.foundation.expectedIdentity = snapshot.graphicsDeviceIdentity;
  facts.foundation.display = snapshot.display;
  facts.foundation.commandCapacity = 32;
  facts.surface = snapshot.surface;
  facts.surfaceIdentity = snapshot.surfaceIdentity;
  facts.drawableGeneration = *snapshot.geometry.drawableGeneration;
  facts.geometry = snapshot.geometry;
  facts.guiExtent = {static_cast<uint32_t>(snapshot.geometry.drawableExtent.Width()),
                     static_cast<uint32_t>(snapshot.geometry.drawableExtent.Height())};
  facts.guiTargetGeneration = guiTargetGeneration;
  facts.guiPoolGeneration = guiPoolGeneration;
  facts.compositionPoolGeneration = compositionPoolGeneration;
  return facts;
}

VulkanNativeRuntimeRecipe MakeRuntimeRecipe(const VulkanNativeRuntimeAdmissionFacts& facts)
{
  VulkanNativeRuntimeRecipe recipe;
  recipe.outputTransitionCorrelation = facts.outputTransitionCorrelation;
  recipe.videoOutputPreparationIntent = facts.videoOutputPreparationIntent;
  recipe.outputPolicy = facts.outputPolicy;
  recipe.outputEnvironment = facts.outputEnvironment;
  recipe.foundation = facts.foundation;
  recipe.surface = facts.surface;
  recipe.surfaceIdentity = facts.surfaceIdentity;
  recipe.guiTargetGeneration = facts.guiTargetGeneration;
  recipe.guiPoolGeneration = facts.guiPoolGeneration;
  recipe.guiDescriptorCapacity = facts.guiDescriptorCapacity;
  recipe.samplerApi = facts.samplerApi;
  recipe.descriptorApi = facts.descriptorApi;
  recipe.guiPipelineApi = facts.guiPipelineApi;
  recipe.guiImageApi = facts.guiImageApi;
  recipe.guiOffscreenApi = facts.guiOffscreenApi;
  // A core GUI-only admission does not imply a video producer request. The recipe
  // is promoted only by AdmitNativeVideo after that graph has actually succeeded.
  recipe.compositionPoolGeneration = facts.compositionPoolGeneration;
  recipe.compositionPipelineApi = facts.compositionPipelineApi;
  recipe.compositionImageApi = facts.compositionImageApi;
  recipe.compositionOffscreenApi = facts.compositionOffscreenApi;
  recipe.compositionApi = facts.compositionApi;
  recipe.outputPipelineApi = facts.outputPipelineApi;
  recipe.outputImageApi = facts.outputImageApi;
  recipe.outputOffscreenApi = facts.outputOffscreenApi;
  return recipe;
}
} // namespace

void CWinSystemWaylandVulkan::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland-vulkan");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandVulkan::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandVulkan>();
}

CWinSystemWaylandVulkan::~CWinSystemWaylandVulkan() noexcept
{
  // Unregister synchronizes with an in-flight signal invocation before the callback inbox and
  // runtime controller begin destruction.
  m_nativePresentationFeedbackRegistration.Unregister();
  {
    std::lock_guard lock(m_firstPresentationFeedbackMutex);
    m_pendingNativePresentationFeedback.clear();
  }
  UnregisterOutputEnvironmentSettingsCallback();
  if (m_runtimeController && m_runtimeController->CurrentState() !=
                                 VulkanRuntimeGenerationState::State::NO_RUNTIME)
  {
    m_runtimeController->RequestShutdown();
    static_cast<void>(m_runtimeController->Progress());
  }
}

KODI::VIDEO::PresentationTargetCoordinatorResult
CWinSystemWaylandVulkan::PublishGuiPresentationTarget(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable)
{
  return PublishGuiPresentationTarget(surface, drawable, false);
}

KODI::VIDEO::PresentationTargetCoordinatorResult
CWinSystemWaylandVulkan::PublishGuiPresentationTarget(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable,
    bool successorRequired)
{
  using namespace KODI::VIDEO;
  if (!surface || !drawable)
    return GetPresentationTargetAuthority().ReconcileCandidate(
        {PresentationTargetCandidateAvailability::UNAVAILABLE, std::nullopt, false});

  // Geometry observation may nominate a candidate, but its output identity must
  // describe the currently authoritative realization intent and environment.
  // In particular, do not infer a new target's encoding from the legacy SDR
  // setting while a PQ policy candidate is being prepared.
  const auto policy = m_outputPolicyAuthority.Current();
  const auto published = GetVideoColorPolicyAuthority().GetPublished();
  if (!policy.IsValid() || !published || !published->hasOutputEnvironment ||
      !published->outputEnvironment.HasAuthoritativeGuiFacts() ||
      !published->outputEnvironment.range)
  {
    return GetPresentationTargetAuthority().ReconcileCandidate(
        {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt, false});
  }

  PresentationTargetOutputProjection output;
  output.surfaceEncoding = policy.encoding;
  output.primaries = policy.outputPrimaries;
  output.range = *published->outputEnvironment.range;
  switch (policy.encoding)
  {
    case OutputSurfaceEncoding::SDR:
      output.transfer = OutputColorTransfer::SDR;
      output.targetEncoding = OutputEncoding::SDR_BT709;
      break;
    case OutputSurfaceEncoding::PQ:
      output.transfer = OutputColorTransfer::PQ;
      output.targetEncoding = OutputEncoding::PQ_BT2020;
      break;
    case OutputSurfaceEncoding::HLG:
      return GetPresentationTargetAuthority().ReconcileCandidate(
          {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt, false});
  }
  if (!output.IsValid())
    return GetPresentationTargetAuthority().ReconcileCandidate(
        {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt, false});

  const auto formatAlpha = BuildPresentationTargetFormatAlphaRequirements(output);
  if (!formatAlpha)
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;
  const auto identity = BuildPresentationTargetIdentity(surface, drawable, output, *formatAlpha);
  if (!identity)
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  // Geometry is only a candidate observation. Physical Vulkan readiness and activation are
  // published later by the runtime host after the exact WSI target has been realized.
  auto& authority = GetPresentationTargetAuthority();
  const auto before = authority.Snapshot();
  if (m_unpresentedInitialActivationTicket && before.preparing &&
      before.preparing->generation == m_unpresentedInitialActivationTicket->generation &&
      before.preparing->identity == m_unpresentedInitialActivationTicket->identity &&
      before.preparing->identity.drawable != identity->drawable)
  {
    // This retained ticket can exist only for an uncorrelated initial runtime. Such a target
    // cannot enter the exact first-presentation lane. If a feedback authority does exist, keep
    // the sealed candidate intact and let that result resolve; geometry must never erase an
    // in-flight physical attempt.
    auto pendingFirstPresentation =
        m_runtimeController ? m_runtimeController->PendingFirstPresentationAuthority()
                            : std::nullopt;
    if (pendingFirstPresentation && m_runtimeController &&
        m_runtimeController->RevokeUnsubmittedInitialFirstPresentation(
            *m_unpresentedInitialActivationTicket))
    {
      m_claimedFirstPresentationAuthority.reset();
      pendingFirstPresentation.reset();
    }
    auto* const runtime =
        m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
    const bool exactUnpresentedRuntime =
        !pendingFirstPresentation && !m_stagedHostActivation && runtime && runtime->IsActive() &&
        runtime->OutputPresentationTargetGeneration() == before.preparing->generation.value &&
        runtime->OutputPresentationTargetIdentity() == before.preparing->identity &&
        runtime->RealizationKey() &&
        runtime->RealizationKey()->drawable == before.preparing->identity.drawable &&
        authority.IsActivationTicketCurrent(*m_unpresentedInitialActivationTicket);
    if (!exactUnpresentedRuntime)
      return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;

    const auto superseded = authority.SupersedeUnpresentedActivation(
        *m_unpresentedInitialActivationTicket, *identity);
    if (superseded != PresentationTargetCoordinatorResult::ACCEPTED)
      return superseded;

    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "PRESENTATION-TARGET-SUPERSESSION result=COMPLETE reason=AUTHORITATIVE_DRAWABLE_ADVANCE "
        "oldTargetGeneration={} oldDrawable={} newDrawable={}",
        before.preparing->generation.value, before.preparing->identity.drawable.value,
        identity->drawable.value);
    m_unpresentedInitialActivationTicket.reset();
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (before.preparing && before.preparing->identity.drawable != identity->drawable)
  {
    const bool matchingInitialTicket =
        m_unpresentedInitialActivationTicket &&
        m_unpresentedInitialActivationTicket->generation == before.preparing->generation &&
        m_unpresentedInitialActivationTicket->identity == before.preparing->identity;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PRESENTATION-TARGET-SUPERSESSION result=NOT_ATTEMPTED reason={} "
        "preparingGeneration={} oldDrawable={} newDrawable={} initialTicketPresent={} "
        "initialTicketMatches={} activePresent={} retiringPresent={}",
        matchingInitialTicket ? "INITIAL_SUPERSESSION_GUARD_NOT_ENTERED"
                              : "NO_EXACT_UNPRESENTED_INITIAL_TICKET",
        before.preparing->generation.value, before.preparing->identity.drawable.value,
        identity->drawable.value, m_unpresentedInitialActivationTicket.has_value(),
        matchingInitialTicket, before.active.has_value(), before.retiring.has_value());
  }
  return authority.ReconcileCandidate(
      {PresentationTargetCandidateAvailability::AVAILABLE, *identity, successorRequired});
}

bool CWinSystemWaylandVulkan::InitWindowSystem()
{
  // An unconsumed final-shutdown authority still owns the execution domain. It must never be
  // silently dropped in order to reuse this window-system object.
  if (!m_finalShutdownAuthorities.empty())
    return false;
  if (m_runtimeController)
    m_runtimeController->ResetShutdownForNewWindowSystem();
  m_finalShutdownRequested = false;
  m_finalWindowDestructionPrepared = false;
  m_lastRuntimeShutdownProgress.reset();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!m_outputEnvironmentSettingsCallbackRegistered)
  {
    settings->RegisterCallback(
        this, {CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE,
               CSettings::SETTING_VIDEOSCREEN_10BITSURFACES,
               CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE,
               CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE,
               CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY});
    m_outputEnvironmentSettingsCallbackRegistered = true;
  }
  if (CWinSystemWayland::InitWindowSystem())
  {
    m_nativePresentationFeedbackRegistration = RegisterOnNativePresentationFeedback(
        [this](const NativePresentationFeedback& feedback)
        { HandleNativePresentationFeedback(feedback); });
    return true;
  }
  UnregisterOutputEnvironmentSettingsCallback();
  return false;
}

void CWinSystemWaylandVulkan::HandleNativePresentationFeedback(
    const NativePresentationFeedback& feedback) noexcept
{
  if (feedback.feedbackId == 0)
    return;

  std::lock_guard lock(m_firstPresentationFeedbackMutex);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      feedback.result == NativePresentationFeedback::Result::PRESENTED
          ? KODI::UTILS::FlightEvent::COMPLETE
          : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(feedback.result), 0,
      {feedback.feedbackId, feedback.authorityIdentity,
       static_cast<uint64_t>(m_pendingNativePresentationFeedback.size()), 0, 0, 0, 0, 0});
  try
  {
    m_pendingNativePresentationFeedback.push_back(feedback);
  }
  catch (...)
  {
    // Allocation failure is fail-closed: retain already queued evidence and never authorize
    // promotion from an event that could not be durably handed to the owner thread.
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "PRESENTATION_FEEDBACK handoff=REJECTED reason=QUEUE_ALLOCATION_FAILURE "
        "incomingId={} incomingAuthority={}",
        feedback.feedbackId, feedback.authorityIdentity);
    return;
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PRESENTATION_FEEDBACK handoff=QUEUED depth={} feedbackId={} authority={} outcome={}",
      m_pendingNativePresentationFeedback.size(),
      feedback.feedbackId, feedback.authorityIdentity,
      feedback.result == NativePresentationFeedback::Result::PRESENTED ? "PRESENTED"
                                                                       : "DISCARDED");
}

void CWinSystemWaylandVulkan::ConsumeNativePresentationFeedback() noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return;

  std::deque<NativePresentationFeedback> feedbacks;
  {
    std::lock_guard lock(m_firstPresentationFeedbackMutex);
    feedbacks.swap(m_pendingNativePresentationFeedback);
  }
  size_t index{};
  const auto permitOutcome = [](NativePresentationFeedback::Result result)
  {
    return result == NativePresentationFeedback::Result::PRESENTED
               ? KODI::VIDEO::VideoPresentationFeedbackOutcome::PRESENTED
               : KODI::VIDEO::VideoPresentationFeedbackOutcome::DISCARDED;
  };
  for (const auto& feedback : feedbacks)
  {
    if (feedback.authorityIdentity == 0)
    {
      const bool permitFeedbackMatched =
          m_renderManager && m_renderManager->ObserveVideoPresentationFeedback(
                                 feedback.feedbackId, permitOutcome(feedback.result));
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          permitFeedbackMatched ? KODI::UTILS::FlightEvent::COMPLETE
                                : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(permitFeedbackMatched), 209,
          {feedback.feedbackId, 0, static_cast<uint64_t>(feedback.result), 0, 0, 0, 0, 0});
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "PRESENTATION_FEEDBACK ownerThread=CONSUMED feedbackId={} outcome={} "
          "videoPermitMatched={} "
          "authority=NONE physicalPromotion=NOT_AUTHORIZED",
          feedback.feedbackId,
          feedback.result == NativePresentationFeedback::Result::PRESENTED ? "PRESENTED"
                                                                           : "DISCARDED",
          permitFeedbackMatched);
      continue;
    }
    const auto outcome = feedback.result == NativePresentationFeedback::Result::PRESENTED
                             ? VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED
                             : VulkanRuntimeGenerationController::FirstPresentationOutcome::DISCARDED;
    const bool accepted = m_runtimeController->RecordFirstPresentationFeedback(
        feedback.feedbackId, feedback.authorityIdentity, outcome);
    const bool permitFeedbackMatched =
        accepted && m_renderManager &&
        m_renderManager->ObserveVideoPresentationFeedback(feedback.feedbackId,
                                                          permitOutcome(feedback.result));
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        accepted ? KODI::UTILS::FlightEvent::COMPLETE : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(feedback.result), accepted ? 0 : 1,
        {feedback.feedbackId, feedback.authorityIdentity, index, feedbacks.size(),
         static_cast<uint64_t>(permitFeedbackMatched), 0, 0, 0});
    KODI_VULKAN_DIAGNOSTIC_LOG(
        accepted ? LOGINFO : LOGWARNING,
        "PRESENTATION_FEEDBACK ownerThread=CONSUMED index={} count={} feedbackId={} authority={} "
        "outcome={} accepted={} videoPermitMatched={}",
        index++, feedbacks.size(), feedback.feedbackId, feedback.authorityIdentity,
        feedback.result == NativePresentationFeedback::Result::PRESENTED ? "PRESENTED"
                                                                         : "DISCARDED",
        accepted, permitFeedbackMatched);
  }
}

void CWinSystemWaylandVulkan::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;
  const auto& id = setting->GetId();
  if (id == CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE ||
      id == CSettings::SETTING_VIDEOSCREEN_10BITSURFACES ||
      id == CSettings::SETTING_VIDEOSCREEN_USESYSTEMSDRPEAKLUMINANCE ||
      id == CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE ||
      id == CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY)
    m_outputEnvironmentRefreshRequested.store(true, std::memory_order_release);
}

bool CWinSystemWaylandVulkan::SupportsHDRGuiOutput()
{
  return GetHDRGuiOutputCapability() == KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED;
}

KODI::WINDOWING::HDRGuiOutputCapability
CWinSystemWaylandVulkan::GetHDRGuiOutputCapability()
{
  const auto snapshots = GetVideoColorPolicyAuthority().GetPublished();
  if (!snapshots || !snapshots->hasOutputEnvironment)
    return KODI::WINDOWING::HDRGuiOutputCapability::UNKNOWN;

  const auto query = snapshots->outputEnvironment.displayQuery;
  if (query.status == DisplayCapabilityQueryStatus::UNSUPPORTED)
    return KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED;
  if (query.status != DisplayCapabilityQueryStatus::AVAILABLE)
    return KODI::WINDOWING::HDRGuiOutputCapability::UNKNOWN;
  if (!query.capabilities.SupportsHDR10())
    return KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED;

  return (static_cast<bool>(GetOutputImageDescriptionPreparationPlatform()) ||
          m_imageDescriptionPlatformAvailableForTesting.value_or(false))
             ? KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED
             : KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED;
}

bool CWinSystemWaylandVulkan::IsRuntimeOutputCandidateCurrent(
    const KODI::VIDEO::RuntimeOutputCandidateScope& scope)
{
  using namespace KODI::VIDEO;
  if (!CheckRuntimeOwnerThread() || !scope.IsValid() || !m_runtimeController)
    return false;
  const auto staged = m_runtimeController->StagedOutputRequestObservation();
  auto* const candidate = m_runtimeController->StagedExecutionRuntime();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const bool heldForCorrelation =
      staged && staged->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION;
  const bool armedForExactScope =
      staged && staged->armState == VulkanRuntimePresentationArmState::ARMED &&
      staged->candidateScope && *staged->candidateScope == scope;
  if (!staged || !candidate || !staged->sigtQualification ||
      staged->request != scope.request || staged->candidateOwner != scope.runtimeCandidateOwner ||
      staged->candidateRuntimeGeneration != scope.runtimeGeneration ||
      (!heldForCorrelation && !armedForExactScope) ||
      !staged->sigtQualification->IsValidFor(staged->request) || !presentation.preparing ||
      presentation.preparing->generation != scope.presentationGeneration ||
      presentation.preparing->identity != scope.presentationIdentity ||
      candidate->OwnerInstanceIdentity() != scope.runtimeCandidateOwner ||
      candidate->Generation() != scope.runtimeGeneration || !candidate->OutputPolicy() ||
      OutputPolicyGenerationIdentity{candidate->OutputPolicy()->authorityIdentity,
                                     candidate->OutputPolicy()->generation} != scope.outputPolicy ||
      !candidate->OutputEnvironment() ||
      candidate->OutputEnvironment()->Identity() != scope.outputEnvironment ||
      candidate->OutputPresentationTargetGeneration() != scope.presentationGeneration.value ||
      candidate->OutputPresentationTargetIdentity() != scope.presentationIdentity ||
      !candidate->WaylandTarget() || !candidate->WaylandTarget()->SurfaceOwner())
    return false;

  const auto* const wayland = candidate->WaylandTarget();
  const auto* const surfaceOwner = wayland->SurfaceOwner();
  if (!surfaceOwner->IsValid() ||
      surfaceOwner->SurfaceIdentity() != scope.presentationIdentity.surface ||
      surfaceOwner->SurfaceGeneration() != scope.surfaceResourceGeneration)
    return false;

  // Before ARM, the candidate owns its exact VkSurfaceKHR and all S/I/G qualification, but it
  // intentionally has no committed swapchain target yet. Validate staged currentness against
  // that prepared surface. If a target has already been committed, additionally prove that it
  // is the same candidate target; readiness itself is not a Slice-1 admission prerequisite.
  if (wayland->Target().IsReady())
  {
    const auto& target = wayland->Target().Identity();
    if (target.surface != scope.presentationIdentity.surface ||
        target.drawable != scope.presentationIdentity.drawable ||
        target.presentationGeneration != scope.presentationGeneration.value ||
        target.executionContext != surfaceOwner->ExecutionContext())
      return false;
  }

  const auto& qualification = *staged->sigtQualification;
  if (qualification.imageDescriptionResourceGeneration !=
          scope.imageDescriptionResourceGeneration ||
      qualification.guiTargetPoolGeneration != scope.guiResourceGeneration ||
      qualification.executionContextGeneration != scope.executionContextGeneration)
    return false;

  if (scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR)
  {
    if (!candidate->CandidateImageDescription())
      return false;
    const auto description = candidate->CandidateImageDescription()->GetSnapshot();
    const auto& identity = description.identity;
    if (description.state !=
            KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState::READY ||
        description.preparedResourceGeneration != scope.imageDescriptionResourceGeneration ||
        identity.runtimeCandidate != scope.runtimeCandidateOwner ||
        identity.runtimeGeneration != scope.runtimeGeneration ||
        identity.outputPolicy != scope.outputPolicy ||
        identity.surface != scope.presentationIdentity.surface ||
        identity.drawable != scope.presentationIdentity.drawable)
      return false;
  }
  else if (scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR)
  {
    if (scope.imageDescriptionResourceGeneration != 0 ||
        candidate->CandidateImageDescription() || candidate->PqOutputContract())
      return false;
  }
  else
    return false;

  const auto composition = candidate->CompositionGraph()
                               ? candidate->CompositionGraph()->ObserveTargetPreparation()
                               : std::nullopt;
  return composition && composition->IsValid() &&
         composition->poolGeneration == scope.guiResourceGeneration &&
         composition->extent.width == scope.outputWidth &&
         composition->extent.height == scope.outputHeight &&
         composition->executionContext.contextGeneration ==
             scope.executionContextGeneration &&
         surfaceOwner->ExecutionContext() == composition->executionContext &&
         candidate->OutputTransform().inputExecutionContext == composition->executionContext &&
         ((scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
           composition->mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709) ||
          (scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
           composition->mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)) &&
         ((scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
           candidate->OutputTransform().surfaceEncoding == OutputSurfaceEncoding::PQ &&
           candidate->OutputTransform().primaries == OutputColorPrimaries::BT2020 &&
           candidate->OutputTransform().transfer == OutputColorTransfer::PQ) ||
          (scope.request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
           candidate->OutputTransform().surfaceEncoding == OutputSurfaceEncoding::SDR &&
           candidate->OutputTransform().primaries == OutputColorPrimaries::BT709 &&
           candidate->OutputTransform().transfer == OutputColorTransfer::SDR));
}

bool CWinSystemWaylandVulkan::IsRuntimeOutputCandidateArmCurrent(
    const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  const auto staged = m_runtimeController
                          ? m_runtimeController->StagedOutputRequestObservation()
                          : std::nullopt;
  const bool held = staged &&
                    staged->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
                    !staged->presentationCorrelation && !staged->candidateScope;
  const bool alreadyArmed = staged &&
                            staged->armState == VulkanRuntimePresentationArmState::ARMED &&
                            staged->presentationCorrelation == correlation &&
                            staged->candidateScope == scope;
  if (!correlation.IsValid() || !staged || (!held && !alreadyArmed) ||
      !IsRuntimeOutputCandidateCurrent(scope))
    return false;

  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& coordinator = observer.Coordinator();
  const auto& pending = coordinator.GetPending();
  const auto& command = observer.CurrentCommand();
  const auto currentCorrelation =
      pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
  return pending && pending->state == PendingOutputState::READY && currentCorrelation == correlation &&
         pending->authorization.owner == OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST &&
         pending->authorization.runtimeOutputRequest == scope.request &&
         pending->authorization.targetUse &&
         pending->authorization.targetUse->targetGeneration == scope.presentationGeneration &&
         pending->authorization.targetUse->targetIdentity == scope.presentationIdentity &&
         pending->contracts.participants == OutputParticipantComposition::GUI_ONLY &&
         !pending->contracts.videoRenderTargetRequired && command &&
         command->runtimeOutputCandidateScope &&
         *command->runtimeOutputCandidateScope == scope &&
         command->authorization.runtimeOutputRequest == scope.request &&
         command->authorization.targetUse &&
         command->authorization.targetUse->targetGeneration == scope.presentationGeneration &&
         command->authorization.targetUse->targetIdentity == scope.presentationIdentity;
}

void CWinSystemWaylandVulkan::OnRuntimeOutputRequestChanged(
    const KODI::WINDOWING::RuntimeOutputRequest& request)
{
  if (!request.IsValid())
    return;
  std::lock_guard lock(m_runtimeOutputRequestMutex);
  if (!m_pendingRuntimeOutputRequest ||
      m_pendingRuntimeOutputRequest->generation < request.generation)
    m_pendingRuntimeOutputRequest = request;
}

void CWinSystemWaylandVulkan::OnRuntimeContentRequirementChanged(
    const KODI::WINDOWING::RuntimeContentRequirementPublication& publication)
{
  if (!publication.IsValid())
    return;
  std::lock_guard lock(m_runtimeContentRequirementMutex);
  if (!m_pendingRuntimeContentRequirement ||
      m_pendingRuntimeContentRequirement->publicationGeneration < publication.publicationGeneration)
    m_pendingRuntimeContentRequirement = publication;
}

void CWinSystemWaylandVulkan::OnOutputEnvironmentMayHaveChanged()
{
  m_outputEnvironmentRefreshRequested.store(true, std::memory_order_release);
}

void CWinSystemWaylandVulkan::UnregisterOutputEnvironmentSettingsCallback() noexcept
{
  if (!m_outputEnvironmentSettingsCallbackRegistered)
    return;
  if (auto settingsComponent = CServiceBroker::GetSettingsComponent())
  {
    if (auto settings = settingsComponent->GetSettings())
      settings->UnregisterCallback(this);
  }
  m_outputEnvironmentSettingsCallbackRegistered = false;
}

void CWinSystemWaylandVulkan::RefreshOutputEnvironmentOnOwnerThread() noexcept
{
  const bool refreshRequested =
      m_outputEnvironmentRefreshRequested.exchange(false, std::memory_order_acq_rel);
  if (refreshRequested && !RefreshVideoColorPolicyEnvironment())
  {
    m_outputEnvironmentRefreshRequested.store(true, std::memory_order_release);
    return;
  }

  if (!m_runtimeController)
    return;
  const auto published = GetVideoColorPolicyAuthority().GetPublished();
  if (!published || !published->hasOutputEnvironment ||
      !published->outputEnvironment.Identity().IsValid())
    return;

  const auto identity = published->outputEnvironment.Identity();
  const auto physical = GetPresentationTargetAuthority().Snapshot();
  auto* const active = physical.active
      ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
            physical.active->generation, physical.active->identity)
      : nullptr;
  const auto activeEnvironment = active ? active->OutputEnvironment() : std::nullopt;
  if (!m_lastOutputEnvironmentDiagnosticIdentity ||
      *m_lastOutputEnvironmentDiagnosticIdentity != identity)
  {
    const auto snapshot = GetVideoColorPolicyAuthority().GetPublished();
    const auto recipeIdentity = m_runtimeRecipe.outputEnvironment.Identity();
    CLog::Log(LOGINFO,
              "OUTPUT_ENVIRONMENT_LIFECYCLE state=OWNER_REFRESH source=COALESCED_DISPLAY_SETTINGS_CALLBACK "
              "sourceReason=NOT_CARRIED published={}:{} recipe={}:{} activeRuntimeOwner={} "
              "activeRuntimeGeneration={} activeEnvironment={}:{} snapshot={}:{} "
              "refreshExpected={} recipeRefreshPending={}",
              identity.displayGeneration, identity.settingsGeneration,
              recipeIdentity.displayGeneration, recipeIdentity.settingsGeneration,
              active ? active->OwnerInstanceIdentity().value : 0,
              active ? active->Generation() : 0,
              activeEnvironment ? activeEnvironment->Identity().displayGeneration : 0,
              activeEnvironment ? activeEnvironment->Identity().settingsGeneration : 0,
              snapshot ? snapshot->outputEnvironment.Identity().displayGeneration : 0,
              snapshot ? snapshot->outputEnvironment.Identity().settingsGeneration : 0,
              recipeIdentity != identity, m_runtimeRecipeUpdatePending);
    m_lastOutputEnvironmentDiagnosticIdentity = identity;
  }
  if (!m_runtimeRecipeUpdatePending &&
      m_runtimeRecipe.outputEnvironment.Identity() == identity)
    return;

  auto desiredRecipe = m_runtimeRecipe;
  desiredRecipe.outputEnvironment = published->outputEnvironment;
  if (const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
      scope && scope->outputEnvironment != identity)
  {
    if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
        gui->ready->resource.generation == scope->runtimeGeneration)
      static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
    static_cast<void>(GetVideoOutputPreparationAuthority().RevokeCandidate(*scope));
  }
  const bool recipeAccepted = m_runtimeController->SetRecipe(desiredRecipe);
  if (recipeAccepted)
    m_runtimeRecipeUpdatePending = !CompleteAbandonedVideoPreparationCancellation();
  else
    m_runtimeRecipeUpdatePending = true;
  CLog::Log(LOGINFO,
            "OUTPUT_ENVIRONMENT_LIFECYCLE state=RECIPE_REFRESH result={} requested={}:{} "
            "storedRecipe={}:{} activeRuntimeOwner={} activeRuntimeGeneration={} "
            "activeEnvironment={}:{} recipeRefreshPending={} replacementDecision=CONTROLLER_OWNED",
            recipeAccepted ? "ACCEPTED" : "WAITING", identity.displayGeneration,
            identity.settingsGeneration,
            desiredRecipe.outputEnvironment.Identity().displayGeneration,
            desiredRecipe.outputEnvironment.Identity().settingsGeneration,
            active ? active->OwnerInstanceIdentity().value : 0,
            active ? active->Generation() : 0,
            activeEnvironment ? activeEnvironment->Identity().displayGeneration : 0,
            activeEnvironment ? activeEnvironment->Identity().settingsGeneration : 0,
            m_runtimeRecipeUpdatePending);
  // Keep the owner-side desired value even when SetRecipe is temporarily rejected by an
  // activation transaction. The controller's activation-time snapshot check will reject an
  // obsolete candidate; the next owner-thread progression retries this latest recipe.
  m_runtimeRecipe = std::move(desiredRecipe);
}

void CWinSystemWaylandVulkan::ClearVideoRuntimeIntentAfterRendererShutdown() noexcept
{
  {
    std::unique_lock lock(m_videoOutputPreparationMutex);
    m_pendingVideoOutputPreparation.reset();
  }

  if (const auto candidateScope = GetVideoOutputPreparationAuthority().CandidateScope())
  {
    if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
        gui->ready->resource.generation == candidateScope->runtimeGeneration)
      static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
    static_cast<void>(GetVideoOutputPreparationAuthority().RevokeCandidate(*candidateScope));
  }

  if (!m_runtimeRecipe.videoRequest && !m_runtimeRecipe.outputTransitionCorrelation &&
      !m_runtimeRecipe.videoOutputPreparationIntent &&
      !m_runtimeRecipe.runtimeOutputRequest &&
      !m_abandonedVideoPreparationTarget)
    return;

  if (m_runtimeRecipe.videoOutputPreparationIntent)
  {
    const auto& intent = *m_runtimeRecipe.videoOutputPreparationIntent;
    if (intent.IsValid())
      m_abandonedVideoPreparationTarget = AbandonedVideoPreparationTarget{
          intent.presentationTargetGeneration, intent.presentationTargetIdentity};
    else
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGWARNING,
          "VULKAN-VIDEO-PREPARE-INTENT cancel=SKIPPED reason=INVALID_ABANDONED_INTENT");
  }

  auto idleRecipe = m_runtimeRecipe;
  idleRecipe.videoRequest.reset();
  idleRecipe.outputTransitionCorrelation.reset();
  idleRecipe.videoOutputPreparationIntent.reset();
  // The next exact GUI_ONLY RuntimeOutputRequest is derived from the persistent application GUI
  // preference. Do not force SDR here or publish an incomplete intermediate recipe.
  idleRecipe.runtimeOutputRequest.reset();
  m_runtimeRecipe = std::move(idleRecipe);
  m_runtimeRecipeUpdatePending = true;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO, "VULKAN-VIDEO-FRAME-BRIDGE RUNTIME_INTENT state=VIDEO_DETACHED videoRequest=0 "
               "correlation=0 preparationIntent=0 applicationRequest=PENDING policy=UNCHANGED");
}

bool CWinSystemWaylandVulkan::CompleteAbandonedVideoPreparationCancellation() noexcept
{
  if (!m_abandonedVideoPreparationTarget)
    return true;

  const auto target = *m_abandonedVideoPreparationTarget;
  auto& authority = GetPresentationTargetAuthority();
  auto snapshot = authority.Snapshot();
  if (!snapshot.preparing || snapshot.preparing->generation != target.generation ||
      snapshot.preparing->identity != target.identity)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE-INTENT cancel=NOT_NEEDED reason=EXACT_TARGET_NOT_PREPARING "
        "generation={} activePresent={} preparingGeneration={}",
        target.generation.value, snapshot.active.has_value(),
        snapshot.preparing ? snapshot.preparing->generation.value : 0);
    m_abandonedVideoPreparationTarget.reset();
    return true;
  }

  if (m_runtimeController &&
      !m_runtimeController->CanCancelPreparingPresentationTarget(target.generation,
                                                                  target.identity))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE-INTENT cancel=DEFERRED reason=ACTIVATION_NOT_CANCELABLE "
        "generation={}",
        target.generation.value);
    return false;
  }

  const auto result = authority.CancelPreparing(target.generation, target.identity);
  if (result == KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE-INTENT cancel=ACCEPTED generation={} activePreserved={}",
        target.generation.value, authority.Snapshot().active.has_value());
    m_abandonedVideoPreparationTarget.reset();
    return true;
  }

  snapshot = authority.Snapshot();
  if (!snapshot.preparing || snapshot.preparing->generation != target.generation ||
      snapshot.preparing->identity != target.identity)
  {
    // A concurrent/newer authority update superseded the exact target; never cancel that newer
    // target on behalf of this abandoned intent.
    m_abandonedVideoPreparationTarget.reset();
    return true;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGWARNING,
      "VULKAN-VIDEO-PREPARE-INTENT cancel=DEFERRED reason=EXACT_AUTHORITY_REJECTED "
      "generation={} result={}",
      target.generation.value, static_cast<int>(result));
  return false;
}

bool CWinSystemWaylandVulkan::UpdateRuntimeRecipeForVideoOutputTransition(
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    const KODI::VIDEO::VideoOutputColorState* desiredOutput) noexcept
{
  using namespace KODI::VIDEO;
  if (!correlation.IsValid() || !CheckRuntimeOwnerThread())
    return false;

  auto desiredRecipe = m_runtimeRecipe;
  const auto previousCorrelation = desiredRecipe.outputTransitionCorrelation;
  const auto previousPolicy = desiredRecipe.outputPolicy;
  const auto previousEnvironment = desiredRecipe.outputEnvironment.Identity();
  const auto previousSourceIdentity = desiredRecipe.videoOutputPreparationIntent
                                          ? desiredRecipe.videoOutputPreparationIntent->sourceIdentity
                                          : VideoPictureIdentity{};
  desiredRecipe.outputTransitionCorrelation = correlation;

  if (desiredOutput && IsVideoColorOutputStateValid(*desiredOutput))
  {
    std::optional<std::pair<OutputSurfaceEncoding, OutputColorPrimaries>> selection;
    if (desiredOutput->encoding == OutputEncoding::SDR_BT709 &&
        desiredOutput->mode == VideoOutputMode::SDR)
      selection = std::pair{OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709};
    else if (desiredOutput->encoding == OutputEncoding::PQ_BT2020 &&
             desiredOutput->mode == VideoOutputMode::HDR_PQ)
      selection = std::pair{OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020};

    if (selection)
    {
      const auto request =
          m_outputPolicyAuthority.RequestSystemNeutral(selection->first, selection->second);
      if (!request.Succeeded())
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-VIDEO-POLICY transition rejected policy request status={} correlation={}:{}",
            static_cast<int>(request.status), correlation.coordinatorLifetimeIdentity.value,
            correlation.transitionGeneration);
      }
      else
        desiredRecipe.outputPolicy = request.snapshot;
    }
  }

  const bool recipePublished =
      !m_runtimeController || m_runtimeController->SetRecipe(desiredRecipe);
  const auto nextSourceIdentity = desiredRecipe.videoOutputPreparationIntent
                                      ? desiredRecipe.videoOutputPreparationIntent->sourceIdentity
                                      : VideoPictureIdentity{};
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-VIDEO-POLICY recipe-delta correlationChanged={} outputPolicyChanged={} "
      "outputEnvironmentChanged={} sourceSequenceChanged={} sourceSequence={}->{} "
      "transition={}:{}",
      previousCorrelation != desiredRecipe.outputTransitionCorrelation,
      previousPolicy != desiredRecipe.outputPolicy,
      previousEnvironment != desiredRecipe.outputEnvironment.Identity(),
      previousSourceIdentity.sequence != nextSourceIdentity.sequence,
      previousSourceIdentity.sequence, nextSourceIdentity.sequence,
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration);
  m_runtimeRecipe = std::move(desiredRecipe);
  m_runtimeRecipeUpdatePending = !recipePublished;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      recipePublished ? LOGINFO : LOGWARNING,
      "VULKAN-VIDEO-POLICY transition correlation={}:{} outputPolicy={}/{} recipeStatus={} retryPending={}",
      correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
      static_cast<int>(m_runtimeRecipe.outputPolicy.encoding),
      static_cast<int>(m_runtimeRecipe.outputPolicy.outputPrimaries),
      recipePublished ? "ACCEPTED" : "RETRY_PENDING", m_runtimeRecipeUpdatePending);
  return recipePublished;
}

bool CWinSystemWaylandVulkan::CheckRuntimeOwnerThread() noexcept
{
  const auto current = std::this_thread::get_id();
  if (m_runtimeOwnerThread == std::thread::id{})
  {
    m_runtimeOwnerThread = current;
    return true;
  }
  const bool ownerThread = current == m_runtimeOwnerThread;
  assert(ownerThread && "Wayland Vulkan runtime lifecycle is owner-thread serialized");
  if (!ownerThread)
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN runtime lifecycle called from a non-owner thread");
  return ownerThread;
}

bool CWinSystemWaylandVulkan::InitRenderSystem()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  RefreshOutputEnvironmentOnOwnerThread();
  if (!m_runtimeController)
  {
    const auto snapshot = GetNativeSurfaceSnapshotForRuntime();
    if (!snapshot)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN core admission failed: surface snapshot invalid");
      return false;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "WAYLAND-VULKAN core admission begin");
    if (snapshot->graphicsDeviceIdentity)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "WAYLAND-VULKAN expected physical identity: {} generation={}",
                FormatGraphicsPhysicalDeviceIdentity(*snapshot->graphicsDeviceIdentity),
                snapshot->graphicsDeviceGeneration);
    }
    else
    {
      CLog::Log(LOGINFO,
                "WAYLAND graphics-device feedback unavailable; Vulkan admission has no expected physical identity");
    }
    auto facts = BuildNativeCoreAdmissionFacts(*snapshot, m_guiTargetGeneration,
                                               m_guiPoolGeneration,
                                               m_compositionPoolGeneration);
    if (!facts)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN core admission failed: invalid core facts");
      return false;
    }
    facts->outputPolicy = m_outputPolicyAuthority.Current();
    if (!facts->outputPolicy.IsValid())
      return false;
    const auto environment = GetVideoColorPolicyAuthority().GetPublished();
    if (!environment || !environment->hasOutputEnvironment)
      return false;
    facts->outputEnvironment = environment->outputEnvironment;
    const auto transitionCorrelation = m_runtimeRecipe.outputTransitionCorrelation;
    m_runtimeRecipe = MakeRuntimeRecipe(*facts);
    if (transitionCorrelation)
      m_runtimeRecipe.outputTransitionCorrelation = transitionCorrelation;
    if (!PrepareInitialRuntimeOutputRequest(*snapshot, m_runtimeRecipe))
      return false;
    m_runtimeController = std::make_unique<VulkanRuntimeGenerationController>(*this);
    if (!m_runtimeController->SetRecipe(m_runtimeRecipe))
      return false;
    if (m_runtimeRecipe.runtimeOutputRequest)
    {
      std::lock_guard lock(m_runtimeOutputRequestMutex);
      if (m_pendingRuntimeOutputRequest == m_runtimeRecipe.runtimeOutputRequest)
        m_pendingRuntimeOutputRequest.reset();
    }
  }
  if (m_runtimeController->Progress() != VulkanRuntimeGenerationProgress::CURRENT ||
      !m_runtimeController->IsActive())
    return false;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "WAYLAND-VULKAN render-system active");
  return true;
}

bool CWinSystemWaylandVulkan::PrepareInitialRuntimeOutputRequest(
    const WaylandNativeSurfaceSnapshot& snapshot,
    KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;

  std::optional<RuntimeOutputRequest> request;
  {
    std::lock_guard lock(m_runtimeOutputRequestMutex);
    request = m_pendingRuntimeOutputRequest;
  }
  if (!request)
    return true;
  if (!request->IsValid() || request->participants != RuntimeOutputParticipants::GUI_ONLY ||
      recipe.outputTransitionCorrelation || recipe.videoOutputPreparationIntent ||
      recipe.videoRequest || !snapshot.IsValid() || !snapshot.geometry.drawableGeneration)
    return false;

  OutputSurfaceEncoding encoding;
  OutputColorPrimaries primaries;
  OutputColorTransfer transfer;
  OutputEncoding targetEncoding;
  switch (request->domain)
  {
    case RuntimeOutputDomain::SDR:
      encoding = OutputSurfaceEncoding::SDR;
      primaries = OutputColorPrimaries::BT709;
      transfer = OutputColorTransfer::SDR;
      targetEncoding = OutputEncoding::SDR_BT709;
      break;
    case RuntimeOutputDomain::HDR:
    {
      const auto capability = GetHDRGuiOutputCapability();
      if (capability != HDRGuiOutputCapability::SUPPORTED)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "GUI-OUTPUT requested=HDR result={} capabilityAuthoritative={}",
            capability == HDRGuiOutputCapability::UNSUPPORTED ? "UNSUPPORTED"
                                                               : "CAPABILITY_UNAVAILABLE",
            capability == HDRGuiOutputCapability::UNSUPPORTED);
        return false;
      }
      encoding = OutputSurfaceEncoding::PQ;
      primaries = OutputColorPrimaries::BT2020;
      transfer = OutputColorTransfer::PQ;
      targetEncoding = OutputEncoding::PQ_BT2020;
      break;
    }
    default:
      return false;
  }

  const auto policy = m_outputPolicyAuthority.RequestSystemNeutral(encoding, primaries);
  if (!policy.Succeeded() || policy.snapshot.encoding != encoding ||
      policy.snapshot.outputPrimaries != primaries)
    return false;
  recipe.outputPolicy = policy.snapshot;
  recipe.runtimeOutputRequest = *request;

  const auto presentationBefore = GetPresentationTargetAuthority().Snapshot();
  if (presentationBefore.active || presentationBefore.retiring)
    return false;
  const auto nomination = PublishGuiPresentationTarget(
      snapshot.surfaceIdentity, snapshot.geometry.drawableGeneration);
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const bool exactPreparing = presentation.preparing &&
      presentation.preparing->identity.surface == snapshot.surfaceIdentity &&
      presentation.preparing->identity.drawable == *snapshot.geometry.drawableGeneration &&
      presentation.preparing->identity.output.surfaceEncoding == encoding &&
      presentation.preparing->identity.output.primaries == primaries &&
      presentation.preparing->identity.output.transfer == transfer &&
      presentation.preparing->identity.output.targetEncoding == targetEncoding;
  if ((nomination != PresentationTargetCoordinatorResult::ACCEPTED && !exactPreparing) ||
      !exactPreparing || presentation.active || presentation.retiring)
    return false;

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "RUNTIME-OUTPUT-REQUEST initial=PREPARED generation={} domain={} participants={} "
      "ptaPreparing={} drawable={} physicalPromotion=UNREACHED",
      request->generation, static_cast<int>(request->domain),
      static_cast<int>(request->participants), presentation.preparing->generation.value,
      snapshot.geometry.drawableGeneration->value);
  return true;
}

bool CWinSystemWaylandVulkan::BeginRender()
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return false;
  PublishCurrentVideoFrame();
  ProgressPresentationTargetRetirement();
  CRenderSystemVulkan::SetGuiAdmissionDeferred(true);
  if (m_runtimeController->BeginRender())
  {
    AdmitStagedRuntimeOutputCandidate();
    return true;
  }
  CRenderSystemVulkan::SetGuiAdmissionDeferred(false);
  return false;
}

void CWinSystemWaylandVulkan::ProgressPresentationTargetRetirement() noexcept
{
  using namespace KODI::VIDEO;
  if (!CheckRuntimeOwnerThread())
    return;

  auto& authority = GetPresentationTargetAuthority();
  const auto before = authority.Snapshot();
  if (!before.retiring)
    return;
  const auto retiring = *before.retiring;
  const PresentationTargetUseCorrelation target{retiring.generation, retiring.identity};
  if (!target.IsValid() || retiring.useAdmission != PresentationTargetUseAdmission::CLOSED)
    return;

  PresentationTargetRetirementEvidence evidence{retiring.generation, retiring.identity};
  std::string unavailableReason;
  if (m_renderManager)
  {
    const auto request = m_renderManager->RequestPresentationTargetRealizationRetirement(
        retiring.generation, retiring.identity);
    if (request != PresentationTargetRealizationRetirementRequestResult::REQUESTED &&
        request != PresentationTargetRealizationRetirementRequestResult::ALREADY_REQUESTED &&
        request != PresentationTargetRealizationRetirementRequestResult::NOT_PARTICIPATING)
    {
      unavailableReason = "VIDEO_REALIZATION_RETIREMENT_REQUEST_REJECTED";
    }
    else if (const auto observed = m_renderManager->ObservePresentationTargetRetirementEvidence(
                 retiring.generation, retiring.identity, &unavailableReason))
      evidence = *observed;
  }
  else
  {
    const auto video = GetVideoOutputTransitionService().ObservePresentationTargetVideoRetirement(
        retiring.generation, retiring.identity);
    if (video.frameReferences)
      evidence.frameReferences = *video.frameReferences;
    else if (video.realizations.empty())
      evidence.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;

    if (video.realizations.empty())
      evidence.realization = PresentationTargetRetirementEvidenceState::COMPLETE;
    else
    {
      const bool allTerminal = std::all_of(
          video.realizations.begin(), video.realizations.end(), [&video](const auto& participant)
          {
            return std::find(video.terminalities.begin(), video.terminalities.end(), participant) !=
                   video.terminalities.end();
          });
      evidence.realization = allTerminal
                                 ? PresentationTargetRetirementEvidenceState::COMPLETE
                                 : PresentationTargetRetirementEvidenceState::UNKNOWN;
    }

    const auto observeGui = [this, &target]()
    {
      const auto snapshot = GetGuiCompositeParticipantSnapshot();
      if (!snapshot)
        return PresentationTargetRetirementEvidenceState::COMPLETE;
      return snapshot->consumerUse && snapshot->consumerUse->target == target
                 ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                 : PresentationTargetRetirementEvidenceState::COMPLETE;
    };
    const auto guiFirst = observeGui();
    const auto guiSecond = observeGui();
    if (guiFirst == guiSecond)
      evidence.guiReferences = guiFirst;

    const auto outputFirst = GetVideoOutputTransitionService()
                                 .ObservePresentationTargetOutputRetirement(target);
    const auto outputSecond = GetVideoOutputTransitionService()
                                  .ObservePresentationTargetOutputRetirement(target);
    if (outputFirst == outputSecond)
      evidence.output = outputFirst;

    const auto current = authority.Snapshot();
    if (!current.retiring || current.retiring->generation != retiring.generation ||
        current.retiring->identity != retiring.identity)
      return;
    if (unavailableReason.empty())
      unavailableReason = "APPLICATION_LIFETIME_EVIDENCE_AVAILABLE";
  }

  const auto current = authority.Snapshot();
  const auto qualification = QualifyPresentationTargetRetirement(current, evidence);
  if (!current.retiring || current.retiring->generation != retiring.generation ||
      current.retiring->identity != retiring.identity ||
      current.retiring->useAdmission != PresentationTargetUseAdmission::CLOSED)
    return;

  const std::string signature =
      std::to_string(retiring.generation.value) + ":" +
      std::to_string(static_cast<int>(evidence.frameReferences)) + ":" +
      std::to_string(static_cast<int>(evidence.guiReferences)) + ":" +
      std::to_string(static_cast<int>(evidence.realization)) + ":" +
      std::to_string(static_cast<int>(evidence.output)) + ":" +
      std::to_string(static_cast<int>(qualification));
  if (signature != m_lastPresentationRetirementEvidenceDiagnostic)
  {
    m_lastPresentationRetirementEvidenceDiagnostic = signature;
    CLog::Log(LOGINFO,
              "PRESENTATION-TARGET-RETIREMENT generation={} frameReferences={} "
              "guiReferences={} realization={} output={} result={} reason={}",
              retiring.generation.value, static_cast<int>(evidence.frameReferences),
              static_cast<int>(evidence.guiReferences), static_cast<int>(evidence.realization),
              static_cast<int>(evidence.output),
              qualification == PresentationTargetCoordinatorResult::ACCEPTED
                  ? "READY_TO_TERMINALIZE"
                  : "WAITING",
              unavailableReason);
  }
  if (qualification != PresentationTargetCoordinatorResult::ACCEPTED)
    return;

  if (authority.MarkTerminal(retiring.generation) ==
      PresentationTargetCoordinatorResult::ACCEPTED)
  {
    GetVideoOutputTransitionService().ForgetPresentationTargetVideoRetirement(
        retiring.generation, retiring.identity);
    m_lastPresentationRetirementEvidenceDiagnostic.clear();
  }
}

CWinSystemWaylandVulkan::PqFrameReadiness
CWinSystemWaylandVulkan::PreparePqSurfaceActivation(
    VulkanRuntimeBundle& runtime,
    const VulkanRuntimeGenerationController::FirstPresentationAuthority* firstPresentation) noexcept
{
  using AttachmentState = WaylandCandidateImageDescriptionAttachmentState;
  using Phase = VulkanPqSurfaceActivationPhase;

  const auto policy = runtime.OutputPolicy();
  const bool pqSelected = policy && policy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
  const auto currentSurface = GetNativeSurfaceSnapshotForRuntime();
  const auto currentTarget = runtime.WaylandTarget() &&
                                     runtime.WaylandTarget()->Target().IsReady()
                                 ? std::optional{runtime.WaylandTarget()->Target().Identity()}
                                 : std::nullopt;

  std::shared_ptr<CWaylandCandidateImageDescriptionOwner> descriptionOwner =
      pqSelected ? runtime.CandidateImageDescription() : nullptr;
  std::optional<VulkanPqSurfaceActivationIdentity> currentIdentity;
  if (pqSelected && descriptionOwner && currentTarget && currentSurface &&
      currentTarget->surface == currentSurface->surfaceIdentity &&
      currentTarget->drawable == currentSurface->geometry.drawableGeneration.value_or(
                                     PresentationDrawableGeneration{}))
  {
    currentIdentity = VulkanPqSurfaceActivationIdentity{descriptionOwner->GetSnapshot().identity,
                                                        *currentTarget};
    if (!currentIdentity->IsValid() ||
        currentIdentity->description.runtimeCandidate != runtime.OwnerInstanceIdentity() ||
        currentIdentity->description.runtimeGeneration != runtime.Generation() ||
        currentIdentity->description.outputPolicy !=
            KODI::VIDEO::OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                       policy->generation})
      currentIdentity.reset();
  }

  const auto transition = m_pqSurfaceActivation.Transition();
  if (transition)
  {
    const auto ownerSnapshot = m_pqSurfaceActivationOwner
                                   ? std::optional{m_pqSurfaceActivationOwner->GetSnapshot()}
                                   : std::nullopt;
    if (ownerSnapshot &&
        ownerSnapshot->attachmentState == AttachmentState::MARSHALLED &&
        m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
    {
      static_cast<void>(m_pqSurfaceActivation.MarkDescriptionMarshalled(*transition));
    }
    else if (ownerSnapshot && ownerSnapshot->attachmentState == AttachmentState::MUTATION_UNCERTAIN)
    {
      if (m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
        static_cast<void>(m_pqSurfaceActivation.PoisonUncertainMutation(*transition));
      FailPqSurfaceActivation(transition->target.surface, "DESCRIPTION_MUTATION_UNCERTAIN");
      return PqFrameReadiness::FAILED_CLOSED;
    }

    if (!pqSelected || !currentIdentity || *currentIdentity != *transition ||
        descriptionOwner != m_pqSurfaceActivationOwner)
    {
      if (m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
      {
        CancelPqSurfaceActivationBeforeMarshal();
        if (m_pqSurfaceActivation.Phase() == Phase::POISONED)
          return PqFrameReadiness::FAILED_CLOSED;
      }
      else if (m_pqSurfaceActivation.Phase() == Phase::DESCRIPTION_MARSHALLED)
      {
        static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*transition));
        FailPqSurfaceActivation(transition->target.surface,
                                "IDENTITY_CHANGED_AFTER_DESCRIPTION_MARSHAL");
        return PqFrameReadiness::FAILED_CLOSED;
      }
    }
  }

  if (!pqSelected)
    return PqFrameReadiness::NOT_PQ;

  // This state machine records only PQ attachment/first-present protocol progress. Physical
  // currentness comes exclusively from PresentationTargetAuthority and the exact runtime owner
  // resolved by PresentRender().
  const auto authoritySnapshot = GetPresentationTargetAuthority().Snapshot();
  if (!currentTarget)
    return PqFrameReadiness::WAITING;
  if (firstPresentation)
  {
    const auto* const currentExecution =
        m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
    const bool activePredecessorMatches =
        firstPresentation->predecessorTarget
            ? authoritySnapshot.active &&
                  authoritySnapshot.active->identity ==
                      firstPresentation->predecessorTarget->identity &&
                  authoritySnapshot.active->generation ==
                      firstPresentation->predecessorTarget->generation &&
                  authoritySnapshot.active->lifecycle ==
                      KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
                  authoritySnapshot.active->useAdmission ==
                      KODI::VIDEO::PresentationTargetUseAdmission::CLOSED
            : !authoritySnapshot.active;
    const auto* const pqPresentation = runtime.PqPresentationGraph();
    const auto* const completedPqOutput = pqPresentation ? pqPresentation->ReadyOutput() : nullptr;
    const auto* const sealedVideoAuthority =
        firstPresentation->videoOutputActivationAuthority
            ? &*firstPresentation->videoOutputActivationAuthority
            : nullptr;
    const bool exactCompletedVideoOutput =
        !sealedVideoAuthority ||
        (completedPqOutput && completedPqOutput->IsValid() &&
         completedPqOutput->videoSourceIdentity &&
         *completedPqOutput->videoSourceIdentity ==
             sealedVideoAuthority->candidatePreparation.composedVideoSourceIdentity &&
         completedPqOutput->candidate == runtime.OwnerInstanceIdentity() &&
         completedPqOutput->runtimeGeneration == runtime.Generation());
    if (!m_runtimeController || currentExecution != &runtime ||
        !m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstPresentation) ||
        firstPresentation->candidateRuntime !=
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{runtime.OwnerInstanceIdentity(),
                                                            runtime.Generation()} ||
        !authoritySnapshot.preparing ||
        authoritySnapshot.preparing->identity != firstPresentation->candidateTarget.identity ||
        authoritySnapshot.preparing->generation != firstPresentation->candidateTarget.generation ||
        currentTarget->presentationGeneration != firstPresentation->candidateTarget.generation.value ||
        currentTarget->surface != firstPresentation->candidateTarget.identity.surface ||
        currentTarget->drawable != firstPresentation->candidateTarget.identity.drawable ||
        !activePredecessorMatches || !exactCompletedVideoOutput ||
        firstPresentation->predecessorTarget.has_value() !=
            firstPresentation->plan.predecessorRuntimeIdentity.has_value())
      return PqFrameReadiness::WAITING;
  }
  else if (!authoritySnapshot.active || !authoritySnapshot.active->AdmitsNewUse() ||
           authoritySnapshot.active->generation.value != currentTarget->presentationGeneration ||
           authoritySnapshot.active->identity.surface != currentTarget->surface ||
           authoritySnapshot.active->identity.drawable != currentTarget->drawable)
    return PqFrameReadiness::WAITING;

  if (!runtime.IsActive())
  {
    if (m_pqSurfaceActivation.Phase() == Phase::DESCRIPTION_MARSHALLED)
    {
      const auto armed = m_pqSurfaceActivation.Transition();
      const auto surface = armed ? armed->target.surface
                                 : currentIdentity ? currentIdentity->target.surface
                                                   : PresentationSurfaceIdentity{};
      if (armed)
        static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*armed));
      FailPqSurfaceActivation(surface, "RUNTIME_INACTIVE_AFTER_DESCRIPTION_MARSHAL");
      return PqFrameReadiness::FAILED_CLOSED;
    }
    if (m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
    {
      CancelPqSurfaceActivationBeforeMarshal();
      if (m_pqSurfaceActivation.Phase() == Phase::POISONED)
        return PqFrameReadiness::FAILED_CLOSED;
    }
    return PqFrameReadiness::WAITING;
  }
  if (!currentIdentity || !descriptionOwner)
    return PqFrameReadiness::WAITING;

  const auto authority = m_candidateImageDescriptionAuthorityForTesting.value_or(
      GetCandidateImageDescriptionAuthoritySnapshot());
  if (!descriptionOwner->IsCurrent(
          runtime.OwnerInstanceIdentity(), runtime.Generation(),
          currentIdentity->description.outputPolicy, currentIdentity->target.surface,
          currentIdentity->target.drawable, authority))
  {
    if (m_pqSurfaceActivation.HasTransition() &&
        m_pqSurfaceActivation.Phase() == Phase::DESCRIPTION_MARSHALLED)
    {
      static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*currentIdentity));
      FailPqSurfaceActivation(currentIdentity->target.surface,
                              "CANDIDATE_AUTHORITY_STALE_AFTER_MARSHAL");
      return PqFrameReadiness::FAILED_CLOSED;
    }
    return PqFrameReadiness::WAITING;
  }

  auto* output = runtime.PqOutputGraph();
  auto* presentation = runtime.PqPresentationGraph();
  const auto* readyOutput = presentation ? presentation->ReadyOutput() : nullptr;
  const auto outputIdentity = readyOutput ? MakeVideoOutputIdentity(*readyOutput) : std::nullopt;
  const auto outputDisposition =
      m_renderManager && readyOutput && outputIdentity && readyOutput->workTicket
          ? std::optional{m_renderManager->GetVideoPresentationOutputDisposition(
                *readyOutput->workTicket, *outputIdentity)}
          : std::nullopt;
  const bool exactExpectedVideoOutput =
      firstPresentation || !runtime.IsVideoFrameExpected() ||
      (outputDisposition &&
       outputDisposition->state ==
           KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE);
  const bool destinationReady =
      output && presentation && presentation->CanPresent() && readyOutput &&
      readyOutput->candidate == runtime.OwnerInstanceIdentity() &&
      readyOutput->runtimeGeneration == runtime.Generation() &&
      readyOutput->executionContext == presentation->ExecutionContext() &&
      readyOutput->view.handle.targetGeneration == readyOutput->signalEnvelope.targetGeneration &&
      exactExpectedVideoOutput &&
      currentTarget && currentTarget->IsValid();

  const auto snapshot = descriptionOwner->GetSnapshot();
  const bool hasTransition = m_pqSurfaceActivation.Transition().has_value();
  if (snapshot.attachmentState == AttachmentState::MUTATION_UNCERTAIN)
  {
    if (!hasTransition && m_pqSurfaceActivation.Arm(*currentIdentity))
      m_pqSurfaceActivationOwner = descriptionOwner;
    if (m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
      static_cast<void>(m_pqSurfaceActivation.PoisonUncertainMutation(*currentIdentity));
    FailPqSurfaceActivation(currentIdentity->target.surface, "DESCRIPTION_MUTATION_UNCERTAIN");
    return PqFrameReadiness::FAILED_CLOSED;
  }

  if (!hasTransition && m_pqSurfaceActivation.HasFirstPresentation(*currentIdentity))
  {
    if (destinationReady)
    {
      const auto source = readyOutput && readyOutput->videoSourceIdentity
                              ? *readyOutput->videoSourceIdentity
                              : ::VideoPictureIdentity{};
      const auto key = StringUtils::Format(
          "READY:{}:{}:{}:{}:{}:{}:{}:{}", runtime.OwnerInstanceIdentity().value,
          runtime.Generation(), currentIdentity->target.presentationGeneration,
          currentIdentity->target.surface.generation, currentIdentity->target.drawable.value,
          source.epoch, source.sequence, source.timelineGeneration);
      if (key != m_lastPqSteadyStateReadinessDiagnostic)
      {
        CLog::Log(LOGDEBUG,
                  "PQ_STEADY_PRESENTER considered=true activeRuntimeOwner={} runtimeGeneration={} "
                  "ptaGeneration={} surface={} drawable={} physicalOwnerExact=true "
                  "executionAuthorityExact={} videoGraphActive={} guiContentCurrent={} "
                  "videoCurrent={} outputPreparationAvailable={} coordinatorPending={} "
                  "presentationTransitionPresent={} selectedNextAction=ENTER_PRESENT_RENDER "
                  "source={}:{}:{} outputTargetGeneration={}",
                  runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                  currentIdentity->target.presentationGeneration,
                  currentIdentity->target.surface.generation,
                  currentIdentity->target.drawable.value,
                  m_runtimeController && m_runtimeController->CurrentExecutionRuntime() == &runtime,
                  runtime.VideoGraphForExecution() != nullptr,
                  runtime.GuiGraph() != nullptr, source.IsPresentationAdmissible(),
                  destinationReady, presentation->IsPending(),
                  m_pqSurfaceActivation.HasFirstPresentation(*currentIdentity),
                  source.epoch, source.sequence, source.timelineGeneration,
                  readyOutput ? readyOutput->view.handle.targetGeneration : 0);
        m_lastPqSteadyStateReadinessDiagnostic = key;
      }
      return PqFrameReadiness::STEADY_STATE;
    }

    const auto* const published = output ? &output->Publication().Current() : nullptr;
    const auto publishedSource =
        published && *published ? (*published)->videoSourceIdentity : std::nullopt;
    std::optional<::VideoPictureIdentity> currentFrame;
    if (m_renderManager)
    {
      const auto current = m_renderManager->GetVideoPresentationInfo();
      if (current.valid && current.current)
        currentFrame = current.identity;
    }
    const char* reason =
        !output ? "OUTPUT_GRAPH_MISSING" :
        !presentation ? "PRESENTATION_GRAPH_MISSING" :
        !presentation->CanPresent() ? "PRESENTATION_GRAPH_NOT_READY" :
        !readyOutput ? "COMPLETED_OUTPUT_NOT_READY" :
        !exactExpectedVideoOutput ? "EXPECTED_VIDEO_OUTPUT_NOT_CURRENT" :
        readyOutput->candidate != runtime.OwnerInstanceIdentity() ? "CANDIDATE_OWNER_MISMATCH" :
        readyOutput->runtimeGeneration != runtime.Generation() ? "RUNTIME_GENERATION_MISMATCH" :
        readyOutput->executionContext != presentation->ExecutionContext()
            ? "EXECUTION_CONTEXT_MISMATCH" :
        readyOutput->view.handle.targetGeneration != readyOutput->signalEnvelope.targetGeneration
            ? "TARGET_GENERATION_MISMATCH" :
        !currentTarget || !currentTarget->IsValid() ? "PRESENTATION_TARGET_INVALID" : "UNKNOWN";
    std::string key = reason;
    if (currentFrame)
    {
      key += ":" + std::to_string(currentFrame->epoch) + ":" +
             std::to_string(currentFrame->sequence) + ":" +
             std::to_string(currentFrame->timelineGeneration);
    }
    if (publishedSource)
      key += ":output=" + std::to_string(publishedSource->epoch) + ":" +
             std::to_string(publishedSource->sequence) + ":" +
             std::to_string(publishedSource->timelineGeneration);
    if (key != m_lastPqSteadyStateReadinessDiagnostic)
    {
      m_lastPqSteadyStateReadinessDiagnostic = key;
      if (reason == std::string_view{"EXPECTED_VIDEO_OUTPUT_NOT_CURRENT"} && readyOutput)
      {
        const auto& handle = readyOutput->view.handle;
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::OUTPUT_SLOT,
            KODI::UTILS::FlightEvent::REJECT, 0, 203,
            {readyOutput->videoSourceIdentity ? readyOutput->videoSourceIdentity->epoch : 0,
             readyOutput->videoSourceIdentity ? readyOutput->videoSourceIdentity->sequence : 0,
             readyOutput->videoSourceIdentity
                 ? readyOutput->videoSourceIdentity->timelineGeneration : 0,
             handle.targetGeneration, handle.slot, handle.poolGeneration, handle.slotGeneration,
             currentFrame ? currentFrame->epoch : 0,
             currentFrame ? currentFrame->sequence : 0,
             currentFrame ? currentFrame->timelineGeneration : 0,
             runtime.OwnerInstanceIdentity().value, runtime.Generation()});
      }
      const auto& active = authoritySnapshot.active;
      const bool expectedFrameWait =
          reason == std::string_view{"PRESENTATION_GRAPH_NOT_READY"} ||
          reason == std::string_view{"COMPLETED_OUTPUT_NOT_READY"} ||
          reason == std::string_view{"EXPECTED_VIDEO_OUTPUT_NOT_CURRENT"};
      CLog::LogF(
          expectedFrameWait ? LOGDEBUG : LOGWARNING,
          "VULKAN-PQ-STEADY-READINESS result=WAITING reason={} currentFrame={}:{}:{} "
          "publishedSource={}:{}:{} "
          "candidateOwner={} runtimeGeneration={} ptaActive={}/{} drawable={} "
          "targetGeneration={} presentationCanPresent={} presentationPending={} "
          "presentationOwnershipOutstanding={} readyOutput={} readySource={}:{}:{} "
          "readyCandidate={} readyRuntimeGeneration={} readyContextMatches={} "
          "readyTargetGenerationMatches={} outputPublicationSource={}:{}:{}",
          reason, currentFrame ? currentFrame->epoch : 0,
          currentFrame ? currentFrame->sequence : 0,
          currentFrame ? currentFrame->timelineGeneration : 0,
          publishedSource ? publishedSource->epoch : 0,
          publishedSource ? publishedSource->sequence : 0,
          publishedSource ? publishedSource->timelineGeneration : 0,
          runtime.OwnerInstanceIdentity().value,
          runtime.Generation(), active ? active->generation.value : 0,
          active ? active->identity.surface.generation : 0,
          active ? active->identity.drawable.value : 0,
          currentTarget ? currentTarget->presentationGeneration : 0,
          presentation && presentation->CanPresent(), presentation && presentation->IsPending(),
          presentation && presentation->HasOutstandingOwnership(), readyOutput != nullptr,
          readyOutput && readyOutput->videoSourceIdentity
              ? readyOutput->videoSourceIdentity->epoch
              : 0,
          readyOutput && readyOutput->videoSourceIdentity
              ? readyOutput->videoSourceIdentity->sequence
              : 0,
          readyOutput && readyOutput->videoSourceIdentity
              ? readyOutput->videoSourceIdentity->timelineGeneration
              : 0,
          readyOutput ? readyOutput->candidate.value : 0,
          readyOutput ? readyOutput->runtimeGeneration : 0,
          readyOutput && presentation &&
              readyOutput->executionContext == presentation->ExecutionContext(),
          readyOutput && readyOutput->view.handle.targetGeneration ==
                             readyOutput->signalEnvelope.targetGeneration,
          published && *published && (*published)->videoSourceIdentity
              ? (*published)->videoSourceIdentity->epoch
              : 0,
          published && *published && (*published)->videoSourceIdentity
              ? (*published)->videoSourceIdentity->sequence
              : 0,
          published && *published && (*published)->videoSourceIdentity
              ? (*published)->videoSourceIdentity->timelineGeneration
              : 0);
    }
    return PqFrameReadiness::WAITING;
  }

  if (!hasTransition)
  {
    if (!m_pqSurfaceActivation.CanArm(
            *currentIdentity,
            snapshot.state == WaylandCandidateImageDescriptionState::READY, destinationReady))
      return PqFrameReadiness::WAITING;
    if (!m_pqSurfaceActivation.Arm(*currentIdentity))
      return PqFrameReadiness::WAITING;
    m_pqSurfaceActivationOwner = descriptionOwner;
    if (!SetRuntimeCandidatePqAttachmentAuthority(currentIdentity->description))
    {
      static_cast<void>(descriptionOwner->MarkStale());
      static_cast<void>(m_pqSurfaceActivation.CancelBeforeMarshal(*currentIdentity));
      m_pqSurfaceActivationOwner.reset();
      return PqFrameReadiness::WAITING;
    }

    if (snapshot.attachmentState == AttachmentState::QUEUED)
      return PqFrameReadiness::WAITING;
    if (snapshot.attachmentState == AttachmentState::MARSHALLED)
    {
      if (!m_pqSurfaceActivation.MarkDescriptionMarshalled(*currentIdentity))
      {
        FailPqSurfaceActivation(currentIdentity->target.surface,
                                "UNTRACKED_MARSHALLED_DESCRIPTION");
        return PqFrameReadiness::FAILED_CLOSED;
      }
      return m_pqSurfaceActivation.CanPresentFirst(*currentIdentity, destinationReady)
                 ? PqFrameReadiness::FIRST_PRESENT_READY
                 : PqFrameReadiness::WAITING;
    }
    if (snapshot.attachmentState == AttachmentState::REJECTED_BEFORE_MARSHAL)
    {
      static_cast<void>(ClearRuntimeCandidatePqAttachmentAuthority(currentIdentity->description));
      static_cast<void>(m_pqSurfaceActivation.CancelBeforeMarshal(*currentIdentity));
      m_pqSurfaceActivationOwner.reset();
      return PqFrameReadiness::WAITING;
    }

    const auto queued = descriptionOwner->RequestAttachment();
    if (queued != WaylandImageDescriptionAttachmentResult::ACCEPTED)
    {
      if (queued == WaylandImageDescriptionAttachmentResult::MUTATION_UNCERTAIN)
      {
        static_cast<void>(m_pqSurfaceActivation.PoisonUncertainMutation(*currentIdentity));
        FailPqSurfaceActivation(currentIdentity->target.surface,
                                "ATTACHMENT_REQUEST_MUTATION_UNCERTAIN");
        return PqFrameReadiness::FAILED_CLOSED;
      }
      static_cast<void>(ClearRuntimeCandidatePqAttachmentAuthority(currentIdentity->description));
      static_cast<void>(m_pqSurfaceActivation.CancelBeforeMarshal(*currentIdentity));
      m_pqSurfaceActivationOwner.reset();
      return PqFrameReadiness::WAITING;
    }
    return PqFrameReadiness::WAITING;
  }

  if (m_pqSurfaceActivation.Phase() == Phase::ATTACHMENT_QUEUED)
  {
    if (snapshot.attachmentState == AttachmentState::MARSHALLED)
      static_cast<void>(m_pqSurfaceActivation.MarkDescriptionMarshalled(*currentIdentity));
    else if (snapshot.attachmentState == AttachmentState::REJECTED_BEFORE_MARSHAL)
    {
      CancelPqSurfaceActivationBeforeMarshal();
      return PqFrameReadiness::WAITING;
    }
    else
      return PqFrameReadiness::WAITING;
  }

  if (m_pqSurfaceActivation.CanPresentFirst(*currentIdentity, destinationReady))
    return PqFrameReadiness::FIRST_PRESENT_READY;
  return PqFrameReadiness::WAITING;
}

uint64_t CWinSystemWaylandVulkan::PrepareRuntimeFramePresentation(bool requestFeedback,
                                                                  bool waitForFrameCallback)
{
  if (m_prepareFramePresentationForTesting)
    return m_prepareFramePresentationForTesting(requestFeedback, waitForFrameCallback);
  return PrepareFramePresentation(requestFeedback, waitForFrameCallback);
}

bool CWinSystemWaylandVulkan::AssociateRuntimePresentationFeedback(uint64_t feedbackId,
                                                                  uint64_t authorityIdentity)
{
  if (m_associatePresentationFeedbackForTesting)
    return m_associatePresentationFeedbackForTesting(feedbackId, authorityIdentity);
  return AssociateNativePresentationFeedback(feedbackId, authorityIdentity);
}

bool CWinSystemWaylandVulkan::CancelRuntimePresentationFeedback(uint64_t feedbackId,
                                                                uint64_t authorityIdentity) noexcept
{
  if (m_cancelPresentationFeedbackForTesting)
    return m_cancelPresentationFeedbackForTesting(feedbackId, authorityIdentity);
  return CancelNativePresentationFeedback(feedbackId, authorityIdentity);
}

bool CWinSystemWaylandVulkan::BeginVideoPresentationIssue(
    void* context, const KODI::VIDEO::VideoPresentationPermit& permit) noexcept
{
  auto* const system = static_cast<CWinSystemWaylandVulkan*>(context);
  if (!system || !system->CheckRuntimeOwnerThread() || !system->m_renderManager ||
      !system->m_runtimeController || !permit.IsValid())
    return false;
  const auto target = system->GetPresentationTargetAuthority().Snapshot();
  const auto matchesTarget = [&permit](
                                 const std::optional<KODI::VIDEO::PresentationTargetInstance>& value)
  {
    return value && value->identity == permit.presentationTargetIdentity &&
           value->generation.value == permit.presentationTargetGeneration;
  };
  if (!matchesTarget(target.active) && !matchesTarget(target.preparing))
    return false;
  auto* const execution = system->m_runtimeController->CurrentExecutionRuntime();
  if (!execution || execution->OwnerInstanceIdentity().value != permit.runtimeOwnerIdentity ||
      execution->Generation() != permit.runtimeGeneration)
    return false;
  return system->m_renderManager->BeginVideoPresentationIssue(permit);
}

void CWinSystemWaylandVulkan::FinishVideoPresentationIssue(
    void* context,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    KODI::VIDEO::VideoPresentationIssueResult result,
    const KODI::VIDEO::VideoPresentationNativeAttemptIdentity& attempt) noexcept
{
  auto* const system = static_cast<CWinSystemWaylandVulkan*>(context);
  if (!system || !system->m_renderManager)
    return;
  system->m_renderManager->FinishVideoPresentationIssue(permit, result, attempt);
}

VulkanRuntimeGenerationHost::FirstPresentationCancellationResult
CWinSystemWaylandVulkan::CancelFirstPresentationFeedback(uint64_t feedbackId,
                                                        uint64_t authorityIdentity) noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController || feedbackId == 0 ||
      authorityIdentity == 0)
    return FirstPresentationCancellationResult::UNRESOLVED;
  if (CancelRuntimePresentationFeedback(feedbackId, authorityIdentity))
    return FirstPresentationCancellationResult::CANCELLED;

  // Cancellation lost the native mutex race. Consume only the already-queued owner-thread event;
  // if the protocol callback is between terminal ownership and queue insertion, the caller will
  // remain pending and re-enter on the next ordinary progression event.
  ConsumeNativePresentationFeedback();
  const auto authority = m_runtimeController->PendingFirstPresentationAuthority();
  const auto outcome = m_runtimeController->PendingFirstPresentationOutcome();
  if (!authority || authority->feedbackProvenanceIdentity != authorityIdentity || !outcome)
    return FirstPresentationCancellationResult::UNRESOLVED;
  return *outcome == VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED
             ? FirstPresentationCancellationResult::PRESENTED_WON
             : FirstPresentationCancellationResult::DISCARDED_WON;
}

bool CWinSystemWaylandVulkan::SetRuntimeCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  if (m_setCandidatePqAttachmentAuthorityForTesting)
    return m_setCandidatePqAttachmentAuthorityForTesting(identity);
  return SetCandidatePqAttachmentAuthority(identity);
}

bool CWinSystemWaylandVulkan::ClearRuntimeCandidatePqAttachmentAuthority(
    const WaylandCandidateImageDescriptionIdentity& identity)
{
  if (m_clearCandidatePqAttachmentAuthorityForTesting)
    return m_clearCandidatePqAttachmentAuthorityForTesting(identity);
  return ClearCandidatePqAttachmentAuthority(identity);
}

void CWinSystemWaylandVulkan::CancelPqSurfaceActivationBeforeMarshal() noexcept
{
  const auto transition = m_pqSurfaceActivation.Transition();
  if (!transition || m_pqSurfaceActivation.Phase() !=
                         VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED)
    return;

  if (m_pqSurfaceActivationOwner)
  {
    static_cast<void>(m_pqSurfaceActivationOwner->MarkStale());
    const auto attachment = m_pqSurfaceActivationOwner->GetSnapshot().attachmentState;
    if (attachment == WaylandCandidateImageDescriptionAttachmentState::MARSHALLED)
    {
      static_cast<void>(m_pqSurfaceActivation.MarkDescriptionMarshalled(*transition));
      static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*transition));
      FailPqSurfaceActivation(transition->target.surface,
                              "STALE_CANDIDATE_MARSHALLED_DURING_CANCELLATION");
      return;
    }
    if (attachment == WaylandCandidateImageDescriptionAttachmentState::MUTATION_UNCERTAIN)
    {
      static_cast<void>(m_pqSurfaceActivation.PoisonUncertainMutation(*transition));
      FailPqSurfaceActivation(transition->target.surface,
                              "STALE_CANDIDATE_MUTATION_UNCERTAIN");
      return;
    }
  }
  static_cast<void>(ClearRuntimeCandidatePqAttachmentAuthority(transition->description));
  static_cast<void>(m_pqSurfaceActivation.CancelBeforeMarshal(*transition));
  m_pqSurfaceActivationOwner.reset();
}

void CWinSystemWaylandVulkan::FailPqSurfaceActivation(
    PresentationSurfaceIdentity surface, const char* reason) noexcept
{
  // Every caller reaches this method only after mutation is marshalled/uncertain or after the
  // first presentation failed. Preserve the exact surface barrier even if the local transition
  // record itself was unexpectedly lost or no longer matches. Keep the image-description write
  // authority too: a marshalled/uncertain request remains pending surface state until destruction.
  m_pqSurfaceActivation.PoisonSurface(surface);
  m_finalShutdownRequested = true;
  if (m_runtimeController)
    m_runtimeController->RequestShutdown();
  CLog::Log(LOGERROR,
            "WAYLAND-VULKAN-PQ activation poisoned surface={} reason={}; requesting terminal runtime shutdown",
            surface.generation, reason ? reason : "UNKNOWN");
}

GuiCompositeRenderDisposition CWinSystemWaylandVulkan::BeginGuiComposite(bool guiWillRender)
{
  m_guiCompositeAdmitted = false;
  m_guiRenderExecuted = false;
  if (!guiWillRender)
    return GuiCompositeRenderDisposition::DIRECT;

  const auto status = CRenderSystemVulkan::BeginGuiFrame();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH WAYLAND_GUI_ADMISSION status={} guiWillRender={}",
            static_cast<int>(status), guiWillRender);
  if (status == KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::SUCCESS)
  {
    m_guiCompositeAdmitted = true;
    return GuiCompositeRenderDisposition::COMPOSITED;
  }
  if (status == KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::TARGET_NOT_READY)
    return GuiCompositeRenderDisposition::BLOCKED;

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN GUI frame admission failed: status={}",
            static_cast<int>(status));
  return GuiCompositeRenderDisposition::BLOCKED;
}

void CWinSystemWaylandVulkan::ObserveGuiRenderExecution(bool executed)
{
  m_guiRenderExecuted = executed;
}

void CWinSystemWaylandVulkan::EndGuiComposite()
{
  if (!m_guiCompositeAdmitted)
    return;
  const auto status = m_guiRenderExecuted ? CRenderSystemVulkan::EndGuiFrame()
                                          : CRenderSystemVulkan::CancelGuiFrame();
  if (status != KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::SUCCESS &&
      status != KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::NO_WORK)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN GUI frame finalization failed: status={}",
              static_cast<int>(status));
  }
  m_guiCompositeAdmitted = false;
  m_guiRenderExecuted = false;
}

void CWinSystemWaylandVulkan::PresentRender(bool rendered, bool videoLayer)
{
  if (!CheckRuntimeOwnerThread())
    return;

  // Preserve diagnostic lineage before the presentation executor transfers its
  // single-consumer output. This snapshot has no authority over any decision.
  struct SelectedPqOutputLineage
  {
    bool available{};
    std::array<uint64_t, 12> facts{};
  } selectedPqOutput;

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_RENDER rendered={} videoLayer={}",
            rendered, videoLayer);
  VulkanRuntimeBundle* runtime = nullptr;
  PqFrameReadiness pqReadiness = PqFrameReadiness::NOT_PQ;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  std::optional<KODI::VIDEO::PresentationTargetInstance> presentationTarget;
  bool firstCandidatePresentation{};
  bool firstPresentationAlreadySubmitted{};
  if (m_runtimeController)
  {
    PublishCurrentVideoFrame();
    if (presentation.active)
    {
      runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          presentation.active->generation, presentation.active->identity);
      if (runtime)
        presentationTarget = presentation.active;
    }

    firstPresentationAlreadySubmitted =
        m_runtimeController->HasFirstPresentationBeenSubmitted();
    // A preserved predecessor may still resolve exactly as the backing owner of PTA::active.
    // That physical truth must not suppress the one-shot first-present lane for the exact
    // preparing successor; the FPA, not absence of an old runtime, authorizes this candidate.
    if (!firstPresentationAlreadySubmitted && presentation.preparing)
    {
      auto pending = m_runtimeController->PendingFirstPresentationAuthority();
      if (pending)
      {
        if (!m_claimedFirstPresentationAuthority)
          m_claimedFirstPresentationAuthority =
              m_runtimeController->ClaimFirstPresentationAuthority(*pending);

        const auto& first = m_claimedFirstPresentationAuthority;
        auto* const candidate = m_runtimeController->CurrentExecutionRuntime();
        const bool exactCandidate =
            first && candidate && candidate->IsActive() &&
            first->candidateRuntime ==
                KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                    candidate->OwnerInstanceIdentity(), candidate->Generation()} &&
            first->candidateTarget.identity == presentation.preparing->identity &&
            first->candidateTarget.generation == presentation.preparing->generation &&
            presentation.preparing->lifecycle ==
                KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
            m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*first);
        if (exactCandidate)
        {
          runtime = candidate;
          presentationTarget = presentation.preparing;
          firstCandidatePresentation = true;
        }
      }
    }
  }
  if (runtime && presentationTarget)
  {
    const auto* selectedOutput = runtime->PqPresentationGraph()
                                     ? runtime->PqPresentationGraph()->ReadyOutput()
                                     : nullptr;
    const auto currentVideo = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                              : KODI::VIDEO::VideoPresentationInfo{};
    const uint64_t selectedSwapchainGeneration =
        runtime->WaylandTarget() && runtime->WaylandTarget()->Target().IsReady()
            ? runtime->WaylandTarget()->Target().Identity().swapchainGeneration
            : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        KODI::UTILS::FlightEvent::SELECT, static_cast<uint16_t>(pqReadiness), 0,
        {selectedOutput && selectedOutput->videoSourceIdentity
             ? selectedOutput->videoSourceIdentity->epoch : 0,
         selectedOutput && selectedOutput->videoSourceIdentity
             ? selectedOutput->videoSourceIdentity->sequence : 0,
         selectedOutput && selectedOutput->videoSourceIdentity
             ? selectedOutput->videoSourceIdentity->timelineGeneration : 0,
         runtime->OwnerInstanceIdentity().value, runtime->Generation(),
         presentationTarget->generation.value, presentationTarget->identity.drawable.value,
         currentVideo.valid ? currentVideo.identity.epoch : 0,
         currentVideo.valid ? currentVideo.identity.sequence : 0,
         currentVideo.valid ? currentVideo.identity.timelineGeneration : 0,
         0, selectedSwapchainGeneration});
    m_lastUnresolvedPresentationTargetGeneration = 0;
    pqReadiness = PreparePqSurfaceActivation(
        *runtime, firstCandidatePresentation ? &*m_claimedFirstPresentationAuthority : nullptr);
  }
  else if (presentation.active && !firstPresentationAlreadySubmitted)
  {
    // An ACTIVE physical target without an exact committed runtime owner is an invariant
    // violation. Fail closed for native presentation; never substitute the current execution
    // runtime or a merely staged successor.
    if (m_lastUnresolvedPresentationTargetGeneration != presentation.active->generation.value)
    {
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN presentation owner unresolved for ACTIVE target generation={} "
                "drawable={}; deferring surface presentation",
                presentation.active->generation.value,
                presentation.active->identity.drawable.value);
      m_lastUnresolvedPresentationTargetGeneration = presentation.active->generation.value;
    }
  }
  else if (const auto transition = m_pqSurfaceActivation.Transition())
  {
    if (m_pqSurfaceActivation.Phase() == VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED)
    {
      static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*transition));
      FailPqSurfaceActivation(transition->target.surface, "ACTIVE_RUNTIME_DISAPPEARED_AFTER_MARSHAL");
      pqReadiness = PqFrameReadiness::FAILED_CLOSED;
    }
    else if (m_pqSurfaceActivation.Phase() == VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED)
    {
      CancelPqSurfaceActivationBeforeMarshal();
      if (m_pqSurfaceActivation.Phase() == VulkanPqSurfaceActivationPhase::POISONED)
        pqReadiness = PqFrameReadiness::FAILED_CLOSED;
    }
  }

  uint64_t presentationFeedbackId{};
  const bool pqSelected = pqReadiness != PqFrameReadiness::NOT_PQ;
  if (!runtime)
  {
    // Keep frame-callback pacing, but do not attach presentation feedback or submit without the
    // exact runtime that backs the active physical target.
    static_cast<void>(PrepareRuntimeFramePresentation(false, true));
  }
  else if (!pqSelected)
  {
    presentationFeedbackId = PrepareRuntimeFramePresentation(true, true);
  }
  else
  {
    // Pacing is still driven by the Wayland frame callback, but presentation feedback is
    // created only after the exact activation identity has been revalidated below.
    static_cast<void>(PrepareRuntimeFramePresentation(false, true));
    if (runtime)
      pqReadiness = PreparePqSurfaceActivation(
          *runtime, firstCandidatePresentation ? &*m_claimedFirstPresentationAuthority : nullptr);
    if (pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY ||
        pqReadiness == PqFrameReadiness::STEADY_STATE)
      presentationFeedbackId = PrepareRuntimeFramePresentation(true, false);
  }

  VulkanRuntimeBundle::VulkanNativePresentationDisposition disposition =
      presentation.active && !runtime
          ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT
          : VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE;
  if (firstCandidatePresentation && presentationFeedbackId == 0)
  {
    // A first candidate present is not submitted unless the exact Wayland feedback object exists
    // before the native attempt, so the asynchronous result cannot be orphaned.
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }
  else if (runtime && presentationTarget)
  {
    if (pqReadiness == PqFrameReadiness::NOT_PQ ||
        pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY ||
        pqReadiness == PqFrameReadiness::STEADY_STATE)
    {
      bool firstFeedbackAssociated{};
      std::optional<KODI::VIDEO::VideoPresentationPermit> videoPermit;
      if (firstCandidatePresentation && presentationFeedbackId != 0 &&
          m_claimedFirstPresentationAuthority)
      {
        // Bind the exact Wayland feedback object to the sealed first-presentation authority
        // before entering the native present path. The Wayland callback runs on a separate
        // event thread and may arrive as soon as the surface commit is processed.
        firstFeedbackAssociated = AssociateRuntimePresentationFeedback(
            presentationFeedbackId,
            m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity);
        if (firstFeedbackAssociated)
        {
          CLog::Log(LOGINFO,
                    "VULKAN-GUI-PROGRESS phase=FEEDBACK_BOUND feedbackId={} "
                    "feedbackProvenance={} candidateRuntime={} presentationGeneration={} "
                    "drawableGeneration={} next=WAYLAND_PRESENTATION_RESULT",
                    presentationFeedbackId,
                    m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity,
                    m_claimedFirstPresentationAuthority->candidateRuntime.runtimeGeneration,
                    m_claimedFirstPresentationAuthority->candidateTarget.generation.value,
                    m_claimedFirstPresentationAuthority->candidateTarget.identity.drawable.value);
        }
        KODI_VULKAN_DIAGNOSTIC_LOG(
            firstFeedbackAssociated ? LOGINFO : LOGERROR,
            "VULKAN-NATIVE-PRESENT phase=FEEDBACK_ASSOCIATION presentationFeedbackId={} "
            "authority={} ordering=BEFORE_NATIVE_PRESENT result={}",
            presentationFeedbackId,
            m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity,
            firstFeedbackAssociated ? "ASSOCIATED" : "NOT_FOUND");
      }

      if (!(firstCandidatePresentation && !firstFeedbackAssociated))
      {
        const auto* const selectedOutput = runtime->PqPresentationGraph()
                                               ? runtime->PqPresentationGraph()->ReadyOutput()
                                               : nullptr;
        if (selectedOutput)
        {
          const auto& handle = selectedOutput->view.handle;
          selectedPqOutput.available = true;
          selectedPqOutput.facts = {
              selectedOutput->videoSourceIdentity ? selectedOutput->videoSourceIdentity->epoch : 0,
              selectedOutput->videoSourceIdentity ? selectedOutput->videoSourceIdentity->sequence : 0,
              selectedOutput->videoSourceIdentity
                  ? selectedOutput->videoSourceIdentity->timelineGeneration : 0,
              handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
              selectedOutput->candidate.value, selectedOutput->runtimeGeneration,
              selectedOutput->executionContext.contextGeneration,
              selectedOutput->completion.timelineValue, presentationFeedbackId};
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::OUTPUT_SLOT,
              KODI::UTILS::FlightEvent::SELECT, 1, 208, selectedPqOutput.facts);
          if (selectedOutput->videoSourceIdentity && selectedOutput->workTicket &&
              m_renderManager && presentationFeedbackId != 0)
          {
            const auto& outputHandle = selectedOutput->view.handle;
            const KODI::VIDEO::VideoPresentationOutputIdentity outputIdentity{
                selectedOutput->workTicket->identity, *selectedOutput->videoSourceIdentity,
                selectedOutput->publicationGeneration, outputHandle.poolGeneration,
                static_cast<uint64_t>(outputHandle.slot), outputHandle.slotGeneration,
                outputHandle.targetGeneration, outputHandle.imageGeneration,
                outputHandle.executionContext.contextGeneration,
                selectedOutput->candidate.value, selectedOutput->runtimeGeneration};
            videoPermit = m_renderManager->ReserveVideoPresentationPermit(
                *selectedOutput->workTicket, outputIdentity, presentationFeedbackId);
          }
        }
        CLog::Log(LOGINFO,
                  "PRESENT_RENDER state=SUBMIT_ATTEMPT mode={} runtimeOwner={} runtimeGeneration={} "
                  "ptaGeneration={} surface={} drawable={} swapchainGeneration={} "
                  "outputAvailable={} outputFrame={}:{}:{} outputTargetGeneration={} "
                  "feedbackId={} feedbackAuthority={}",
                  firstCandidatePresentation ? "FIRST_PRESENTATION" : "STEADY_STATE",
                  runtime->OwnerInstanceIdentity().value, runtime->Generation(),
                  presentationTarget->generation.value,
                  presentationTarget->identity.surface.generation,
                  presentationTarget->identity.drawable.value,
                  runtime->WaylandTarget() && runtime->WaylandTarget()->Target().IsReady()
                      ? runtime->WaylandTarget()->Target().Identity().swapchainGeneration
                      : 0,
                  selectedOutput != nullptr,
                  selectedOutput && selectedOutput->videoSourceIdentity
                      ? selectedOutput->videoSourceIdentity->epoch : 0,
                  selectedOutput && selectedOutput->videoSourceIdentity
                      ? selectedOutput->videoSourceIdentity->sequence : 0,
                  selectedOutput && selectedOutput->videoSourceIdentity
                      ? selectedOutput->videoSourceIdentity->timelineGeneration : 0,
                  selectedOutput ? selectedOutput->view.handle.targetGeneration : 0,
                  presentationFeedbackId,
                  firstCandidatePresentation ? "EXACT_FPA" : "NONE");
      }
      disposition = firstCandidatePresentation && !firstFeedbackAssociated
                        ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                              DEFER_SURFACE_COMMIT
                        : runtime->PresentCompletedOutputForPresentationTarget(
                              presentationTarget->generation, presentationTarget->identity,
                              presentationFeedbackId, videoPermit,
                              {this, &CWinSystemWaylandVulkan::BeginVideoPresentationIssue,
                               &CWinSystemWaylandVulkan::FinishVideoPresentationIssue})
                              .presentation;
      if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED &&
          videoPermit && m_renderManager)
        static_cast<void>(m_renderManager->CancelVideoPresentationPermit(*videoPermit));
      const bool firstAttemptOutcomeUncertain =
          firstCandidatePresentation && videoPermit && m_renderManager &&
          m_renderManager->GetVideoPresentationPermitState(*videoPermit) ==
              KODI::VIDEO::VideoPresentationPermitState::UNCERTAIN_SUBMISSION;
      if (firstCandidatePresentation && firstFeedbackAssociated &&
          disposition != VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
          !firstAttemptOutcomeUncertain)
      {
        // A terminal protocol result already observed by the event thread remains authoritative;
        // otherwise remove the pre-binding so a later unrelated surface commit cannot inherit it.
        const bool cancelled = CancelRuntimePresentationFeedback(
            presentationFeedbackId,
            m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity);
        KODI_VULKAN_DIAGNOSTIC_LOG(
            cancelled ? LOGINFO : LOGWARNING,
            "VULKAN-NATIVE-PRESENT phase=FEEDBACK_ASSOCIATION_CANCELLATION "
            "presentationFeedbackId={} result={}",
            presentationFeedbackId, cancelled ? "CANCELLED" : "TERMINAL_OR_MISSING");
      }
      if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
          presentationFeedbackId != 0 && !firstCandidatePresentation)
      {
        const bool associated = AssociateNativePresentationFeedback(presentationFeedbackId);
        KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                  "VULKAN-NATIVE-PRESENT phase=FEEDBACK_ASSOCIATION "
                  "presentationFeedbackId={} authority={} result={}",
                  presentationFeedbackId, uint64_t{0}, associated ? "ASSOCIATED" : "NOT_FOUND");
      }

      bool firstAttemptRecorded = !firstCandidatePresentation;
      if (firstCandidatePresentation &&
          disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
      {
        firstAttemptRecorded = m_runtimeController && m_claimedFirstPresentationAuthority &&
            m_runtimeController->MarkFirstPresentationSubmitted(
                presentationFeedbackId,
                m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity);
        if (!firstAttemptRecorded)
        {
          CLog::Log(LOGFATAL,
                    "VULKAN-NATIVE-PRESENT submitted candidate attempt without current exact "
                    "first-presentation authority");
          if (m_runtimeController)
            m_runtimeController->RequestShutdown();
        }
      }
      else if (firstAttemptOutcomeUncertain)
      {
        firstAttemptRecorded = m_runtimeController && m_claimedFirstPresentationAuthority &&
            m_runtimeController->MarkFirstPresentationSubmissionUncertain(
                presentationFeedbackId,
                m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity);
        if (!firstAttemptRecorded)
        {
          CLog::Log(LOGFATAL,
                    "VULKAN-NATIVE-PRESENT uncertain candidate attempt lacks exact feedback "
                    "authority");
          if (m_runtimeController)
            m_runtimeController->RequestShutdown();
        }
      }

      if (pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY)
      {
        const auto transition = m_pqSurfaceActivation.Transition();
        if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
        {
          if (transition && m_pqSurfaceActivation.MarkFirstPresentationSubmitted(*transition))
          {
            static_cast<void>(ClearRuntimeCandidatePqAttachmentAuthority(transition->description));
            m_pqSurfaceActivationOwner.reset();
            if (!firstAttemptRecorded)
              CLog::Log(LOGFATAL,
                        "VULKAN-NATIVE-PRESENT first PQ submission lacks exact attempt authority");
            KODI_VULKAN_DIAGNOSTIC_LOG(
                LOGINFO,
                "VULKAN-PQ-ACTIVATION phase=FIRST_PRESENT_SUBMITTED candidate={} runtimeGeneration={} "
                "surface={} drawable={} presentationGeneration={} swapchainGeneration={}",
                transition->description.runtimeCandidate.value,
                transition->description.runtimeGeneration, transition->target.surface.generation,
                transition->target.drawable.value, transition->target.presentationGeneration,
                transition->target.swapchainGeneration);
          }
          else
          {
            FailPqSurfaceActivation(
                transition ? transition->target.surface :
                             GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{}),
                "FIRST_PQ_PRESENT_SUBMITTED_WITH_UNRECONCILED_ACTIVATION");
            disposition =
                VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
          }
        }
        else if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED)
        {
          if (transition)
            static_cast<void>(m_pqSurfaceActivation.PoisonAfterMarshal(*transition));
          FailPqSurfaceActivation(
              transition ? transition->target.surface :
                           GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{}),
              "FIRST_PQ_PRESENT_FAILED_AFTER_DESCRIPTION_MARSHAL");
          disposition =
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
        }
        else if (disposition !=
                 VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
        {
          // Acquire-not-ready and other nonterminal no-submit outcomes retain the exact barrier.
          disposition =
              VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
        }
      }
      else if (pqReadiness == PqFrameReadiness::FAILED_CLOSED ||
               (pqReadiness == PqFrameReadiness::WAITING &&
                m_pqSurfaceActivation.ShouldDeferSurfaceCommit(
                    GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{}))))
      {
        disposition =
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
      }
    }
    else if (pqReadiness == PqFrameReadiness::FAILED_CLOSED ||
             m_pqSurfaceActivation.ShouldDeferSurfaceCommit(
                 GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{})))
      disposition =
          VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }
  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE &&
      m_pqSurfaceActivation.ShouldDeferSurfaceCommit(
          GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{})))
  {
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }

  const auto videoPresentation = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                                 : KODI::VIDEO::VideoPresentationInfo{};
  const auto* const pqPresentation = runtime ? runtime->PqPresentationGraph() : nullptr;
  const auto* const selectedTarget = presentationTarget ? &*presentationTarget : nullptr;
  const bool exactExecution = runtime && m_runtimeController &&
                              m_runtimeController->CurrentExecutionRuntime() == runtime;
  const auto target = selectedTarget ? selectedTarget->identity
                                     : KODI::VIDEO::PresentationTargetIdentity{};
  const uint64_t targetGeneration = selectedTarget ? selectedTarget->generation.value : 0;
  const uint64_t swapchainGeneration =
      runtime && runtime->WaylandTarget() && runtime->WaylandTarget()->Target().IsReady()
          ? runtime->WaylandTarget()->Target().Identity().swapchainGeneration
          : 0;
  const bool hasPendingFpa = m_runtimeController &&
                             m_runtimeController->PendingFirstPresentationAuthority().has_value();
  const char* presenterReason =
      !runtime ? "EXACT_RUNTIME_NOT_RESOLVED" :
      !selectedTarget ? "PRESENTATION_TARGET_NOT_SELECTED" :
      !exactExecution && firstCandidatePresentation ? "CANDIDATE_NOT_EXECUTION_CURRENT" :
      pqReadiness == PqFrameReadiness::WAITING ? "PQ_READINESS_WAITING" :
      pqReadiness == PqFrameReadiness::FAILED_CLOSED ? "PQ_READINESS_FAILED_CLOSED" :
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED
          ? "NATIVE_SUBMISSION_ACCEPTED" :
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED
          ? "NATIVE_SUBMISSION_FAILED" :
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT
          ? "SURFACE_COMMIT_DEFERRED" :
      !rendered ? "GUI_RENDER_NOT_REPORTED" : "NO_PRESENTATION_SUBMISSION";
  std::string presenterKey = std::to_string(videoPresentation.valid) + ":" +
      std::to_string(videoPresentation.identity.epoch) + ":" +
      std::to_string(videoPresentation.identity.sequence) + ":" +
      std::to_string(videoPresentation.identity.timelineGeneration) + ":" +
      videoPresentation.handle.ToString() + ":" +
      std::to_string(runtime ? runtime->OwnerInstanceIdentity().value : 0) + ":" +
      std::to_string(runtime ? runtime->Generation() : 0) + ":" +
      std::to_string(targetGeneration) + ":" + std::to_string(target.drawable.value) + ":" +
      std::to_string(swapchainGeneration) + ":" + std::to_string(static_cast<int>(pqReadiness)) + ":" +
      std::to_string(static_cast<int>(disposition)) + ":" +
      std::to_string(selectedPqOutput.facts[6]) + ":" +
      std::to_string(selectedPqOutput.facts[1]);
  if (presenterKey != m_lastPresentRenderDiagnostic)
  {
    const bool activePhysicalTarget = presentation.active && selectedTarget &&
        presentation.active->identity == selectedTarget->identity &&
        presentation.active->generation == selectedTarget->generation;
    CLog::Log(LOGINFO,
              "PRESENT_RENDER state=DECISION rendered={} videoLayer={} frame={}:{}:{} handle={} "
              "considered={} selectedMode={} runtimeOwner={} runtimeGeneration={} "
              "executionExact={} activePhysicalTarget={} ptaActive={} ptaPreparing={} "
              "surface={} drawable={} targetGeneration={} swapchainGeneration={} "
              "videoGraph={} guiGraph={} outputAvailable={} outputFrame={}:{}:{} "
              "outputTargetGeneration={} pqPresentationPending={} FPA={} feedbackId={} "
              "feedbackAuthority={} result={} firstReason={}",
              rendered, videoLayer, videoPresentation.identity.epoch,
              videoPresentation.identity.sequence, videoPresentation.identity.timelineGeneration,
              videoPresentation.handle.ToString(), runtime != nullptr,
              firstCandidatePresentation ? "FIRST_PRESENTATION" : "STEADY_STATE",
              runtime ? runtime->OwnerInstanceIdentity().value : 0,
              runtime ? runtime->Generation() : 0, exactExecution, activePhysicalTarget,
              presentation.active ? presentation.active->generation.value : 0,
              presentation.preparing ? presentation.preparing->generation.value : 0,
              target.surface.generation, target.drawable.value, targetGeneration,
              swapchainGeneration, runtime && runtime->VideoGraphForExecution(),
              runtime && runtime->GuiGraph(), selectedPqOutput.available,
              selectedPqOutput.facts[0], selectedPqOutput.facts[1],
              selectedPqOutput.facts[2], selectedPqOutput.facts[6],
              pqPresentation && pqPresentation->IsPending(), hasPendingFpa,
              presentationFeedbackId,
              firstCandidatePresentation ? "EXACT_FPA" : "NONE",
              static_cast<int>(disposition), presenterReason);
    m_lastPresentRenderDiagnostic = std::move(presenterKey);
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_DISPOSITION status={} "
            "presentationFeedbackId={} feedbackAvailable={}",
            static_cast<int>(disposition), presentationFeedbackId,
            presentationFeedbackId != 0);

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED
          ? KODI::UTILS::FlightEvent::SUBMIT
          : disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED
                ? KODI::UTILS::FlightEvent::REJECT
                : KODI::UTILS::FlightEvent::DEFER,
      static_cast<uint16_t>(disposition), runtime && runtime->PqPresentationGraph() ? 110 : 111,
      {selectedPqOutput.facts[0], selectedPqOutput.facts[1], selectedPqOutput.facts[2],
       runtime ? runtime->OwnerInstanceIdentity().value : 0,
       runtime ? runtime->Generation() : 0, targetGeneration, target.drawable.value,
       videoPresentation.valid ? videoPresentation.identity.epoch : 0,
       videoPresentation.valid ? videoPresentation.identity.sequence : 0,
       videoPresentation.valid ? videoPresentation.identity.timelineGeneration : 0,
       presentationFeedbackId, static_cast<uint64_t>(pqReadiness)});

  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE)
  {
    if (m_commitMainSurfaceForTesting)
      m_commitMainSurfaceForTesting();
    else
    {
      GetMainSurface().commit();
      GetConnection()->GetDisplay().flush();
    }
  }

  // CRenderSystemVulkan::PresentRender only forwards the legacy callback now;
  // NORMAL native progression is owned by this Wayland pacing boundary.
  CRenderSystemVulkan::PresentRender(rendered, videoLayer);
  FinishFramePresentation();
}

void CWinSystemWaylandVulkan::PublishCurrentVideoFrame() noexcept
{
  if (!m_runtimeController || !m_renderManager)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_ATTEMPT available=0 reason={} "
              "presentationAvailable=0",
              !m_runtimeController ? "RUNTIME_CONTROLLER_UNAVAILABLE"
                                   : "RENDER_MANAGER_UNAVAILABLE");
    return;
  }

  auto* runtime = m_runtimeController->CurrentExecutionRuntime();
  if (!runtime || !runtime->IsActive() || !runtime->HasNativeGraph())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                               "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_ATTEMPT available=0 reason={} "
                               "presentationAvailable=0",
                               !runtime               ? "RUNTIME_UNAVAILABLE"
                               : !runtime->IsActive() ? "RUNTIME_INACTIVE"
                                                      : "NATIVE_GRAPH_UNAVAILABLE");
    return;
  }

  std::optional<KODI::VIDEO::VideoPresentationOutputDisposition> outputDisposition;
  if (m_renderManager && runtime->PqPresentationGraph())
  {
    const auto* const readyOutput = runtime->PqPresentationGraph()->ReadyOutput();
    const auto outputIdentity = readyOutput ? MakeVideoOutputIdentity(*readyOutput) : std::nullopt;
    if (readyOutput && readyOutput->workTicket && outputIdentity)
      outputDisposition = m_renderManager->GetVideoPresentationOutputDisposition(
          *readyOutput->workTicket, *outputIdentity);
  }
  runtime->SetVideoPresentationOutputDisposition(std::move(outputDisposition));

  const bool videoExpected = m_renderManager->IsConfigured();
  if (!videoExpected)
  {
    m_lastVideoGeometryDiagnosticKey.reset();
    m_lastVideoGeometryConsumeDiagnosticKey.reset();
    m_lastVideoGeometryRejectReason = -1;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-FRAME-BRIDGE EXPECTATION old=unknown new=0 "
                                        "reason=RENDERER_NOT_CONFIGURED");
    static_cast<void>(runtime->SetPresentedVideoFrame(false, std::nullopt));
    if (auto* staged = m_runtimeController->StagedExecutionRuntime();
        staged && staged != runtime && staged->HasNativeGraph())
      static_cast<void>(staged->SetPresentedVideoFrame(false, std::nullopt));
    return;
  }

  std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame;
  auto presentation = m_renderManager->GetVideoPresentationInfo();
  const auto previousRuntimeSource = runtime->PresentedVideoSourceIdentity();
  bool retainedNearDueSelected{};
  // A completed source-bearing T may outlive the scheduler-current role of its
  // frame. Prefer that exact retained near-due source before allowing a newer
  // frame to occupy the single PQ publication, but only while the normal
  // coordinator and output graph are idle and have genuine capacity.
  if (runtime->FrameCoordinator() && runtime->PqOutputGraph() && runtime->VideoGraph() &&
      runtime->PqOutputGraph()->CanAcceptComposition() &&
      !runtime->PqOutputGraph()->Publication().Current() &&
      runtime->FrameCoordinator()->State() ==
          KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      (!runtime->PqPresentationGraph() ||
       (!runtime->PqPresentationGraph()->ActivePermit() &&
        !runtime->PqPresentationGraph()->ReadyOutput() &&
        !runtime->PqPresentationGraph()->IsPending())))
  {
    const auto retained = m_renderManager->GetRetainedVideoPresentationInfo();
    const auto* const exactTarget = retained && retained->workTicket
                                        ? runtime->VideoGraph()->Producer().Publication().FindExact(
                                              retained->identity)
                                        : nullptr;
    if (retained && retained->workTicket &&
        retained->presentationEligibility ==
            KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE &&
        retained->presentationEligibilityReason ==
            KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE &&
      exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->workTicket == retained->workTicket &&
        exactTarget->executionContext == runtime->VideoGraph()->ExecutionContext())
    {
      retainedNearDueSelected = true;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VIDEO-GEOMETRY-RETAINED-WORK selected=1 reason=EXACT_COMPLETED_T_AND_RM_ELIGIBLE "
          "frame={}:{}:{} ticket={} current={}:{}:{} runtimeOwner={} runtimeGeneration={}",
          retained->identity.epoch, retained->identity.sequence,
          retained->identity.timelineGeneration, retained->workTicket->identity.value,
          presentation.identity.epoch, presentation.identity.sequence,
          presentation.identity.timelineGeneration, runtime->OwnerInstanceIdentity().value,
          runtime->Generation());
      presentation = *retained;
    }
  }
  const auto logGeometryResolutionRejection = [&](const char* reason,
                                                  VulkanRuntimeBundle& owner)
  {
    const auto key = std::string(reason) + ":" +
                     std::to_string(presentation.identity.epoch) + ":" +
                     std::to_string(presentation.identity.sequence) + ":" +
                     std::to_string(presentation.identity.timelineGeneration) + ":" +
                     std::to_string(owner.OwnerInstanceIdentity().value) + ":" +
                     std::to_string(owner.Generation());
    if (key == m_lastVideoGeometryResolutionDiagnostic)
      return;
    CLog::Log(LOGINFO,
              "VIDEO-GEOMETRY-RESOLUTION result=REJECTED reason={} frame={}:{}:{} "
              "handle={} runtimeOwner={} runtimeGeneration={} rendererExecutionGeneration={} "
              "publicationPresent={} publicationValid={} publicationFrameMatches={} "
              "compositionGraph={} videoGraph={} completedTargetPresent={} "
              "completedTargetValid={} targetIdentityValid={} targetGeneration={} outputExtent={}:{}",
              reason, presentation.identity.epoch, presentation.identity.sequence,
              presentation.identity.timelineGeneration, presentation.handle.ToString(),
              owner.OwnerInstanceIdentity().value, owner.Generation(),
              presentation.rendererCapabilities.rendererExecutionGeneration,
              presentation.geometryPublication.has_value(),
              presentation.geometryPublication &&
                  presentation.geometryPublication->IsStructurallyValid(),
              presentation.geometryPublication &&
                  presentation.geometryPublication->frame == presentation.identity,
              owner.CompositionGraph() != nullptr, owner.VideoGraph() != nullptr,
              owner.VideoGraph() && owner.VideoGraph()->Producer().Publication().FindExact(
                                       presentation.identity),
              owner.VideoGraph() && owner.VideoGraph()->Producer().Publication().FindExact(
                                        presentation.identity) &&
                  owner.VideoGraph()->Producer().Publication().FindExact(
                      presentation.identity)->IsStructurallyValid(),
              owner.OutputPresentationTargetIdentity().IsValid(),
              owner.OutputPresentationTargetGeneration(),
              owner.CompositionGraph() ? owner.CompositionGraph()->Targets().Extent().width : 0,
              owner.CompositionGraph() ? owner.CompositionGraph()->Targets().Extent().height : 0);
    m_lastVideoGeometryResolutionDiagnostic = key;
  };
  const auto resolveForRuntime = [&](const KODI::VIDEO::VideoPresentationInfo& sourcePresentation,
                                     VulkanRuntimeBundle& owner)
      -> std::optional<VulkanRuntimeFrameInput::VideoFrame> {
    if (!sourcePresentation.IsValid() ||
        (!sourcePresentation.current &&
         (!sourcePresentation.workTicket ||
          sourcePresentation.presentationEligibility !=
              KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE ||
          sourcePresentation.presentationEligibilityReason !=
              KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE)))
    {
      logGeometryResolutionRejection(sourcePresentation.current ? "PRESENTATION_INVALID"
                                                                : "RETAINED_WORK_NOT_ELIGIBLE",
                                     owner);
      return std::nullopt;
    }
    if (!sourcePresentation.geometryPublication)
    {
      logGeometryResolutionRejection("GEOMETRY_PUBLICATION_ABSENT", owner);
      return std::nullopt;
    }
    if (!sourcePresentation.geometryPublication->IsStructurallyValid())
    {
      logGeometryResolutionRejection("GEOMETRY_PUBLICATION_INVALID", owner);
      return std::nullopt;
    }
    if (sourcePresentation.geometryPublication->frame != sourcePresentation.identity)
    {
      logGeometryResolutionRejection("PUBLICATION_FRAME_IDENTITY_MISMATCH", owner);
      return std::nullopt;
    }
    if (sourcePresentation.rendererCapabilities.rendererExecutionGeneration == 0)
    {
      logGeometryResolutionRejection("RENDERER_EXECUTION_GENERATION_ABSENT", owner);
      return std::nullopt;
    }

    const auto* ownerComposition = owner.CompositionGraph();
    auto* ownerVideo = owner.VideoGraph();
    const auto& targetIdentity = owner.OutputPresentationTargetIdentity();
    const auto targetGeneration = owner.OutputPresentationTargetGeneration();
    const auto* completedVideo = ownerVideo
                                     ? ownerVideo->Producer().Publication().FindExact(
                                           sourcePresentation.identity)
                                     : nullptr;
    if (!ownerComposition)
    {
      logGeometryResolutionRejection("COMPOSITION_GRAPH_ABSENT", owner);
      return std::nullopt;
    }
    if (!completedVideo)
    {
      logGeometryResolutionRejection("EXACT_COMPLETED_VIDEO_TARGET_ABSENT", owner);
      return std::nullopt;
    }
    if (!completedVideo->IsStructurallyValid())
    {
      logGeometryResolutionRejection("EXACT_COMPLETED_VIDEO_TARGET_INVALID", owner);
      return std::nullopt;
    }
    if (!targetIdentity.IsValid())
    {
      logGeometryResolutionRejection("RUNTIME_TARGET_IDENTITY_INVALID", owner);
      return std::nullopt;
    }
    if (targetGeneration == 0)
    {
      logGeometryResolutionRejection("RUNTIME_TARGET_GENERATION_ABSENT", owner);
      return std::nullopt;
    }

    const auto outputExtent = ownerComposition->Targets().Extent();
    if (sourcePresentation.workTicket &&
        !m_renderManager->ValidateVideoPresentationWorkTicket(*sourcePresentation.workTicket))
    {
      logGeometryResolutionRejection("RENDER_MANAGER_WORK_TICKET_REVOKED", owner);
      return std::nullopt;
    }
    const KODI::VIDEO::PixelExtent processedExtent{completedVideo->extent.width,
                                                   completedVideo->extent.height};
    const KODI::VIDEO::CompositionResourceGeometry resource{
        {completedVideo->targetGeneration, completedVideo->imageGeneration}, processedExtent};
    auto resolved = ResolveVulkanRuntimeVideoFrame(
        *sourcePresentation.geometryPublication,
        sourcePresentation.rendererCapabilities.rendererExecutionGeneration, owner.Generation(),
        targetIdentity, {targetGeneration}, {outputExtent.width, outputExtent.height}, resource,
        sourcePresentation.workTicket);
    if (!resolved)
      logGeometryResolutionRejection("CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED", owner);
    else
    {
      const auto key = "ACCEPTED:" + std::to_string(resolved->source.epoch) + ":" +
                       std::to_string(resolved->source.sequence) + ":" +
                       std::to_string(resolved->source.timelineGeneration) + ":" +
                       std::to_string(owner.OwnerInstanceIdentity().value) + ":" +
                       std::to_string(owner.Generation()) + ":" +
                       std::to_string(resolved->geometry->targetGeneration.value);
      if (key != m_lastVideoGeometryResolutionDiagnostic)
      {
        CLog::Log(LOGINFO,
                  "VIDEO-GEOMETRY-RESOLUTION result=ACCEPTED frame={}:{}:{} "
                  "runtimeOwner={} runtimeGeneration={} resourceTargetGeneration={} "
                  "resourceImageGeneration={} presentationTargetGeneration={} surface={} drawable={}",
                  resolved->source.epoch, resolved->source.sequence,
                  resolved->source.timelineGeneration, owner.OwnerInstanceIdentity().value,
                  owner.Generation(), resolved->geometry->compositionResourceIdentity.targetGeneration,
                  resolved->geometry->compositionResourceIdentity.imageGeneration,
                  resolved->geometry->targetGeneration.value,
                  resolved->geometry->targetIdentity.surface.generation,
                  resolved->geometry->targetIdentity.drawable.value);
        m_lastVideoGeometryResolutionDiagnostic = key;
      }
    }
    return resolved;
  };

  const auto currentFrame = resolveForRuntime(presentation, *runtime);
  std::optional<VulkanCompositionVideoPlacement> placement;
  std::optional<KODI::VIDEO::ResolvedPresentationGeometry> resolvedGeometry;
  if (currentFrame)
  {
    placement = currentFrame->placement;
    resolvedGeometry = currentFrame->geometry;
  }

  if (resolvedGeometry && presentation.geometryPublication)
  {
    const auto& source = presentation.geometryPublication->source;
    const auto& layout = source.layout;
    const auto& semantic = presentation.geometryPublication->semantic;
    const VideoGeometryDiagnosticKey key{runtime->OwnerInstanceIdentity().value,
                                         runtime->Generation(),
                                         resolvedGeometry->compositionResourceIdentity.targetGeneration,
                                         resolvedGeometry->compositionResourceIdentity.imageGeneration,
                                         semantic.identity.value,
                                         resolvedGeometry->targetIdentity.surface.generation,
                                         resolvedGeometry->targetIdentity.drawable.value,
                                         resolvedGeometry->targetGeneration.value,
                                         resolvedGeometry->targetExtent.width,
                                         resolvedGeometry->targetExtent.height,
                                         static_cast<uint8_t>(semantic.rotation),
                                         static_cast<uint8_t>(semantic.warp),
                                         layout.decodedWidth,
                                         layout.decodedHeight,
                                         layout.visibleWidth,
                                         layout.visibleHeight,
                                         layout.cropLeft,
                                         layout.cropTop,
                                         layout.cropRight,
                                         layout.cropBottom,
                                         source.sampleAspectRatio.numerator,
                                         source.sampleAspectRatio.denominator,
                                         source.orientationDegrees};
    if (!m_lastVideoGeometryDiagnosticKey || *m_lastVideoGeometryDiagnosticKey != key)
    {
      CLog::Log(LOGINFO,
                "VIDEO-GEOMETRY-SOURCE frame={}:{}:{} decoded={}x{} visible={}x{} "
                "coded={}x{} crop={},{},{},{} sar={}/{} orientation={} origin={}",
                presentation.identity.epoch, presentation.identity.sequence,
                presentation.identity.timelineGeneration, layout.decodedWidth, layout.decodedHeight,
                layout.visibleWidth, layout.visibleHeight, layout.codedWidth, layout.codedHeight,
                layout.cropLeft, layout.cropTop, layout.cropRight, layout.cropBottom,
                source.sampleAspectRatio.numerator, source.sampleAspectRatio.denominator,
                source.orientationDegrees, static_cast<int>(source.orientationOrigin));
      CLog::Log(LOGINFO,
                "VIDEO-GEOMETRY-SEMANTIC identity={} source=({},{},{},{}) "
                "destination=({},{},{},{}) view=({},{},{},{}) rotation={} warp={}",
                semantic.identity.value, semantic.source.x1, semantic.source.y1, semantic.source.x2,
                semantic.source.y2, semantic.destination.x1, semantic.destination.y1,
                semantic.destination.x2, semantic.destination.y2, semantic.view.x1,
                semantic.view.y1, semantic.view.x2, semantic.view.y2,
                static_cast<int>(semantic.rotation), static_cast<int>(semantic.warp));
      CLog::Log(LOGINFO,
                "VIDEO-GEOMETRY-TARGET surface={} drawable={} targetGeneration={} "
                "physical={}x{} logical=UNAVAILABLE platformScale=UNUSED",
                key.surfaceGeneration, key.drawableGeneration, key.targetGeneration,
                key.targetWidth, key.targetHeight);
      CLog::Log(LOGINFO,
                "VIDEO-GEOMETRY-RESOURCE runtimeOwner={} runtimeGeneration={} frame={}:{}:{} "
                "resourceTargetGeneration={} resourceImageGeneration={} expectedExtent={}x{} "
                "actualExtent={}x{} decodedSample=({},{},{},{}) compositionSample=({},{},{},{})",
                key.runtimeOwner, key.runtimeGeneration, presentation.identity.epoch,
                presentation.identity.sequence, presentation.identity.timelineGeneration,
                key.resourceTargetGeneration, key.resourceImageGeneration,
                KODI::VIDEO::ExpectedCompositionResourceExtent(source).width,
                KODI::VIDEO::ExpectedCompositionResourceExtent(source).height,
                resolvedGeometry->compositionResourceExtent.width,
                resolvedGeometry->compositionResourceExtent.height,
                resolvedGeometry->decodedSampleProvenance.x1,
                resolvedGeometry->decodedSampleProvenance.y1,
                resolvedGeometry->decodedSampleProvenance.x2,
                resolvedGeometry->decodedSampleProvenance.y2, resolvedGeometry->sample.x1,
                resolvedGeometry->sample.y1, resolvedGeometry->sample.x2,
                resolvedGeometry->sample.y2);
      CLog::Log(
          LOGINFO,
          "VIDEO-GEOMETRY-RESOLVE frame={}:{}:{} semantic={} surface={} drawable={} "
          "targetGeneration={} sample=({},{},{},{}) destination=({},{},{},{}) "
          "coverage=({},{},{},{}) visibility={} execution={}",
          resolvedGeometry->frameIdentity.epoch, resolvedGeometry->frameIdentity.sequence,
          resolvedGeometry->frameIdentity.timelineGeneration,
          resolvedGeometry->semanticIdentity.value,
          resolvedGeometry->targetIdentity.surface.generation,
          resolvedGeometry->targetIdentity.drawable.value, resolvedGeometry->targetGeneration.value,
          resolvedGeometry->sample.x1, resolvedGeometry->sample.y1, resolvedGeometry->sample.x2,
          resolvedGeometry->sample.y2, resolvedGeometry->destination.x1,
          resolvedGeometry->destination.y1, resolvedGeometry->destination.x2,
          resolvedGeometry->destination.y2, resolvedGeometry->coverage.left,
          resolvedGeometry->coverage.top, resolvedGeometry->coverage.right,
          resolvedGeometry->coverage.bottom, resolvedGeometry->visible ? "VISIBLE" : "INVISIBLE",
          placement ? (semantic.warp == KODI::VIDEO::VideoSpatialWarp::LINEAR
                           ? "SUPPORTED"
                           : "UNSUPPORTED_NONLINEAR_WARP")
                    : "REJECTED_BY_VULKAN_ADAPTER");
      m_lastVideoGeometryDiagnosticKey = key;
    }
  }

  if (!resolvedGeometry)
  {
    const int reason =
                !presentation.IsValid()                                                                 ? 0
                : !presentation.current &&
                          presentation.presentationEligibility !=
                              KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE
                    ? 0
        : !presentation.geometryPublication                                                     ? 1
        : !runtime->CompositionGraph()                                                          ? 2
        : !presentation.geometryPublication->IsStructurallyValid()                              ? 3
        : presentation.geometryPublication->frame != presentation.identity                      ? 4
        : !runtime->OutputPresentationTargetIdentity().IsValid() ||
                  runtime->OutputPresentationTargetGeneration() == 0
            ? 5
            : 6;
    if (reason != m_lastVideoGeometryRejectReason)
    {
      static constexpr const char* reasons[]{
          "PRESENTATION_NOT_CURRENT", "PUBLICATION_ABSENT", "COMPOSITION_TARGET_ABSENT",
          "PUBLICATION_INVALID", "FRAME_IDENTITY_MISMATCH", "EXECUTION_TARGET_ABSENT",
          "RESOLUTION_REJECTED"};
      CLog::Log(reason <= 2 || reason == 5 ? LOGDEBUG : LOGWARNING,
                "VIDEO-GEOMETRY-REJECT reason={} frame={}:{}:{} semantic={} targetGeneration={}",
                reasons[reason], presentation.identity.epoch, presentation.identity.sequence,
                presentation.identity.timelineGeneration,
                presentation.geometryPublication
                    ? presentation.geometryPublication->semantic.identity.value
                    : 0,
                runtime->OutputPresentationTargetGeneration());
      m_lastVideoGeometryRejectReason = reason;
    }
  }
  else
    m_lastVideoGeometryRejectReason = -1;

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_ATTEMPT presentationAvailable={} "
      "source={}:{}:{} handle={} placementValid={} layoutSource=({},{} {}x{}) "
      "layoutDestination=({},{} {}x{}) orientation={} sampling={} rendererGeneration={} "
      "runtimeGeneration={} geometry={} semanticIdentity={} targetGeneration={} "
      "rendererGenerationValid={}",
      presentation.IsCurrent(), presentation.identity.epoch, presentation.identity.sequence,
      presentation.identity.timelineGeneration, presentation.handle.ToString(),
      placement.has_value(), placement ? placement->source.x : 0.0F,
      placement ? placement->source.y : 0.0F, placement ? placement->source.width : 0.0F,
      placement ? placement->source.height : 0.0F, placement ? placement->destination.x : 0.0F,
      placement ? placement->destination.y : 0.0F, placement ? placement->destination.width : 0.0F,
      placement ? placement->destination.height : 0.0F,
      placement ? placement->orientationDegrees
                : (presentation.geometry ? presentation.geometry->orientation : UINT32_MAX),
      placement ? static_cast<int>(placement->sampling) : -1,
      presentation.rendererCapabilities.rendererExecutionGeneration, runtime->Generation(),
      resolvedGeometry.has_value(), resolvedGeometry ? resolvedGeometry->semanticIdentity.value : 0,
      resolvedGeometry ? resolvedGeometry->targetGeneration.value : 0,
      presentation.rendererCapabilities.rendererExecutionGeneration != 0);

  videoFrame = currentFrame;

  const auto selectedSource = videoFrame ? std::optional{videoFrame->source} : std::nullopt;
  if (previousRuntimeSource != selectedSource)
  {
    const auto* const selectedTarget = selectedSource && runtime->VideoGraph()
                                           ? runtime->VideoGraph()->Producer().Publication().FindExact(
                                                 *selectedSource)
                                           : nullptr;
    const KODI::RENDERING::VULKAN::VulkanCompletedPqOutput* occupied{};
    if (runtime->PqOutputGraph())
    {
      const auto& publication = runtime->PqOutputGraph()->Publication().Current();
      if (publication)
        occupied = &*publication;
    }
    const auto retainedDisposition = m_renderManager->GetRetainedVideoPresentationInfo();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VIDEO-FRAME-SOURCE-DECISION runtimeOwner={} runtimeGeneration={} reason={} "
        "old={}:{}:{} scheduler={}:{}:{} schedulerTicket={} retained={}:{}:{} "
        "retainedTicket={} retainedEligibility={} retainedReason={} selected={}:{}:{} "
        "selectedTicket={} selectedT={} selectedTGeneration={} coordinatorState={} "
        "compositionState={} pqPublication={}:{}:{} pqTicket={} pqPublicationGeneration={}",
        runtime->OwnerInstanceIdentity().value, runtime->Generation(),
        retainedNearDueSelected ? "EXACT_RETAINED_NEAR_DUE" : "SCHEDULER_CURRENT",
        previousRuntimeSource ? previousRuntimeSource->epoch : 0,
        previousRuntimeSource ? previousRuntimeSource->sequence : 0,
        previousRuntimeSource ? previousRuntimeSource->timelineGeneration : 0,
        presentation.identity.epoch, presentation.identity.sequence,
        presentation.identity.timelineGeneration,
        presentation.workTicket ? presentation.workTicket->identity.value : 0,
        retainedDisposition ? retainedDisposition->identity.epoch : 0,
        retainedDisposition ? retainedDisposition->identity.sequence : 0,
        retainedDisposition ? retainedDisposition->identity.timelineGeneration : 0,
        retainedDisposition && retainedDisposition->workTicket
            ? retainedDisposition->workTicket->identity.value
            : 0,
        retainedDisposition ? static_cast<int>(retainedDisposition->presentationEligibility) : -1,
        retainedDisposition ? static_cast<int>(retainedDisposition->presentationEligibilityReason)
                            : -1,
        selectedSource ? selectedSource->epoch : 0, selectedSource ? selectedSource->sequence : 0,
        selectedSource ? selectedSource->timelineGeneration : 0,
        videoFrame && videoFrame->workTicket ? videoFrame->workTicket->identity.value : 0,
        selectedTarget != nullptr, selectedTarget ? selectedTarget->targetGeneration : 0,
        runtime->FrameCoordinator() ? static_cast<int>(runtime->FrameCoordinator()->State()) : -1,
        runtime->CompositionGraph()
            ? static_cast<int>(runtime->CompositionGraph()->Executor().State())
            : -1,
        occupied && occupied->videoSourceIdentity ? occupied->videoSourceIdentity->epoch : 0,
        occupied && occupied->videoSourceIdentity ? occupied->videoSourceIdentity->sequence : 0,
        occupied && occupied->videoSourceIdentity
            ? occupied->videoSourceIdentity->timelineGeneration
            : 0,
        occupied && occupied->workTicket ? occupied->workTicket->identity.value : 0,
        occupied ? occupied->publicationGeneration : 0);
  }

  const bool frameAccepted = runtime->SetPresentedVideoFrame(videoExpected, std::move(videoFrame));
  if (resolvedGeometry)
  {
    const uint8_t disposition =
        !placement ? 3 : frameAccepted ? 1 : 2;
    const VideoGeometryConsumeDiagnosticKey key{
        resolvedGeometry->frameIdentity.epoch, resolvedGeometry->frameIdentity.sequence,
        resolvedGeometry->frameIdentity.timelineGeneration,
        resolvedGeometry->semanticIdentity.value,
        resolvedGeometry->targetIdentity, resolvedGeometry->targetGeneration, disposition};
    if (!m_lastVideoGeometryConsumeDiagnosticKey ||
        *m_lastVideoGeometryConsumeDiagnosticKey != key)
    {
      CLog::Log(disposition == 1 ? LOGINFO : LOGWARNING,
                "VIDEO-GEOMETRY-{} frame={}:{}:{} semantic={} surface={} drawable={} "
                "targetGeneration={} backend=VULKAN result={} reason={}",
                disposition == 1 ? "CONSUME" : "REJECT", key.frameEpoch,
                key.frameSequence, key.frameTimelineGeneration, key.semanticIdentity,
                key.target.surface.generation, key.target.drawable.value,
                key.targetGeneration.value, disposition == 1 ? "ACCEPTED" : "REJECTED",
                disposition == 2 ? "RUNTIME_FRAME_CONTRACT" :
                disposition == 3 ? "UNSUPPORTED_NONLINEAR_WARP" : "NONE");
      m_lastVideoGeometryConsumeDiagnosticKey = key;
    }
  }
  if (!frameAccepted)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
              "WAYLAND-VULKAN current video frame rejected by runtime generation contract");
  }

  if (auto* staged = m_runtimeController->StagedExecutionRuntime();
      staged && staged != runtime && staged->HasNativeGraph())
  {
    std::optional<VulkanRuntimeFrameInput::VideoFrame> stagedFrame;
    if (staged->VideoGraph())
      stagedFrame = resolveForRuntime(presentation, *staged);
    if (!staged->SetPresentedVideoFrame(true, std::move(stagedFrame)))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "WAYLAND-VULKAN staged current video frame rejected by candidate generation contract");
    }
  }
}

void CWinSystemWaylandVulkan::ProgressRuntimeStateBeforeRender() noexcept
{
  if (!m_loggedRuntimeStateProgression)
  {
    CLog::Log(LOGINFO,
              "WAYLAND_RUNTIME_STATE progression=invoked boundary=VULKAN_BEGIN_RENDER");
    m_loggedRuntimeStateProgression = true;
  }
  // Consume owner-thread inputs before the controller's single Progress() call in
  // VulkanRuntimeGenerationController::BeginRender(). In particular, a GUI output request must
  // publish its exact PTA target and recipe before generic runtime replacement is considered.
  // PRESENTED feedback is still consumed first and resolves only its sealed transaction; the
  // subsequent controller progression can then observe any newer request without retargeting
  // that physical result.
  ProcessRuntimeWaylandState();
  // wp_presentation callbacks run on CWinEventsWaylandThread. Preserve their exact feedback
  // identity in the inbox and mutate runtime/output authority only here, on the runtime owner.
  ConsumeNativePresentationFeedback();
  ConsumeRuntimeContentRequirement();
  ConsumeVideoOutputPreparationRequest();
  RefreshOutputEnvironmentOnOwnerThread();
  ConsumeRuntimeOutputRequest();
  ReconcileReadyStagedVideoCandidatePreparation();
  ProgressPendingVideoGraphDetach();
}

void CWinSystemWaylandVulkan::OnOutputPreparationReady() noexcept
{
  // The app-message dispatcher invokes this on Kodi's main/runtime-owner thread. The Wayland
  // callback only posts the message; all exact candidate reconciliation remains owner-thread work.
  ProgressRuntimeStateBeforeRender();
}

void CWinSystemWaylandVulkan::ReconcileReadyStagedVideoCandidatePreparation() noexcept
{
  using namespace KODI::VIDEO;
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return;

  const auto staged = m_runtimeController->StagedPreparationObservation();
  auto* const runtime = m_runtimeController->StagedExecutionRuntime();
  if (!staged || !runtime || !staged->intent.IsValid() ||
      staged->candidateOwner != runtime->OwnerInstanceIdentity() ||
      staged->candidateRuntimeGeneration != runtime->Generation())
    return;

  const auto& descriptionOwner = runtime->CandidateImageDescription();
  const auto* composition = runtime->CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                  : std::nullopt;
  const auto policy = runtime->OutputPolicy();
  const auto& environment = runtime->OutputEnvironment();
  if (!descriptionOwner || !compositionPreparation || !policy || !environment ||
      descriptionOwner->GetSnapshot().state != WaylandCandidateImageDescriptionState::READY)
    return;

  const auto& intent = staged->intent;
  const VideoOutputPreparationCandidateScope exactScope{
      intent.sourceIdentity,
      intent.intentGeneration,
      intent.rendererPolicyGeneration,
      intent.displayPolicyGeneration,
      intent.settingsPolicyGeneration,
      intent.presentationTargetGeneration,
      intent.presentationTargetIdentity,
      runtime->OwnerInstanceIdentity(),
      runtime->Generation(),
      {policy->authorityIdentity, policy->generation},
      environment->Identity(),
      compositionPreparation->executionContext.contextGeneration,
      descriptionOwner->GetSnapshot().preparedResourceGeneration,
      intent.desiredOutputState};
  const auto currentScope = GetVideoOutputPreparationAuthority().CandidateScope();
  const auto candidateMask =
      GetVideoOutputPreparationAuthority().CandidateStoredComponentMask(exactScope);
  constexpr uint8_t requiredPersistentFacts =
      static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
      static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
      static_cast<uint8_t>(OutputPreparationComponentMask::GUI);
  const auto componentMask =
      candidateMask ? static_cast<uint8_t>(*candidateMask) : uint8_t{0};
  if (currentScope && *currentScope == exactScope &&
      (componentMask & requiredPersistentFacts) == requiredPersistentFacts)
    return;

  // READY is delivered asynchronously. Reconcile the exact staged transaction after the
  // Wayland message pump, so candidate S/I/G does not depend on a later picture-intent refresh.
  // This only publishes candidate qualification facts; it grants neither execution authority nor
  // physical presentation/promotion authority.
  static_cast<void>(PublishVideoCandidatePreparationFacts(*runtime, intent));
}

void CWinSystemWaylandVulkan::ProgressPendingVideoGraphDetach() noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_pendingVideoGraphDetach || !m_runtimeController)
    return;

  const auto target = *m_pendingVideoGraphDetach;
  auto* const runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
      target.targetGeneration, target.targetIdentity);
  if (!runtime)
  {
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    const auto stillAuthoritative = [&](const auto& instance)
    {
      return instance && instance->generation == target.targetGeneration &&
             instance->identity == target.targetIdentity;
    };
    if (!stillAuthoritative(targets.active) && !stillAuthoritative(targets.preparing) &&
        !stillAuthoritative(targets.retiring))
      m_pendingVideoGraphDetach.reset(); // Exact target left PTA; its runtime retirement owns it.
    return;
  }

  if (!runtime->VideoGraph())
  {
    m_pendingVideoGraphDetach.reset();
    return;
  }

  // UnInit has revoked the producer and closed graph admission. Progress only this exact
  // presentation owner's native work, then retry detachment; never substitute execution-current.
  runtime->ProgressNativeVideoGraphDetach();
  if (runtime->DetachVideoGraph())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-FRAME-BRIDGE GRAPH state=DETACHED targetGeneration={} runtimeOwner={} "
        "runtimeGeneration={}",
        target.targetGeneration.value, runtime->OwnerInstanceIdentity().value,
        runtime->Generation());
    m_pendingVideoGraphDetach.reset();
  }
}

void CWinSystemWaylandVulkan::ConsumeRuntimeContentRequirement() noexcept
{
  if (!CheckRuntimeOwnerThread())
    return;

  std::unique_lock lock(m_runtimeContentRequirementMutex);
  if (!m_pendingRuntimeContentRequirement)
    return;
  const auto publication = *m_pendingRuntimeContentRequirement;
  if (!m_renderManager ||
      !m_renderManager->IsRuntimeContentRequirementPublicationCurrent(publication))
  {
    if (m_pendingRuntimeContentRequirement == publication)
      m_pendingRuntimeContentRequirement.reset();
    return;
  }

  const auto policy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  if (!policy)
    return;

  const auto update = policy->SetContentRequirement(publication.requirement);
  if (m_pendingRuntimeContentRequirement == publication)
    m_pendingRuntimeContentRequirement.reset();
  if (update.changed)
    OnRuntimeOutputRequestChanged(update.request);

  // An SDR source can participate in a PQ composite when the persistent GUI preference is HDR.
  // Its source ColorPolicy correctly remains SDR, so it will not emit the HDR-source preparation
  // request from AddVideoPicture(). Build the candidate's PQ output description from the exact
  // application request and current display environment, while retaining the exact SDR source
  // identity and policy generations from its qualified publication.
  const auto currentRequest = policy->CurrentRequest();
  if (publication.requirement == KODI::WINDOWING::RuntimeContentRequirement::SDR &&
      currentRequest && currentRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
      currentRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      m_renderManager)
  {
    const auto snapshots = GetVideoColorPolicyAuthority().GetPublished();
    if (!snapshots || !snapshots->HasValidGenerations() ||
        snapshots->display.generation != publication.displayPolicyGeneration ||
        !snapshots->display.hdrEnabled || !snapshots->display.pqBt2020 ||
        !snapshots->display.peakLuminanceNits ||
        !snapshots->outputEnvironment.IsValidForDisplay(publication.displayPolicyGeneration) ||
        !snapshots->outputEnvironment.HasAuthoritativeGuiFacts() ||
        !snapshots->outputEnvironment.range)
      return;

    KODI::VIDEO::VideoOutputColorState outputState;
    outputState.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    outputState.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
    outputState.renderTarget.mode = snapshots->renderer.renderTargetMode;
    outputState.renderTarget.minimumLuminanceNits = snapshots->display.minimumLuminanceNits;
    outputState.renderTarget.peakLuminanceNits = snapshots->display.peakLuminanceNits;
    outputState.renderTarget.luminanceSource = snapshots->display.luminanceSource;
    outputState.outputSignal.decision = KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
    if (!KODI::VIDEO::IsVideoColorOutputStateValid(outputState))
      return;
    const auto outputDescription = KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
        outputState, *snapshots->outputEnvironment.range);
    if (!outputDescription)
      return;
    const auto preparation = m_renderManager->CreateVideoOutputPreparationRequestForOutput(
        publication, *currentRequest, snapshots->outputEnvironment, outputState, *outputDescription);
    if (preparation)
      OnVideoOutputPreparationRequested(*preparation);
  }
}

void CWinSystemWaylandVulkan::ConsumeRuntimeOutputRequest() noexcept
{
  using namespace KODI::WINDOWING;
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;
  if (!CheckRuntimeOwnerThread())
    return;

  std::optional<RuntimeOutputRequest> request;
  {
    std::lock_guard lock(m_runtimeOutputRequestMutex);
    request = m_pendingRuntimeOutputRequest;
  }
  if (!request)
    return;
  const auto clearRequest = [&]() {
    std::lock_guard lock(m_runtimeOutputRequestMutex);
    if (m_pendingRuntimeOutputRequest == request)
      m_pendingRuntimeOutputRequest.reset();
  };
  if (!request->IsValid())
  {
    clearRequest();
    return;
  }
  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto currentApplicationRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
  if (!currentApplicationRequest || *currentApplicationRequest != *request)
  {
    if (currentApplicationRequest && currentApplicationRequest->generation > request->generation)
      clearRequest();
    return;
  }
  if (!m_runtimeController)
    return;

  // A new GUI-only request must not be "published" against the PREPARING target of an
  // already-invalidated candidate. The request is consumed before controller Progress() in the
  // normal BeginRender owner boundary; let that same boundary revoke the stale arm, then retain
  // this request until the candidate's exact PTA cancellation/retirement completes. A later
  // BeginRender will publish a fresh target generation and runtime owner for this request.
  const auto stagedOutput = m_runtimeController->StagedOutputRequestObservation();
  if (stagedOutput && stagedOutput->request != *request &&
      stagedOutput->armState == VulkanRuntimePresentationArmState::ARMED &&
      stagedOutput->candidateScope && stagedOutput->presentationCorrelation &&
      !IsRuntimeOutputCandidateArmCurrent(*stagedOutput->candidateScope,
                                          *stagedOutput->presentationCorrelation))
    return;

  if (request->participants == RuntimeOutputParticipants::VIDEO_GUI)
  {
    if (!m_renderManager || !m_runtimeRecipe.videoRequest)
      return;

    if (request->domain == RuntimeOutputDomain::HDR)
    {
      // The exact video preparation intent, not this application-level request, owns the PQ
      // realization contract. Consume this request only after that exact intent has replaced any
      // stale GUI_ONLY request in the desired recipe.
      const auto& intent = m_runtimeRecipe.videoOutputPreparationIntent;
      if (m_runtimeRecipe.runtimeOutputRequest == request && intent && intent->IsValid() &&
          m_runtimeRecipe.outputPolicy.encoding == OutputSurfaceEncoding::PQ &&
          m_runtimeRecipe.outputPolicy.outputPrimaries == OutputColorPrimaries::BT2020)
        clearRequest();
      return;
    }
    if (request->domain != RuntimeOutputDomain::SDR)
      return;

    const auto policy = m_outputPolicyAuthority.RequestSystemNeutral(OutputSurfaceEncoding::SDR,
                                                                     OutputColorPrimaries::BT709);
    if (!policy.Succeeded())
      return;
    auto desiredRecipe = m_runtimeRecipe;
    desiredRecipe.runtimeOutputRequest = *request;
    desiredRecipe.outputPolicy = policy.snapshot;
    desiredRecipe.outputTransitionCorrelation.reset();
    if (desiredRecipe.videoOutputPreparationIntent)
    {
      const auto& intent = *desiredRecipe.videoOutputPreparationIntent;
      if (intent.IsValid())
        m_abandonedVideoPreparationTarget = AbandonedVideoPreparationTarget{
            intent.presentationTargetGeneration, intent.presentationTargetIdentity};
      if (m_abandonedVideoPreparationTarget &&
          !m_runtimeController->CanCancelPreparingPresentationTarget(
              m_abandonedVideoPreparationTarget->generation,
              m_abandonedVideoPreparationTarget->identity))
        return;
      desiredRecipe.videoOutputPreparationIntent.reset();
    }
    const bool published = m_runtimeController->SetRecipe(desiredRecipe);
    m_runtimeRecipe = std::move(desiredRecipe);
    m_runtimeRecipeUpdatePending = !published;
    if (published)
    {
      if (CompleteAbandonedVideoPreparationCancellation())
        clearRequest();
      else
        m_runtimeRecipeUpdatePending = true;
    }
    return;
  }
  if (request->participants != RuntimeOutputParticipants::GUI_ONLY)
    return;

  const auto desiredEncoding = request->domain == RuntimeOutputDomain::HDR
                                   ? OutputSurfaceEncoding::PQ
                                   : OutputSurfaceEncoding::SDR;
  const auto desiredPrimaries = request->domain == RuntimeOutputDomain::HDR
                                    ? OutputColorPrimaries::BT2020
                                    : OutputColorPrimaries::BT709;
  const auto desiredTransfer = request->domain == RuntimeOutputDomain::HDR
                                   ? OutputColorTransfer::PQ
                                   : OutputColorTransfer::SDR;
  const auto desiredTargetEncoding = request->domain == RuntimeOutputDomain::HDR
                                         ? OutputEncoding::PQ_BT2020
                                         : OutputEncoding::SDR_BT709;
  if (request->domain == RuntimeOutputDomain::HDR && !SupportsHDRGuiOutput())
  {
    clearRequest();
    return;
  }

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  auto* const active = presentation.active
                           ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                 presentation.active->generation, presentation.active->identity)
                           : nullptr;
  if (!active || !active->OutputPolicy() || m_renderManager ||
      m_runtimeRecipe.outputTransitionCorrelation || m_runtimeRecipe.videoOutputPreparationIntent ||
      m_runtimeRecipe.videoRequest)
    return;

  if (m_abandonedVideoPreparationTarget &&
      !m_runtimeController->CanCancelPreparingPresentationTarget(
          m_abandonedVideoPreparationTarget->generation,
          m_abandonedVideoPreparationTarget->identity))
    return;

  const auto snapshot = GetNativeSurfaceSnapshotForRuntime();
  if (!snapshot || !snapshot->geometry.drawableGeneration)
    return;

  const auto policy = m_outputPolicyAuthority.RequestSystemNeutral(desiredEncoding,
                                                                    desiredPrimaries);
  if (!policy.Succeeded())
    return;
  const auto nominated = PublishGuiPresentationTarget(
      snapshot->surfaceIdentity, snapshot->geometry.drawableGeneration, true);
  const auto updatedPresentation = GetPresentationTargetAuthority().Snapshot();
  const auto targetMatches = [&](const auto& target) {
    return target && target->identity.surface == snapshot->surfaceIdentity &&
           target->identity.drawable == *snapshot->geometry.drawableGeneration &&
           target->identity.output.surfaceEncoding == desiredEncoding &&
           target->identity.output.primaries == desiredPrimaries &&
           target->identity.output.transfer == desiredTransfer &&
           target->identity.output.targetEncoding == desiredTargetEncoding;
  };
  if (nominated != PresentationTargetCoordinatorResult::ACCEPTED ||
      (!targetMatches(updatedPresentation.preparing) &&
       !targetMatches(updatedPresentation.active)))
    return;

  auto desiredRecipe = m_runtimeRecipe;
  desiredRecipe.runtimeOutputRequest = *request;
  desiredRecipe.outputPolicy = policy.snapshot;
  desiredRecipe.outputTransitionCorrelation.reset();
  const bool published = m_runtimeController->SetRecipe(desiredRecipe);
  m_runtimeRecipe = std::move(desiredRecipe);
  const bool cancellationComplete = published && CompleteAbandonedVideoPreparationCancellation();
  m_runtimeRecipeUpdatePending = !published || !cancellationComplete;
  if (cancellationComplete)
    clearRequest();
  KODI_VULKAN_DIAGNOSTIC_LOG(
      published ? LOGINFO : LOGWARNING,
      "RUNTIME-OUTPUT-REQUEST result={} generation={} domain={} participants={} "
      "ptaActive={} ptaPreparing={} candidate=HELD",
      published ? "PUBLISHED" : "RETRY_PENDING", request->generation,
      static_cast<int>(request->domain), static_cast<int>(request->participants),
      updatedPresentation.active ? updatedPresentation.active->generation.value : 0,
      updatedPresentation.preparing->generation.value);
}

void CWinSystemWaylandVulkan::AdmitStagedRuntimeOutputCandidate() noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return;
  const auto staged = m_runtimeController->StagedOutputRequestObservation();
  auto* const candidate = m_runtimeController->StagedExecutionRuntime();
  if (!staged || !candidate || !staged->sigtQualification ||
      staged->armState != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION ||
      !staged->sigtQualification->IsValidFor(staged->request) ||
      staged->request.participants != RuntimeOutputParticipants::GUI_ONLY ||
      !candidate->OutputPolicy() || !candidate->OutputEnvironment() ||
      !candidate->WaylandTarget() || !candidate->CompositionGraph())
    return;

  const bool hdr = staged->request.domain == RuntimeOutputDomain::HDR;
  const bool sdr = staged->request.domain == RuntimeOutputDomain::SDR;
  if (!hdr && !sdr)
    return;
  const auto description = candidate->CandidateImageDescription()
                               ? candidate->CandidateImageDescription()->GetSnapshot()
                               : WaylandCandidateImageDescriptionSnapshot{};
  const auto composition = candidate->CompositionGraph()->ObserveTargetPreparation();
  const auto& transform = candidate->OutputTransform();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const bool realizationMatches =
      hdr ? description.parameters &&
                description.state == WaylandCandidateImageDescriptionState::READY &&
                description.preparedResourceGeneration != 0 &&
                transform.surfaceEncoding == OutputSurfaceEncoding::PQ &&
                transform.primaries == OutputColorPrimaries::BT2020 &&
                transform.transfer == OutputColorTransfer::PQ &&
                transform.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
                candidate->OutputPolicy()->encoding == OutputSurfaceEncoding::PQ &&
                candidate->OutputPolicy()->outputPrimaries == OutputColorPrimaries::BT2020 &&
                composition && composition->mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
          : !candidate->CandidateImageDescription() && !candidate->PqOutputContract() &&
                transform.surfaceEncoding == OutputSurfaceEncoding::SDR &&
                transform.primaries == OutputColorPrimaries::BT709 &&
                transform.transfer == OutputColorTransfer::SDR &&
                transform.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
                candidate->OutputPolicy()->encoding == OutputSurfaceEncoding::SDR &&
                candidate->OutputPolicy()->outputPrimaries == OutputColorPrimaries::BT709 &&
                composition && composition->mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  if (!presentation.preparing || !composition || !composition->IsValid() ||
      !candidate->OutputEnvironment()->HasAuthoritativeGuiFacts() ||
      !candidate->OutputEnvironment()->range ||
      !candidate->OutputEnvironment()->guiReferenceWhiteNits || !realizationMatches)
    return;

  RuntimeOutputCandidateScope scope;
  scope.request = staged->request;
  scope.presentationGeneration = presentation.preparing->generation;
  scope.presentationIdentity = presentation.preparing->identity;
  scope.runtimeCandidateOwner = candidate->OwnerInstanceIdentity();
  scope.runtimeGeneration = candidate->Generation();
  scope.outputPolicy = {candidate->OutputPolicy()->authorityIdentity,
                        candidate->OutputPolicy()->generation};
  scope.outputEnvironment = candidate->OutputEnvironment()->Identity();
  const auto* const surfaceOwner = candidate->WaylandTarget()->SurfaceOwner();
  if (!surfaceOwner)
    return;
  scope.surfaceResourceGeneration = surfaceOwner->SurfaceGeneration();
  scope.imageDescriptionResourceGeneration =
      hdr ? description.preparedResourceGeneration : 0;
  scope.guiResourceGeneration = composition->poolGeneration;
  scope.outputWidth = composition->extent.width;
  scope.outputHeight = composition->extent.height;
  scope.executionContextGeneration = composition->executionContext.contextGeneration;
  if (!scope.IsValid() || !IsRuntimeOutputCandidateCurrent(scope))
    return;

  VideoOutputContracts contracts;
  contracts.surface = {transform.surfaceEncoding, transform.channelDepth, transform.range};
  contracts.metadata = hdr
                           ? *description.parameters
                           : OutputImageDescriptionContract{OutputSurfaceEncoding::SDR,
                                                            OutputColorPrimaries::BT709,
                                                            OutputColorTransfer::SDR,
                                                            transform.range,
                                                            {}};
  contracts.gui = {hdr ? GuiCompositeEncoding::SDR_IN_PQ : GuiCompositeEncoding::SDR_DIRECT,
                   *candidate->OutputEnvironment()->guiReferenceWhiteNits,
                   *candidate->OutputEnvironment()->range};
  contracts.participants = OutputParticipantComposition::GUI_ONLY;
  contracts.videoRenderTargetRequired = false;
  contracts.outputWidth = scope.outputWidth;
  contracts.outputHeight = scope.outputHeight;
  contracts.executionContextGeneration = scope.executionContextGeneration;

  CurrentOutputAuthorizationCommand command;
  command.authorization.owner = OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST;
  command.authorization.targetUse = PresentationTargetUseCorrelation{
      scope.presentationGeneration, scope.presentationIdentity};
  command.authorization.runtimeOutputRequest = scope.request;
  command.runtimeOutputCandidateScope = scope;
  command.runtimeOutputContracts = contracts;

  auto& transitionService = GetVideoOutputTransitionService();
  const auto observation = transitionService.AdmitRuntimeOutputCandidate(std::move(command));
  if (observation.classification == VideoOutputShadowClassification::REJECTED ||
      !observation.correlation)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "RUNTIME-OUTPUT-CANDIDATE admission=REJECTED reason={} request={} runtimeOwner={} "
        "runtimeGeneration={} ptaPreparing={}",
        static_cast<int>(observation.reason), scope.request.generation,
        scope.runtimeCandidateOwner.value, scope.runtimeGeneration,
        scope.presentationGeneration.value);
    return;
  }
  const auto& coordinator = transitionService.Observer().Coordinator();
  const auto& pending = coordinator.GetPending();
  if (!pending || pending->state != PendingOutputState::READY ||
      coordinator.Correlate(pending->transitionGeneration) != observation.correlation ||
      !m_runtimeController->ArmStagedRuntimeOutputCandidate(scope, *observation.correlation))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "RUNTIME-OUTPUT-CANDIDATE arm=REJECTED request={} correlation={}:{} "
        "pendingReady={} pendingCorrelationMatch={}",
        scope.request.generation, observation.correlation->coordinatorLifetimeIdentity.value,
        observation.correlation->transitionGeneration,
        pending && pending->state == PendingOutputState::READY,
        pending && coordinator.Correlate(pending->transitionGeneration) == observation.correlation);
    return;
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "RUNTIME-OUTPUT-CANDIDATE admission={} arm=ARMED request={} correlation={}:{} "
      "coordinatorPendingState={} ptaActive={} ptaPreparing={} targetRequirement=NOT_REQUIRED",
      static_cast<int>(observation.classification), scope.request.generation,
      observation.correlation->coordinatorLifetimeIdentity.value,
      observation.correlation->transitionGeneration,
      static_cast<int>(transitionService.Observer().Coordinator().GetPending()
                           ? transitionService.Observer().Coordinator().GetPending()->state
                           : PendingOutputState::ACTIVATION_FAILED_PRESERVED),
      presentation.active ? presentation.active->generation.value : 0,
      presentation.preparing->generation.value);
}

void CWinSystemWaylandVulkan::OnVideoOutputPreparationRequested(
    const KODI::VIDEO::VideoOutputPreparationRequest& request)
{
  if (!request.IsValid())
    return;

  std::unique_lock lock(m_videoOutputPreparationMutex);
  if (m_pendingVideoOutputPreparation)
  {
    const auto& pending = *m_pendingVideoOutputPreparation;
    const bool sameStream = pending.sourceIdentity.epoch == request.sourceIdentity.epoch &&
                            pending.sourceIdentity.timelineGeneration ==
                                request.sourceIdentity.timelineGeneration;
    if (request.intentGeneration < pending.intentGeneration ||
        (request.intentGeneration == pending.intentGeneration &&
         (!sameStream || request.sourceIdentity.sequence < pending.sourceIdentity.sequence)) ||
        (sameStream && request.sourceIdentity.sequence < pending.sourceIdentity.sequence))
      return;
    if (pending == request && pending.sourceIdentity == request.sourceIdentity)
      return;
  }
  m_pendingVideoOutputPreparation = request;
}

void CWinSystemWaylandVulkan::ConsumeVideoOutputPreparationRequest() noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  if (!CheckRuntimeOwnerThread())
    return;

  std::optional<VideoOutputPreparationRequest> request;
  {
    std::unique_lock lock(m_videoOutputPreparationMutex);
    request = std::exchange(m_pendingVideoOutputPreparation, std::nullopt);
  }
  if (!request || !request->IsValid() || !m_runtimeController || !m_renderManager ||
      !m_runtimeRecipe.videoRequest)
    return;

  if (!m_renderManager->IsVideoOutputPreparationRequestCurrent(*request))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE-INTENT result=STALE reason=RENDERER_OR_TIMELINE_AUTHORITY_CHANGED "
        "intent={} source={}:{}:{} lifecycle={} execution={}",
        request->intentGeneration, request->sourceIdentity.epoch,
        request->sourceIdentity.sequence, request->sourceIdentity.timelineGeneration,
        request->rendererLifecycleGeneration, request->rendererExecutionGeneration);
    return;
  }

  const auto policySnapshots = GetVideoColorPolicyAuthority().GetPublished();
  if (!policySnapshots || request->rendererPolicyGeneration != policySnapshots->renderer.generation ||
      request->displayPolicyGeneration != policySnapshots->display.generation ||
      request->settingsPolicyGeneration != policySnapshots->settings.generation)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-PREPARE-INTENT result=STALE reason=POLICY_GENERATION_MISMATCH "
        "intent={} policy={}/{}/{} current={}/{}/{}",
        request->intentGeneration, request->rendererPolicyGeneration,
        request->displayPolicyGeneration, request->settingsPolicyGeneration,
        policySnapshots ? policySnapshots->renderer.generation : 0,
        policySnapshots ? policySnapshots->display.generation : 0,
        policySnapshots ? policySnapshots->settings.generation : 0);
    return;
  }

  const auto presentationBefore = GetPresentationTargetAuthority().Snapshot();
  auto* const active = presentationBefore.active
                           ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                 presentationBefore.active->generation,
                                 presentationBefore.active->identity)
                           : nullptr;
  const auto activeOutputPolicy = active ? active->OutputPolicy() : std::nullopt;
  const bool activeOutputSupportsPqVideoSuccessor =
      activeOutputPolicy &&
      ((activeOutputPolicy->encoding == OutputSurfaceEncoding::SDR &&
        activeOutputPolicy->outputPrimaries == OutputColorPrimaries::BT709) ||
       (activeOutputPolicy->encoding == OutputSurfaceEncoding::PQ &&
        activeOutputPolicy->outputPrimaries == OutputColorPrimaries::BT2020));
  if (!activeOutputSupportsPqVideoSuccessor || m_runtimeRecipe.outputTransitionCorrelation)
    return;

  const auto policy = m_outputPolicyAuthority.RequestSystemNeutral(
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020);
  if (!policy.Succeeded() || policy.snapshot.encoding != OutputSurfaceEncoding::PQ ||
      policy.snapshot.outputPrimaries != OutputColorPrimaries::BT2020)
    return;

  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto runtimeOutputRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
  if (!runtimeOutputRequest || !runtimeOutputRequest->IsValid() ||
      runtimeOutputRequest->participants != RuntimeOutputParticipants::VIDEO_GUI ||
      runtimeOutputRequest->domain != RuntimeOutputDomain::HDR)
    return;

  const auto nativeSnapshot = GetNativeSurfaceSnapshotForRuntime();
  if (!nativeSnapshot || !nativeSnapshot->geometry.drawableGeneration)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-VIDEO-PREPARE-INTENT result=REJECTED reason=PQ_PRESENTATION_SNAPSHOT_UNAVAILABLE");
    return;
  }
  const auto nomination = PublishGuiPresentationTarget(
      nativeSnapshot->surfaceIdentity, nativeSnapshot->geometry.drawableGeneration, true);
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (nomination != PresentationTargetCoordinatorResult::ACCEPTED ||
      !presentation.preparing || presentation.preparing->identity.surface !=
                                     nativeSnapshot->surfaceIdentity ||
      presentation.preparing->identity.drawable !=
          *nativeSnapshot->geometry.drawableGeneration ||
      presentation.preparing->identity.output.surfaceEncoding != OutputSurfaceEncoding::PQ ||
      presentation.preparing->identity.output.primaries != OutputColorPrimaries::BT2020)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-VIDEO-PREPARE-INTENT result=REJECTED reason=PQ_PTA_NOMINATION_FAILED "
        "nomination={} activeGeneration={} preparingGeneration={} preparingPresent={}",
        static_cast<int>(nomination),
        presentation.active ? presentation.active->generation.value : 0,
        presentation.preparing ? presentation.preparing->generation.value : 0,
        presentation.preparing.has_value());
    return;
  }

  VulkanVideoOutputPreparationIntent intent;
  intent.sourceIdentity = request->sourceIdentity;
  intent.intentGeneration = request->intentGeneration;
  intent.rendererLifecycleGeneration = request->rendererLifecycleGeneration;
  intent.rendererExecutionGeneration = request->rendererExecutionGeneration;
  intent.rendererPolicyGeneration = request->rendererPolicyGeneration;
  intent.displayPolicyGeneration = request->displayPolicyGeneration;
  intent.settingsPolicyGeneration = request->settingsPolicyGeneration;
  intent.outputPolicyAuthorityIdentity = policy.snapshot.authorityIdentity;
  intent.outputPolicyGeneration = policy.snapshot.generation;
  intent.presentationTargetGeneration = presentation.preparing->generation;
  intent.presentationTargetIdentity = presentation.preparing->identity;
  intent.desiredEncoding = request->desiredEncoding;
  intent.desiredMode = request->desiredMode;
  intent.outputImageDescription = request->outputImageDescription;
  intent.outputProcessingIntent = request->outputProcessingIntent;
  intent.desiredOutputState = request->desiredOutputState;
  if (!intent.IsValid())
    return;

  const auto sameStablePreparationEnvironment = [](const VulkanVideoOutputPreparationIntent& a,
                                                   const VulkanVideoOutputPreparationIntent& b)
  {
    const bool sameProcessingEnvironment =
        a.outputProcessingIntent.has_value() == b.outputProcessingIntent.has_value() &&
        (!a.outputProcessingIntent ||
         (a.outputProcessingIntent->applicationRequest == b.outputProcessingIntent->applicationRequest &&
          a.outputProcessingIntent->outputEnvironment == b.outputProcessingIntent->outputEnvironment &&
          a.outputProcessingIntent->outputRange == b.outputProcessingIntent->outputRange &&
          a.outputProcessingIntent->guiReferenceWhiteNits ==
              b.outputProcessingIntent->guiReferenceWhiteNits &&
          a.outputProcessingIntent->guiReferenceWhiteProvenance ==
              b.outputProcessingIntent->guiReferenceWhiteProvenance));
    const auto sameDescription = [&]()
    {
      if (a.outputImageDescription.has_value() != b.outputImageDescription.has_value())
        return false;
      if (!a.outputImageDescription)
        return true;
      const auto& left = *a.outputImageDescription;
      const auto& right = *b.outputImageDescription;
      return left.encoding == right.encoding && left.primaries == right.primaries &&
             left.transfer == right.transfer && left.range == right.range &&
             KODI::VIDEO::HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata);
    };
    const auto sameTarget = [&]()
    {
      const auto& left = a.desiredOutputState;
      const auto& right = b.desiredOutputState;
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
    return a.sourceIdentity.epoch == b.sourceIdentity.epoch &&
           a.sourceIdentity.timelineGeneration == b.sourceIdentity.timelineGeneration &&
           a.rendererLifecycleGeneration == b.rendererLifecycleGeneration &&
           a.rendererExecutionGeneration == b.rendererExecutionGeneration &&
           a.rendererPolicyGeneration == b.rendererPolicyGeneration &&
           a.displayPolicyGeneration == b.displayPolicyGeneration &&
           a.settingsPolicyGeneration == b.settingsPolicyGeneration &&
           a.outputPolicyAuthorityIdentity == b.outputPolicyAuthorityIdentity &&
           a.outputPolicyGeneration == b.outputPolicyGeneration &&
           a.presentationTargetGeneration == b.presentationTargetGeneration &&
           a.presentationTargetIdentity == b.presentationTargetIdentity &&
           a.desiredEncoding == b.desiredEncoding && a.desiredMode == b.desiredMode &&
           sameProcessingEnvironment && sameDescription() && sameTarget();
  };

  // Once the exact candidate has crossed into its presentation attempt, frame refreshes are
  // still individually qualified by RenderManager, but must not replace that physical-output
  // transaction or its correlation. A genuinely changed environment/target continues below as
  // a new recipe and follows the ordinary supersession path.
  const auto staged = m_runtimeController->StagedPreparationObservation();
  auto* const stagedRuntime = staged ? m_runtimeController->StagedExecutionRuntime() : nullptr;
  const auto stagedEnvironment = stagedRuntime ? stagedRuntime->OutputEnvironment() : std::nullopt;
  const auto stagedPolicy = stagedRuntime ? stagedRuntime->OutputPolicy() : std::nullopt;
  if (staged && staged->armState != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
      sameStablePreparationEnvironment(staged->intent, intent) && stagedEnvironment &&
      stagedEnvironment->Identity() == policySnapshots->outputEnvironment.Identity() &&
      stagedPolicy && *stagedPolicy == policy.snapshot)
    return;

  const auto presentationNow = GetPresentationTargetAuthority().Snapshot();
  auto* const activeOwner = presentationNow.active
                                ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                      presentationNow.active->generation,
                                      presentationNow.active->identity)
                                : nullptr;
  const auto activePolicy = activeOwner ? activeOwner->OutputPolicy() : std::nullopt;
  const auto activeEnvironment = activeOwner ? activeOwner->OutputEnvironment() : std::nullopt;
  if (!staged && activeOwner && activePolicy && activeEnvironment &&
      m_runtimeRecipe.videoOutputPreparationIntent &&
      sameStablePreparationEnvironment(*m_runtimeRecipe.videoOutputPreparationIntent, intent) &&
      activeOwner->OutputPresentationTargetGeneration() == intent.presentationTargetGeneration.value &&
      activeOwner->OutputPresentationTargetIdentity() == intent.presentationTargetIdentity &&
      activePolicy->authorityIdentity == intent.outputPolicyAuthorityIdentity &&
      activePolicy->generation == intent.outputPolicyGeneration &&
      activeEnvironment->Identity() == policySnapshots->outputEnvironment.Identity() &&
      (!intent.outputProcessingIntent ||
       activeEnvironment->Identity() == intent.outputProcessingIntent->outputEnvironment))
    return;

  if (m_runtimeRecipe.videoOutputPreparationIntent == intent &&
      m_runtimeRecipe.outputPolicy == policy.snapshot)
    return;

  auto desiredRecipe = m_runtimeRecipe;
  desiredRecipe.outputPolicy = policy.snapshot;
  // Replace the startup GUI_ONLY request with the exact current application intent. Keeping the
  // former alongside video PQ preparation makes SetRecipe correctly reject contradictory facts.
  desiredRecipe.runtimeOutputRequest = *runtimeOutputRequest;
  desiredRecipe.videoOutputPreparationIntent = intent;
  desiredRecipe.outputTransitionCorrelation.reset();
  const auto oldScope = GetVideoOutputPreparationAuthority().CandidateScope();
  const bool published = m_runtimeController->SetRecipe(desiredRecipe);
  if (published && oldScope)
  {
    const auto updated = m_runtimeController->StagedPreparationObservation();
    if (updated && updated->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
        updated->intent == intent && updated->candidateOwner == oldScope->runtimeCandidateOwner &&
        updated->candidateRuntimeGeneration == oldScope->runtimeGeneration)
    {
      auto refreshedScope = *oldScope;
      refreshedScope.sourceIdentity = intent.sourceIdentity;
      refreshedScope.intentGeneration = intent.intentGeneration;
      if (!GetVideoOutputPreparationAuthority().RefreshCandidateFrameScope(*oldScope,
                                                                           refreshedScope))
      {
        if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
            gui->ready->resource.generation == oldScope->runtimeGeneration)
          static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
        static_cast<void>(GetVideoOutputPreparationAuthority().RevokeCandidate(*oldScope));
      }
    }
    else
    {
      if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
          gui->ready->resource.generation == oldScope->runtimeGeneration)
        static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
      static_cast<void>(GetVideoOutputPreparationAuthority().RevokeCandidate(*oldScope));
    }
  }
  m_runtimeRecipe = std::move(desiredRecipe);
  m_runtimeRecipeUpdatePending = !published;
  if (published)
  {
    const auto refreshed = m_runtimeController->StagedPreparationObservation();
    auto* const refreshedRuntime = m_runtimeController->StagedExecutionRuntime();
    const bool exactCandidate =
        refreshed && refreshedRuntime && refreshed->intent == intent &&
        refreshed->candidateOwner == refreshedRuntime->OwnerInstanceIdentity() &&
        refreshed->candidateRuntimeGeneration == refreshedRuntime->Generation();
    const auto* const retryRuntime = exactCandidate ? refreshedRuntime : nullptr;
    const std::string retryKey =
        std::to_string(retryRuntime ? retryRuntime->OwnerInstanceIdentity().value : 0) + ":" +
        std::to_string(retryRuntime ? retryRuntime->Generation() : 0) + ":" +
        (exactCandidate ? "EXACT_CANDIDATE" : "EXACT_CANDIDATE_UNAVAILABLE");
    if (retryKey != m_lastCandidateImageDescriptionRetryDiagnostic)
    {
      m_lastCandidateImageDescriptionRetryDiagnostic = retryKey;
      CLog::Log(exactCandidate ? LOGINFO : LOGWARNING,
                "VULKAN-CANDIDATE-OUTPUT-METADATA stage=OWNER_RETRY result={} reason={} "
                "source={}:{}:{} intent={} recipeAccepted={} stagedPresent={} runtimePresent={} "
                "intentMatches={} ownerMatches={} runtimeGenerationMatches={} owner={} runtime={}",
                exactCandidate ? "ENTERED" : "SKIPPED",
                exactCandidate ? "NONE" : "NO_EXACT_STAGED_CANDIDATE",
                request->sourceIdentity.epoch, request->sourceIdentity.sequence,
                request->sourceIdentity.timelineGeneration, request->intentGeneration, published,
                refreshed.has_value(), refreshedRuntime != nullptr,
                refreshed && refreshed->intent == intent,
                refreshed && refreshedRuntime &&
                    refreshed->candidateOwner == refreshedRuntime->OwnerInstanceIdentity(),
                refreshed && refreshedRuntime &&
                    refreshed->candidateRuntimeGeneration == refreshedRuntime->Generation(),
                refreshed ? refreshed->candidateOwner.value : 0,
                refreshed ? refreshed->candidateRuntimeGeneration : 0);
    }
    if (exactCandidate)
      static_cast<void>(PublishVideoCandidatePreparationFacts(*retryRuntime, intent));
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(
      published ? LOGINFO : LOGWARNING,
      "VULKAN-VIDEO-PREPARE-INTENT result={} source={}:{}:{} intent={} policy={}/{} "
      "lifecycle={} execution={} recipeVideoRequest={} presentation=HELD_FOR_CORRELATION "
      "ptaActive={} ptaPreparing={} ptaSurface={} ptaDrawable={} intentTarget={}/{}",
      published ? "PUBLISHED" : "RETRY_PENDING", request->sourceIdentity.epoch,
      request->sourceIdentity.sequence, request->sourceIdentity.timelineGeneration,
      request->intentGeneration, policy.snapshot.authorityIdentity,
      policy.snapshot.generation, request->rendererLifecycleGeneration,
      request->rendererExecutionGeneration, m_runtimeRecipe.videoRequest.has_value(),
      presentation.active ? presentation.active->generation.value : 0,
      presentation.preparing->generation.value,
      presentation.preparing->identity.surface.generation,
      presentation.preparing->identity.drawable.value,
      intent.presentationTargetGeneration.value,
      intent.presentationTargetIdentity.surface.generation);
}

void CWinSystemWaylandVulkan::ReportCandidateImageDescriptionPreparationState(
    const VulkanRuntimeBundle& runtime,
    const VulkanVideoOutputPreparationIntent& intent,
    const WaylandCandidateImageDescriptionSnapshot& description,
    const char* stage,
    const char* reason) noexcept
{
  const auto environment = runtime.OutputEnvironment();
  const auto policy = runtime.OutputPolicy();
  const auto* composition = runtime.CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                  : std::nullopt;
  std::string key = std::to_string(runtime.OwnerInstanceIdentity().value) + ":" +
                    std::to_string(runtime.Generation()) + ":" +
                    std::to_string(intent.presentationTargetGeneration.value) + ":" +
                    std::to_string(description.preparedResourceGeneration) + ":" +
                    std::to_string(static_cast<int>(description.state)) + ":" + stage + ":" +
                    reason;
  if (key == m_lastCandidateImageDescriptionDiagnostic)
    return;
  m_lastCandidateImageDescriptionDiagnostic = std::move(key);
  CLog::Log(LOGWARNING,
            "VULKAN-CANDIDATE-OUTPUT-METADATA stage={} result=WAIT reason={} "
            "owner={} runtime={} source={}:{}:{} intent={} target={}/{} drawable={} "
            "resourceGeneration={} resourceState={} resourceOwner={} "
            "resourceRuntime={} resourcePolicy={}/{} resourceSurface={} resourceDrawable={} "
            "policy={}/{} environment={}/{} range={} guiReferenceWhiteNits={} "
            "guiReferenceWhiteProvenance={} compositionReady={} compositionPool={} "
            "executionContext={}",
            stage, reason, runtime.OwnerInstanceIdentity().value, runtime.Generation(),
            intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
            intent.sourceIdentity.timelineGeneration, intent.intentGeneration,
            intent.presentationTargetGeneration.value,
            intent.presentationTargetIdentity.surface.generation,
            intent.presentationTargetIdentity.drawable.value,
            description.preparedResourceGeneration, static_cast<int>(description.state),
            description.identity.runtimeCandidate.value,
            description.identity.runtimeGeneration,
            description.identity.outputPolicy.authorityIdentity,
            description.identity.outputPolicy.generation, description.identity.surface.generation,
            description.identity.drawable.value, policy ? policy->authorityIdentity : 0,
            policy ? policy->generation : 0,
            environment ? environment->Identity().displayGeneration : 0,
            environment ? environment->Identity().settingsGeneration : 0,
            environment && environment->range ? static_cast<int>(*environment->range) : -1,
            environment && environment->guiReferenceWhiteNits
                ? *environment->guiReferenceWhiteNits
                : 0.0f,
            environment ? static_cast<int>(environment->guiReferenceWhiteProvenance) : -1,
            compositionPreparation.has_value(),
            compositionPreparation ? compositionPreparation->poolGeneration : 0,
            compositionPreparation ? compositionPreparation->executionContext.contextGeneration
                                  : 0);
}

bool CWinSystemWaylandVulkan::PublishVideoCandidatePreparationFacts(
    const VulkanRuntimeBundle& runtime,
    const VulkanVideoOutputPreparationIntent& intent) noexcept
{
  using namespace KODI::VIDEO;
  const auto& wayland = runtime.WaylandTarget();
  const auto& pq = runtime.PqOutputContract();
  const auto& descriptionOwner = runtime.CandidateImageDescription();
  const auto* composition = runtime.CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                  : std::nullopt;
  const auto& environment = runtime.OutputEnvironment();
  const auto policy = runtime.OutputPolicy();
  const auto description = descriptionOwner ? descriptionOwner->GetSnapshot()
                                           : WaylandCandidateImageDescriptionSnapshot{};

  if (!CheckRuntimeOwnerThread())
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "OWNER_THREAD",
                                                    "UNAUTHORIZED_THREAD");
    return false;
  }
  if (!intent.IsValid())
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "INTENT",
                                                    "INVALID_INTENT");
    return false;
  }
  const auto reject = [&](const char* stage, const char* reason)
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, stage, reason);
    return false;
  };
  if (!wayland)
    return reject("CANDIDATE", "WAYLAND_TARGET_ABSENT");
  if (!pq)
    return reject("CANDIDATE", "PQ_CONTRACT_ABSENT");
  if (!pq->IsValid())
    return reject("CANDIDATE", "PQ_CONTRACT_INVALID");
  if (!descriptionOwner)
    return reject("CANDIDATE", "IMAGE_DESCRIPTION_OWNER_ABSENT");
  if (!composition)
    return reject("CANDIDATE", "COMPOSITION_GRAPH_ABSENT");
  if (!compositionPreparation)
    return reject("CANDIDATE", "COMPOSITION_PREPARATION_ABSENT");
  if (!compositionPreparation->IsValid())
    return reject("CANDIDATE", "COMPOSITION_PREPARATION_INVALID");
  if (!environment)
    return reject("ENVIRONMENT", "OUTPUT_ENVIRONMENT_ABSENT");
  if (!environment->HasAuthoritativeGuiFacts())
    return reject("ENVIRONMENT", "GUI_ENVIRONMENT_FACTS_NOT_AUTHORITATIVE");
  if (!environment->range)
    return reject("ENVIRONMENT", "OUTPUT_RANGE_ABSENT");
  if (!environment->guiReferenceWhiteNits)
    return reject("ENVIRONMENT", "GUI_REFERENCE_WHITE_ABSENT");
  if (!wayland->PreparedPqPresentationRepresentation())
    return reject("REALIZATION", "PREPARED_PQ_REPRESENTATION_ABSENT");
  if (wayland->Realization().surfaceEncoding != OutputSurfaceEncoding::PQ)
    return reject("REALIZATION", "SURFACE_ENCODING_NOT_PQ");
  if (wayland->Realization().primaries != OutputColorPrimaries::BT2020)
    return reject("REALIZATION", "PRIMARIES_NOT_BT2020");
  if (wayland->Realization().transfer != OutputColorTransfer::PQ)
    return reject("REALIZATION", "TRANSFER_NOT_PQ");
  if (wayland->Realization().range != *environment->range)
    return reject("REALIZATION", "OUTPUT_RANGE_MISMATCH");
  if (wayland->Realization().channelDepth != pq->channelDepth)
    return reject("REALIZATION", "CHANNEL_DEPTH_MISMATCH");
  if (compositionPreparation->mode !=
      KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return reject("COMPOSITION", "PREPARATION_MODE_NOT_HDR_LINEAR_BT2020");
  if (!policy)
    return reject("POLICY", "OUTPUT_POLICY_ABSENT");
  if (policy->authorityIdentity != intent.outputPolicyAuthorityIdentity)
    return reject("POLICY", "OUTPUT_POLICY_AUTHORITY_MISMATCH");
  if (policy->generation != intent.outputPolicyGeneration)
    return reject("POLICY", "OUTPUT_POLICY_GENERATION_MISMATCH");
  if (intent.presentationTargetGeneration.value != runtime.OutputPresentationTargetGeneration())
    return reject("TARGET", "PRESENTATION_TARGET_GENERATION_MISMATCH");
  if (intent.presentationTargetIdentity != runtime.OutputPresentationTargetIdentity())
    return reject("TARGET", "PRESENTATION_TARGET_IDENTITY_MISMATCH");

  // Wayland image-description creation is asynchronous. Its exact candidate owner is already
  // retained by this runtime, but S/I/G qualification must wait until that owner reports READY.
  // This method is called again from the owner-thread preparation progression after a fresh
  // frame intent; never publish metadata from a merely requested or pending resource.
  if (description.state != WaylandCandidateImageDescriptionState::READY)
  {
    ReportCandidateImageDescriptionPreparationState(
        runtime, intent, description, "RESOURCE",
        description.state == WaylandCandidateImageDescriptionState::PENDING ? "RESOURCE_PENDING"
                                                                            : "RESOURCE_NOT_READY");
    return false;
  }
  if (description.preparedResourceGeneration == 0 || !description.parameters)
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "RESOURCE",
                                                    "READY_RESOURCE_FACTS_ABSENT");
    return false;
  }
  if (description.identity.runtimeCandidate != runtime.OwnerInstanceIdentity() ||
      description.identity.runtimeGeneration != runtime.Generation())
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "IDENTITY",
                                                    "RUNTIME_OWNER_MISMATCH");
    return false;
  }
  if (description.identity.outputPolicy !=
      OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation})
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "IDENTITY",
                                                    "OUTPUT_POLICY_MISMATCH");
    return false;
  }
  if (description.identity.surface != intent.presentationTargetIdentity.surface ||
      description.identity.drawable != intent.presentationTargetIdentity.drawable)
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "IDENTITY",
                                                    "SURFACE_OR_DRAWABLE_MISMATCH");
    return false;
  }
  if (!intent.outputImageDescription ||
      !HasSameOutputImageDescriptionContract(*description.parameters,
                                             *intent.outputImageDescription))
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "DESCRIPTION",
                                                    "OUTPUT_DESCRIPTION_CONTRACT_MISMATCH");
    return false;
  }
  if (!compositionPreparation->poolGeneration ||
      composition->WorkingDomain().mode !=
          KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      composition->WorkingDomain().policy !=
          OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} ||
      composition->ExecutionContext() != compositionPreparation->executionContext)
  {
    ReportCandidateImageDescriptionPreparationState(
        runtime, intent, description, "COMPOSITION", "WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH");
    return false;
  }

  const VideoOutputPreparationCandidateScope scope{
      intent.sourceIdentity,
      intent.intentGeneration,
      intent.rendererPolicyGeneration,
      intent.displayPolicyGeneration,
      intent.settingsPolicyGeneration,
      intent.presentationTargetGeneration,
      intent.presentationTargetIdentity,
      runtime.OwnerInstanceIdentity(),
      runtime.Generation(),
      {policy->authorityIdentity, policy->generation},
      environment->Identity(),
      compositionPreparation->executionContext.contextGeneration,
      description.preparedResourceGeneration,
      intent.desiredOutputState};
  auto& authority = GetVideoOutputPreparationAuthority();
  const auto previousScope = authority.CandidateScope();
  if (previousScope && *previousScope != scope)
  {
    if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
        gui->ready->resource.generation == previousScope->runtimeGeneration)
      static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
    static_cast<void>(authority.RevokeCandidate(*previousScope));
  }
  if (!scope.IsValid() || !authority.BeginCandidate(scope))
  {
    ReportCandidateImageDescriptionPreparationState(runtime, intent, description, "COLLECTOR",
                                                    "CANDIDATE_SCOPE_REJECTED");
    return false;
  }

  const auto& metadata = *description.parameters;
  const OutputPreparationSupport staticMetadata =
      metadata.staticMetadata.masteringDisplay || metadata.staticMetadata.contentLight
          ? OutputPreparationSupport::SUPPORTED
          : OutputPreparationSupport::UNSUPPORTED;
  const OutputSurfacePreparationPublication surface{
      1, OutputPreparationAvailability::AVAILABLE, wayland->Realization().surfaceEncoding,
      wayland->Realization().channelDepth, wayland->Realization().range,
      OutputPreparationSupport::UNSUPPORTED};
  const OutputImageDescriptionPreparationPublication imageDescription{
      1, OutputPreparationAvailability::AVAILABLE, metadata.encoding, metadata.primaries,
      metadata.transfer, metadata.range, staticMetadata, OutputPreparationSupport::UNSUPPORTED,
      description.preparedResourceGeneration, OutputMetadataPreparationKind::PREPARED_RESOURCE};
  const GuiCompositePreparationPublication gui{
      1, OutputPreparationAvailability::AVAILABLE, GuiCompositeEncoding::SDR_IN_PQ,
      *environment->guiReferenceWhiteNits, *environment->range,
      OutputPreparationSupport::UNSUPPORTED, runtime.Generation()};
  const auto acceptable = [](const OutputPreparationPublicationResult& result)
  {
    return result.status == OutputPreparationPublicationStatus::PUBLISHED ||
           result.status == OutputPreparationPublicationStatus::UNCHANGED;
  };
  const auto surfaceResult = authority.PublishCandidateSurface(scope, surface);
  const auto imageDescriptionResult =
      authority.PublishCandidateImageDescription(scope, imageDescription);
  const auto guiResult = authority.PublishCandidateGui(scope, gui);
  if (acceptable(surfaceResult) && acceptable(imageDescriptionResult) &&
      acceptable(guiResult))
  {
    const auto candidateMask = authority.CandidateStoredComponentMask(scope);
    const std::string key = std::to_string(runtime.OwnerInstanceIdentity().value) + ":" +
                            std::to_string(runtime.Generation()) + ":" +
                            std::to_string(description.preparedResourceGeneration) +
                            ":PUBLISHED";
    if (key != m_lastCandidateImageDescriptionDiagnostic)
    {
      m_lastCandidateImageDescriptionDiagnostic = key;
      CLog::Log(LOGINFO,
                "VULKAN-CANDIDATE-OUTPUT-METADATA stage=COLLECTOR result=PUBLISHED "
                "owner={} runtime={} source={}:{}:{} intent={} target={} resourceGeneration={} "
                "publicationStatus={}/{}/{} candidateComponentMask={} qualification={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
                intent.sourceIdentity.timelineGeneration, intent.intentGeneration,
                intent.presentationTargetGeneration.value,
                description.preparedResourceGeneration,
                static_cast<int>(surfaceResult.status),
                static_cast<int>(imageDescriptionResult.status),
                static_cast<int>(guiResult.status),
                candidateMask ? static_cast<unsigned int>(*candidateMask) : 0U,
                authority.QualificationGeneration());
    }
    return true;
  }

  const std::string rejectedKey =
      std::to_string(runtime.OwnerInstanceIdentity().value) + ":" +
      std::to_string(runtime.Generation()) + ":" +
      std::to_string(intent.presentationTargetGeneration.value) + ":" +
      std::to_string(description.preparedResourceGeneration) + ":COLLECTOR_REJECTED:" +
      std::to_string(static_cast<int>(surfaceResult.status)) + ":" +
      std::to_string(static_cast<int>(imageDescriptionResult.status)) + ":" +
      std::to_string(static_cast<int>(guiResult.status));
  if (rejectedKey != m_lastCandidateImageDescriptionDiagnostic)
  {
    m_lastCandidateImageDescriptionDiagnostic = rejectedKey;
    const auto candidateMask = authority.CandidateStoredComponentMask(scope);
    CLog::Log(LOGWARNING,
              "VULKAN-CANDIDATE-OUTPUT-METADATA stage=COLLECTOR result=REJECTED "
              "owner={} runtime={} source={}:{}:{} intent={} target={} resourceGeneration={} "
              "publicationStatus={}/{}/{} candidateComponentMask={} qualification={}",
              runtime.OwnerInstanceIdentity().value, runtime.Generation(),
              intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
              intent.sourceIdentity.timelineGeneration, intent.intentGeneration,
              intent.presentationTargetGeneration.value,
              description.preparedResourceGeneration, static_cast<int>(surfaceResult.status),
              static_cast<int>(imageDescriptionResult.status), static_cast<int>(guiResult.status),
              candidateMask ? static_cast<unsigned int>(*candidateMask) : 0U,
              authority.QualificationGeneration());
  }
  static_cast<void>(authority.RevokeCandidate(scope));
  return false;
}

std::optional<VulkanRuntimeBundle::OutputRealizationInput>
CWinSystemWaylandVulkan::BuildOutputRealizationInput(
    VulkanRuntimeBundle& runtime,
    const WaylandNativeSurfaceSnapshot& snapshot,
    std::optional<VulkanVideoOutputPreparationIntent> preparationIntent,
    std::optional<RuntimeOutputRequest> runtimeOutputRequest) noexcept
{
  const auto preparation = runtime.CompositionGraph()
                               ? runtime.CompositionGraph()->ObserveTargetPreparation()
                               : std::nullopt;
  const auto& outputPolicy = runtime.OutputPolicy();
  const auto snapshots = GetVideoColorPolicyAuthority().GetPublished();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto drawableGeneration = snapshot.geometry.drawableGeneration
                                      ? snapshot.geometry.drawableGeneration->value
                                      : 0;
  const auto width = snapshot.geometry.drawableExtent.Width();
  const auto height = snapshot.geometry.drawableExtent.Height();
  const auto preparingGeneration = presentation.preparing
                                       ? presentation.preparing->generation.value
                                       : 0;
  const auto activeGeneration = presentation.active ? presentation.active->generation.value : 0;
  const auto retiringGeneration = presentation.retiring
                                      ? presentation.retiring->generation.value
                                      : 0;
  m_lastOutputResolveFailureReason = nullptr;
  m_lastOutputResolveFailureDetail = -1;
  const auto fail = [&](const char* reason, int detail = -1) {
    m_lastOutputResolveFailureReason = reason;
    m_lastOutputResolveFailureDetail = detail;
    CLog::Log(LOGINFO,
              "VULKAN_OUTPUT_RESOLVE drawable_generation={} drawable_extent={}x{} "
              "candidate_generation={} presentation_preparing={} presentation_active={} "
              "presentation_retiring={} stage=OUTPUT_RESOLVE status=FAILED reason={} detail={}",
              drawableGeneration, width, height, runtime.Generation(), preparingGeneration,
              activeGeneration, retiringGeneration, reason, detail);
    return std::optional<VulkanRuntimeBundle::OutputRealizationInput>{};
  };
  CLog::Log(LOGINFO,
            "VULKAN_OUTPUT_RESOLVE drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} presentation_preparing={} presentation_active={} "
            "presentation_retiring={} stage=OUTPUT_RESOLVE status=BEGIN",
            drawableGeneration, width, height, runtime.Generation(), preparingGeneration,
            activeGeneration, retiringGeneration);
  if (!preparation)
    return fail("composition_target_preparation_unavailable");
  if (!outputPolicy || !outputPolicy->IsValid())
    return fail("candidate_output_policy_unavailable");
  if (!snapshot.IsValid())
    return fail("wayland_native_surface_snapshot_invalid");

  const auto intent = outputPolicy->MakeRealizationIntent();
  if (!intent)
    return fail("candidate_output_policy_has_no_realization_intent");
  VulkanRuntimeBundle::OutputRealizationInput output;
  output.intent = *intent;

  // PQ preparation belongs to an exact future physical target already nominated by
  // PresentationTargetAuthority. Runtime-local realization generations are not PTA authority.
  if (outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    if (!snapshots || !snapshots->hasOutputEnvironment ||
        !snapshots->outputEnvironment.HasAuthoritativeGuiFacts() ||
        !snapshots->outputEnvironment.range)
      return fail("pq_output_environment_unavailable");

    if (!presentation.preparing)
      return fail("pq_preparing_target_missing_or_stale");

    const auto& preparing = *presentation.preparing;
    if (preparing.identity.surface != snapshot.surfaceIdentity ||
        preparing.identity.drawable.value != drawableGeneration ||
        preparing.identity.output.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
        preparing.identity.output.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
        preparing.identity.output.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
        preparing.identity.output.range != *snapshots->outputEnvironment.range ||
        preparing.identity.output.targetEncoding != KODI::VIDEO::OutputEncoding::PQ_BT2020)
      return fail("pq_preparing_target_missing_or_stale");

    // Video PQ preparation must carry the policy-derived exact output contract. GUI-only PQ has
    // no video source/output signal; its system-neutral policy authorizes a metadata-free contract.
    KODI::VIDEO::OutputImageDescriptionContract guiOnlyDescription{
        KODI::VIDEO::OutputSurfaceEncoding::PQ,
        KODI::VIDEO::OutputColorPrimaries::BT2020,
        KODI::VIDEO::OutputColorTransfer::PQ,
        *snapshots->outputEnvironment.range,
        {}};
    const KODI::VIDEO::OutputImageDescriptionContract* requestedDescription =
        &guiOnlyDescription;
    if (preparationIntent)
    {
      if (!preparationIntent->outputImageDescription)
        return fail("pq_output_image_description_contract_unavailable");
      requestedDescription = &*preparationIntent->outputImageDescription;
      const bool preparationIntentMatchesPolicy =
          preparationIntent->IsValid() &&
          preparationIntent->outputPolicyAuthorityIdentity == outputPolicy->authorityIdentity &&
          preparationIntent->outputPolicyGeneration == outputPolicy->generation &&
          preparationIntent->desiredEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
          preparationIntent->desiredMode == KODI::VIDEO::VideoOutputMode::HDR_PQ &&
          requestedDescription->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
          requestedDescription->primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
          requestedDescription->transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
          requestedDescription->range == *snapshots->outputEnvironment.range &&
          requestedDescription->range == preparing.identity.output.range &&
          requestedDescription->staticMetadata.IsStructurallyValid() &&
          preparationIntent->presentationTargetGeneration == preparing.generation &&
          preparationIntent->presentationTargetIdentity == preparing.identity;
      if (!preparationIntentMatchesPolicy)
        return fail("pq_video_preparation_contract_mismatch");
    }
    else if (runtime.VideoGraph())
      return fail("pq_video_preparation_contract_unavailable");

    if (!requestedDescription->staticMetadata.IsStructurallyValid())
      return fail("pq_output_image_description_contract_invalid");

    output.presentationGeneration = preparing.generation.value;
    output.presentationTargetIdentity = preparing.identity;
    if (drawableGeneration != 0)
    {
      output.candidateImageDescription =
          m_prepareCandidateImageDescriptionForTesting
              ? m_prepareCandidateImageDescriptionForTesting(
                    runtime.OwnerInstanceIdentity(), runtime.Generation(),
                    {outputPolicy->authorityIdentity, outputPolicy->generation},
                    *requestedDescription, snapshot.surfaceIdentity,
                    KODI::WINDOWING::PresentationDrawableGeneration{drawableGeneration})
              : PrepareCandidatePqImageDescription(
                    runtime.OwnerInstanceIdentity(), runtime.Generation(),
                    {outputPolicy->authorityIdentity, outputPolicy->generation},
                    *requestedDescription, snapshot.surfaceIdentity,
                    KODI::WINDOWING::PresentationDrawableGeneration{drawableGeneration});
    }
    CLog::Log(LOGINFO,
              "VULKAN_OUTPUT_RESOLVE stage=PQ_INTERNAL status=SELECTED transfer=PQ "
              "primaries=BT2020 representation=VK_FORMAT_A2B10G10R10_UNORM_PACK32 "
              "presentation_format_status=NOT_YET_PREPARED attachment=UNREACHED "
              "authority={} policyGeneration={} runtimeGeneration={} boundPtaGeneration={} "
              "boundPtaSurface={} boundPtaDrawable={}",
              outputPolicy->authorityIdentity, outputPolicy->generation, runtime.Generation(),
              output.presentationGeneration, output.presentationTargetIdentity.surface.generation,
              output.presentationTargetIdentity.drawable.value);
    return output;
  }

  // A system-neutral SDR request is resolved entirely from this candidate's immutable facts.
  // Do not route it through the legacy output-preparation collector: that collector represents
  // the active video/output preparation and may correctly be empty after its predecessor retires.
  if (runtimeOutputRequest &&
      runtimeOutputRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY)
  {
    using namespace KODI::VIDEO;
    const auto& environment = runtime.OutputEnvironment();
    const auto* const surfaceOwner = runtime.WaylandTarget()
                                         ? runtime.WaylandTarget()->SurfaceOwner()
                                         : nullptr;
    if (!runtimeOutputRequest->IsValid() ||
        runtimeOutputRequest->domain != RuntimeOutputDomain::SDR ||
        runtimeOutputRequest->participants != RuntimeOutputParticipants::GUI_ONLY ||
        preparationIntent || runtime.VideoGraph() ||
        outputPolicy->encoding != OutputSurfaceEncoding::SDR ||
        outputPolicy->outputPrimaries != OutputColorPrimaries::BT709 || !environment ||
        !environment->HasAuthoritativeGuiFacts() || !environment->range ||
        !environment->guiReferenceWhiteNits || !preparation || !preparation->IsValid() ||
        preparation->mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 || !surfaceOwner ||
        surfaceOwner->SurfaceIdentity() != snapshot.surfaceIdentity ||
        !presentation.preparing ||
        presentation.preparing->identity.surface != snapshot.surfaceIdentity ||
        presentation.preparing->identity.drawable.value != drawableGeneration ||
        presentation.preparing->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
        presentation.preparing->identity.output.primaries != OutputColorPrimaries::BT709 ||
        presentation.preparing->identity.output.transfer != OutputColorTransfer::SDR ||
        presentation.preparing->identity.output.range != *environment->range ||
        presentation.preparing->identity.output.targetEncoding != OutputEncoding::SDR_BT709)
      return fail("gui_only_sdr_candidate_facts_invalid");

    const auto candidateIntent =
        outputPolicy->MakeRealizationIntent(*environment->guiReferenceWhiteNits);
    const VulkanOutputTransformInput transformInput{
        preparation->target,
        preparation->executionContext,
        preparation->extent,
        preparation->format,
        preparation->producedLayout,
        preparation->mode,
        true,
        true};
    if (!candidateIntent)
      return fail("gui_only_sdr_candidate_intent_invalid");
    const auto transform = ResolveVulkanGuiOnlySdrOutputTransformContract(
        transformInput, *candidateIntent, *environment->range, *environment,
        *runtimeOutputRequest);
    if (!transform.IsValid())
      return fail("gui_only_sdr_candidate_transform_invalid", static_cast<int>(transform.status));

    output.intent = *candidateIntent;
    output.contract = *transform.contract;
    output.runtimeOutputRequest = *runtimeOutputRequest;
    output.presentationGeneration = presentation.preparing->generation.value;
    output.presentationTargetIdentity = presentation.preparing->identity;
    output.outputPipelineApi = m_runtimeRecipe.outputPipelineApi;
    output.outputImageApi = m_runtimeRecipe.outputImageApi;
    output.outputOffscreenApi = m_runtimeRecipe.outputOffscreenApi;
    CLog::Log(LOGINFO,
              "VULKAN_OUTPUT_RESOLVE stage=GUI_ONLY_SDR_CANDIDATE status=SUCCESS "
              "requestGeneration={} runtimeGeneration={} presentationGeneration={} "
              "surfaceGeneration={} outputEnvironmentDisplay={} outputEnvironmentSettings={}",
              runtimeOutputRequest->generation, runtime.Generation(),
              output.presentationGeneration, surfaceOwner->SurfaceGeneration(),
              environment->displayGeneration, environment->settingsGeneration);
    return output;
  }

  if (!presentation.preparing && !presentation.active)
    return fail("presentation_target_missing");

  const auto presentationGeneration = presentation.preparing
                                          ? presentation.preparing->generation.value
                                          : presentation.active->generation.value;
  output.presentationGeneration = presentationGeneration;
  output.presentationTargetIdentity = presentation.preparing ? presentation.preparing->identity
                                                              : presentation.active->identity;

  if (!snapshots)
    return fail("video_color_policy_snapshot_unavailable");
  if (!snapshots->HasValidGenerations())
    return fail("video_color_policy_generations_invalid");
  if (!snapshots->hasOutputEnvironment)
    return fail("output_environment_unavailable");
  if (!snapshots->outputEnvironment.HasAuthoritativeGuiFacts())
    return fail("authoritative_gui_facts_unavailable");

  const auto& environment = snapshots->outputEnvironment;
  if (!environment.range)
    return fail("output_range_missing");

  using namespace KODI::VIDEO;
  const auto publication = VideoRenderTargetPreparationPublication{
      0,
      OutputPreparationAvailability::AVAILABLE,
      {},
      RenderFrameHandle::ReservedPresentation(),
      snapshots->renderer.generation,
      preparation->executionContext.contextGeneration,
      OutputEncoding::SDR_BT709,
      *environment.range,
      preparation->extent.width,
      preparation->extent.height,
      VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
      OutputPreparationSupport::UNSUPPORTED,
      true};
  const auto published =
      GetVideoOutputPreparationAuthority().PublishNextRenderTarget(publication);
  if (published.status != OutputPreparationPublicationStatus::PUBLISHED &&
      published.status != OutputPreparationPublicationStatus::UNCHANGED)
    return fail("render_target_publication_rejected", static_cast<int>(published.status));

  VideoOutputColorState desired;
  desired.encoding = OutputEncoding::SDR_BT709;
  desired.mode = VideoOutputMode::SDR;
  const OutputPresentationAuthorization authorization{
      OutputAuthorizationOwner::SYSTEM_NEUTRAL,
      {},
      RenderFrameHandle::ReservedPresentation(),
      snapshots->renderer.generation,
      snapshots->display.generation,
      snapshots->settings.generation,
      std::nullopt,
      std::nullopt};
  const VideoOutputPolicyContract policy{
      desired,
      snapshots->renderer.generation,
      snapshots->display.generation,
      snapshots->settings.generation,
      snapshots->outputEnvironment,
      ColorExecutionDisposition::REJECT,
      SafeFallbackExecution::NONE};
  auto& outputPreparationAuthority = GetVideoOutputPreparationAuthority();
  const auto prepared = outputPreparationAuthority.Prepare(
      authorization, desired, preparation->executionContext.contextGeneration,
      snapshots->outputEnvironment);
  if (!prepared.IsValid())
  {
    return fail("output_preparation_invalid",
                static_cast<int>(prepared.status));
  }
  const auto contracts = BuildVideoOutputContracts(policy, prepared.preparation);
  if (!contracts.IsValid())
    return fail("video_output_contracts_invalid", static_cast<int>(contracts.status));
  const VulkanOutputTransformInput transformInput{
      preparation->target,
      preparation->executionContext,
      preparation->extent,
      preparation->format,
      preparation->producedLayout,
      preparation->mode,
      true,
      true};
  const auto transform = ResolveVulkanOutputTransformContract(transformInput, contracts);
  if (!transform.IsValid())
    return fail("vulkan_output_transform_invalid", static_cast<int>(transform.status));
  output.contract = *transform.contract;
  const auto qualifiedIntent =
      outputPolicy->MakeRealizationIntent(contracts.contracts.gui.sdrReferenceWhiteNits);
  if (!qualifiedIntent)
    return fail("sdr_output_intent_invalid");
  output.intent = *qualifiedIntent;
  output.outputPipelineApi = m_runtimeRecipe.outputPipelineApi;
  output.outputImageApi = m_runtimeRecipe.outputImageApi;
  output.outputOffscreenApi = m_runtimeRecipe.outputOffscreenApi;
  CLog::Log(LOGINFO,
            "VULKAN_OUTPUT_RESOLVE drawable_generation={} drawable_extent={}x{} "
            "candidate_generation={} publication_generation={} presentation_generation={} "
            "stage=OUTPUT_RESOLVE status=SUCCESS",
            drawableGeneration, width, height, runtime.Generation(),
            published.publicationGeneration, presentationGeneration);
  return output;
}

VulkanRuntimePresentationEligibility CWinSystemWaylandVulkan::PresentationEligibility(
    const VulkanRuntimeBundle& candidate) const noexcept
{
  const auto policy = candidate.OutputPolicy();
  if (!policy || policy->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return candidate.PresentationEligibility();

  const auto& description = candidate.CandidateImageDescription();
  if (description)
  {
    const auto surface = GetNativeSurfaceSnapshotForRuntime();
    const auto authority = m_candidateImageDescriptionAuthorityForTesting.value_or(
        GetCandidateImageDescriptionAuthoritySnapshot());
    const auto drawable = surface && surface->geometry.drawableGeneration
                              ? *surface->geometry.drawableGeneration
                              : KODI::WINDOWING::PresentationDrawableGeneration{};
    if (!surface || !description->IsCurrent(
                        candidate.OwnerInstanceIdentity(), candidate.Generation(),
                        {policy->authorityIdentity, policy->generation},
                        surface->surfaceIdentity, drawable, authority))
    {
      static_cast<void>(description->MarkStale());
    }
  }

  // Renderer execution readiness is candidate-scoped and is not presentation ACTIVE. Keep the
  // SDR predecessor presentation-current until this exact candidate has produced and completed
  // a PQ output publication. The controller then advances the same candidate into the existing
  // presentation activation transaction.
  if (!candidate.HasCompletedPqOutputForPresentation())
    return VulkanRuntimePresentationEligibility::BLOCKED;

  // The candidate's packed-10 output and presentation contracts establish pre-commit
  // eligibility. The generation controller still owns the irreversible swapchain commit; this
  // candidate-owned image description does not claim that the surface has already been mutated.
  return candidate.PresentationEligibility();
}

bool CWinSystemWaylandVulkan::DestroyWindowSystem()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  if (!m_finalWindowDestructionPrepared && !PrepareWindowSystemDestruction())
    return false;
  UnregisterOutputEnvironmentSettingsCallback();
  return CWinSystemWayland::DestroyWindowSystem();
}

bool CWinSystemWaylandVulkan::DestroyRenderSystem()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  m_finalShutdownRequested = true;
  m_lastRuntimeShutdownProgress.reset();
  if (m_runtimeController)
  {
    m_runtimeController->RequestShutdown();
    const auto result = m_runtimeController->Progress();
    m_lastRuntimeShutdownProgress = result;
    return result == VulkanRuntimeGenerationProgress::SHUTDOWN &&
           CRenderSystemVulkan::DestroyRenderSystem();
  }
  return CRenderSystemVulkan::DestroyRenderSystem();
}

bool CWinSystemWaylandVulkan::PrepareWindowSystemDestruction()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  if (m_finalWindowDestructionPrepared)
    return true;

  m_finalShutdownRequested = true;
  if (m_runtimeController)
  {
    const auto result = m_runtimeController->ProgressFinalShutdown();
    m_lastRuntimeShutdownProgress = result;
    if (result != VulkanRuntimeGenerationProgress::SHUTDOWN)
    {
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed before window destruction progress={}",
                static_cast<int>(result));
      return false;
    }
  }

  if (!ConsumeFinalShutdownAuthorities())
  {
    CLog::Log(LOGERROR,
              "WAYLAND-VULKAN-SHUTDOWN terminal Foundation teardown was not authorized");
    return false;
  }

  if (!CRenderSystemVulkan::DestroyRenderSystem())
  {
    CLog::Log(LOGERROR, "WAYLAND-VULKAN-SHUTDOWN render-system retirement failed");
    return false;
  }

  // The Vulkan controller is now terminal, so this common Wayland boundary may revoke
  // ColorManager producers and drain their accepted owner work while the pump and surface live.
  if (!PrepareWaylandWindowDestruction())
    return false;

  m_finalWindowDestructionPrepared = true;
  return true;
}

bool CWinSystemWaylandVulkan::DestroyWindow()
{
  if (!m_finalWindowDestructionPrepared)
  {
    CLog::Log(LOGERROR,
              "WAYLAND-VULKAN-SHUTDOWN refusing native window destruction before terminal runtime");
    return false;
  }
  const auto destroyedSurface = GetPresentationSurfaceIdentity();
  const bool destroyed = CWinSystemWayland::DestroyWindow();
  if (destroyed)
    RetirePresentationTargetsAfterSurfaceDestruction();
  if (destroyed && destroyedSurface)
  {
    m_pqSurfaceActivation.ForgetDestroyedSurface(*destroyedSurface);
    m_pqSurfaceActivationOwner.reset();
  }
  return destroyed;
}

void CWinSystemWaylandVulkan::RetirePresentationTargetsAfterSurfaceDestruction() noexcept
{
  // At this point final runtime shutdown has completed and the Wayland base has destroyed the
  // native surface. Only now is it correct for the application-lifetime physical target
  // authority to leave ACTIVE. Video RenderManager shutdown intentionally does not do this.
  auto& authority = GetPresentationTargetAuthority();
  auto snapshot = authority.Snapshot();
  if (snapshot.preparing)
  {
    const bool exactUnpresentedInitial =
        m_unpresentedInitialActivationTicket &&
        m_unpresentedInitialActivationTicket->generation == snapshot.preparing->generation &&
        m_unpresentedInitialActivationTicket->identity == snapshot.preparing->identity;
    const auto result = exactUnpresentedInitial
                            ? authority.AbandonActivation(*m_unpresentedInitialActivationTicket)
                            : authority.MarkTerminal(snapshot.preparing->generation);
    if (result != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed to terminalize preparing presentation target "
                "generation={} result={}",
                snapshot.preparing->generation.value, static_cast<int>(result));
    else if (exactUnpresentedInitial)
      m_unpresentedInitialActivationTicket.reset();
  }

  snapshot = authority.Snapshot();
  if (snapshot.retiring)
  {
    const auto result = authority.MarkTerminal(snapshot.retiring->generation);
    if (result != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed to terminalize retiring presentation target "
                "generation={} result={}",
                snapshot.retiring->generation.value, static_cast<int>(result));
  }

  snapshot = authority.Snapshot();
  if (snapshot.active)
  {
    const auto generation = snapshot.active->generation;
    const auto retirement = authority.BeginRetirement(generation);
    if (retirement != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
    {
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed to begin terminal presentation-target "
                "retirement generation={} result={}",
                generation.value, static_cast<int>(retirement));
      return;
    }
    const auto terminal = authority.MarkTerminal(generation);
    if (terminal != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed to terminalize active presentation target "
                "generation={} result={}",
                generation.value, static_cast<int>(terminal));
  }
}

VulkanRuntimeShutdownWaitStatus CWinSystemWaylandVulkan::WaitForFinalShutdownOwnerTasks() noexcept
{
  if (!CheckRuntimeOwnerThread())
    return VulkanRuntimeShutdownWaitStatus::WOULD_DEADLOCK;
  switch (CWinEventsWayland::WaitForOwnerTasks())
  {
    case WaylandOwnerTaskWaitStatus::COMPLETE:
      return VulkanRuntimeShutdownWaitStatus::COMPLETE;
    case WaylandOwnerTaskWaitStatus::NO_PENDING_TASKS:
      return VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS;
    case WaylandOwnerTaskWaitStatus::OWNER_UNAVAILABLE:
      return VulkanRuntimeShutdownWaitStatus::OWNER_UNAVAILABLE;
    case WaylandOwnerTaskWaitStatus::ADMISSION_CLOSED:
      return VulkanRuntimeShutdownWaitStatus::OWNER_ADMISSION_CLOSED;
    case WaylandOwnerTaskWaitStatus::WOULD_DEADLOCK:
      return VulkanRuntimeShutdownWaitStatus::WOULD_DEADLOCK;
  }
  return VulkanRuntimeShutdownWaitStatus::OWNER_UNAVAILABLE;
}

bool CWinSystemWaylandVulkan::EnsureFinalShutdownAuthority(
    VulkanRuntimeBundle& runtime) noexcept
{
  if (!m_finalShutdownRequested || !CheckRuntimeOwnerThread() || !runtime.Foundation() ||
      (runtime.State() != VulkanRuntimeState::QUIESCING &&
       runtime.State() != VulkanRuntimeState::QUIESCENT &&
       runtime.State() != VulkanRuntimeState::RETIRING))
    return false;

  const auto& foundation = runtime.FoundationDomain();
  if (!foundation)
    return false;
  const auto existing = std::find_if(
      m_finalShutdownAuthorities.begin(), m_finalShutdownAuthorities.end(),
      [&foundation](const auto& entry) { return entry.foundation == foundation; });
  if (existing != m_finalShutdownAuthorities.end())
    return existing->authority && existing->authority->IsValid() &&
           existing->authority->Device() == foundation->Device().Get() &&
           existing->authority->ExecutionContext() == foundation->Device().ExecutionContext();

  auto attempt = foundation->Device().EstablishTerminalTeardownAuthority();
  if (attempt.status != VulkanDeviceTerminalTeardownStatus::AUTHORIZED || !attempt.authority)
  {
    CLog::Log(LOGERROR,
              "WAYLAND-VULKAN-SHUTDOWN terminal device authority failed status={} VkResult={}",
              static_cast<int>(attempt.status), static_cast<int>(attempt.result));
    return false;
  }

  FinalShutdownFoundationAuthority entry;
  entry.foundation = foundation;
  entry.authority = std::move(attempt.authority);
  m_finalShutdownAuthorities.emplace_back(std::move(entry));
  return true;
}

bool CWinSystemWaylandVulkan::AuthorizeFinalShutdownRuntime(
    VulkanRuntimeBundle& runtime) noexcept
{
  return EnsureFinalShutdownAuthority(runtime);
}

bool CWinSystemWaylandVulkan::HasFinalShutdownAuthority(
    const VulkanRuntimeBundle& runtime) const noexcept
{
  const auto& foundation = runtime.FoundationDomain();
  if (!foundation)
    return false;
  const auto existing = std::find_if(
      m_finalShutdownAuthorities.begin(), m_finalShutdownAuthorities.end(),
      [&foundation](const auto& entry) { return entry.foundation == foundation; });
  return existing != m_finalShutdownAuthorities.end() && existing->authority &&
         existing->authority->IsValid() &&
         existing->authority->Device() == foundation->Device().Get() &&
         existing->authority->ExecutionContext() == foundation->Device().ExecutionContext();
}

bool CWinSystemWaylandVulkan::FinalizeRuntimeForFinalShutdown(
    VulkanRuntimeBundle& runtime) noexcept
{
  if (!m_finalShutdownRequested || !CheckRuntimeOwnerThread() ||
      !runtime.IsCandidateImageDescriptionRetirementTerminal())
    return false;
  const auto& foundation = runtime.FoundationDomain();
  if (!foundation)
    return false;
  const auto authority = std::find_if(
      m_finalShutdownAuthorities.begin(), m_finalShutdownAuthorities.end(),
      [&foundation](const auto& entry) { return entry.foundation == foundation; });
  return authority != m_finalShutdownAuthorities.end() && authority->authority &&
         runtime.FinalizeForTerminalShutdown(*authority->authority);
}

bool CWinSystemWaylandVulkan::ConsumeFinalShutdownAuthorities() noexcept
{
  for (auto& entry : m_finalShutdownAuthorities)
  {
    if (entry.consumed)
      continue;
    if (!entry.foundation || !entry.authority || !entry.authority->IsValid() ||
        !entry.foundation->ConsumeTerminalTeardownAuthority(*entry.authority))
      return false;
    entry.authority.reset();
    entry.consumed = true;
  }
  m_finalShutdownAuthorities.clear();
  return true;
}

std::optional<VulkanNativeRuntimeSnapshot> CWinSystemWaylandVulkan::AcquireSnapshot() noexcept
{
  const auto snapshot = GetNativeSurfaceSnapshotForRuntime();
  if (!snapshot || !snapshot->geometry.drawableGeneration)
    return std::nullopt;
  std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> physicalDevice =
      m_runtimeRecipe.foundation.expectedIdentity;
  if (m_runtimeController)
  {
    const auto* active = m_runtimeController->CurrentExecutionRuntime();
    if (active && active->Foundation())
      physicalDevice = active->Foundation()->Device().ExecutionContext().physicalDevice;
  }
  const auto environment = GetVideoColorPolicyAuthority().GetPublished();
  if (!environment || !environment->hasOutputEnvironment)
    return std::nullopt;
  if (m_nativeRuntimeSnapshotForTesting)
  {
    auto testSnapshot = *m_nativeRuntimeSnapshotForTesting;
    testSnapshot.physicalDeviceIdentity = physicalDevice;
    testSnapshot.outputEnvironmentIdentity = environment->outputEnvironment.Identity();
    return testSnapshot;
  }
  return VulkanNativeRuntimeSnapshot{
      snapshot->display,
      snapshot->surface,
      snapshot->surfaceIdentity,
      *snapshot->geometry.drawableGeneration,
      snapshot->geometry,
      {static_cast<uint32_t>(snapshot->geometry.drawableExtent.Width()),
       static_cast<uint32_t>(snapshot->geometry.drawableExtent.Height())},
      physicalDevice,
      environment->outputEnvironment.Identity()};
}

std::optional<WaylandNativeSurfaceSnapshot>
CWinSystemWaylandVulkan::GetNativeSurfaceSnapshotForRuntime() const
{
  if (m_nativeRuntimeSnapshotForTesting)
  {
    const auto& snapshot = *m_nativeRuntimeSnapshotForTesting;
    return WaylandNativeSurfaceSnapshot{snapshot.display, snapshot.surface,
                                        snapshot.surfaceIdentity, snapshot.geometry,
                                        std::nullopt, 0};
  }
  return GetVulkanNativeSurfaceSnapshot();
}

KODI::VIDEO::PresentationTargetCoordinatorSnapshot
CWinSystemWaylandVulkan::ObservePresentationTargets() const
{
  return GetPresentationTargetAuthority().Snapshot();
}

VulkanNativeRuntimeBuilderResult CWinSystemWaylandVulkan::BuildCandidate(
    const VulkanNativeRuntimeRecipe& recipe,
    const VulkanNativeRuntimeSnapshot& snapshot,
    VulkanRuntimeBundle* predecessor) noexcept
{
  if (!m_outputPolicyAuthority.IsCurrent(recipe.outputPolicy))
  {
    const auto currentPolicy = m_outputPolicyAuthority.Current();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-RUNTIME-ADMISSION-REJECT reason=OUTPUT_POLICY_NOT_CURRENT "
        "recipePolicy={}:{}:{}/{} currentPolicy={}:{}:{}/{} owner={} runtime={} drawable={}",
        recipe.outputPolicy.authorityIdentity, recipe.outputPolicy.generation,
        static_cast<int>(recipe.outputPolicy.encoding),
        static_cast<int>(recipe.outputPolicy.outputPrimaries), currentPolicy.authorityIdentity,
        currentPolicy.generation, static_cast<int>(currentPolicy.encoding),
        static_cast<int>(currentPolicy.outputPrimaries),
        predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
        predecessor ? predecessor->Generation() : 0, snapshot.drawableGeneration.value);
    VulkanNativeRuntimeBuilderResult result;
    result.status = VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS;
    return result;
  }
  const auto environment = GetVideoColorPolicyAuthority().GetPublished();
  if (!environment || !environment->hasOutputEnvironment ||
      environment->outputEnvironment.Identity() != recipe.outputEnvironment.Identity() ||
      snapshot.outputEnvironmentIdentity != recipe.outputEnvironment.Identity())
  {
    const auto publishedIdentity =
        environment && environment->hasOutputEnvironment
            ? environment->outputEnvironment.Identity()
            : KODI::VIDEO::OutputEnvironmentIdentity{};
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-RUNTIME-ADMISSION-REJECT reason=OUTPUT_ENVIRONMENT_NOT_CURRENT "
        "publishedPresent={} publishedHasEnvironment={} recipeEnvironment={}:{} "
        "publishedEnvironment={}:{} snapshotEnvironment={}:{} owner={} runtime={} drawable={}",
        environment.has_value(), environment && environment->hasOutputEnvironment,
        recipe.outputEnvironment.Identity().displayGeneration,
        recipe.outputEnvironment.Identity().settingsGeneration, publishedIdentity.displayGeneration,
        publishedIdentity.settingsGeneration, snapshot.outputEnvironmentIdentity.displayGeneration,
        snapshot.outputEnvironmentIdentity.settingsGeneration,
        predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
        predecessor ? predecessor->Generation() : 0, snapshot.drawableGeneration.value);
    VulkanNativeRuntimeBuilderResult result;
    result.status = VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS;
    return result;
  }
  auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot,
      [this, &recipe](VulkanRuntimeBundle& candidate, const VulkanNativeRuntimeSnapshot& fresh)
          -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
        const WaylandNativeSurfaceSnapshot waylandSnapshot{
            fresh.display, fresh.surface, fresh.surfaceIdentity, fresh.geometry, std::nullopt, 0};
        auto output = BuildOutputRealizationInput(candidate, waylandSnapshot,
                                                  recipe.videoOutputPreparationIntent,
                                                  recipe.runtimeOutputRequest);
        if (output && m_configureOutputApisForTesting)
          m_configureOutputApisForTesting(*output);
        return output;
      }, m_nativeRuntimeApisForTesting.value_or(VulkanNativeRuntimeApis{}), predecessor);

  // Project the already-created candidate resources into the generic
  // pre-correlation S/I/G preparation collector. These facts are scoped to
  // this exact runtime/PTA preparation and never replace the ACTIVE tuple.
  if (result.Succeeded() && result.bundle && recipe.videoOutputPreparationIntent)
  {
    using namespace KODI::VIDEO;
    const auto& intent = *recipe.videoOutputPreparationIntent;
    const auto& wayland = result.bundle->WaylandTarget();
    const auto& pq = result.bundle->PqOutputContract();
    const auto& descriptionOwner = result.bundle->CandidateImageDescription();
    const auto* composition = result.bundle->CompositionGraph();
    const auto compositionPreparation = composition
                                            ? composition->ObserveTargetPreparation()
                                            : std::nullopt;
    const auto& environment = result.bundle->OutputEnvironment();

    bool published{false};
    if (intent.IsValid() && wayland && pq && pq->IsValid() && descriptionOwner && composition &&
        compositionPreparation && compositionPreparation->IsValid() && environment &&
        environment->HasAuthoritativeGuiFacts() && environment->range &&
        environment->guiReferenceWhiteNits &&
        wayland->PreparedPqPresentationRepresentation() &&
        wayland->Realization().surfaceEncoding == OutputSurfaceEncoding::PQ &&
        wayland->Realization().primaries == OutputColorPrimaries::BT2020 &&
        wayland->Realization().transfer == OutputColorTransfer::PQ &&
        wayland->Realization().range == *environment->range &&
        wayland->Realization().channelDepth == pq->channelDepth &&
        compositionPreparation->mode ==
            KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    {
      const auto description = descriptionOwner->GetSnapshot();
      const auto policy = result.bundle->OutputPolicy();
      const bool descriptionMatches =
          description.state == WaylandCandidateImageDescriptionState::READY &&
          description.preparedResourceGeneration != 0 && description.parameters &&
          description.identity.runtimeCandidate == result.bundle->OwnerInstanceIdentity() &&
          description.identity.runtimeGeneration == result.bundle->Generation() && policy &&
          description.identity.outputPolicy ==
              OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} &&
          description.identity.surface == intent.presentationTargetIdentity.surface &&
          description.identity.drawable == intent.presentationTargetIdentity.drawable &&
          HasSameOutputImageDescriptionContract(*description.parameters,
                                                *intent.outputImageDescription);
      const bool candidateGeometryMatches =
          compositionPreparation->poolGeneration != 0 &&
          composition->WorkingDomain().mode ==
              KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
          composition->WorkingDomain().policy ==
              OutputPolicyGenerationIdentity{policy ? policy->authorityIdentity : 0,
                                             policy ? policy->generation : 0} &&
          composition->ExecutionContext() == compositionPreparation->executionContext;
      if (descriptionMatches && candidateGeometryMatches && policy &&
          policy->authorityIdentity == intent.outputPolicyAuthorityIdentity &&
          policy->generation == intent.outputPolicyGeneration)
      {
        const VideoOutputPreparationCandidateScope scope{
            intent.sourceIdentity,
            intent.intentGeneration,
            intent.rendererPolicyGeneration,
            intent.displayPolicyGeneration,
            intent.settingsPolicyGeneration,
            intent.presentationTargetGeneration,
            intent.presentationTargetIdentity,
            result.bundle->OwnerInstanceIdentity(),
            result.bundle->Generation(),
            {policy->authorityIdentity, policy->generation},
            environment->Identity(),
            compositionPreparation->executionContext.contextGeneration,
            description.preparedResourceGeneration,
            intent.desiredOutputState};
        auto& authority = GetVideoOutputPreparationAuthority();
        const auto previousScope = authority.CandidateScope();
        if (previousScope && *previousScope != scope)
        {
          if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
              gui->ready->resource.generation == previousScope->runtimeGeneration)
            static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
          static_cast<void>(authority.RevokeCandidate(*previousScope));
        }
        if (scope.IsValid() && authority.BeginCandidate(scope))
        {
          const auto metadata = *description.parameters;
          const OutputPreparationSupport staticMetadata =
              metadata.staticMetadata.masteringDisplay || metadata.staticMetadata.contentLight
                  ? OutputPreparationSupport::SUPPORTED
                  : OutputPreparationSupport::UNSUPPORTED;
          const OutputSurfacePreparationPublication surface{
              1, OutputPreparationAvailability::AVAILABLE, wayland->Realization().surfaceEncoding,
              wayland->Realization().channelDepth, wayland->Realization().range,
              OutputPreparationSupport::UNSUPPORTED};
          const OutputImageDescriptionPreparationPublication imageDescription{
              1, OutputPreparationAvailability::AVAILABLE, metadata.encoding, metadata.primaries,
              metadata.transfer, metadata.range, staticMetadata,
              OutputPreparationSupport::UNSUPPORTED, description.preparedResourceGeneration,
              OutputMetadataPreparationKind::PREPARED_RESOURCE};
          const GuiCompositePreparationPublication gui{
              1, OutputPreparationAvailability::AVAILABLE, GuiCompositeEncoding::SDR_IN_PQ,
              *environment->guiReferenceWhiteNits, *environment->range,
              OutputPreparationSupport::UNSUPPORTED, result.bundle->Generation()};
          const auto surfaceResult = authority.PublishCandidateSurface(scope, surface);
          const auto imageDescriptionResult =
              authority.PublishCandidateImageDescription(scope, imageDescription);
          const auto guiResult = authority.PublishCandidateGui(scope, gui);
          published = surfaceResult.status == OutputPreparationPublicationStatus::PUBLISHED &&
                      imageDescriptionResult.status ==
                          OutputPreparationPublicationStatus::PUBLISHED &&
                      guiResult.status == OutputPreparationPublicationStatus::PUBLISHED;
          if (!published)
            static_cast<void>(authority.RevokeCandidate(scope));
        }
      }
    }
    if (!published)
      CLog::Log(LOGWARNING,
                "VULKAN-VIDEO-CANDIDATE-QUALIFICATION state=WAIT reason=PREPARING_S_I_G_"
                "RESOURCE_UNAVAILABLE owner={} runtimeGeneration={} intent={}",
                result.bundle->OwnerInstanceIdentity().value, result.bundle->Generation(),
                intent.intentGeneration);
  }
  return result;
}

bool CWinSystemWaylandVulkan::CanPrepareSuccessorWhileActive(
    const VulkanRuntimeBundle& active,
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto reportGate = [&](const char* result, const char* reason, bool routesEvaluated,
                              bool routePqTransition,
                              bool routePqPreparation, bool routePqParticipant,
                              bool routeSdrEnvironment, bool routeNonVideo) {
    std::vector<uint64_t> key;
    key.reserve(64);
    const auto appendTarget = [&](const auto& target) {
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
    appendTarget(presentation.active);
    appendTarget(presentation.preparing);
    appendTarget(presentation.retiring);
    key.push_back(active.OwnerInstanceIdentity().value);
    key.push_back(active.Generation());
    key.push_back(active.OutputPresentationTargetGeneration());
    key.push_back(active.OutputPresentationTargetIdentity().surface.generation);
    key.push_back(active.OutputPresentationTargetIdentity().drawable.value);
    key.push_back(active.IsActive());
    key.push_back(active.CanAcceptNewWork());
    key.push_back(desired.outputPolicy.authorityIdentity);
    key.push_back(desired.outputPolicy.generation);
    key.push_back(static_cast<uint64_t>(desired.outputPolicy.encoding));
    key.push_back(static_cast<uint64_t>(desired.outputPolicy.outputPrimaries));
    key.push_back(desired.videoRequest.has_value());
    key.push_back(desired.videoOutputPreparationIntent.has_value());
    if (desired.videoOutputPreparationIntent)
    {
      const auto& intent = *desired.videoOutputPreparationIntent;
      key.push_back(intent.sourceIdentity.epoch);
      key.push_back(intent.sourceIdentity.timelineGeneration);
      key.push_back(intent.rendererLifecycleGeneration);
      key.push_back(intent.rendererExecutionGeneration);
      key.push_back(intent.rendererPolicyGeneration);
      key.push_back(intent.displayPolicyGeneration);
      key.push_back(intent.settingsPolicyGeneration);
      key.push_back(intent.presentationTargetGeneration.value);
      key.push_back(intent.presentationTargetIdentity.surface.generation);
      key.push_back(intent.presentationTargetIdentity.drawable.value);
    }
    key.push_back(routePqTransition);
    key.push_back(routePqPreparation);
    key.push_back(routePqParticipant);
    key.push_back(routeSdrEnvironment);
    key.push_back(routeNonVideo);
    key.push_back(routesEvaluated);
    for (const char* cursor = result; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
    for (const char* cursor = reason; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
    if (key == m_lastSuccessorGateDiagnostic)
      return;
    m_lastSuccessorGateDiagnostic = std::move(key);

    const auto generation = [](const auto& target) {
      return target ? target->generation.value : uint64_t{0};
    };
    const auto surfaceGeneration = [](const auto& target) {
      return target ? target->identity.surface.generation : uint64_t{0};
    };
    const auto drawable = [](const auto& target) {
      return target ? target->identity.drawable.value : uint64_t{0};
    };
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-SUCCESSOR-GATE result={} reason={} runtimeOwner={} runtimeGeneration={} "
        "runtimePta={}/{}:{} ptaActive={}/{}:{} ptaPreparing={}/{}:{} ptaRetiring={}/{}:{} "
        "desiredPolicy={}/{}/{} videoRequest={} preparation={} prepSource={}:{} prepTarget={}/{}:{} "
        "routesEvaluated={} routes={}/{}/{}/{}/{} "
        "ptaActiveOutput={}/{}/{}/{}/{} ptaPreparingOutput={}/{}/{}/{}/{} "
        "ptaRetiringOutput={}/{}/{}/{}/{}",
        result, reason, active.OwnerInstanceIdentity().value, active.Generation(),
        active.OutputPresentationTargetGeneration(),
        active.OutputPresentationTargetIdentity().surface.generation,
        active.OutputPresentationTargetIdentity().drawable.value, generation(presentation.active),
        surfaceGeneration(presentation.active), drawable(presentation.active),
        generation(presentation.preparing), surfaceGeneration(presentation.preparing),
        drawable(presentation.preparing), generation(presentation.retiring),
        surfaceGeneration(presentation.retiring), drawable(presentation.retiring),
        static_cast<int>(desired.outputPolicy.encoding),
        static_cast<int>(desired.outputPolicy.outputPrimaries), desired.outputPolicy.generation,
        desired.videoRequest.has_value(), desired.videoOutputPreparationIntent.has_value(),
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->sourceIdentity.epoch
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->sourceIdentity.timelineGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->presentationTargetGeneration.value
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->presentationTargetIdentity.surface.generation
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->presentationTargetIdentity.drawable.value
            : 0,
        routesEvaluated, routePqTransition, routePqPreparation, routePqParticipant,
        routeSdrEnvironment, routeNonVideo,
        presentation.active ? static_cast<int>(presentation.active->identity.output.surfaceEncoding)
                            : -1,
        presentation.active ? static_cast<int>(presentation.active->identity.output.primaries) : -1,
        presentation.active ? static_cast<int>(presentation.active->identity.output.transfer) : -1,
        presentation.active ? static_cast<int>(presentation.active->identity.output.range) : -1,
        presentation.active ? static_cast<int>(presentation.active->identity.output.targetEncoding)
                            : -1,
        presentation.preparing
            ? static_cast<int>(presentation.preparing->identity.output.surfaceEncoding)
            : -1,
        presentation.preparing ? static_cast<int>(presentation.preparing->identity.output.primaries)
                               : -1,
        presentation.preparing ? static_cast<int>(presentation.preparing->identity.output.transfer)
                               : -1,
        presentation.preparing ? static_cast<int>(presentation.preparing->identity.output.range) : -1,
        presentation.preparing
            ? static_cast<int>(presentation.preparing->identity.output.targetEncoding)
            : -1,
        presentation.retiring ? static_cast<int>(presentation.retiring->identity.output.surfaceEncoding)
                              : -1,
        presentation.retiring ? static_cast<int>(presentation.retiring->identity.output.primaries)
                              : -1,
        presentation.retiring ? static_cast<int>(presentation.retiring->identity.output.transfer)
                              : -1,
        presentation.retiring ? static_cast<int>(presentation.retiring->identity.output.range) : -1,
        presentation.retiring
            ? static_cast<int>(presentation.retiring->identity.output.targetEncoding)
            : -1);
  };
  const auto reject = [&](const char* reason) {
    reportGate("BLOCKED", reason, false, false, false, false, false, false);
    return false;
  };
  if (!CheckRuntimeOwnerThread())
    return reject("WRONG_OWNER_THREAD");
  if (!active.IsActive())
    return reject("RUNTIME_NOT_ACTIVE");
  if (!active.CanAcceptNewWork())
    return reject("RUNTIME_NOT_ACCEPTING_WORK");
  if (!active.Foundation() || !active.FoundationDomain())
    return reject("FOUNDATION_UNAVAILABLE");
  if (active.Foundation()->Device().Get() == VK_NULL_HANDLE)
    return reject("DEVICE_UNAVAILABLE");
  // Exactly one presentation graph is built for a realized output domain. SDR uses the
  // ordinary graph; PQ uses the PQ graph. A physically active PQ predecessor is still a
  // valid presentation owner while an SDR GUI-only successor is prepared beside it.
  if (!active.PresentationGraph() && !active.PqPresentationGraph())
    return reject("PRESENTATION_GRAPH_UNAVAILABLE");
  if (!active.WaylandTarget() || !active.WaylandTarget()->Target().IsReady())
    return reject("WAYLAND_TARGET_NOT_READY");
  if (!active.WaylandTarget()->SurfaceDomain())
    return reject("SURFACE_DOMAIN_UNAVAILABLE");
  if (!active.RealizationKey())
    return reject("REALIZATION_KEY_UNAVAILABLE");

  const auto* surface = active.WaylandTarget()->SurfaceOwner();
  const auto& activePolicy = active.OutputPolicy();
  const auto& activeEnvironment = active.OutputEnvironment();

  const bool pqVideoSuccessor = desired.outputTransitionCorrelation &&
                                desired.outputTransitionCorrelation->IsValid() &&
                                desired.videoRequest && activePolicy &&
                                activePolicy->encoding ==
                                    KODI::VIDEO::OutputSurfaceEncoding::SDR &&
                                desired.outputPolicy.IsValid() &&
                                desired.outputPolicy.encoding ==
                                    KODI::VIDEO::OutputSurfaceEncoding::PQ &&
                                desired.outputPolicy.outputPrimaries ==
                                    KODI::VIDEO::OutputColorPrimaries::BT2020 &&
                                !active.OutputTransitionProvenance();

  const bool pqVideoPreparationSuccessor =
      desired.videoOutputPreparationIntent &&
      desired.videoOutputPreparationIntent->IsValid() && !desired.outputTransitionCorrelation &&
      presentation.preparing &&
      desired.videoOutputPreparationIntent->presentationTargetGeneration ==
          presentation.preparing->generation &&
      desired.videoOutputPreparationIntent->presentationTargetIdentity ==
          presentation.preparing->identity &&
      desired.videoRequest && activePolicy &&
      activePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      desired.outputPolicy.IsValid() &&
      desired.outputPolicy.encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      desired.outputPolicy.outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      desired.videoOutputPreparationIntent->outputPolicyAuthorityIdentity ==
          desired.outputPolicy.authorityIdentity &&
      desired.videoOutputPreparationIntent->outputPolicyGeneration ==
          desired.outputPolicy.generation &&
      !active.OutputTransitionProvenance();

  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto currentApplicationRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
  const auto& preparationIntent = desired.videoOutputPreparationIntent;
  bool preparationRequestCurrent{false};
  if (preparationIntent && m_renderManager)
  {
    KODI::VIDEO::VideoOutputPreparationRequest request;
    request.sourceIdentity = preparationIntent->sourceIdentity;
    request.intentGeneration = preparationIntent->intentGeneration;
    request.rendererLifecycleGeneration = preparationIntent->rendererLifecycleGeneration;
    request.rendererExecutionGeneration = preparationIntent->rendererExecutionGeneration;
    request.rendererPolicyGeneration = preparationIntent->rendererPolicyGeneration;
    request.displayPolicyGeneration = preparationIntent->displayPolicyGeneration;
    request.settingsPolicyGeneration = preparationIntent->settingsPolicyGeneration;
    request.desiredOutputState = preparationIntent->desiredOutputState;
    request.desiredEncoding = preparationIntent->desiredEncoding;
    request.desiredMode = preparationIntent->desiredMode;
    request.outputImageDescription = preparationIntent->outputImageDescription;
    request.outputProcessingIntent = preparationIntent->outputProcessingIntent;
    const bool processingIntentCurrent =
        !preparationIntent->outputProcessingIntent ||
        (currentApplicationRequest &&
         preparationIntent->outputProcessingIntent->applicationRequest ==
             *currentApplicationRequest &&
         m_renderManager->IsRuntimeContentRequirementPublicationCurrent(
             preparationIntent->outputProcessingIntent->sourceRequirement));
    preparationRequestCurrent = processingIntentCurrent &&
                                m_renderManager->IsVideoOutputPreparationRequestCurrent(request);
  }

  // A video participant can join an already-PQ GUI without changing the physical output
  // encoding. Keep this separate from the SDR-predecessor PQ route above: the exact application
  // request, current renderer preparation, ACTIVE target owner, and fresh PREPARING target all
  // have to agree before this route may stage a candidate beside the predecessor.
  const bool pqVideoParticipantSuccessor =
      desired.runtimeOutputRequest && desired.runtimeOutputRequest->IsValid() &&
      currentApplicationRequest == desired.runtimeOutputRequest &&
      desired.runtimeOutputRequest->domain == RuntimeOutputDomain::HDR &&
      desired.runtimeOutputRequest->participants == RuntimeOutputParticipants::VIDEO_GUI &&
      preparationIntent && preparationIntent->IsValid() && preparationRequestCurrent &&
      !desired.outputTransitionCorrelation && desired.videoRequest && activePolicy &&
      activePolicy->encoding == OutputSurfaceEncoding::PQ &&
      activePolicy->outputPrimaries == OutputColorPrimaries::BT2020 &&
      desired.outputPolicy.IsValid() && desired.outputPolicy.encoding == OutputSurfaceEncoding::PQ &&
      desired.outputPolicy.outputPrimaries == OutputColorPrimaries::BT2020 &&
      preparationIntent->desiredEncoding == OutputEncoding::PQ_BT2020 &&
      preparationIntent->desiredMode == VideoOutputMode::HDR_PQ &&
      preparationIntent->outputPolicyAuthorityIdentity == desired.outputPolicy.authorityIdentity &&
      preparationIntent->outputPolicyGeneration == desired.outputPolicy.generation &&
      presentation.active &&
      presentation.active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
      presentation.active->useAdmission == PresentationTargetUseAdmission::OPEN &&
      presentation.active->identity == active.OutputPresentationTargetIdentity() &&
      presentation.active->generation.value == active.OutputPresentationTargetGeneration() &&
      presentation.active->identity.output.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      presentation.active->identity.output.primaries == OutputColorPrimaries::BT2020 &&
      presentation.preparing &&
      presentation.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
      presentation.preparing->useAdmission == PresentationTargetUseAdmission::CLOSED &&
      preparationIntent->presentationTargetGeneration == presentation.preparing->generation &&
      preparationIntent->presentationTargetIdentity == presentation.preparing->identity &&
      presentation.preparing->identity.surface == snapshot.surfaceIdentity &&
      snapshot.geometry.drawableGeneration &&
      presentation.preparing->identity.drawable == *snapshot.geometry.drawableGeneration &&
      presentation.preparing->identity.output.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      presentation.preparing->identity.output.primaries == OutputColorPrimaries::BT2020 &&
      presentation.preparing->identity.output.transfer == OutputColorTransfer::PQ &&
      presentation.preparing->identity.output.targetEncoding == OutputEncoding::PQ_BT2020 &&
      active.OwnerInstanceIdentity().IsValid() && active.Generation() != 0 &&
      m_runtimeController &&
      m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          presentation.active->generation, presentation.active->identity) == &active;

  // An output-environment refresh does not require the current SDR video
  // generation to stop accepting work before its successor can be prepared.
  // The physical output policy is unchanged; only the immutable environment
  // facts consumed by the replacement generation differ. Keep the current
  // runtime authoritative until the replacement is fully prepared, then let
  // the existing staged-successor activation transaction close admission,
  // quiesce the predecessor and publish the successor atomically.
  const bool sdrEnvironmentVideoSuccessor =
      (!desired.outputTransitionCorrelation ||
       desired.outputTransitionCorrelation->IsValid()) &&
      desired.videoRequest &&
      active.VideoGraph() &&
      activePolicy &&
      activePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      activePolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
      desired.outputPolicy.IsValid() &&
      desired.outputPolicy == *activePolicy &&
      activeEnvironment &&
      activeEnvironment->HasAuthoritativeGuiFacts() &&
      desired.outputEnvironment.Identity().IsValid() &&
      activeEnvironment->Identity() != desired.outputEnvironment.Identity() &&
      desired.outputEnvironment.HasAuthoritativeGuiFacts() &&
      desired.outputEnvironment.range == activeEnvironment->range &&
      desired.outputEnvironment.guiReferenceWhiteNits ==
          activeEnvironment->guiReferenceWhiteNits;

  // A GUI-only RuntimeOutputRequest is an exact output transition even when its predecessor
  // runtime itself carries the provenance of an earlier transition. Keep that predecessor
  // usable while the new SDR/PQ candidate is staged and admitted through the coordinator; do
  // not fall back to an uncorrelated replacement transaction.
  const auto preparingMatchesRequest = [&]() {
    if (!desired.runtimeOutputRequest || !desired.runtimeOutputRequest->IsValid() ||
        desired.runtimeOutputRequest->participants != RuntimeOutputParticipants::GUI_ONLY ||
        desired.videoRequest || desired.videoOutputPreparationIntent ||
        desired.outputTransitionCorrelation || !presentation.preparing)
      return false;
    const bool hdr = desired.runtimeOutputRequest->domain == RuntimeOutputDomain::HDR;
    const bool sdr = desired.runtimeOutputRequest->domain == RuntimeOutputDomain::SDR;
    if ((!hdr && !sdr) || !desired.outputPolicy.IsValid() ||
        desired.outputPolicy.encoding !=
            (hdr ? KODI::VIDEO::OutputSurfaceEncoding::PQ
                 : KODI::VIDEO::OutputSurfaceEncoding::SDR) ||
        desired.outputPolicy.outputPrimaries !=
            (hdr ? KODI::VIDEO::OutputColorPrimaries::BT2020
                 : KODI::VIDEO::OutputColorPrimaries::BT709))
      return false;
    const auto& target = *presentation.preparing;
    return snapshot.geometry.drawableGeneration &&
           target.identity.surface == snapshot.surfaceIdentity &&
           target.identity.drawable == *snapshot.geometry.drawableGeneration &&
           target.identity.output.surfaceEncoding == desired.outputPolicy.encoding &&
           target.identity.output.primaries == desired.outputPolicy.outputPrimaries &&
           target.identity.output.transfer ==
               (hdr ? KODI::VIDEO::OutputColorTransfer::PQ
                    : KODI::VIDEO::OutputColorTransfer::SDR) &&
           target.identity.output.targetEncoding ==
               (hdr ? KODI::VIDEO::OutputEncoding::PQ_BT2020
                    : KODI::VIDEO::OutputEncoding::SDR_BT709);
  };
  const bool guiOnlyRuntimeOutputSuccessor = preparingMatchesRequest();

  // Renderer shutdown revokes the producer and removes video intent from the
  // recipe. The current bundle may retain an idle video graph until its normal
  // runtime replacement/retirement boundary; that graph is not evidence of a
  // live producer and must not turn a system-neutral environment refresh into
  // an SDR video-environment successor.
  const bool existingNonVideoSuccessor =
      !desired.outputTransitionCorrelation && !desired.videoRequest &&
      ((!active.VideoGraph() || m_renderManager == nullptr) ||
       guiOnlyRuntimeOutputSuccessor);
  if (!surface || !surface->IsValid() || surface->Display() != snapshot.display ||
      surface->WaylandSurface() != snapshot.surface ||
      surface->SurfaceIdentity() != snapshot.surfaceIdentity)
  {
    reportGate("BLOCKED", "ACTIVE_SURFACE_MISMATCH", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (desired.foundation.display != snapshot.display || desired.surface != snapshot.surface ||
      desired.surfaceIdentity != snapshot.surfaceIdentity)
  {
    reportGate("BLOCKED", "DESIRED_SURFACE_MISMATCH", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (active.OutputTransitionProvenance() && !guiOnlyRuntimeOutputSuccessor &&
      !pqVideoParticipantSuccessor)
  {
    reportGate("BLOCKED", "ACTIVE_TRANSITION_PROVENANCE_PRESENT", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (!pqVideoSuccessor && !pqVideoPreparationSuccessor && !pqVideoParticipantSuccessor &&
      !sdrEnvironmentVideoSuccessor && !existingNonVideoSuccessor)
  {
    reportGate("BLOCKED", "NO_QUALIFIED_SUCCESSOR_ROUTE", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }

  if (sdrEnvironmentVideoSuccessor)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-STAGING route=SDR_ENVIRONMENT_SUCCESSOR "
        "activeGeneration={} policy={}/{} environmentChanged=true",
        active.Generation(),
        static_cast<int>(activePolicy->encoding),
        static_cast<int>(activePolicy->outputPrimaries));
  }

  const auto physicalDevice = active.Foundation()->Device().ExecutionContext().physicalDevice;
  if (!physicalDevice.IsValid() ||
      (desired.foundation.expectedIdentity &&
       *desired.foundation.expectedIdentity != physicalDevice) ||
      (snapshot.physicalDeviceIdentity && *snapshot.physicalDeviceIdentity != physicalDevice))
  {
    reportGate("BLOCKED", "PHYSICAL_DEVICE_IDENTITY_MISMATCH", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }

  // The active runtime must still be the current surface/drawable/presentation realization.
  // This is freshness needed to keep S1 render-admissible, not a successor-selection key.
  const auto activeSnapshotKey = MakeVulkanRuntimeRealizationKey(snapshot, physicalDevice);
  if (!activeSnapshotKey || *activeSnapshotKey != *active.RealizationKey())
  {
    reportGate("BLOCKED", "ACTIVE_REALIZATION_STALE", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }

  // CreateFromRecipe shares these exact strong lifetime authorities when the device and
  // surface identities above match. Candidate graphs and image pools are then separately
  // allocated; their preparation path does not submit command-pool work or create a swapchain.
  reportGate("ALLOWED", "QUALIFIED_COEXISTENCE", true, pqVideoSuccessor,
             pqVideoPreparationSuccessor, pqVideoParticipantSuccessor,
             sdrEnvironmentVideoSuccessor,
             existingNonVideoSuccessor);
  return true;
}

KODI::RENDERING::VULKAN::CandidateBuildReadiness
CWinSystemWaylandVulkan::EvaluateCandidateBuildReadiness(
    const VulkanRuntimeBundle& active,
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  using namespace KODI::VIDEO;

  static_cast<void>(snapshot);

  const auto& activePolicy = active.OutputPolicy();
  const auto& activeEnvironment = active.OutputEnvironment();

  // This is a readiness gate, not a coexistence/route-selection gate.
  // Keep the current SDR runtime authoritative while persistent preparation
  // facts are recollected for the new collector qualification.
  const bool sdrEnvironmentVideoSuccessor =
      (!desired.outputTransitionCorrelation ||
       desired.outputTransitionCorrelation->IsValid()) &&
      desired.videoRequest &&
      active.VideoGraph() &&
      activePolicy &&
      activePolicy->encoding == OutputSurfaceEncoding::SDR &&
      activePolicy->outputPrimaries == OutputColorPrimaries::BT709 &&
      desired.outputPolicy.IsValid() &&
      desired.outputPolicy == *activePolicy &&
      activeEnvironment &&
      activeEnvironment->HasAuthoritativeGuiFacts() &&
      desired.outputEnvironment.Identity().IsValid() &&
      activeEnvironment->Identity() != desired.outputEnvironment.Identity() &&
      desired.outputEnvironment.HasAuthoritativeGuiFacts() &&
      desired.outputEnvironment.range == activeEnvironment->range &&
      desired.outputEnvironment.guiReferenceWhiteNits ==
          activeEnvironment->guiReferenceWhiteNits;

  if (!sdrEnvironmentVideoSuccessor)
    return CandidateBuildReadiness::READY;

  const auto& authority = GetVideoOutputPreparationAuthority();
  const auto componentMask =
      static_cast<uint8_t>(authority.StoredComponentMask());

  constexpr uint8_t requiredPersistentMask =
      static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
      static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
      static_cast<uint8_t>(OutputPreparationComponentMask::GUI);

  if ((componentMask & requiredPersistentMask) != requiredPersistentMask)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-STAGING route=SDR_ENVIRONMENT_SUCCESSOR "
        "readiness=WAITING collectorQualification={} collectorMask={} "
        "requiredMask={}",
        authority.QualificationGeneration(),
        static_cast<unsigned int>(componentMask),
        static_cast<unsigned int>(requiredPersistentMask));

    return CandidateBuildReadiness::WAITING;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-RUNTIME-STAGING route=SDR_ENVIRONMENT_SUCCESSOR "
      "readiness=READY collectorQualification={} collectorMask={}",
      authority.QualificationGeneration(),
      static_cast<unsigned int>(componentMask));

  return CandidateBuildReadiness::READY;
}

KODI::RENDERING::VULKAN::CandidatePublicationReadiness
CWinSystemWaylandVulkan::PrepareCandidatePublication(
    VulkanRuntimeBundle& runtime) noexcept
{
  const auto& correlation = runtime.OutputTransitionProvenance();
  if (!correlation)
    return CandidatePublicationReadiness::READY;

  auto* output = runtime.OutputGraph();
  auto* pqOutput = runtime.PqOutputGraph();
  VulkanOutputTargetPool* targets = output ? &output->Targets()
                                            : pqOutput ? &pqOutput->Targets() : nullptr;
  auto* wayland = runtime.WaylandTarget();
  if (!CheckRuntimeOwnerThread() || !runtime.IsPreparedForActivation() || !targets || !wayland ||
      !targets->IsValid() || targets->TargetCount() == 0 ||
      !wayland->IsCoreReady() || !wayland->SurfaceFacts().IsValid())
    return CandidatePublicationReadiness::FAILED;

  const auto status = GetVideoOutputTransitionService().RegisterRuntimeOutputOwnersCandidate(
      *correlation, runtime.OwnerInstanceIdentity());
  if (status == KODI::VIDEO::OutputOwnerBindingStatus::BOUND ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::DUPLICATE ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::NOT_REQUIRED)
    return CandidatePublicationReadiness::READY;

  if (status == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
    return CandidatePublicationReadiness::WAITING;

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
            "WAYLAND-VULKAN candidate output-owner registration rejected: status={} "
            "coordinator_lifetime={} transition={} owner={}",
            static_cast<int>(status), correlation->coordinatorLifetimeIdentity.value,
            correlation->transitionGeneration, runtime.OwnerInstanceIdentity().value);
  return CandidatePublicationReadiness::FAILED;
}

void CWinSystemWaylandVulkan::CancelCandidatePublication(VulkanRuntimeBundle& runtime) noexcept
{
  const auto& correlation = runtime.OutputTransitionProvenance();
  if (!correlation || !CheckRuntimeOwnerThread())
    return;
  const auto status = GetVideoOutputTransitionService().CancelRuntimeOutputOwnersCandidate(
      *correlation, runtime.OwnerInstanceIdentity());
  if (status != KODI::VIDEO::OutputOwnerBindingStatus::BOUND &&
      status != KODI::VIDEO::OutputOwnerBindingStatus::NOT_REQUIRED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
              "WAYLAND-VULKAN candidate output-owner cancellation rejected: status={} "
              "coordinator_lifetime={} transition={} owner={}",
              static_cast<int>(status), correlation->coordinatorLifetimeIdentity.value,
              correlation->transitionGeneration, runtime.OwnerInstanceIdentity().value);
  }
  else
    runtime.SetOutputOwnerBindingsPublished(false);
}

std::optional<VulkanRuntimeGenerationHost::HostActivationTicket>
CWinSystemWaylandVulkan::PrepareHostActivation(VulkanRuntimeBundle& runtime) noexcept
{
  if (!CheckRuntimeOwnerThread() || m_stagedHostActivation ||
      m_hostActivationTicketGeneration == std::numeric_limits<uint64_t>::max())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=HOST_BUSY ownerThread={} staged={} ticketExhausted={}",
                              CheckRuntimeOwnerThread(), m_stagedHostActivation.has_value(),
                              m_hostActivationTicketGeneration == std::numeric_limits<uint64_t>::max());
    return std::nullopt;
  }
  auto& authority = GetPresentationTargetAuthority();
  const auto presentation = authority.Snapshot();
  const auto& candidateIdentity = runtime.OutputPresentationTargetIdentity();
  const auto candidateGeneration =
      KODI::VIDEO::PresentationTargetGeneration{runtime.OutputPresentationTargetGeneration()};
  if (!candidateIdentity.IsValid() || !candidateGeneration.IsValid() ||
      !runtime.RealizationKey() || !runtime.RealizationKey()->IsValid() ||
      candidateIdentity.drawable != runtime.RealizationKey()->drawable)
  {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=CANDIDATE_IDENTITY_VALIDATION identityValid={} targetGeneration={} realizationKey={} drawableMatch={}",
                              candidateIdentity.IsValid(), candidateGeneration.value,
                              runtime.RealizationKey().has_value(),
                              runtime.RealizationKey() && candidateIdentity.drawable == runtime.RealizationKey()->drawable);
    return std::nullopt;
  }

  const auto exactPreparing = presentation.preparing &&
                                      presentation.preparing->generation == candidateGeneration &&
                                      presentation.preparing->identity == candidateIdentity
                                  ? presentation.preparing
                                  : std::nullopt;
  const auto exactActive = presentation.active &&
                                   presentation.active->generation == candidateGeneration &&
                                   presentation.active->identity == candidateIdentity &&
                                   !presentation.preparing
                               ? presentation.active
                               : std::nullopt;
  const bool pqCandidate = runtime.OutputPolicy() &&
                           runtime.OutputPolicy()->encoding ==
                               KODI::VIDEO::OutputSurfaceEncoding::PQ;
  const auto target = pqCandidate ? exactPreparing
                                  : (exactPreparing ? exactPreparing : exactActive);
  if (!target)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=NO_EXACT_PTA_TARGET "
                              "pqCandidate={} candidateGeneration={} preparingGeneration={} "
                              "preparingIdentityMatch={} activeGeneration={} activeIdentityMatch={}",
                              pqCandidate, candidateGeneration.value,
                              presentation.preparing ? presentation.preparing->generation.value : 0,
                              presentation.preparing &&
                                  presentation.preparing->identity == candidateIdentity,
                              presentation.active ? presentation.active->generation.value : 0,
                              presentation.active && presentation.active->identity == candidateIdentity);
    return std::nullopt;
  }

  const auto staged = CRenderSystemVulkan::PrepareHostActivation(runtime, m_renderManager);
  if (!staged)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=VULKAN_HOST_STAGING prepared={} runtimeState={} nativeGraph={}",
                              runtime.IsPreparedForActivation(),
                              static_cast<int>(runtime.State()), runtime.HasNativeGraph());
    return std::nullopt;
  }

  const bool activeReaffirmed = exactActive.has_value();

  const KODI::VIDEO::PresentationTargetActivationEvidence evidence{
      target->generation,
      target->identity,
      KODI::VIDEO::PresentationTargetReadiness::READY,
      KODI::VIDEO::PresentationTargetReadiness::READY,
      KODI::VIDEO::PresentationTargetReadiness::READY};
  const auto activation = authority.PrepareActivation(
      evidence, presentation.active
                    ? std::optional{presentation.active->generation}
                    : std::nullopt);
  if (!activation)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=AUTHORITY_TICKET generation={} active={} preparing={} retiring={} reaffirm={}",
                              target->generation.value, presentation.active.has_value(),
                              presentation.preparing.has_value(), presentation.retiring.has_value(),
                              activeReaffirmed);
    CRenderSystemVulkan::CancelHostActivation(*staged);
    return std::nullopt;
  }

  const auto stagedObservation =
      m_runtimeController ? m_runtimeController->StagedPreparationObservation() : std::nullopt;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PRESENTATION-CONDUCTOR prepare result=ACCEPTED runtimeGeneration={} targetGeneration={} "
      "targetSurface={} targetDrawable={} pqCandidate={} ptaPreparingMatch={} "
      "armState={} candidateEligibility={} pqOutputComplete={}",
      runtime.Generation(), target->generation.value, target->identity.surface.generation,
      target->identity.drawable.value, pqCandidate, exactPreparing.has_value(),
      stagedObservation ? static_cast<int>(stagedObservation->armState) : -1,
      static_cast<int>(runtime.PresentationEligibility()),
      runtime.PqOutputGraph() && runtime.PqOutputGraph()->Publication().HasCurrent());

  ++m_hostActivationTicketGeneration;
  m_stagedHostActivation = *staged;
  m_stagedHostBundle = &runtime;
  return VulkanRuntimeGenerationHost::HostActivationTicket{m_hostActivationTicketGeneration,
                                                             &runtime, activation};
}

void CWinSystemWaylandVulkan::CommitHostActivation(
    VulkanRuntimeGenerationHost::HostActivationTicket ticket) noexcept
{
  assert(ticket.IsValid() && m_stagedHostActivation &&
         ticket.value == m_hostActivationTicketGeneration &&
         ticket.candidate == m_stagedHostBundle);
  if (!ticket.IsValid() || !m_stagedHostActivation ||
      ticket.value != m_hostActivationTicketGeneration ||
      ticket.candidate != m_stagedHostBundle)
    return;
  CRenderSystemVulkan::CommitHostActivation(*m_stagedHostActivation);
  m_stagedHostActivation.reset();
  m_stagedHostBundle = nullptr;
}

void CWinSystemWaylandVulkan::CancelHostActivation(
    VulkanRuntimeGenerationHost::HostActivationTicket ticket) noexcept
{
  if (!ticket.IsValid() || !m_stagedHostActivation ||
      ticket.value != m_hostActivationTicketGeneration ||
      ticket.candidate != m_stagedHostBundle)
    return;
  CRenderSystemVulkan::CancelHostActivation(*m_stagedHostActivation);
  if (ticket.presentation)
    static_cast<void>(GetPresentationTargetAuthority().CancelActivation(*ticket.presentation));
  m_stagedHostActivation.reset();
  m_stagedHostBundle = nullptr;
}

bool CWinSystemWaylandVulkan::IsHostActivationCurrent(
    VulkanRuntimeGenerationHost::HostActivationTicket ticket) const noexcept
{
  return ticket.IsValid() && m_stagedHostActivation && m_stagedHostBundle == ticket.candidate &&
         ticket.value == m_hostActivationTicketGeneration &&
         m_stagedHostActivation->value == ticket.value && ticket.presentation &&
         GetPresentationTargetAuthority().IsActivationTicketCurrent(*ticket.presentation);
}

VulkanRuntimeGenerationHost::OutputActivationPreparation
CWinSystemWaylandVulkan::PrepareOutputActivation(
    VulkanRuntimeBundle& candidate,
    VulkanRuntimeBundle* predecessor,
    VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
    KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
{
  using namespace KODI::VIDEO;
  reservation = {};
  m_lastOutputActivationDiagnostic = {};
  m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::DEFERRAL;
  const auto& correlation = candidate.OutputTransitionProvenance();
  if (!correlation || !correlation->IsValid() || !CheckRuntimeOwnerThread())
  {
    m_lastOutputActivationDiagnostic.failureReason =
        !correlation ? "CANDIDATE_CORRELATION_MISSING"
        : !correlation->IsValid() ? "CANDIDATE_CORRELATION_INVALID"
                                  : "NOT_RUNTIME_OWNER_THREAD";
    return OutputActivationPreparation::FAILED;
  }
  if (!preparation.IsValid())
    preparation.correlation = *correlation;
  if (preparation.correlation != *correlation)
  {
    m_lastOutputActivationDiagnostic.failureReason = "PREPARATION_CORRELATION_CHANGED";
    return OutputActivationPreparation::FAILED;
  }

  if (!preparation.deferralBegun)
  {
    m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::DEFERRAL;
    auto& transitionService = GetVideoOutputTransitionService();
    const auto deferral = transitionService.BeginActivationDeferral(*correlation);
    if (deferral == OutputActivationDeferralResult::STALE_CORRELATION)
    {
      m_lastOutputActivationDiagnostic.failureReason = "STALE_COORDINATOR_CORRELATION";
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "R1-OUTPUT-ACT-FAILED stage=STALE_COORDINATOR_CORRELATION "
          "candidateOwner={} coordinatorLifetime={} transition={}",
          candidate.OwnerInstanceIdentity().value,
          correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration);
      return OutputActivationPreparation::FAILED;
    }
    if (deferral ==
        OutputActivationDeferralResult::WAITING_FOR_PENDING_READY)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=DEFERRAL");
      return OutputActivationPreparation::WAITING;
    }
    preparation.deferralBegun = true;
  }

  // Seal the exact VIDEO_GUI S/I/T/G tuple before any irreversible surface work. It is carried
  // by this activation ticket into FirstPresentationAuthority; PRESENTED must not discover the
  // collector's latest candidate after the compositor callback arrives.
  const auto candidatePolicy = candidate.OutputPolicy();
  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& pending = observer.Coordinator().GetPending();
  if (candidatePolicy && candidatePolicy->encoding == OutputSurfaceEncoding::PQ && pending &&
      pending->contracts.participants == OutputParticipantComposition::VIDEO_GUI)
  {
    const auto frameAuthorization =
        GetVideoOutputPreparationAuthority().PreparedCandidateFrameAuthorization();
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    const auto& command = observer.CurrentCommand();
    const auto candidateEnvironment = candidate.OutputEnvironment();
    const auto* videoGraph = candidate.VideoGraph();
    const auto presentationCorrelation =
        pending ? observer.Coordinator().Correlate(pending->transitionGeneration) : std::nullopt;
    const char* candidateFailure = nullptr;
    if (!scope || !frameAuthorization || !command || !command->candidatePreparationScope ||
        !command->preparation || !candidateEnvironment || !videoGraph || !presentationCorrelation)
      candidateFailure = "EXACT_FACT_MISSING";
    else if (*presentationCorrelation != *correlation ||
             pending->state != PendingOutputState::READY ||
             !pending->contracts.videoRenderTargetRequired)
      candidateFailure = "COORDINATOR_NOT_EXACT_READY";
    else if (pending->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
             !HasSameVideoPictureIdentity(pending->authorization.identity,
                                          frameAuthorization->frameIdentity) ||
             !pending->authorization.targetUse ||
             pending->authorization.targetUse->targetGeneration != scope->presentationGeneration ||
             pending->authorization.targetUse->targetIdentity != scope->presentationIdentity)
      candidateFailure = "PENDING_FRAME_OR_TARGET_MISMATCH";
    else if (command->candidatePreparationScope != scope ||
             command->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
             !HasSameVideoPictureIdentity(command->authorization.identity,
                                          frameAuthorization->frameIdentity) ||
             !command->authorization.targetUse ||
             command->authorization.targetUse->targetGeneration != scope->presentationGeneration ||
             command->authorization.targetUse->targetIdentity != scope->presentationIdentity)
      candidateFailure = "COMMAND_FRAME_OR_TARGET_MISMATCH";
    else if (scope->runtimeCandidateOwner != candidate.OwnerInstanceIdentity() ||
             scope->runtimeGeneration != candidate.Generation() ||
             scope->presentationGeneration.value != candidate.OutputPresentationTargetGeneration() ||
             scope->presentationIdentity != candidate.OutputPresentationTargetIdentity())
      candidateFailure = "CANDIDATE_RUNTIME_OR_PTA_MISMATCH";
    else if (scope->outputPolicy != OutputPolicyGenerationIdentity{candidatePolicy->authorityIdentity,
                                                                    candidatePolicy->generation} ||
             scope->outputEnvironment != candidateEnvironment->Identity() ||
             scope->executionContextGeneration != videoGraph->ExecutionContext().contextGeneration ||
             scope->imageDescriptionResourceGeneration == 0)
      candidateFailure = "CANDIDATE_POLICY_ENVIRONMENT_OR_CONTEXT_MISMATCH";
    else if (GetVideoOutputPreparationAuthority().CandidateCorrelation(*scope) != *correlation ||
             candidate.OutputTransitionProvenance() != correlation)
      candidateFailure = "CANDIDATE_TRANSITION_CORRELATION_MISMATCH";
    if (candidateFailure)
    {
      m_lastOutputActivationDiagnostic.failureReason = candidateFailure;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-VIDEO-ACTIVATION-PREPARATION result=REJECTED reason={} "
          "scopeSource={}:{}:{} frameSource={}:{}:{} candidateOwner={} candidateRuntime={} "
          "correlation={}:{}",
          candidateFailure, scope ? scope->sourceIdentity.epoch : 0,
          scope ? scope->sourceIdentity.sequence : 0,
          scope ? scope->sourceIdentity.timelineGeneration : 0,
          frameAuthorization ? frameAuthorization->frameIdentity.epoch : 0,
          frameAuthorization ? frameAuthorization->frameIdentity.sequence : 0,
          frameAuthorization ? frameAuthorization->frameIdentity.timelineGeneration : 0,
          candidate.OwnerInstanceIdentity().value, candidate.Generation(),
          correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration);
      return OutputActivationPreparation::FAILED;
    }

    const auto* const pqPresentation = candidate.PqPresentationGraph();
    const auto* const completedPqOutput = pqPresentation ? pqPresentation->ReadyOutput() : nullptr;
    const auto imageDescription = candidate.CandidateImageDescription();
    if (completedPqOutput && completedPqOutput->IsValid() &&
        !completedPqOutput->videoSourceIdentity)
    {
      const bool exactCandidateOutput =
          completedPqOutput->candidate == candidate.OwnerInstanceIdentity() &&
          completedPqOutput->runtimeGeneration == candidate.Generation() &&
          completedPqOutput->executionContext == videoGraph->ExecutionContext() &&
          completedPqOutput->outputTransformGeneration == candidate.OutputTransformGeneration();
      if (exactCandidateOutput && frameAuthorization && candidate.PqOutputGraph() &&
          candidate.PqOutputGraph()->RetireCompletedGuiOnlyOutputForVideoComposition())
      {
        m_lastOutputActivationDiagnostic.failureReason =
            "GUI_ONLY_OUTPUT_RETIRED_FOR_EXACT_VIDEO_FRAME";
        return OutputActivationPreparation::WAITING;
      }
      m_lastOutputActivationDiagnostic.failureReason =
          !exactCandidateOutput ? "GUI_ONLY_OUTPUT_RUNTIME_MISMATCH"
          : !frameAuthorization ? "FRAME_AUTHORIZATION_MISSING"
                                : "GUI_ONLY_OUTPUT_RETIRE_FAILED";
    }
    if (!completedPqOutput || !completedPqOutput->videoSourceIdentity)
    {
      if (!m_lastOutputActivationDiagnostic.failureReason)
        m_lastOutputActivationDiagnostic.failureReason = "PQ_OUTPUT_SOURCE_IDENTITY_MISSING";
      return OutputActivationPreparation::FAILED;
    }
    VulkanVideoOutputCandidatePreparation exactPreparation{
        *scope, *command->preparation, *presentationCorrelation, *frameAuthorization,
        *completedPqOutput->videoSourceIdentity};
    if (!exactPreparation.IsValid() || !imageDescription ||
        imageDescription->GetSnapshot().preparedResourceGeneration !=
            scope->imageDescriptionResourceGeneration ||
        !candidate.HasCompletedPqOutputForPresentation() || !completedPqOutput ||
        !completedPqOutput->IsValid() ||
        completedPqOutput->candidate != candidate.OwnerInstanceIdentity() ||
        completedPqOutput->runtimeGeneration != candidate.Generation() ||
        completedPqOutput->executionContext != videoGraph->ExecutionContext() ||
        completedPqOutput->outputTransformGeneration != candidate.OutputTransformGeneration() ||
        (preparation.videoOutputPreparation &&
         *preparation.videoOutputPreparation != exactPreparation))
    {
      m_lastOutputActivationDiagnostic.failureReason =
          !exactPreparation.IsValid() ? "SEALED_TUPLE_INVALID"
          : !imageDescription       ? "IMAGE_DESCRIPTION_MISSING"
          : imageDescription->GetSnapshot().preparedResourceGeneration !=
                    scope->imageDescriptionResourceGeneration
              ? "IMAGE_DESCRIPTION_GENERATION_MISMATCH"
          : !candidate.HasCompletedPqOutputForPresentation() ? "PQ_OUTPUT_INCOMPLETE"
          : !completedPqOutput->IsValid()                     ? "PQ_OUTPUT_INVALID"
          : completedPqOutput->candidate != candidate.OwnerInstanceIdentity()
              ? "PQ_OUTPUT_CANDIDATE_MISMATCH"
          : completedPqOutput->runtimeGeneration != candidate.Generation()
              ? "PQ_OUTPUT_RUNTIME_MISMATCH"
          : completedPqOutput->executionContext != videoGraph->ExecutionContext()
              ? "PQ_OUTPUT_CONTEXT_MISMATCH"
          : completedPqOutput->outputTransformGeneration != candidate.OutputTransformGeneration()
              ? "PQ_OUTPUT_TRANSFORM_MISMATCH"
              : "SEALED_TUPLE_CHANGED";
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-VIDEO-ACTIVATION-PREPARATION result=REJECTED reason=SEALED_TUPLE_INVALID "
          "scopeSource={}:{} frameSource={}:{} composedSource={}:{} frameAuthValid={} "
          "exactValid={} descriptionPresent={} descriptionGenerationMatch={} "
          "completedOutput={} outputValid={} outputCandidateMatch={} outputRuntimeMatch={} "
          "outputContextMatch={} outputTransformMatch={} priorSealMatch={}",
          scope->sourceIdentity.epoch, scope->sourceIdentity.sequence,
          frameAuthorization->frameIdentity.epoch, frameAuthorization->frameIdentity.sequence,
          completedPqOutput->videoSourceIdentity->epoch,
          completedPqOutput->videoSourceIdentity->sequence, frameAuthorization->IsValid(),
          exactPreparation.IsValid(), static_cast<bool>(imageDescription),
          imageDescription && imageDescription->GetSnapshot().preparedResourceGeneration ==
                                  scope->imageDescriptionResourceGeneration,
          candidate.HasCompletedPqOutputForPresentation(), completedPqOutput->IsValid(),
          completedPqOutput->candidate == candidate.OwnerInstanceIdentity(),
          completedPqOutput->runtimeGeneration == candidate.Generation(),
          completedPqOutput->executionContext == videoGraph->ExecutionContext(),
          completedPqOutput->outputTransformGeneration == candidate.OutputTransformGeneration(),
          !preparation.videoOutputPreparation ||
              *preparation.videoOutputPreparation == exactPreparation);
      return OutputActivationPreparation::FAILED;
    }

    const VideoOutputPolicyContract policy{
        scope->desiredOutputState, scope->rendererGeneration, scope->displayGeneration,
        scope->settingsGeneration, *candidateEnvironment};
    const auto builtContracts = BuildVideoOutputContracts(policy, *command->preparation);
    if (!builtContracts.IsValid() ||
        !HasSameVideoOutputContracts(builtContracts.contracts, pending->contracts))
    {
      m_lastOutputActivationDiagnostic.failureReason =
          !builtContracts.IsValid() ? "OUTPUT_CONTRACT_BUILD_INVALID"
                                    : "OUTPUT_CONTRACTS_DIFFER";
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-VIDEO-ACTIVATION-PREPARATION result=REJECTED "
          "reason=OUTPUT_CONTRACT_MISMATCH builtValid={} contractsEqual={}",
          builtContracts.IsValid(),
          HasSameVideoOutputContracts(builtContracts.contracts, pending->contracts));
      return OutputActivationPreparation::FAILED;
    }
    preparation.videoOutputPreparation = std::move(exactPreparation);
  }

  if (!preparation.physicalActivationPlan.IsValid())
  {
    m_lastOutputActivationDiagnostic.stage =
        OutputActivationDiagnosticStage::PHYSICAL_ACTIVATION_PLAN;
    PhysicalActivationPlanContext planContext;
    planContext.candidateRuntime = PhysicalActivationRuntimeIdentity{
        candidate.OwnerInstanceIdentity(), candidate.Generation()};
    if (predecessor)
      planContext.predecessorRuntime = PhysicalActivationRuntimeIdentity{
          predecessor->OwnerInstanceIdentity(), predecessor->Generation()};
    const auto planResult = GetVideoOutputTransitionService().PreparePhysicalActivationPlan(
        *correlation, preparation.physicalActivationPlan, planContext);
    m_lastOutputActivationDiagnostic.coordinatorResult = static_cast<int>(planResult.code);
    if (planResult.code != OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED ||
        !preparation.physicalActivationPlan.IsValid())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=PHYSICAL_ACTIVATION_PLAN code={}",
          static_cast<int>(planResult.code));
      return planResult.code == OutputCoordinatorResultCode::INVALID_PREREQUISITES
                 ? OutputActivationPreparation::WAITING
                 : OutputActivationPreparation::FAILED;
    }
  }

  m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::PLAN_LINEAGE;
  if (preparation.physicalActivationPlan.correlation != *correlation)
    return OutputActivationPreparation::FAILED;
  const auto& activationPlan = preparation.physicalActivationPlan;
  if (!activationPlan.candidateRuntimeIdentity ||
      activationPlan.candidateRuntimeIdentity->owner != candidate.OwnerInstanceIdentity() ||
      activationPlan.candidateRuntimeIdentity->runtimeGeneration != candidate.Generation() ||
      activationPlan.predecessorRuntimeIdentity.has_value() != (predecessor != nullptr) ||
      (predecessor &&
       (activationPlan.predecessorRuntimeIdentity->owner != predecessor->OwnerInstanceIdentity() ||
        activationPlan.predecessorRuntimeIdentity->runtimeGeneration != predecessor->Generation())))
    return OutputActivationPreparation::FAILED;
  const bool destructiveActivation =
      preparation.physicalActivationPlan.destructiveActivationRequired;

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-OUTPUT-ACT-PATH deferralBegun={} destructive={} "
      "attempt={} previousDestroyed={} surfaceToken={}",
      preparation.deferralBegun,
      destructiveActivation,
      preparation.activationAttemptGeneration.value_or(0),
      preparation.previousSurfaceDestroyed,
      preparation.candidateSurfaceToken
          ? preparation.candidateSurfaceToken->generation
          : 0);

  // A predecessor stops admitting normal work once its exact successor enters the irreversible
  // activation transaction, regardless of whether the native backing is preserved or destroyed.
  // PRESERVED keeps the shared surface domain alive; it does not keep the predecessor runtime's
  // presentation-target use lane open after execution has moved to the candidate.
  if (predecessor)
  {
    auto* oldWayland = predecessor->WaylandTarget();
    if (!predecessor->IsLocallyQuiescent() || !oldWayland || !oldWayland->Target().IsReady())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=PREDECESSOR "
          "quiescent={} waylandPresent={} targetReady={}",
          predecessor->IsLocallyQuiescent(), oldWayland != nullptr,
          oldWayland && oldWayland->Target().IsReady());
      return OutputActivationPreparation::WAITING;
    }

    const auto& predecessorUse = activationPlan.predecessorTargetUse;
    if (!predecessorUse ||
        activationPlan.predecessorRuntimeIdentity !=
            std::optional{PhysicalActivationRuntimeIdentity{
                predecessor->OwnerInstanceIdentity(), predecessor->Generation()}})
      return OutputActivationPreparation::FAILED;

    m_lastOutputActivationDiagnostic.stage =
        OutputActivationDiagnosticStage::PREDECESSOR_ACTIVE_USE_CLOSE;
    if (GetPresentationTargetAuthority().CloseActiveUseAdmission(
            predecessorUse->targetGeneration, predecessorUse->targetIdentity) !=
        PresentationTargetCoordinatorResult::ACCEPTED)
      return OutputActivationPreparation::FAILED;
  }

  if (destructiveActivation)
  {
    m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::DESTRUCTIVE_BEGIN;
    preparation.destructiveAttemptBegun = true;
    if (!preparation.activationAttemptGeneration)
      preparation.activationAttemptGeneration =
          GetVideoOutputTransitionService().DestructiveActivationAttempt(*correlation);
    if (!preparation.activationAttemptGeneration)
    {
      const auto begun = GetVideoOutputTransitionService().BeginDestructiveActivation(
          preparation.physicalActivationPlan);
      if (begun.code != OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED ||
          !begun.activationAttemptGeneration)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "R1-OUTPUT-ACT-WAIT stage=DESTRUCTIVE_BEGIN code={} attempt={}",
            static_cast<int>(begun.code),
            begun.activationAttemptGeneration.value_or(0));

        return begun.code == OutputCoordinatorResultCode::INVALID_PREREQUISITES
                   ? OutputActivationPreparation::WAITING
                   : OutputActivationPreparation::FAILED;
      }
      preparation.activationAttemptGeneration = begun.activationAttemptGeneration;
    }

    if (!preparation.previousSurfaceDestroyed &&
        !GetVideoOutputTransitionService().PreviousSurfaceDestroyed(*correlation))
    {
      PreviousSurfaceDisposition disposition{PreviousSurfaceDisposition::NOT_PRESENT};
      if (predecessor)
      {
        auto* oldWayland = predecessor->WaylandTarget();
        m_lastOutputActivationDiagnostic.stage =
            OutputActivationDiagnosticStage::PREDECESSOR_WSI_RELEASE;
        if (!oldWayland->DestroyForDestructiveActivation())
        {
          m_lastOutputActivationDiagnostic.stage =
              OutputActivationDiagnosticStage::PREDECESSOR_DESTROY;
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGINFO,
              "R1-OUTPUT-ACT-WAIT stage=DESTROY_PREDECESSOR");
          return OutputActivationPreparation::WAITING;
        }
        preparation.previousSurfaceDestructionPerformed = true;
        disposition = PreviousSurfaceDisposition::DESTROYED;
      }
      m_lastOutputActivationDiagnostic.stage =
          OutputActivationDiagnosticStage::PREVIOUS_SURFACE_DISPOSITION;
      const auto recorded = GetVideoOutputTransitionService().RecordPreviousSurfaceDisposition(
          preparation.physicalActivationPlan, *preparation.activationAttemptGeneration,
          disposition);
      if (recorded.code != OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
        return OutputActivationPreparation::FAILED;
      preparation.previousSurfaceDestroyed = true;
    }
    if (GetVideoOutputTransitionService().PreviousSurfaceDestroyed(*correlation))
      preparation.previousSurfaceDestroyed = true;
    m_lastOutputActivationDiagnostic.stage =
        OutputActivationDiagnosticStage::CANDIDATE_SURFACE_TOKEN;
    preparation.candidateSurfaceToken =
        GetVideoOutputTransitionService().PreparedSurfaceOwnerToken(*correlation);
    if (!preparation.candidateSurfaceToken)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=CANDIDATE_SURFACE_TOKEN");
      return OutputActivationPreparation::WAITING;
    }
  }

  KODI::VIDEO::OutputActivationReservationPreparationDiagnostics reservationDiagnostics;
  m_lastOutputActivationDiagnostic.stage =
      OutputActivationDiagnosticStage::COORDINATOR_PREPARE_ACTIVATION;
  m_lastOutputActivationDiagnostic.candidateSurfaceTokenGeneration =
      preparation.candidateSurfaceToken ? preparation.candidateSurfaceToken->generation : 0;
  m_lastOutputActivationDiagnostic.activationAttemptGeneration =
      preparation.activationAttemptGeneration.value_or(0);
  const auto status = GetVideoOutputTransitionService().PrepareOutputActivation(
      preparation.physicalActivationPlan, preparation.candidateSurfaceToken,
      preparation.activationAttemptGeneration, reservation, &reservationDiagnostics);
  m_lastOutputActivationDiagnostic.coordinatorResult =
      static_cast<int>(reservationDiagnostics.coordinatorResult);
  m_lastOutputActivationDiagnostic.ownerBindingStatus =
      static_cast<int>(reservationDiagnostics.ownerBindingStatus);
  m_lastOutputActivationDiagnostic.ownerBindingFailure =
      static_cast<int>(reservationDiagnostics.ownerBinding.failure);
  m_lastOutputActivationDiagnostic.ownerBindingResourceKind =
      reservationDiagnostics.ownerBinding.resourceKind
          ? static_cast<int>(*reservationDiagnostics.ownerBinding.resourceKind)
          : -1;
  m_lastOutputActivationDiagnostic.ownerBindingMatchCount =
      reservationDiagnostics.ownerBinding.matchingBindings;
  m_lastOutputActivationDiagnostic.coordinatorPhysicalActivationPlanGeneration =
      reservationDiagnostics.coordinatorPhysicalActivationPlanGeneration;
  if (reservationDiagnostics.stage ==
      OutputActivationReservationPreparationStage::OWNER_BINDING_PROMOTION)
    m_lastOutputActivationDiagnostic.stage =
        OutputActivationDiagnosticStage::OWNER_BINDING_PROMOTION;
  else if (reservationDiagnostics.stage ==
           OutputActivationReservationPreparationStage::COORDINATOR_PREPARATION)
    m_lastOutputActivationDiagnostic.stage =
        OutputActivationDiagnosticStage::COORDINATOR_PREPARE_ACTIVATION;
  else if (reservationDiagnostics.stage ==
           OutputActivationReservationPreparationStage::MAILBOX_CORRELATION)
    m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::DEFERRAL;
  if (status == OutputOwnerBindingStatus::BOUND)
  {
    m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::RESERVATION_VALIDITY;
    m_lastOutputActivationDiagnostic.reservationValid = reservation.IsValid();
    m_lastOutputActivationDiagnostic.reservationCorrelationMatches =
        reservation.correlation == *correlation;
    m_lastOutputActivationDiagnostic.reservationPhysicalPlanMatches =
        reservation.physicalPlan == preparation.physicalActivationPlan;
    if (!reservation.IsValid() || reservation.physicalPlan != preparation.physicalActivationPlan)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "R1-OUTPUT-ACT-RESERVATION result=FAILED reason=PLAN_LINEAGE_MISMATCH");
      return OutputActivationPreparation::FAILED;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "R1-OUTPUT-ACT-RESERVATION result=READY status={} valid={}",
        static_cast<int>(status),
        reservation.IsValid());
    m_lastOutputActivationDiagnostic.stage = OutputActivationDiagnosticStage::READY;
    return OutputActivationPreparation::READY;
  }

  if (status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
      status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "R1-OUTPUT-ACT-WAIT stage=COORDINATOR_RESERVATION "
        "status={} surfaceToken={} attempt={}",
        static_cast<int>(status),
        preparation.candidateSurfaceToken
            ? preparation.candidateSurfaceToken->generation
            : 0,
        preparation.activationAttemptGeneration.value_or(0));
    return OutputActivationPreparation::WAITING;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "R1-OUTPUT-ACT-RESERVATION result=FAILED status={}",
      static_cast<int>(status));
  return OutputActivationPreparation::FAILED;
}

bool CWinSystemWaylandVulkan::PreparePhysicalActivationPlan(
    VulkanRuntimeBundle& candidate,
    VulkanRuntimeBundle* predecessor,
    VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation) noexcept
{
  using namespace KODI::VIDEO;
  const auto correlation = candidate.OutputTransitionProvenance();
  if (!correlation || !correlation->IsValid() || !CheckRuntimeOwnerThread())
    return false;
  if (!preparation.IsValid())
    preparation.correlation = *correlation;
  if (preparation.correlation != *correlation)
    return false;
  if (preparation.physicalActivationPlan.IsValid())
    return GetVideoOutputTransitionService().Observer().Coordinator()
        .IsPhysicalActivationPlanCurrent(preparation.physicalActivationPlan);

  // The coordinator's plan API is intentionally reachable only inside the exact mailbox
  // activation deferral. Establish that reversible, correlation-scoped gate here, before the
  // controller closes predecessor execution admission. PrepareOutputActivation() observes this
  // same ticket later and will not create a second deferral.
  if (!preparation.deferralBegun)
  {
    const auto deferral = GetVideoOutputTransitionService().BeginActivationDeferral(*correlation);
    if (deferral != OutputActivationDeferralResult::BEGUN)
    {
      preparation.physicalPlanPreflightRejection =
          deferral == OutputActivationDeferralResult::STALE_CORRELATION ? -2 : -3;
      return false;
    }
    preparation.deferralBegun = true;
  }

  PhysicalActivationPlanContext context;
  context.candidateRuntime = PhysicalActivationRuntimeIdentity{
      candidate.OwnerInstanceIdentity(), candidate.Generation()};
  if (predecessor)
    context.predecessorRuntime = PhysicalActivationRuntimeIdentity{
        predecessor->OwnerInstanceIdentity(), predecessor->Generation()};

  const auto result = GetVideoOutputTransitionService().PreparePhysicalActivationPlan(
      *correlation, preparation.physicalActivationPlan, context);
  preparation.physicalPlanPreflightResult = static_cast<int>(result.code);
  preparation.physicalPlanPreflightRejection =
      static_cast<int>(result.physicalActivationPlanRejection);
  const auto& coordinator = GetVideoOutputTransitionService().Observer().Coordinator();
  const auto& pending = coordinator.GetPending();
  const auto pendingCorrelation =
      pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const bool prepared = result.code == OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED &&
                        preparation.physicalActivationPlan.IsValid() &&
                        preparation.physicalActivationPlan.correlation == *correlation &&
                        preparation.physicalActivationPlan.candidateRuntimeIdentity ==
                            context.candidateRuntime &&
                        preparation.physicalActivationPlan.predecessorRuntimeIdentity ==
                            context.predecessorRuntime;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      prepared ? LOGINFO : LOGWARNING,
      "R1-ACTIVATION-PREFLIGHT stage=PHYSICAL_PLAN result={} coordinatorCode={} "
      "correlation={}:{} activeRecordPresent={} pendingState={} candidateOwner={} "
      "candidateRuntime={} candidatePta={}/{}:{} request={} predecessorPresent={} "
      "predecessorOwner={} predecessorRuntime={} activePta={}/{}:{} "
      "preparingPta={}/{}:{} pendingCorrelation={}:{} requestGeneration={} "
      "preparedActivation={} rejection={}",
      prepared ? "READY" : "WAITING", static_cast<int>(result.code),
      correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration,
      coordinator.GetActive().has_value(),
      pending ? static_cast<int>(pending->state) : -1,
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      candidate.OutputPresentationTargetGeneration(),
      candidate.OutputPresentationTargetIdentity().surface.generation,
      candidate.OutputPresentationTargetIdentity().drawable.value,
      pending && pending->authorization.runtimeOutputRequest
          ? pending->authorization.runtimeOutputRequest->generation
          : 0,
      predecessor != nullptr, predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
      predecessor ? predecessor->Generation() : 0,
      presentation.active ? presentation.active->generation.value : 0,
      presentation.active ? presentation.active->identity.surface.generation : 0,
      presentation.active ? presentation.active->identity.drawable.value : 0,
      presentation.preparing ? presentation.preparing->generation.value : 0,
      presentation.preparing ? presentation.preparing->identity.surface.generation : 0,
      presentation.preparing ? presentation.preparing->identity.drawable.value : 0,
      pendingCorrelation ? pendingCorrelation->coordinatorLifetimeIdentity.value : 0,
      pendingCorrelation ? pendingCorrelation->transitionGeneration : 0,
      pending ? pending->authorization.runtimeOutputRequest
                    ? pending->authorization.runtimeOutputRequest->generation
                    : pending->authorization.handle.generation
              : 0,
      coordinator.HasPreparedActivation(),
      static_cast<int>(result.physicalActivationPlanRejection));
  return prepared;
}

VulkanRuntimeGenerationHost::OutputActivationProgressIdentity
CWinSystemWaylandVulkan::OutputActivationProgressState() const noexcept
{
  const auto& transitionService = GetVideoOutputTransitionService();
  std::scoped_lock serviceLock(transitionService.Mutex());
  const auto& coordinator = transitionService.Observer().Coordinator();
  const auto generation = coordinator.GenerationState();
  const auto active = coordinator.GetActive();
  const auto pending = coordinator.GetPending();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto activationDeferral = transitionService.Mailbox().ActivationDeferral();
  return {generation.coordinatorLifetimeIdentity.value,
          generation.transitionGeneration,
          generation.outputGeneration,
          generation.activationAttemptGeneration,
          generation.resourceTokenGeneration,
          generation.activeOwnerGeneration,
          active ? active->ownerIdentity.value : 0,
          pending ? pending->transitionGeneration : 0,
          pending ? static_cast<uint64_t>(pending->state) + 1 : 0,
          transitionService.Observer().OwnerBindingRevision(),
          presentation.active ? presentation.active->generation.value : 0,
          presentation.preparing ? presentation.preparing->generation.value : 0,
          activationDeferral ? activationDeferral->coordinatorLifetimeIdentity.value : 0,
          activationDeferral ? activationDeferral->transitionGeneration : 0};
}

KODI::VIDEO::OutputActivationCommitGateResult CWinSystemWaylandVulkan::CommitOutputActivation(
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
    void* commitContext) noexcept
{
  if (!CheckRuntimeOwnerThread() || !reservation.IsValid())
    return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  return GetVideoOutputTransitionService().CommitOutputActivation(
      reservation, commitHostAndRuntime, commitContext);
}

KODI::VIDEO::OutputActivationCommitGateResult CWinSystemWaylandVulkan::PublishOutputExecution(
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    KODI::VIDEO::OutputActivationCommitFunction publishExecution,
    void* publishContext) noexcept
{
  if (!CheckRuntimeOwnerThread() || !reservation.IsValid())
    return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  return GetVideoOutputTransitionService().PublishOutputExecution(
      reservation, publishExecution, publishContext);
}

bool CWinSystemWaylandVulkan::IsPresentationActivationCurrent(
    const KODI::VIDEO::PresentationTargetActivationTicket& ticket) const noexcept
{
  return GetPresentationTargetAuthority().IsActivationTicketCurrent(ticket);
}

bool CWinSystemWaylandVulkan::IsOutputActivationReservationCurrent(
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) const noexcept
{
  return GetVideoOutputTransitionService().IsOutputActivationCurrent(reservation);
}

void CWinSystemWaylandVulkan::OutputExecutionPublished(
    VulkanRuntimeBundle* predecessor,
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
    const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope) noexcept
{
  using namespace KODI::VIDEO;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto policy = candidate.OutputPolicy();
  const bool exactPreparing = hostTicket.presentation && presentation.preparing &&
                              presentation.preparing->generation ==
                                  hostTicket.presentation->generation &&
                              presentation.preparing->identity ==
                                  hostTicket.presentation->identity &&
                              presentation.active.has_value() ==
                                  hostTicket.presentation->expectedActive.has_value() &&
                              (!presentation.active ||
                               presentation.active->generation ==
                                  *hostTicket.presentation->expectedActive);
  bool candidatePreparationValid = true;
  if (runtimeOutputScope)
  {
    const auto& scope = *runtimeOutputScope;
    const bool hdr = scope.request.domain == RuntimeOutputDomain::HDR;
    const bool sdr = scope.request.domain == RuntimeOutputDomain::SDR;
    const auto expectedEncoding = hdr ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR;
    const auto expectedPrimaries = hdr ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709;
    const auto expectedMode = hdr ? VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                                  : VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    const auto composition = candidate.CompositionGraph()
                                 ? candidate.CompositionGraph()->ObserveTargetPreparation()
                                 : std::nullopt;
    const auto candidateEnvironment = candidate.OutputEnvironment();
    const auto candidateRuntimeIdentity = reservation.physicalPlan.candidateRuntimeIdentity;
    const auto* const wayland = candidate.WaylandTarget();
    candidatePreparationValid = (hdr || sdr) && scope.IsValid() && hostTicket.presentation &&
        scope.request.participants == RuntimeOutputParticipants::GUI_ONLY && policy &&
        policy->encoding == expectedEncoding && policy->outputPrimaries == expectedPrimaries &&
        scope.runtimeCandidateOwner == candidate.OwnerInstanceIdentity() &&
        scope.runtimeGeneration == candidate.Generation() &&
        scope.outputPolicy == OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                              policy->generation} &&
        candidateEnvironment && scope.outputEnvironment == candidateEnvironment->Identity() &&
        scope.presentationGeneration == hostTicket.presentation->generation &&
        scope.presentationIdentity == hostTicket.presentation->identity &&
        scope.presentationGeneration.value == candidate.OutputPresentationTargetGeneration() &&
        scope.presentationIdentity == candidate.OutputPresentationTargetIdentity() &&
        scope.request.generation == reservation.physicalPlan.requestGeneration &&
        reservation.IsValid() && reservation.correlation.IsValid() &&
        candidate.OutputTransitionProvenance() == reservation.correlation &&
        reservation.physicalPlan.correlation == reservation.correlation &&
        candidateRuntimeIdentity &&
        candidateRuntimeIdentity->owner == candidate.OwnerInstanceIdentity() &&
        candidateRuntimeIdentity->runtimeGeneration == candidate.Generation() &&
        reservation.physicalPlan.candidateTargetUse &&
        reservation.physicalPlan.candidateTargetUse->targetGeneration ==
            scope.presentationGeneration &&
        reservation.physicalPlan.candidateTargetUse->targetIdentity == scope.presentationIdentity &&
        composition && composition->IsValid() && composition->mode == expectedMode && wayland &&
        wayland->Target().IsReady() &&
        wayland->Target().Identity().presentationGeneration == scope.presentationGeneration.value &&
        wayland->Target().Identity().surface == scope.presentationIdentity.surface &&
        wayland->Target().Identity().drawable == scope.presentationIdentity.drawable &&
        (hdr ? candidate.CandidateImageDescription() && candidate.PqOutputContract() &&
                   scope.imageDescriptionResourceGeneration != 0
             : sdr && !candidate.CandidateImageDescription() && !candidate.PqOutputContract() &&
                   scope.imageDescriptionResourceGeneration == 0);
  }
  else if (policy && policy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    // Video HDR has a source-bound preparation authority. Its domain-specific qualification
    // remains separate from the common physical first-presentation lifecycle.
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    candidatePreparationValid = scope && hostTicket.presentation && reservation.IsValid() &&
        scope->runtimeCandidateOwner == candidate.OwnerInstanceIdentity() &&
        scope->runtimeGeneration == candidate.Generation() &&
        GetVideoOutputPreparationAuthority().CandidateCorrelation(*scope) ==
            reservation.correlation &&
        scope->presentationGeneration == hostTicket.presentation->generation &&
        scope->presentationIdentity == hostTicket.presentation->identity;
  }

  if (!CheckRuntimeOwnerThread() || !exactPreparing || !candidatePreparationValid)
  {
    CLog::Log(LOGFATAL,
              "WAYLAND-VULKAN execution publication lost exact held output authority; "
              "requesting fail-closed shutdown");
    if (m_runtimeController)
      m_runtimeController->RequestShutdown();
    return;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "WAYLAND-VULKAN output execution published candidateOwner={} runtime={} "
      "predecessorOwner={} coordinatorPromotion=HELD ownerPromotion=HELD "
      "pta=ACTIVE/PREPARING firstPresent=NOT_SUBMITTED",
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      predecessor ? predecessor->OwnerInstanceIdentity().value : 0);
}

bool CWinSystemWaylandVulkan::CommitPresentedOutputActivation(
    VulkanRuntimeBundle& candidate,
    VulkanRuntimeBundle* predecessor,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
    const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope,
    const std::optional<VulkanVideoOutputActivationAuthority>& videoOutputActivationAuthority)
    noexcept
{
  using namespace KODI::VIDEO;
  m_lastPhysicalPromotionRejection = nullptr;
  const auto reject = [this](const char* reason) {
    m_lastPhysicalPromotionRejection = reason;
    CLog::Log(LOGERROR,
              "PHYSICAL_PROMOTION phase=VALIDATE result=REJECTED reason={}", reason);
    return false;
  };
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return reject("OWNER_OR_RUNTIME_UNAVAILABLE");
  const bool guiOnlyActivation = runtimeOutputScope.has_value();
  const bool videoGuiActivation = videoOutputActivationAuthority.has_value();
  if (guiOnlyActivation == videoGuiActivation || !reservation.IsValid() ||
      !hostTicket.IsValid() || !hostTicket.presentation)
    return reject("SEALED_AUTHORITY_MISSING");

  const auto* const videoPreparation =
      videoGuiActivation ? &videoOutputActivationAuthority->candidatePreparation : nullptr;
  const auto* const videoScope = videoPreparation ? &videoPreparation->scope : nullptr;
  const auto targetGeneration = guiOnlyActivation ? runtimeOutputScope->presentationGeneration
                                                   : videoScope->presentationGeneration;
  const auto& targetIdentity = guiOnlyActivation ? runtimeOutputScope->presentationIdentity
                                                  : videoScope->presentationIdentity;
  const auto candidateOwner = guiOnlyActivation ? runtimeOutputScope->runtimeCandidateOwner
                                                 : videoScope->runtimeCandidateOwner;
  const auto candidateRuntimeGeneration = guiOnlyActivation ? runtimeOutputScope->runtimeGeneration
                                                            : videoScope->runtimeGeneration;
  const auto imageDescriptionResourceGeneration =
      guiOnlyActivation ? runtimeOutputScope->imageDescriptionResourceGeneration
                        : videoScope->imageDescriptionResourceGeneration;
  const uint64_t outputRequestGeneration =
      guiOnlyActivation ? runtimeOutputScope->request.generation
                        : reservation.physicalPlan.requestGeneration;

  if ((guiOnlyActivation && !runtimeOutputScope->IsValid()) ||
      (videoGuiActivation && !videoOutputActivationAuthority->IsValid()))
    return reject("VIDEO_OR_GUI_OUTPUT_AUTHORITY_INVALID");
  if (!candidate.IsActive() || m_runtimeController->CurrentExecutionRuntime() != &candidate ||
      candidate.OwnerInstanceIdentity() != candidateOwner ||
      candidate.Generation() != candidateRuntimeGeneration ||
      candidate.OutputPresentationTargetGeneration() != targetGeneration.value ||
      candidate.OutputPresentationTargetIdentity() != targetIdentity ||
      reservation.correlation != reservation.physicalPlan.correlation ||
      (guiOnlyActivation &&
       reservation.physicalPlan.requestGeneration != outputRequestGeneration) ||
      reservation.physicalPlan.candidateRuntimeIdentity !=
          std::optional{PhysicalActivationRuntimeIdentity{candidate.OwnerInstanceIdentity(),
                                                          candidate.Generation()}} ||
      hostTicket.candidate != &candidate ||
      hostTicket.presentation->generation != targetGeneration ||
      hostTicket.presentation->identity != targetIdentity ||
      candidate.OutputTransitionProvenance() != reservation.correlation)
    return reject("CANDIDATE_OR_LINEAGE_MISMATCH");
  if (!GetVideoOutputTransitionService().IsOutputActivationCurrent(reservation) ||
      !GetPresentationTargetAuthority().IsActivationTicketCurrent(*hostTicket.presentation))
    return reject("RESERVATION_OR_PTA_TICKET_STALE");

  if (videoGuiActivation)
  {
    const auto& videoAuthority = *videoOutputActivationAuthority;
    const auto& intent = videoAuthority.intent;
    const auto& scope = *videoScope;
    const auto& processing = intent.outputProcessingIntent;
    const auto* videoGraph = candidate.VideoGraph();
    if (processing)
    {
      if (!processing->IsValid())
        return reject("VIDEO_PROCESSING_INTENT_INVALID");
      if (processing->sourceRequirement.requirement != RuntimeContentRequirement::SDR)
        return reject("VIDEO_CONTENT_REQUIREMENT_NOT_SDR");
      if (processing->applicationRequest.domain != RuntimeOutputDomain::HDR ||
          processing->applicationRequest.participants != RuntimeOutputParticipants::VIDEO_GUI)
        return reject("VIDEO_APPLICATION_REQUEST_NOT_HDR_VIDEO_GUI");
    }
    if (!videoGraph)
      return reject("VIDEO_GRAPH_MISSING");
    // The exact composed source was sealed into the first-presentation authority before native
    // submission, and PreparePqSurfaceActivation revalidated that same output immediately before
    // submitting the attempt. The one-shot output may be consumed or replaced before asynchronous
    // PRESENTED feedback arrives; do not re-resolve the mutable ReadyOutput slot here.
    if (!videoAuthority.candidatePreparation.IsValid() ||
        videoAuthority.candidatePreparation.composedVideoSourceIdentity !=
            videoAuthority.candidatePreparation.frameAuthorization->frameIdentity)
      return reject("SEALED_COMPOSED_VIDEO_SOURCE_INVALID");
    if (GetVideoOutputPreparationAuthority().CandidateCorrelation(scope) !=
        std::optional{reservation.correlation})
      return reject("VIDEO_CANDIDATE_CORRELATION_MISMATCH");
    if (!GetVideoOutputPreparationAuthority().CandidateMatches(scope))
      return reject("VIDEO_CANDIDATE_PREPARATION_MISMATCH");
  }

  const auto policy = candidate.OutputPolicy();
  const auto* wayland = candidate.WaylandTarget();
  const bool hdr = videoGuiActivation ||
                   runtimeOutputScope->request.domain == RuntimeOutputDomain::HDR;
  const bool sdr = guiOnlyActivation &&
                   runtimeOutputScope->request.domain == RuntimeOutputDomain::SDR;
  const auto expectedEncoding = hdr ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR;
  const auto expectedPrimaries = hdr ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709;
  const auto expectedTransfer = hdr ? OutputColorTransfer::PQ : OutputColorTransfer::SDR;
  const auto expectedTargetEncoding = hdr ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709;
  const auto expectedComposition = hdr ? VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                                       : VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  const auto composition = candidate.CompositionGraph()
                               ? candidate.CompositionGraph()->ObserveTargetPreparation()
                               : std::nullopt;
  const bool candidateDomainMatches =
      policy && policy->encoding == expectedEncoding &&
      policy->outputPrimaries == expectedPrimaries &&
      candidate.OutputTransform().surfaceEncoding == expectedEncoding &&
      candidate.OutputTransform().primaries == expectedPrimaries &&
      candidate.OutputTransform().transfer == expectedTransfer &&
      candidate.OutputTransform().inputMode == expectedComposition && composition &&
      composition->mode == expectedComposition && composition->IsValid() &&
      (hdr ? candidate.CandidateImageDescription() && candidate.PqOutputContract()
           : sdr && !candidate.CandidateImageDescription() && !candidate.PqOutputContract());
  const auto& nativeIdentity = wayland ? wayland->Target().Identity()
                                       : VulkanWaylandPresentationTargetIdentity{};
  if ((!hdr && !sdr) || !candidateDomainMatches ||
      (guiOnlyActivation &&
       runtimeOutputScope->request.participants != RuntimeOutputParticipants::GUI_ONLY) ||
      !wayland || !wayland->Target().IsReady() ||
      nativeIdentity.presentationGeneration != targetGeneration.value ||
      nativeIdentity.surface != targetIdentity.surface ||
      nativeIdentity.drawable != targetIdentity.drawable ||
      candidate.OutputTransform().encoding != expectedTargetEncoding ||
      candidate.OutputTransform().range != targetIdentity.output.range)
    return reject("CANDIDATE_OUTPUT_DOMAIN_NOT_READY_OR_NOT_EXACT");

  if (hdr)
  {
    const auto description = candidate.CandidateImageDescription()->GetSnapshot();
    if (description.state != WaylandCandidateImageDescriptionState::READY ||
        !description.parameters || description.preparedResourceGeneration == 0 ||
        description.identity.runtimeCandidate != candidate.OwnerInstanceIdentity() ||
        description.identity.runtimeGeneration != candidate.Generation() ||
        description.identity.surface != targetIdentity.surface ||
        description.identity.drawable != targetIdentity.drawable ||
        description.preparedResourceGeneration != imageDescriptionResourceGeneration)
      return reject("PQ_IMAGE_DESCRIPTION_NOT_EXACT");
  }
  else if (imageDescriptionResourceGeneration != 0)
    return reject("SDR_IMAGE_DESCRIPTION_MUST_BE_NOT_REQUIRED");

  if (videoGuiActivation)
  {
    const auto& exactPreparation = videoPreparation->preparation;
    const auto& intent = videoOutputActivationAuthority->intent;
    const auto outputEnvironment = candidate.OutputEnvironment();
    if (videoPreparation->correlation != reservation.correlation ||
        !HasSameVideoPictureIdentity(videoPreparation->scope.sourceIdentity,
                                     intent.sourceIdentity) ||
        videoPreparation->scope.intentGeneration != intent.intentGeneration ||
        !intent.outputImageDescription ||
        exactPreparation.metadata.preparedResourceGeneration !=
            imageDescriptionResourceGeneration ||
        exactPreparation.metadata.encoding != intent.outputImageDescription->encoding ||
        exactPreparation.metadata.primaries != intent.outputImageDescription->primaries ||
        exactPreparation.metadata.transfer != intent.outputImageDescription->transfer ||
        exactPreparation.metadata.range != intent.outputImageDescription->range ||
        exactPreparation.gui.encoding != GuiCompositeEncoding::SDR_IN_PQ ||
        !outputEnvironment || !outputEnvironment->guiReferenceWhiteNits ||
        exactPreparation.gui.sdrReferenceWhiteNits !=
            *outputEnvironment->guiReferenceWhiteNits ||
        (intent.outputProcessingIntent &&
         exactPreparation.gui.sdrReferenceWhiteNits !=
             intent.outputProcessingIntent->guiReferenceWhiteNits))
      return reject("VIDEO_GUI_SI_TG_PREPARATION_MISMATCH");
  }

  const auto targets = GetPresentationTargetAuthority().Snapshot();
  const auto pendingAuthority = m_runtimeController->PendingFirstPresentationAuthority();
  if (!targets.preparing || targets.preparing->generation != targetGeneration ||
      targets.preparing->identity != targetIdentity ||
      targets.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      targets.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      targets.active.has_value() != hostTicket.presentation->expectedActive.has_value() ||
      (targets.active &&
       (targets.active->generation != *hostTicket.presentation->expectedActive ||
        targets.active->useAdmission != PresentationTargetUseAdmission::CLOSED)) ||
      (!targets.active && predecessor) ||
      (targets.active && (!predecessor ||
       predecessor->OutputPresentationTargetGeneration() != targets.active->generation.value ||
       predecessor->OutputPresentationTargetIdentity() != targets.active->identity ||
       !pendingAuthority ||
       !m_runtimeController->IsExactRetiredPredecessorProvenanceCurrent(*pendingAuthority))))
    return reject("PTA_OR_RETAINED_PREDECESSOR_MISMATCH");

  // Resolve the exact pending command through the sealed reservation correlation. No latest
  // request, current target, or execution-runtime fallback participates in promotion.
  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& pending = observer.Coordinator().GetPending();
  const auto& command = observer.CurrentCommand();
  if (!pending || pending->transitionGeneration != reservation.correlation.transitionGeneration ||
      !command)
    return reject("COORDINATOR_PENDING_COMMAND_MISMATCH");
  if (guiOnlyActivation)
  {
    if (pending->authorization.owner != OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST ||
        pending->authorization.runtimeOutputRequest != runtimeOutputScope->request ||
        !pending->authorization.targetUse ||
        pending->authorization.targetUse->targetGeneration != targetGeneration ||
        pending->authorization.targetUse->targetIdentity != targetIdentity ||
        pending->contracts.participants != OutputParticipantComposition::GUI_ONLY ||
        pending->contracts.videoRenderTargetRequired ||
        command->runtimeOutputCandidateScope != runtimeOutputScope ||
        command->authorization.runtimeOutputRequest != runtimeOutputScope->request)
      return reject("COORDINATOR_PENDING_COMMAND_MISMATCH");
  }
  else
  {
    const auto& exact = *videoOutputActivationAuthority;
    const auto& scope = exact.candidatePreparation.scope;
    const VideoOutputPolicyContract outputPolicy{
        scope.desiredOutputState, scope.rendererGeneration, scope.displayGeneration,
        scope.settingsGeneration, candidate.OutputEnvironment()};
    const auto rebuilt = command->preparation
                             ? BuildVideoOutputContracts(outputPolicy, *command->preparation)
                             : VideoOutputContractBuildResult{};
    const VulkanVideoOutputCandidatePreparation commandPreparation{
        scope, command->preparation.value_or(VideoOutputAdapterPreparation{}),
        reservation.correlation, exact.candidatePreparation.frameAuthorization,
        exact.candidatePreparation.composedVideoSourceIdentity};
    if (pending->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
        !exact.candidatePreparation.frameAuthorization ||
        !HasSameVideoPictureIdentity(
            pending->authorization.identity,
            exact.candidatePreparation.frameAuthorization->frameIdentity) ||
        !pending->authorization.targetUse ||
        pending->authorization.targetUse->targetGeneration != targetGeneration ||
        pending->authorization.targetUse->targetIdentity != targetIdentity ||
        pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
        !pending->contracts.videoRenderTargetRequired ||
        !command->candidatePreparationScope || *command->candidatePreparationScope != scope ||
        command->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
        !HasSameVideoPictureIdentity(
            command->authorization.identity,
            exact.candidatePreparation.frameAuthorization->frameIdentity) ||
        !command->authorization.targetUse ||
        command->authorization.targetUse->targetGeneration != targetGeneration ||
        command->authorization.targetUse->targetIdentity != targetIdentity ||
        !command->preparation || commandPreparation != exact.candidatePreparation ||
        !rebuilt.IsValid() ||
        !HasSameVideoOutputContracts(rebuilt.contracts, pending->contracts) ||
        GetVideoOutputPreparationAuthority().CandidateCorrelation(scope) !=
            std::optional{reservation.correlation})
      return reject("VIDEO_GUI_PENDING_COMMAND_OR_SI_TG_MISMATCH");
    if (!pendingAuthority ||
        pendingAuthority->videoOutputActivationAuthority != videoOutputActivationAuthority ||
        pendingAuthority->runtimeOutputCandidateScope)
      return reject("VIDEO_GUI_FIRST_PRESENT_AUTHORITY_MISMATCH");
  }

  struct CommitContext
  {
    CWinSystemWaylandVulkan* system;
    PresentationTargetActivationTicket ticket;
  } context{this, *hostTicket.presentation};
  const auto commitPresentationTarget = [](void* opaque) noexcept {
    auto* const commit = static_cast<CommitContext*>(opaque);
    return commit && commit->system &&
           commit->system->GetPresentationTargetAuthority().CommitActivation(commit->ticket) ==
               PresentationTargetCoordinatorResult::ACCEPTED;
  };

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_PROMOTION phase=COMMIT_BEGIN request={} transition={} candidateOwner={} "
      "candidateRuntime={} candidatePta={} predecessorPta={}",
      outputRequestGeneration, reservation.correlation.transitionGeneration,
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      targetGeneration.value,
      targets.active ? targets.active->generation.value : 0);

  const auto result = GetVideoOutputTransitionService().CommitOutputActivation(
      reservation, commitPresentationTarget, &context);
  if (result != OutputActivationCommitGateResult::COMMITTED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "PHYSICAL_PROMOTION phase=COMMIT result=REJECTED reason=SEALED_GATE status={}",
        static_cast<int>(result));
    return false;
  }

  if (videoGuiActivation)
  {
    const auto& exact = *videoOutputActivationAuthority;
    const auto& scope = exact.candidatePreparation.scope;
    const auto& frameAuthorization = exact.candidatePreparation.frameAuthorization;
    const auto promoted = frameAuthorization
                              ? GetVideoOutputPreparationAuthority().PromoteCandidateToActive(
                                    *frameAuthorization, reservation.correlation)
                              : std::nullopt;
    const bool exactPreparationPromoted = promoted &&
        VulkanVideoOutputCandidatePreparation{
            scope, *promoted, reservation.correlation, frameAuthorization,
            exact.candidatePreparation.composedVideoSourceIdentity} ==
            exact.candidatePreparation;
    if (!exactPreparationPromoted || !m_renderManager ||
        !m_renderManager->PromoteVulkanCandidateOutputPreparation(
            scope, reservation.correlation, *promoted))
    {
      CLog::Log(LOGFATAL,
                "WAYLAND-VULKAN physical promotion committed but exact video S/I/T/G "
                "publication failed; requesting fail-closed shutdown");
      if (m_runtimeController)
        m_runtimeController->RequestShutdown();
    }
  }

  const auto promotedTargets = GetPresentationTargetAuthority().Snapshot();
  const auto& promotedCoordinator = GetVideoOutputTransitionService().Observer().Coordinator();
  const bool committedStateValid =
      promotedTargets.active && promotedTargets.active->generation ==
                                    targetGeneration &&
      promotedTargets.active->identity == targetIdentity &&
      promotedTargets.active->useAdmission == PresentationTargetUseAdmission::OPEN &&
      (!targets.active ||
       (promotedTargets.retiring && promotedTargets.retiring->generation ==
                                       targets.active->generation &&
        promotedTargets.retiring->identity == targets.active->identity &&
        promotedTargets.retiring->useAdmission == PresentationTargetUseAdmission::CLOSED)) &&
      promotedCoordinator.GetActive() && !promotedCoordinator.GetPending();
  assert(committedStateValid);
  if (!committedStateValid)
    CLog::Log(LOGFATAL,
              "PHYSICAL_PROMOTION committed authority transaction produced an invalid role set");

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "COORDINATOR_PROMOTION candidate=ACTIVE transition={} owner={}",
      reservation.correlation.transitionGeneration,
      promotedCoordinator.GetActive()->ownerIdentity.value);
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "OWNER_PROMOTION candidate=ACTIVE owner={} runtime={}",
      promotedCoordinator.GetActive()->ownerIdentity.value, candidate.Generation());
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PTA_PROMOTION candidate=PREPARING_TO_ACTIVE candidateGeneration={} "
      "predecessor=ACTIVE_TO_RETIRING predecessorGeneration={} candidateUse=OPEN "
      "predecessorUse=CLOSED",
      promotedTargets.active->generation.value,
      promotedTargets.retiring ? promotedTargets.retiring->generation.value : 0);
  CLog::Log(LOGINFO,
            "VULKAN-GUI-PROGRESS phase=PTA_ACTIVE candidateGeneration={} owner={} "
            "runtimeGeneration={} drawableGeneration={} predecessorRetiring={} "
            "next=STEADY_STATE_GUI_PRESENTATION",
            promotedTargets.active->generation.value,
            promotedCoordinator.GetActive()->ownerIdentity.value, candidate.Generation(),
            promotedTargets.active->identity.drawable.value,
            promotedTargets.retiring.has_value());

  const auto facts = PublishActiveOutputPreparationFacts(candidate);
  KODI_VULKAN_DIAGNOSTIC_LOG(
      facts == OutputPreparationFactsStatus::READY ? LOGINFO : LOGWARNING,
      "PHYSICAL_PROMOTION activeOutputFacts={} candidateRuntime={}",
      facts == OutputPreparationFactsStatus::READY ? "READY" : "NOT_READY",
      candidate.Generation());
  if (!GetVideoOutputTransitionService().EndActivationDeferral(reservation.correlation))
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR, "PHYSICAL_PROMOTION activation deferral completion was not accepted");

  m_claimedFirstPresentationAuthority.reset();
  // CommitOutputActivation has crossed the no-fail commit gate. Do not report this as an
  // uncommitted transaction after any authority has published physical promotion.
  return true;
}

bool CWinSystemWaylandVulkan::CommitPresentedInitialOutputActivation(
    VulkanRuntimeBundle& candidate,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
    const VulkanRuntimeRealizationKey& realization,
    const VulkanWaylandPresentationTargetIdentity& nativeTarget,
    const VulkanCompositionTargetIdentity& compositionTarget) noexcept
{
  using namespace KODI::VIDEO;
  const auto reject = [](const char* reason) {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "PHYSICAL_PROMOTION phase=INITIAL_VALIDATE result=REJECTED reason={}", reason);
    return false;
  };
  if (!CheckRuntimeOwnerThread() || !m_runtimeController || !hostTicket.IsValid() ||
      !hostTicket.presentation || !hostTicket.candidate ||
      hostTicket.candidate != &candidate || hostTicket.presentation->expectedActive ||
      hostTicket.presentation->reaffirmsActive || !m_unpresentedInitialActivationTicket ||
      *m_unpresentedInitialActivationTicket != *hostTicket.presentation ||
      !IsPresentationActivationCurrent(*hostTicket.presentation))
    return reject("INITIAL_TICKET_NOT_CURRENT");
  if (!candidate.IsActive() || m_runtimeController->CurrentExecutionRuntime() != &candidate ||
      !candidate.RealizationKey() || *candidate.RealizationKey() != realization ||
      realization.surface != hostTicket.presentation->identity.surface ||
      realization.drawable != hostTicket.presentation->identity.drawable ||
      candidate.OutputPresentationTargetGeneration() != hostTicket.presentation->generation.value ||
      candidate.OutputPresentationTargetIdentity() != hostTicket.presentation->identity)
    return reject("INITIAL_RUNTIME_REALIZATION_MISMATCH");
  const auto* const wayland = candidate.WaylandTarget();
  const auto* const composition = candidate.CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                   : std::nullopt;
  const auto targetState = GetPresentationTargetAuthority().Snapshot();
  if (!wayland || !wayland->Target().IsReady() || wayland->Target().Identity() != nativeTarget ||
      nativeTarget.presentationGeneration != hostTicket.presentation->generation.value ||
      nativeTarget.surface != hostTicket.presentation->identity.surface ||
      nativeTarget.drawable != hostTicket.presentation->identity.drawable ||
      !compositionPreparation || !compositionPreparation->IsValid() ||
      compositionPreparation->target != compositionTarget || targetState.active ||
      targetState.retiring || !targetState.preparing ||
      targetState.preparing->identity != hostTicket.presentation->identity ||
      targetState.preparing->generation != hostTicket.presentation->generation ||
      targetState.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      targetState.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED)
    return reject("INITIAL_PHYSICAL_ROLES_OR_OWNER_PREPARATION_MISMATCH");

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_PROMOTION phase=INITIAL_COMMIT_BEGIN candidateOwner={} runtime={} target={} "
      "drawable={} swapchain={} compositionPool={}",
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      hostTicket.presentation->generation.value, nativeTarget.drawable.value,
      nativeTarget.swapchainGeneration, compositionTarget.poolGeneration);
  if (GetPresentationTargetAuthority().CommitActivation(*hostTicket.presentation) !=
      PresentationTargetCoordinatorResult::ACCEPTED)
    return reject("INITIAL_PTA_COMMIT_REJECTED");

  m_unpresentedInitialActivationTicket.reset();
  const auto facts = PublishActiveOutputPreparationFacts(candidate);
  if (facts != OutputPreparationFactsStatus::READY)
  {
    // PRESENTED is already physical proof. Keep PTA truthful and fail closed instead of
    // undoing the physical promotion or manufacturing a coordinator baseline.
    CLog::Log(LOGFATAL,
              "PHYSICAL_PROMOTION initial target is physically ACTIVE but output facts were not "
              "published status={}; requesting shutdown",
              static_cast<int>(facts));
    m_runtimeController->RequestShutdown();
  }
  // Initial activation consumes this one-shot authority just like a correlated replacement.
  // Do not let its cached claim prevent PresentRender() from claiming the next exact FPA.
  m_claimedFirstPresentationAuthority.reset();
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_PROMOTION phase=INITIAL_COMMIT result=COMPLETE target={} runtime={} "
      "outputFacts={}",
      hostTicket.presentation->generation.value, candidate.Generation(),
      facts == OutputPreparationFactsStatus::READY ? "READY" : "UNAVAILABLE_FAIL_CLOSED");
  return true;
}

KODI::VIDEO::OutputActivationCommitGateResult
CWinSystemWaylandVulkan::AbandonPostExecutionPhysicalActivation(
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
    const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope) noexcept
{
  using namespace KODI::VIDEO;
  if (!CheckRuntimeOwnerThread() || !m_runtimeController || !reservation.IsValid() ||
      !hostTicket.IsValid() || !hostTicket.presentation || !runtimeOutputScope ||
      !runtimeOutputScope->IsValid() || hostTicket.candidate != &candidate ||
      !candidate.IsActive() || m_runtimeController->CurrentExecutionRuntime() != &candidate ||
      candidate.OwnerInstanceIdentity() != runtimeOutputScope->runtimeCandidateOwner ||
      candidate.Generation() != runtimeOutputScope->runtimeGeneration ||
      candidate.OutputPresentationTargetGeneration() !=
          runtimeOutputScope->presentationGeneration.value ||
      candidate.OutputPresentationTargetIdentity() != runtimeOutputScope->presentationIdentity ||
      reservation.physicalPlan.correlation != reservation.correlation ||
      reservation.physicalPlan.requestGeneration != runtimeOutputScope->request.generation ||
      reservation.physicalPlan.candidateRuntimeIdentity !=
          std::optional{PhysicalActivationRuntimeIdentity{candidate.OwnerInstanceIdentity(),
                                                          candidate.Generation()}})
    return OutputActivationCommitGateResult::STALE;

  const auto& ptaTicket = *hostTicket.presentation;
  if (ptaTicket.generation != runtimeOutputScope->presentationGeneration ||
      ptaTicket.identity != runtimeOutputScope->presentationIdentity ||
      !GetPresentationTargetAuthority().IsActivationTicketCurrent(ptaTicket))
    return OutputActivationCommitGateResult::STALE;
  const auto targets = GetPresentationTargetAuthority().Snapshot();
  if (!targets.preparing || targets.preparing->generation != ptaTicket.generation ||
      targets.preparing->identity != ptaTicket.identity ||
      targets.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      targets.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      targets.active.has_value() != ptaTicket.expectedActive.has_value() ||
      (targets.active &&
       (targets.active->generation != *ptaTicket.expectedActive ||
        targets.active->lifecycle != PresentationTargetLifecycle::ACTIVE ||
        targets.active->useAdmission != PresentationTargetUseAdmission::CLOSED)))
    return OutputActivationCommitGateResult::STALE;

  auto& service = GetVideoOutputTransitionService();
  auto ticket = service.PrepareOutputActivationAbandonment(
      reservation, runtimeOutputScope->runtimeCandidateOwner);
  if (!ticket)
    return OutputActivationCommitGateResult::STALE;

  struct AbandonContext
  {
    CWinSystemWaylandVulkan* system{};
    PresentationTargetActivationTicket ticket;
  } context{this, ptaTicket};
  const auto abandonPresentationTarget = [](void* opaque) noexcept {
    auto* const abandon = static_cast<AbandonContext*>(opaque);
    if (!abandon || !abandon->system)
      return false;
    return abandon->system->GetPresentationTargetAuthority().AbandonActivation(
               abandon->ticket) == PresentationTargetCoordinatorResult::ACCEPTED;
  };

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_ACTIVATION_ABANDON phase=VALIDATE result=EXACT request={} transition={} "
      "candidateRuntime={} candidatePta={} predecessorPta={}",
      runtimeOutputScope->request.generation, reservation.correlation.transitionGeneration,
      candidate.Generation(), ptaTicket.generation.value,
      ptaTicket.expectedActive ? ptaTicket.expectedActive->value : 0);
  const auto result =
      service.CommitOutputActivationAbandonment(*ticket, abandonPresentationTarget, &context);
  if (result == OutputActivationCommitGateResult::COMMITTED)
    m_claimedFirstPresentationAuthority.reset();
  return result;
}

void CWinSystemWaylandVulkan::CancelOutputActivationTransaction(
    const VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
{
  if (!preparation.IsValid() || !CheckRuntimeOwnerThread())
    return;
  auto& transitionService = GetVideoOutputTransitionService();
  transitionService.CancelOutputActivationReservation(preparation.correlation, reservation);
  if (preparation.destructiveAttemptBegun && preparation.activationAttemptGeneration &&
      !preparation.previousSurfaceDestroyed &&
      !preparation.previousSurfaceDestructionPerformed &&
      !transitionService.AbortDestructiveActivationBeforeDisposition(
          preparation.correlation, *preparation.activationAttemptGeneration))
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
              "WAYLAND-VULKAN could not abort destructive activation before surface disposition");
  if (preparation.previousSurfaceDestructionPerformed &&
      !preparation.previousSurfaceDestroyed && preparation.activationAttemptGeneration)
  {
    const auto disposition = transitionService.RecordPreviousSurfaceDisposition(
        preparation.physicalActivationPlan, *preparation.activationAttemptGeneration,
        KODI::VIDEO::PreviousSurfaceDisposition::DESTROYED);
    if (disposition.code != KODI::VIDEO::OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
                "WAYLAND-VULKAN failed to record already-destroyed predecessor surface");
  }
}

void CWinSystemWaylandVulkan::FinishOutputActivationCancellation(
    const VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation) noexcept
{
  if (!preparation.IsValid() || !preparation.deferralBegun || !CheckRuntimeOwnerThread())
    return;
  if (!GetVideoOutputTransitionService().EndActivationDeferral(preparation.correlation))
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN activation cancellation lost its mailbox deferral");
}

void CWinSystemWaylandVulkan::OutputActivationCommitted(
    VulkanRuntimeBundle* predecessor,
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket) noexcept
{
  const bool ownerThread = CheckRuntimeOwnerThread();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (ownerThread && !reservation.IsValid() && hostTicket.presentation &&
      !hostTicket.presentation->reaffirmsActive &&
      !hostTicket.presentation->expectedActive && presentation.preparing &&
      presentation.preparing->generation == hostTicket.presentation->generation &&
      presentation.preparing->identity == hostTicket.presentation->identity &&
      m_runtimeController && m_runtimeController->CurrentExecutionRuntime() == &candidate &&
      candidate.OutputPresentationTargetGeneration() == hostTicket.presentation->generation.value &&
      candidate.OutputPresentationTargetIdentity() == hostTicket.presentation->identity)
  {
    // A no-transition startup activation has no output-coordinator reservation and therefore
    // cannot manufacture Slice-2/3 first-presentation authority. Keep only the exact PTA ticket
    // so a newer authoritative drawable can supersede this still-unpresented candidate safely.
    m_unpresentedInitialActivationTicket = hostTicket.presentation;
  }
  const bool alreadyPhysicalCurrent =
      ownerThread && hostTicket.presentation && presentation.active &&
      presentation.active->generation == hostTicket.presentation->generation &&
      presentation.active->identity == hostTicket.presentation->identity &&
      presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE;
  if (!alreadyPhysicalCurrent)
  {
    // This callback reports that runtime/backend activation completed. It is deliberately not
    // physical-presentation evidence: only CommitPresentedOutputActivation(), reached from the
    // exact owner-thread wp_presentation PRESENTED handoff, may promote PREPARING to ACTIVE.
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "WAYLAND-VULKAN runtime activation callback did not promote physical output; "
        "PRESENTED authority required ownerThread={} targetPresent={} targetActive={} "
        "candidateRuntime={} candidateGeneration={}",
        ownerThread, hostTicket.presentation.has_value(), presentation.active.has_value(),
        candidate.OwnerInstanceIdentity().value, candidate.Generation());
    return;
  }

  const auto candidatePolicy = candidate.OutputPolicy();
  if (candidatePolicy && candidatePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    if (!reservation.IsValid() || !scope ||
        scope->runtimeCandidateOwner != candidate.OwnerInstanceIdentity() ||
        scope->runtimeGeneration != candidate.Generation() ||
        GetVideoOutputPreparationAuthority().CandidateCorrelation(*scope) !=
            reservation.correlation ||
        !presentation.active || presentation.active->generation != scope->presentationGeneration ||
        presentation.active->identity != scope->presentationIdentity)
    {
      CLog::Log(LOGFATAL,
                "WAYLAND-VULKAN committed PQ target lacks exact candidate S/I/T/G promotion "
                "authority; requesting fail-closed shutdown");
      if (m_runtimeController)
        m_runtimeController->RequestShutdown();
      return;
    }

    const auto promoted = GetVideoOutputPreparationAuthority().PromoteCandidateToActive(
        *scope, reservation.correlation);
    if (!promoted || !m_renderManager ||
        !m_renderManager->PromoteVulkanCandidateOutputPreparation(
            *scope, reservation.correlation, *promoted))
    {
      CLog::Log(LOGFATAL,
                "WAYLAND-VULKAN failed to promote exact PQ candidate preparation after PTA "
                "activation; requesting fail-closed shutdown");
      if (m_runtimeController)
        m_runtimeController->RequestShutdown();
      return;
    }
  }

  // The conductor now records the physical target role. Publish corresponding preparation
  // facts only after that exact authority transition has committed.
  if (ownerThread)
  {
    static_cast<void>(PublishActiveOutputPreparationFacts(candidate));

    // BuildOutputRealizationInput() used a candidate-owned render-target
    // qualification while the successor was staged. Once this ordinary SDR
    // successor is authoritative, restore the exact current PresentationFrame
    // target before normal video presentation continues. Do not carry the
    // candidate T forward and do not weaken exact-target validation.
    if (predecessor && m_renderManager &&
        candidate.VideoGraph() &&
        candidatePolicy &&
        candidatePolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
        candidatePolicy->outputPrimaries ==
            KODI::VIDEO::OutputColorPrimaries::BT709)
    {
      m_renderManager->RequalifyCurrentOutputTargetAfterVulkanActivation();
    }
  }

  if (reservation.IsValid() && m_renderManager && ownerThread)
    static_cast<void>(m_renderManager->EndVulkanOutputActivationDeferral(
        reservation.correlation));
}

bool CWinSystemWaylandVulkan::RetiredRuntimeResourcesTerminal(
    const VulkanRuntimeBundle& runtime) const noexcept
{
  if (!runtime.IsCandidateImageDescriptionRetirementTerminal())
    return false;

  const auto& correlation = runtime.OutputTransitionProvenance();
  if (m_runtimeOwnerThread == std::thread::id{} ||
      m_runtimeOwnerThread != std::this_thread::get_id())
    return false;
  try
  {
    // A candidate can retain a historical owner identity after coordinator invalidation has
    // cleared currentOwner on its RETIRING bindings. Its immutable transition correlation remains
    // the exact provenance for those records; do not resolve them through the no-longer-current
    // owner identity.
    const auto bindings = correlation
                              ? GetVideoOutputTransitionService().OwnerBindingsFor(*correlation)
                              : runtime.ActiveOutputOwnerIdentity().IsValid()
                                    ? GetVideoOutputTransitionService().OwnerBindingsFor(
                                          runtime.ActiveOutputOwnerIdentity())
                                    : GetVideoOutputTransitionService()
                                          .OwnerBindingsForRuntimeOwner(
                                              runtime.OwnerInstanceIdentity());
    if (bindings.empty())
      return !runtime.HasOutputOwnerBindingsPublished();
    return std::all_of(bindings.begin(), bindings.end(),
                       [this, &runtime, &correlation](const auto& binding)
    {
      if (correlation ? binding.correlation != correlation
                      : binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity())
        return false;
      if (IsExactTransferredSurfaceBindingForActiveSuccessor(runtime, binding))
        return true;
      if ((binding.kind == KODI::VIDEO::OutputResourceKind::SURFACE ||
           binding.kind == KODI::VIDEO::OutputResourceKind::RUNTIME_OUTPUT_TARGET) &&
          binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity())
        return binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL;
      if (binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL)
        return false;
      return true;
    });
  }
  catch (...)
  {
    return false;
  }
}

bool CWinSystemWaylandVulkan::IsExactTransferredSurfaceBindingForActiveSuccessor(
    const VulkanRuntimeBundle& predecessor,
    const KODI::VIDEO::OutputOwnerResourceBinding& binding) const noexcept
{
  using KODI::VIDEO::OutputResourceKind;
  if (binding.kind != OutputResourceKind::SURFACE ||
      binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::ACTIVE ||
      !binding.ownerInstanceIdentity || !binding.creationOwnerInstanceIdentity ||
      *binding.creationOwnerInstanceIdentity != predecessor.OwnerInstanceIdentity() ||
      *binding.ownerInstanceIdentity == predecessor.OwnerInstanceIdentity() ||
      !predecessor.WaylandTarget() || !predecessor.WaylandTarget()->Target().IsReady() ||
      !predecessor.WaylandTarget()->SurfaceDomain() || !m_runtimeController)
    return false;

  // Resolve the backing owner only from the exact physically ACTIVE PTA target. Execution-current
  // or newest-runtime state is not evidence that this surface binding transferred.
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (!presentation.active)
    return false;
  const auto* successor = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
      presentation.active->generation, presentation.active->identity);
  if (!successor || successor == &predecessor ||
      successor->OwnerInstanceIdentity() != *binding.ownerInstanceIdentity ||
      !RuntimeMatchesPresentationTarget(*successor, *presentation.active) ||
      !successor->WaylandTarget() || !successor->WaylandTarget()->Target().IsReady() ||
      !successor->WaylandTarget()->SurfaceDomain())
    return false;

  const auto& predecessorTarget = predecessor.WaylandTarget()->Target().Identity();
  const auto& successorTarget = successor->WaylandTarget()->Target().Identity();
  return predecessorTarget.IsValid() && successorTarget.IsValid() &&
         predecessorTarget.surface == successorTarget.surface &&
         predecessorTarget.executionContext == successorTarget.executionContext &&
         predecessorTarget.swapchainGeneration != successorTarget.swapchainGeneration &&
         predecessor.WaylandTarget()->SurfaceDomain() ==
             successor->WaylandTarget()->SurfaceDomain();
}

bool CWinSystemWaylandVulkan::RuntimeRequiredByPresentationAuthority(
    const VulkanRuntimeBundle& runtime) noexcept
{
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto requiredBy = [&](const auto& target)
  {
    if (!target)
      return false;
    if (m_runtimeController)
    {
      const auto* exactOwner = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          target->generation, target->identity);
      if (exactOwner)
        return exactOwner == &runtime;
    }
    return RuntimeMatchesPresentationTarget(runtime, *target);
  };
  return requiredBy(presentation.active) || requiredBy(presentation.retiring);
}

bool CWinSystemWaylandVulkan::RuntimeMatchesPresentationTarget(
    const VulkanRuntimeBundle& runtime,
    const KODI::VIDEO::PresentationTargetInstance& target) noexcept
{
  return target.IsStructurallyValid() &&
         runtime.OutputPresentationTargetGeneration() == target.generation.value &&
         runtime.OutputPresentationTargetIdentity() == target.identity;
}

bool CWinSystemWaylandVulkan::ProgressRetiredRuntimeResources(
    VulkanRuntimeBundle& runtime) noexcept
{
  return ProgressRetiredRuntimeResourcesWithStatus(runtime) ==
         VulkanRuntimeRetiredResourcesProgress::COMPLETE;
}

VulkanRuntimeRetiredResourcesProgress
CWinSystemWaylandVulkan::ProgressRetiredRuntimeResourcesWithStatus(
    VulkanRuntimeBundle& runtime) noexcept
{
  using Progress = VulkanRuntimeRetiredResourcesProgress;
  if (!CheckRuntimeOwnerThread())
    return Progress::OWNER_UNAVAILABLE;

  const auto candidateDescription = runtime.ProgressCandidateImageDescriptionRetirement();
  if (candidateDescription ==
      VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE)
    return Progress::OWNER_UNAVAILABLE;
  if (candidateDescription ==
      VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
    return Progress::OWNER_ADMISSION_CLOSED;
  if (candidateDescription == VulkanRuntimeCandidateImageDescriptionRetirementStatus::
                                  IDENTITY_MISMATCH ||
      candidateDescription == VulkanRuntimeCandidateImageDescriptionRetirementStatus::
                                  RETIREMENT_FAILED)
    return Progress::FAILED;
  const bool candidateDescriptionTerminal =
      candidateDescription ==
          VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED ||
      candidateDescription == VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE;
  const auto imageDescriptionResourceTerminal =
      [this, &runtime, candidateDescriptionTerminal](
          const KODI::VIDEO::OutputOwnerResourceBinding& binding)
  {
    if (!binding.ownerResourceGeneration)
      return false;
    if (binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity())
    {
      const auto& owner = runtime.CandidateImageDescription();
      if (!owner)
        return false;
      const auto description = owner->GetSnapshot();
      return description.preparedResourceGeneration == *binding.ownerResourceGeneration &&
             candidateDescriptionTerminal;
    }
    return IsImageDescriptionResourceTerminal(*binding.ownerResourceGeneration);
  };

  const bool terminalAuthority = HasFinalShutdownAuthority(runtime);
  if (!runtime.IsLocallyQuiescent() && !terminalAuthority)
    return Progress::PENDING;

  // A stale, never-presented runtime may still own the exact PTA PREPARING slot. Once its
  // candidate-local work is quiescent, terminalize only that exact target before releasing the
  // runtime's target/surface bindings. The existing ACTIVE predecessor is deliberately untouched.
  // Candidates that entered presentation commit, or lack the controller's unpresented-retirement
  // authorization, cannot use this cancellation path.
  if (!terminalAuthority && runtime.UnpresentedCandidateRetirementAuthorized() &&
      !runtime.PresentationCommitEntered())
  {
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    const auto candidateGeneration = KODI::VIDEO::PresentationTargetGeneration{
        runtime.OutputPresentationTargetGeneration()};
    const auto& candidateIdentity = runtime.OutputPresentationTargetIdentity();
    if (presentation.preparing && presentation.preparing->generation == candidateGeneration &&
        presentation.preparing->identity == candidateIdentity)
    {
      if (m_runtimeController &&
          !m_runtimeController->CanCancelPreparingPresentationTarget(candidateGeneration,
                                                                     candidateIdentity))
        return Progress::PENDING;
      const auto cancelled =
          GetPresentationTargetAuthority().CancelPreparing(candidateGeneration, candidateIdentity);
      if (cancelled != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-CANDIDATE-RETIREMENT targetCancellation=PENDING owner={} runtime={} "
            "targetGeneration={} drawable={} result={}",
            runtime.OwnerInstanceIdentity().value, runtime.Generation(), candidateGeneration.value,
            candidateIdentity.drawable.value, static_cast<int>(cancelled));
        return Progress::PENDING;
      }
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-CANDIDATE-RETIREMENT targetCancellation=TERMINAL reason=EXACT_UNPRESENTED_"
          "CANDIDATE_QUIESCENT owner={} runtime={} targetGeneration={} drawable={} "
          "activePredecessorPreserved={}",
          runtime.OwnerInstanceIdentity().value, runtime.Generation(), candidateGeneration.value,
          candidateIdentity.drawable.value,
          GetPresentationTargetAuthority().Snapshot().active.has_value());
    }
  }

  const auto& correlation = runtime.OutputTransitionProvenance();
  try
  {
    const auto getBindings = [&]()
    {
      return correlation
                 ? GetVideoOutputTransitionService().OwnerBindingsFor(*correlation)
                 : runtime.ActiveOutputOwnerIdentity().IsValid()
                       ? GetVideoOutputTransitionService().OwnerBindingsFor(
                             runtime.ActiveOutputOwnerIdentity())
                       : GetVideoOutputTransitionService().OwnerBindingsForRuntimeOwner(
                             runtime.OwnerInstanceIdentity());
    };
    const auto complete = [&](const KODI::VIDEO::OutputOwnerResourceBinding& binding)
    {
      const auto& retiring =
          GetVideoOutputTransitionService().Observer().Coordinator().GetRetiring();
      const bool coordinatorOwnsCurrentOwner =
          binding.currentOwner.IsValid() &&
          std::any_of(retiring.begin(), retiring.end(), [&binding](const auto& record)
                      { return record.ownerIdentity == binding.currentOwner; });
      if (coordinatorOwnsCurrentOwner)
      {
        // A resource created under an older transition correlation can later retire as part of
        // the coordinator's active-owner record. In that case the exact current owner is the
        // coordinator's retirement key; using the immutable creation correlation would address
        // an unrelated (or nonexistent) retirement generation.
        return GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
            binding.currentOwner, binding.kind, *binding.requirement.token,
            KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
      }
      return correlation
                 ? GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
                       *correlation, binding.kind, *binding.requirement.token,
                       KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS)
                 : GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
                       binding.currentOwner, binding.kind, *binding.requirement.token,
                       KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
    };
    const auto ownedByRuntime = [&](const auto& binding)
    {
      return correlation ? binding.correlation == correlation
                         : binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
                               binding.currentOwner.IsValid();
    };
    auto bindings = getBindings();
    if (bindings.empty())
    {
      if (runtime.HasOutputOwnerBindingsPublished())
        return Progress::FAILED;
      if (!candidateDescriptionTerminal)
        return Progress::PENDING;
      if (terminalAuthority && !runtime.IsLocallyQuiescent() &&
          !runtime.IsFinalShutdownTerminal() && !FinalizeRuntimeForFinalShutdown(runtime))
        return Progress::FAILED;
      return runtime.IsLocallyQuiescent() || runtime.IsFinalShutdownTerminal()
                 ? Progress::COMPLETE
                 : Progress::PENDING;
    }

    if (terminalAuthority && !runtime.IsLocallyQuiescent() &&
        !runtime.IsFinalShutdownTerminal())
    {
      // External metadata/GUI owners still require their own exact owner-thread retirement.
      // Terminal device authority only substitutes for Vulkan-owned physical retirement.
      for (const auto& binding : bindings)
      {
        if (!ownedByRuntime(binding))
          return Progress::FAILED;
        if (binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL)
          continue;
        if (binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::RETIRING ||
            !binding.requirement.HasToken())
          return Progress::FAILED;
        if (binding.kind == KODI::VIDEO::OutputResourceKind::METADATA &&
            !imageDescriptionResourceTerminal(binding))
          return Progress::PENDING;
        if (binding.kind == KODI::VIDEO::OutputResourceKind::GUI_COMPOSITE &&
            (!binding.ownerResourceGeneration ||
             !IsGuiCompositeResourceTerminal(
                 {*binding.ownerResourceGeneration,
                  binding.ownerInstanceIdentity.value_or(
                      KODI::VIDEO::OutputOwnerInstanceIdentity{})})))
          return Progress::PENDING;
      }
      if (!FinalizeRuntimeForFinalShutdown(runtime))
        return Progress::FAILED;
      for (const auto& binding : bindings)
      {
        if ((binding.kind != KODI::VIDEO::OutputResourceKind::SURFACE &&
             binding.kind != KODI::VIDEO::OutputResourceKind::RUNTIME_OUTPUT_TARGET) ||
            binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL)
          continue;
        if (binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity() ||
            !binding.requirement.HasToken())
          return Progress::FAILED;
        const auto completed = complete(binding);
        if (completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::UPDATED &&
            completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::COMPLETE &&
            completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::
                                    TERMINAL_AFTER_COORDINATOR_INVALIDATION)
          return Progress::FAILED;
      }
      bindings = getBindings();
    }

    for (const auto& binding : bindings)
    {
      if (!ownedByRuntime(binding))
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-CANDIDATE-RETIREMENT result=FAILED reason=BINDING_PROVENANCE_MISMATCH "
            "owner={} runtime={} correlationPresent={} bindingCorrelation={}:{} "
            "bindingOwner={}",
            runtime.OwnerInstanceIdentity().value, runtime.Generation(), correlation.has_value(),
            binding.correlation ? binding.correlation->coordinatorLifetimeIdentity.value : 0,
            binding.correlation ? binding.correlation->transitionGeneration : 0,
            binding.ownerInstanceIdentity ? binding.ownerInstanceIdentity->value : 0);
        return Progress::FAILED;
      }
      if (IsExactTransferredSurfaceBindingForActiveSuccessor(runtime, binding))
        continue;
      if (binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL)
        continue;
      if (binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::FAILED ||
          binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::RETIRING ||
          !binding.requirement.HasToken())
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-CANDIDATE-RETIREMENT result=FAILED reason=BINDING_NOT_RETIRING "
            "owner={} runtime={} kind={} lifecycle={} tokenPresent={}",
            runtime.OwnerInstanceIdentity().value, runtime.Generation(),
            static_cast<int>(binding.kind), static_cast<int>(binding.lifecycle),
            binding.requirement.HasToken());
        return Progress::FAILED;
      }

      bool ownerTerminal = false;
      switch (binding.kind)
      {
        case KODI::VIDEO::OutputResourceKind::SURFACE:
          if (runtime.IsFinalShutdownTerminal())
            ownerTerminal = binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity();
          else if (binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity())
          {
            auto* wayland = runtime.WaylandTarget();
            if (!wayland || !wayland->Target().IsReady())
              ownerTerminal = runtime.ReleaseRetiredWaylandTarget();
            else if (wayland->Target().CanDestroyForDestructiveActivation())
              ownerTerminal = runtime.ReleaseRetiredWaylandTarget();
            else if (m_finalShutdownRequested && EnsureFinalShutdownAuthority(runtime))
            {
              const auto authority = std::find_if(
                  m_finalShutdownAuthorities.begin(), m_finalShutdownAuthorities.end(),
                  [&runtime](const auto& entry)
                  { return entry.foundation == runtime.FoundationDomain(); });
              ownerTerminal = authority != m_finalShutdownAuthorities.end() &&
                              authority->authority &&
                              runtime.DestroyWaylandTargetForFinalShutdown(*authority->authority);
            }
          }
          break;
        case KODI::VIDEO::OutputResourceKind::RENDER_TARGET:
          ownerTerminal = true;
          break;
        case KODI::VIDEO::OutputResourceKind::RUNTIME_OUTPUT_TARGET:
          ownerTerminal = binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
                          (runtime.IsFinalShutdownTerminal() ||
                           runtime.ReleaseRetiredOutputTarget());
          break;
        case KODI::VIDEO::OutputResourceKind::METADATA:
          ownerTerminal = imageDescriptionResourceTerminal(binding);
          break;
        case KODI::VIDEO::OutputResourceKind::GUI_COMPOSITE:
        {
          const auto resource = binding.ownerResourceGeneration
                                    ? std::optional{KODI::VIDEO::GuiCompositeResourceIdentity{
                                          *binding.ownerResourceGeneration,
                                          binding.ownerInstanceIdentity.value_or(
                                              KODI::VIDEO::OutputOwnerInstanceIdentity{})}}
                                    : std::nullopt;
          ownerTerminal = resource && IsGuiCompositeResourceTerminal(*resource);
          const bool exactCompositionOwnerDrained =
              resource && binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
              binding.creationOwnerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
              *binding.ownerResourceGeneration == runtime.Generation() &&
              runtime.IsLocallyQuiescent() && runtime.CompositionGraph() &&
              !runtime.CompositionGraph()->Targets().HasOutstandingOwnership();
          if (!ownerTerminal && exactCompositionOwnerDrained)
          {
            // Vulkan VIDEO_GUI publishes this participant resource as the runtime generation.
            // Runtime-local quiescence drains graph publication/command ownership, while the
            // exact graph's target pool separately proves that no composition image lease remains.
            // If a separate GUI participant exists, its exact resource must also be absent from
            // active/ready/retiring state; an exact RETIRING record can be completed from this
            // graph proof. A missing optional participant cannot block retirement of the exact
            // runtime-owned graph resource.
            const auto participant = GetGuiCompositeParticipantSnapshot();
            if (!participant)
              ownerTerminal = true;
            else if (IsGuiCompositeResourceTerminal(*resource))
              ownerTerminal = true;
            else
            {
              const bool exactParticipantRetiring = std::any_of(
                  participant->retiring.begin(), participant->retiring.end(),
                  [&resource](const auto& record)
                  { return resource && record.candidate.resource == *resource; });
              if (exactParticipantRetiring)
              {
                const auto retired = CompleteGuiCompositeRetirement(
                    *resource, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE);
                ownerTerminal = retired == KODI::VIDEO::GuiCompositeParticipantStatus::COMPLETE &&
                                IsGuiCompositeResourceTerminal(*resource);
              }
              else
              {
                const bool exactParticipantStillOwnsResource =
                    (participant->active && participant->active->resource == *resource) ||
                    (participant->ready && participant->ready->resource == *resource);
                if (!exactParticipantStillOwnsResource)
                  ownerTerminal = true;
              }
            }
            if (ownerTerminal)
              KODI_VULKAN_DIAGNOSTIC_LOG(
                  LOGINFO,
                  "VULKAN-OWNER-RETIREMENT kind=GUI_COMPOSITE owner={} runtime={} "
                  "resourceGeneration={} evidence=EXACT_COMPOSITION_POOL_DRAINED "
                  "result=TERMINAL",
                  binding.ownerInstanceIdentity->value, runtime.Generation(),
                  *binding.ownerResourceGeneration);
          }
          break;
        }
      }
      if (!ownerTerminal)
      {
        return Progress::PENDING;
      }

      const auto completed = complete(binding);
      if (completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::UPDATED &&
          completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::COMPLETE &&
          completed.status !=
              KODI::VIDEO::OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-CANDIDATE-RETIREMENT result=FAILED reason=EXACT_BINDING_COMPLETION_REJECTED "
            "owner={} runtime={} kind={} token={} completionStatus={}",
            runtime.OwnerInstanceIdentity().value, runtime.Generation(),
            static_cast<int>(binding.kind), binding.requirement.token->generation,
            static_cast<int>(completed.status));
        return Progress::FAILED;
      }
    }
    return candidateDescriptionTerminal && RetiredRuntimeResourcesTerminal(runtime)
               ? Progress::COMPLETE
               : Progress::PENDING;
  }
  catch (...)
  {
    return Progress::FAILED;
  }
}

KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
CWinSystemWaylandVulkan::GetOutputPreparationSurfaceSnapshot() const
{
  return m_outputPreparationSurfaceOwner.GetSnapshot();
}

KODI::VIDEO::GuiCompositePreparationProducerSnapshot
CWinSystemWaylandVulkan::GetOutputPreparationGuiSnapshot() const
{
  return m_outputPreparationGuiOwner.GetSnapshot();
}

std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
CWinSystemWaylandVulkan::GetGuiCompositeParticipantSnapshot() const
{
  if (m_guiCompositeSnapshotForTesting)
    return m_guiCompositeSnapshotForTesting();
  return CWinSystemWayland::GetGuiCompositeParticipantSnapshot();
}

KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
CWinSystemWaylandVulkan::SubmitCurrentOutputAuthorizationCommandWithStatus(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  if (m_submitOutputAuthorizationCommandForTesting)
    return m_submitOutputAuthorizationCommandForTesting(command);
  return CWinSystemWayland::SubmitCurrentOutputAuthorizationCommandWithStatus(command);
}

bool CWinSystemWaylandVulkan::IsOutputPreparationCandidateCurrent(
    const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope) const
{
  using namespace KODI::VIDEO;
  if (!scope.IsValid() || !m_runtimeController ||
      !GetVideoOutputPreparationAuthority().CandidateMatches(scope))
    return false;

  const auto staged = m_runtimeController->StagedPreparationObservation();
  const auto* runtime = m_runtimeController->StagedExecutionRuntime();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto& intent = m_runtimeRecipe.videoOutputPreparationIntent;
  if (!staged || !runtime || !intent || !intent->IsValid() || staged->intent != *intent ||
      m_runtimeRecipe.outputEnvironment.Identity() != scope.outputEnvironment ||
      staged->candidateOwner != scope.runtimeCandidateOwner ||
      staged->candidateRuntimeGeneration != scope.runtimeGeneration ||
      intent->sourceIdentity.epoch != scope.sourceIdentity.epoch ||
      intent->sourceIdentity.sequence != scope.sourceIdentity.sequence ||
      intent->sourceIdentity.timelineGeneration != scope.sourceIdentity.timelineGeneration ||
      intent->intentGeneration != scope.intentGeneration ||
      intent->rendererPolicyGeneration != scope.rendererGeneration ||
      intent->displayPolicyGeneration != scope.displayGeneration ||
      intent->settingsPolicyGeneration != scope.settingsGeneration ||
      intent->presentationTargetGeneration != scope.presentationGeneration ||
      intent->presentationTargetIdentity != scope.presentationIdentity ||
      intent->outputPolicyAuthorityIdentity != scope.outputPolicy.authorityIdentity ||
      intent->outputPolicyGeneration != scope.outputPolicy.generation ||
      runtime->OwnerInstanceIdentity() != scope.runtimeCandidateOwner ||
      runtime->Generation() != scope.runtimeGeneration || !runtime->IsPreparedForActivation() ||
      runtime->OutputPresentationTargetGeneration() != scope.presentationGeneration.value ||
      runtime->OutputPresentationTargetIdentity() != scope.presentationIdentity ||
      !presentation.preparing ||
      presentation.preparing->generation != scope.presentationGeneration ||
      presentation.preparing->identity != scope.presentationIdentity)
    return false;

  const auto policy = runtime->OutputPolicy();
  const auto& environment = runtime->OutputEnvironment();
  const auto* wayland = runtime->WaylandTarget();
  const auto& descriptionOwner = runtime->CandidateImageDescription();
  const auto* composition = runtime->CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                  : std::nullopt;
  if (!policy || policy->authorityIdentity != scope.outputPolicy.authorityIdentity ||
      policy->generation != scope.outputPolicy.generation ||
      policy->encoding != OutputSurfaceEncoding::PQ || !environment ||
      environment->Identity() != scope.outputEnvironment ||
      !environment->IsValidForDisplay(scope.displayGeneration) || !wayland ||
      wayland->Realization().surfaceEncoding != OutputSurfaceEncoding::PQ ||
      wayland->Realization().primaries != OutputColorPrimaries::BT2020 ||
      wayland->Realization().transfer != OutputColorTransfer::PQ ||
      wayland->Realization().range != scope.presentationIdentity.output.range ||
      wayland->Realization().channelDepth != 10 || !runtime->PqOutputContract() ||
      !runtime->PqOutputContract()->IsValid() ||
      runtime->PqOutputContract()->channelDepth != wayland->Realization().channelDepth ||
      !wayland->PreparedPqPresentationRepresentation() || !descriptionOwner || !composition ||
      !compositionPreparation || !compositionPreparation->IsValid() ||
      compositionPreparation->mode !=
          KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      compositionPreparation->executionContext.contextGeneration !=
          scope.executionContextGeneration ||
      composition->ExecutionContext() != compositionPreparation->executionContext ||
      composition->WorkingDomain().policy != scope.outputPolicy)
    return false;

  const auto description = descriptionOwner->GetSnapshot();
  return description.state == WaylandCandidateImageDescriptionState::READY &&
         description.preparedResourceGeneration == scope.imageDescriptionResourceGeneration &&
         description.identity.runtimeCandidate == scope.runtimeCandidateOwner &&
         description.identity.runtimeGeneration == scope.runtimeGeneration &&
         description.identity.outputPolicy == scope.outputPolicy &&
         description.identity.surface == scope.presentationIdentity.surface &&
         description.identity.drawable == scope.presentationIdentity.drawable &&
         description.parameters && intent->outputImageDescription &&
         HasSameOutputImageDescriptionContract(*description.parameters,
                                               *intent->outputImageDescription);
}

bool CWinSystemWaylandVulkan::IsOutputPreparationCandidateFrameCurrent(
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const
{
  using namespace KODI::VIDEO;
  if (!authorization.IsValid() || !m_runtimeController)
    return false;

  const auto currentScope = GetVideoOutputPreparationAuthority().CandidateScope();
  if (!currentScope || !HasSameCandidateOutputEnvironment(authorization.candidateScope,
                                                           *currentScope) ||
      authorization.frameIdentity.epoch != currentScope->sourceIdentity.epoch ||
      authorization.frameIdentity.timelineGeneration !=
          currentScope->sourceIdentity.timelineGeneration ||
      authorization.candidateScope.intentGeneration > currentScope->intentGeneration ||
      authorization.rendererGeneration != currentScope->rendererGeneration ||
      authorization.executionBinding.owner != currentScope->runtimeCandidateOwner ||
      authorization.executionBinding.runtimeGeneration != currentScope->runtimeGeneration ||
      authorization.executionBinding.outputPolicy != currentScope->outputPolicy ||
      authorization.executionBinding.outputEnvironment != currentScope->outputEnvironment ||
      authorization.executionBinding.executionContextGeneration !=
          currentScope->executionContextGeneration ||
      authorization.executionBinding.presentationGeneration != currentScope->presentationGeneration ||
      authorization.executionBinding.presentationIdentity != currentScope->presentationIdentity ||
      authorization.executionBinding.imageDescriptionResourceGeneration !=
          currentScope->imageDescriptionResourceGeneration ||
      !IsOutputPreparationCandidateCurrent(*currentScope))
    return false;

  const auto staged = m_runtimeController->StagedPreparationObservation();
  return staged && staged->intent.sourceIdentity.epoch == authorization.frameIdentity.epoch &&
         staged->intent.sourceIdentity.timelineGeneration ==
             authorization.frameIdentity.timelineGeneration &&
         staged->intent.intentGeneration >= authorization.candidateScope.intentGeneration &&
         staged->intent.rendererLifecycleGeneration == authorization.rendererLifecycleGeneration &&
         staged->intent.rendererExecutionGeneration ==
             authorization.rendererExecutionGeneration &&
         staged->candidateOwner == authorization.candidateScope.runtimeCandidateOwner &&
         staged->candidateRuntimeGeneration == authorization.candidateScope.runtimeGeneration &&
         staged->intent.outputProcessingIntent.has_value() ==
             authorization.processingIntent.has_value() &&
         (!authorization.processingIntent ||
          (staged->intent.outputProcessingIntent->applicationRequest ==
               authorization.processingIntent->applicationRequest &&
           staged->intent.outputProcessingIntent->outputEnvironment ==
               authorization.processingIntent->outputEnvironment &&
           staged->intent.outputProcessingIntent->outputRange ==
               authorization.processingIntent->outputRange &&
           staged->intent.outputProcessingIntent->guiReferenceWhiteNits ==
               authorization.processingIntent->guiReferenceWhiteNits &&
           staged->intent.outputProcessingIntent->guiReferenceWhiteProvenance ==
               authorization.processingIntent->guiReferenceWhiteProvenance));
}

CWinSystemWaylandVulkan::OutputPreparationFactsStatus
CWinSystemWaylandVulkan::PublishActiveOutputPreparationFacts(
    const VulkanRuntimeBundle& runtime) noexcept
{
  using namespace KODI::VIDEO;

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto roleGeneration = [](const auto& role)
  { return role ? role->generation.value : uint64_t{0}; };
  const auto roleDrawable = [](const auto& role)
  { return role ? role->identity.drawable.value : uint64_t{0}; };
  const auto ownerFor = [&](const auto& role)
  {
    if (!role || !m_runtimeController)
      return uint64_t{0};
    const auto* owner = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        role->generation, role->identity);
    return owner ? owner->OwnerInstanceIdentity().value : uint64_t{0};
  };

  const auto* baselineRuntime = presentation.active && m_runtimeController
                                    ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                          presentation.active->generation,
                                          presentation.active->identity)
                                    : nullptr;
  const auto* resolvedWayland = baselineRuntime ? baselineRuntime->WaylandTarget() : nullptr;
  const auto* resolvedTarget = resolvedWayland ? &resolvedWayland->Target() : nullptr;
  const auto* resolvedNative =
      resolvedTarget && resolvedTarget->IsReady() ? &resolvedTarget->Identity() : nullptr;
  CLog::Log(
      LOGINFO,
      "PHYSICAL-PRESENTATION-OWNER activePresentationGeneration={} activeSurface={} "
      "activeDrawable={} resolvedRuntimeOwner={} resolvedRuntimeGeneration={} "
      "resolvedRuntimePresentationGeneration={} resolvedSwapchainGeneration={} "
      "resolvedExecutionContextGeneration={} currentRuntimeOwner={} currentRuntimeGeneration={} "
      "result={} reason={}",
      roleGeneration(presentation.active),
      presentation.active ? presentation.active->identity.surface.generation : uint64_t{0},
      roleDrawable(presentation.active),
      baselineRuntime ? baselineRuntime->OwnerInstanceIdentity().value : uint64_t{0},
      baselineRuntime ? baselineRuntime->Generation() : uint64_t{0},
      resolvedNative ? resolvedNative->presentationGeneration : uint64_t{0},
      resolvedNative ? resolvedNative->swapchainGeneration : uint64_t{0},
      resolvedNative ? resolvedNative->executionContext.contextGeneration : uint64_t{0},
      runtime.OwnerInstanceIdentity().value, runtime.Generation(),
      baselineRuntime ? "EXACT_MATCH" : "WAIT",
      baselineRuntime ? "NONE" : "NO_EXACT_COMMITTED_OWNER");
  const auto currentWayland = runtime.WaylandTarget();
  const uint64_t currentPresentation =
      currentWayland && currentWayland->Target().IsReady()
          ? currentWayland->Target().Identity().presentationGeneration
          : 0;
  CLog::Log(LOGINFO,
            "BASELINE-ADOPT stage=PHYSICAL_TUPLE physicalRuntimeOwner={} "
            "physicalRuntimeGeneration={} physicalPresentationGeneration={} "
            "activeGeneration={} activeDrawable={} activeRuntimeOwner={} "
            "preparingGeneration={} preparingDrawable={} preparingRuntimeOwner={} "
            "retiringGeneration={} retiringDrawable={} retiringRuntimeOwner={} "
            "executionCandidateOwner={} executionCandidateGeneration={} "
            "executionCandidatePresentationGeneration={} executionCandidateState={}",
            baselineRuntime ? baselineRuntime->OwnerInstanceIdentity().value : uint64_t{0},
            baselineRuntime ? baselineRuntime->Generation() : uint64_t{0},
            resolvedNative ? resolvedNative->presentationGeneration : uint64_t{0},
            roleGeneration(presentation.active), roleDrawable(presentation.active),
            ownerFor(presentation.active), roleGeneration(presentation.preparing),
            roleDrawable(presentation.preparing), ownerFor(presentation.preparing),
            roleGeneration(presentation.retiring), roleDrawable(presentation.retiring),
            ownerFor(presentation.retiring), runtime.OwnerInstanceIdentity().value,
            runtime.Generation(), currentPresentation, RuntimeStateName(runtime.State()));

  if (!presentation.active || !presentation.active->AdmitsNewUse() || !baselineRuntime)
  {
    CLog::Log(LOGINFO,
              "BASELINE-ADOPT stage=WAIT reason=ACTIVE_PRESENTATION_RUNTIME_NOT_AVAILABLE");
    return OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME;
  }

  const auto* wayland = baselineRuntime->WaylandTarget();
  const auto& environment = baselineRuntime->OutputEnvironment();
  const auto* outputGraph = baselineRuntime->OutputGraph();
  const auto* pqOutputGraph = baselineRuntime->PqOutputGraph();
  const VulkanOutputTargetPool* outputTargets = outputGraph ? &outputGraph->Targets()
      : pqOutputGraph ? &pqOutputGraph->Targets() : nullptr;

  // Baseline S/T ownership comes from the committed runtime that realizes the exact
  // PresentationTargetAuthority ACTIVE identity, which may be the retained predecessor while
  // a newer runtime candidate is committed for a PREPARING target.
  if (!wayland || !wayland->Target().IsReady() || !environment ||
      !environment->HasAuthoritativeGuiFacts() || !environment->range ||
      !environment->guiReferenceWhiteNits || !outputTargets || !outputTargets->IsValid() ||
      outputTargets->TargetCount() == 0)
  {
    CLog::Log(LOGWARNING,
              "BASELINE-ADOPT stage=REJECT reason=ACTIVE_PRESENTATION_RUNTIME_INCOMPLETE");
    return OutputPreparationFactsStatus::REJECTED;
  }

  const auto& target = wayland->Target();
  const auto& identity = target.Identity();
  const auto& realization = wayland->Realization();
  if (identity.presentationGeneration != presentation.active->generation.value ||
      identity.surface != presentation.active->identity.surface ||
      identity.drawable != presentation.active->identity.drawable ||
      baselineRuntime->OutputPresentationTargetIdentity() != presentation.active->identity)
  {
    CLog::Log(LOGINFO,
              "BASELINE-ADOPT stage=WAIT reason=ACTIVE_PRESENTATION_IDENTITY_UNMATCHED "
              "activeGeneration={} runtimePresentationGeneration={}",
              presentation.active->generation.value, identity.presentationGeneration);
    return OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME;
  }

  const auto policy = baselineRuntime->OutputPolicy();
  const auto compositionPreparation = baselineRuntime->CompositionGraph()
                                          ? baselineRuntime->CompositionGraph()
                                                ->ObserveTargetPreparation()
                                          : std::nullopt;
  const bool sdrRoute =
      realization.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      realization.primaries == OutputColorPrimaries::BT709 &&
      realization.transfer == OutputColorTransfer::SDR && policy &&
      policy->encoding == OutputSurfaceEncoding::SDR;
  const auto description = baselineRuntime->CandidateImageDescription()
                               ? std::optional{baselineRuntime->CandidateImageDescription()
                                                   ->GetSnapshot()}
                               : std::nullopt;
  const bool pqRoute =
      realization.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      realization.primaries == OutputColorPrimaries::BT2020 &&
      realization.transfer == OutputColorTransfer::PQ && policy &&
      policy->encoding == OutputSurfaceEncoding::PQ && baselineRuntime->PqOutputContract() &&
      baselineRuntime->PqOutputContract()->IsValid() && description &&
      description->state == WaylandCandidateImageDescriptionState::READY &&
      description->preparedResourceGeneration != 0 &&
      description->identity.runtimeCandidate == baselineRuntime->OwnerInstanceIdentity() &&
      description->identity.runtimeGeneration == baselineRuntime->Generation() &&
      description->identity.outputPolicy ==
          OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} &&
      description->identity.surface == identity.surface &&
      description->identity.drawable == identity.drawable && compositionPreparation &&
      compositionPreparation->IsValid() &&
      compositionPreparation->mode ==
          KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      description->parameters &&
      description->parameters->encoding == realization.surfaceEncoding &&
      description->parameters->primaries == realization.primaries &&
      description->parameters->transfer == realization.transfer &&
      description->parameters->range == realization.range &&
      baselineRuntime->PqOutputContract()->intent.outputPrimaries == realization.primaries &&
      baselineRuntime->PqOutputContract()->intent.transfer == realization.transfer &&
      baselineRuntime->PqOutputContract()->range == realization.range &&
      baselineRuntime->PqOutputContract()->channelDepth == realization.channelDepth;
  const bool supportedRoute = sdrRoute || pqRoute;
  const auto activeGuiEncoding =
      sdrRoute ? GuiCompositeEncoding::SDR_DIRECT : GuiCompositeEncoding::SDR_IN_PQ;
  const uint64_t activeGuiResourceGeneration =
      sdrRoute ? 0 : baselineRuntime->Generation();

  // Semantic output facts are projected only from the runtime backing the
  // exact ACTIVE PTA target. SDR retains its legacy direct route; PQ uses the
  // already-promoted candidate resources and never re-prepares its description.
  if (!identity.IsValid() || !supportedRoute || realization.channelDepth == 0 ||
      realization.executionContext != identity.executionContext ||
      realization.range != *environment->range ||
      (pqRoute && (realization.channelDepth != 10 || !activeGuiResourceGeneration)))
  {
    CLog::Log(LOGWARNING,
              "BASELINE-ADOPT stage=REJECT reason=ACTIVE_PRESENTATION_REALIZATION_INVALID");
    return OutputPreparationFactsStatus::REJECTED;
  }

  const uint64_t physicalGeneration = identity.swapchainGeneration;

  const bool newPhysicalLifetime =
      m_outputPreparationRuntimeOwner != baselineRuntime->OwnerInstanceIdentity() ||
      m_outputPreparationSwapchainGeneration != physicalGeneration;

  const auto accepted = [](const OutputPreparationProducerPublicationResult& result)
  {
    return result.status == OutputPreparationProducerPublicationStatus::PUBLISHED ||
           result.status == OutputPreparationProducerPublicationStatus::UNCHANGED;
  };

  if (newPhysicalLifetime)
  {
    if (m_outputPreparationRuntimeOwner.IsValid())
    {
      static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());
      static_cast<void>(m_outputPreparationGuiOwner.RetirePhysicalLifetime());
      m_outputPreparationRuntimeOwner = {};
      m_outputPreparationSwapchainGeneration = 0;
    }
    const auto surfaceBegin =
        m_outputPreparationSurfaceOwner.BeginPhysicalLifetime(
            realization.surfaceEncoding);
    const auto guiBegin =
        m_outputPreparationGuiOwner.BeginPhysicalLifetime(
            activeGuiEncoding);

    if (!accepted(surfaceBegin) || !accepted(guiBegin))
    {
      CLog::Log(
          LOGERROR,
          "WAYLAND-VULKAN failed to begin active output "
          "output-preparation producer lifetime");
      return OutputPreparationFactsStatus::REJECTED;
    }
  }

  const auto surface =
      m_outputPreparationSurfaceOwner.PublishAvailable(
          realization.surfaceEncoding,
          realization.channelDepth,
          realization.range,
          OutputPreparationSupport::UNSUPPORTED);

  // The resource generation names the candidate composition target-pool
  // lifetime already owned by this runtime; it is not a per-frame target.
  const auto gui =
      m_outputPreparationGuiOwner.PublishAvailable(
          activeGuiEncoding,
          *environment->guiReferenceWhiteNits,
          *environment->range,
          OutputPreparationSupport::UNSUPPORTED,
          activeGuiResourceGeneration);

  if (!accepted(surface) || !accepted(gui))
  {
      CLog::Log(
          LOGERROR,
          "WAYLAND-VULKAN failed to publish active output "
          "output-preparation facts");
    return OutputPreparationFactsStatus::REJECTED;
  }

  m_outputPreparationRuntimeOwner = baselineRuntime->OwnerInstanceIdentity();
  m_outputPreparationSwapchainGeneration = physicalGeneration;

  const auto surfaceSnapshot =
      m_outputPreparationSurfaceOwner.GetSnapshot();
  const auto guiSnapshot =
      m_outputPreparationGuiOwner.GetSnapshot();

  bool baselineAvailable{false};
  if (supportedRoute && identity.IsValid())
  {
    const auto geometry = target.Geometry().drawableExtent;
    if (geometry.Width() <= 0 || geometry.Height() <= 0 ||
        !guiSnapshot.facts.IsValid() ||
        guiSnapshot.facts.availability != OutputPreparationAvailability::AVAILABLE ||
        guiSnapshot.facts.encoding != activeGuiEncoding ||
        !guiSnapshot.facts.range)
      return OutputPreparationFactsStatus::REJECTED;

    VideoOutputContracts contracts;
    contracts.surface = {realization.surfaceEncoding, realization.channelDepth,
                         realization.range};
    contracts.metadata = pqRoute
                             ? *description->parameters
                             : OutputImageDescriptionContract{realization.surfaceEncoding,
                                                              realization.primaries,
                                                              realization.transfer,
                                                              realization.range,
                                                              {}};
    contracts.gui = {activeGuiEncoding,
                     guiSnapshot.facts.sdrReferenceWhiteNits, *guiSnapshot.facts.range};
    const auto& activeCoordinator =
        GetVideoOutputTransitionService().Observer().Coordinator().GetActive();
    if (baselineRuntime->VideoGraph())
    {
      // The output coordinator already owns the exact VIDEO_GUI contract that was admitted and
      // promoted with this physical target. Requalification must compare that route, not project
      // it into a GUI_ONLY startup baseline (which necessarily differs in participants and T).
      // Retain its exact T identity while deriving surface/metadata/GUI facts afresh from the
      // committed runtime and its output environment.
      if (!activeCoordinator || !activeCoordinator->targetUse ||
          activeCoordinator->targetUse->targetGeneration != presentation.active->generation ||
          activeCoordinator->targetUse->targetIdentity != presentation.active->identity ||
          activeCoordinator->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
          !activeCoordinator->contracts.videoRenderTargetRequired)
        return OutputPreparationFactsStatus::REJECTED;

      contracts.target = activeCoordinator->contracts.target;
      const auto& targetContract = contracts.target;
      if (targetContract.encoding != presentation.active->identity.output.targetEncoding ||
          targetContract.primaries != realization.primaries ||
          targetContract.transfer != realization.transfer ||
          targetContract.range != realization.range || targetContract.width == 0 ||
          targetContract.height == 0 ||
          targetContract.executionContextGeneration != identity.executionContext.contextGeneration)
        return OutputPreparationFactsStatus::REJECTED;
      contracts.participants = OutputParticipantComposition::VIDEO_GUI;
      contracts.videoRenderTargetRequired = true;
      contracts.outputWidth = targetContract.width;
      contracts.outputHeight = targetContract.height;
    }
    else
    {
      contracts.participants = OutputParticipantComposition::GUI_ONLY;
      contracts.videoRenderTargetRequired = false;
      contracts.outputWidth = static_cast<uint32_t>(geometry.Width());
      contracts.outputHeight = static_cast<uint32_t>(geometry.Height());
    }
    contracts.executionContextGeneration = identity.executionContext.contextGeneration;

    const OutputExistingPhysicalBaselineFacts baselineFacts{
        {presentation.active->generation, presentation.active->identity},
        baselineRuntime->OwnerInstanceIdentity(), baselineRuntime->Generation(),
        identity.swapchainGeneration, identity.executionContext.contextGeneration,
        surfaceSnapshot.facts};
    CLog::Log(LOGINFO,
              "BASELINE-ADOPT stage=PHYSICAL_FACTS runtimePresent={} runtimeState={} "
              "runtimeOwner={} runtimeGeneration={} presentationActivePresent=checked "
              "surfacePresent={} surfaceGeneration={} drawableGeneration={} "
              "presentationGeneration={} runtimeOutputTargetPresent={} runtimeOutputTargetCount={} "
              "guiPresent={} metadataRequirement={} qualification=APPLICATION_STARTUP",
              baselineRuntime->IsActive(), RuntimeStateName(baselineRuntime->State()),
              baselineRuntime->OwnerInstanceIdentity().value, baselineRuntime->Generation(),
              identity.surface.IsValid(), identity.swapchainGeneration,
              identity.drawable.value, identity.presentationGeneration,
              outputTargets->TargetCount() != 0, outputTargets->TargetCount(),
              guiSnapshot.IsValid(), pqRoute ? "EXACT_ACTIVE_PQ_DESCRIPTION" : "NATIVE_SDR");
    const auto adopted = GetVideoOutputTransitionService().AdoptExistingPhysicalBaseline(
        baselineFacts, contracts);
    baselineAvailable = adopted.code == OutputCoordinatorResultCode::ADOPTED_BASELINE;
    if (baselineAvailable)
    {
      const auto& active = GetVideoOutputTransitionService().Observer().Coordinator().GetActive();
      CLog::Log(LOGINFO,
                "OUTPUT-COORDINATOR-MUTATION operation=adopt-baseline activeOwner=0->{} "
                "physicalTargetGeneration={} runtimeOwner={} runtimeGeneration={} "
                "coordinatorPending={}",
                active ? active->ownerIdentity.value : 0, presentation.active->generation.value,
                baselineRuntime->OwnerInstanceIdentity().value, baselineRuntime->Generation(),
                GetVideoOutputTransitionService().Observer().Coordinator().GetPending().has_value());
    }
    else
    {
      CLog::Log(LOGWARNING,
                "BASELINE-ADOPT stage=REJECT reason=TRANSITION_SERVICE_REJECTED status={}",
                static_cast<int>(adopted.code));
    }
  }

  CLog::Log(
      LOGINFO,
      "R1-SG-PUBLISH runtimeGeneration={} swapchainGeneration={} "
      "surfaceValid={} surfaceGeneration={} "
      "guiValid={} guiGeneration={}",
      baselineRuntime->Generation(),
      physicalGeneration,
      surfaceSnapshot.IsValid(),
      surfaceSnapshot.publicationGeneration,
      guiSnapshot.IsValid(),
      guiSnapshot.publicationGeneration);
  return baselineAvailable ? OutputPreparationFactsStatus::READY
                           : OutputPreparationFactsStatus::REJECTED;
}

void CWinSystemWaylandVulkan::RetireActiveOutputPreparationFacts(
    const VulkanRuntimeBundle& runtime) noexcept
{
  if (m_outputPreparationRuntimeOwner != runtime.OwnerInstanceIdentity())
    return;

  static_cast<void>(m_outputPreparationSurfaceOwner.RetirePhysicalLifetime());
  static_cast<void>(m_outputPreparationGuiOwner.RetirePhysicalLifetime());

  m_outputPreparationRuntimeOwner = {};
  m_outputPreparationSwapchainGeneration = 0;
}

bool CWinSystemWaylandVulkan::Attach(VulkanRuntimeBundle& runtime) noexcept
{
  return AttachRuntimeBundle(runtime);
}

bool CWinSystemWaylandVulkan::Activate(VulkanRuntimeBundle& runtime) noexcept
{
  if (CRenderSystemVulkan::RuntimeBundle() != &runtime || !CRenderSystemVulkan::InitRenderSystem())
    return false;
  if (m_renderManager && runtime.HasNativeGraph())
    runtime.PublishRendererContext(*m_renderManager);
  static_cast<void>(PublishActiveOutputPreparationFacts(runtime));
  return true;
}

bool CWinSystemWaylandVulkan::Retire(VulkanRuntimeBundle& runtime) noexcept
{
  if (CRenderSystemVulkan::RuntimeBundle() != &runtime)
    return false;

  auto* wayland = runtime.WaylandTarget();
  if (wayland && wayland->Target().IsReady())
  {
    if (wayland->Target().CanDestroy())
    {
      if (!runtime.ReleaseRetiredWaylandTarget())
        return false;
    }
    else
    {
      if (!EnsureFinalShutdownAuthority(runtime))
        return false;
      const auto authority = std::find_if(
          m_finalShutdownAuthorities.begin(), m_finalShutdownAuthorities.end(),
          [&runtime](const auto& entry)
          { return entry.foundation == runtime.FoundationDomain(); });
      if (authority == m_finalShutdownAuthorities.end() || !authority->authority ||
          !runtime.DestroyWaylandTargetForFinalShutdown(*authority->authority))
        return false;
    }
  }
  return CRenderSystemVulkan::DestroyRenderSystem();
}

bool CWinSystemWaylandVulkan::RetireSupersededRuntime(VulkanRuntimeBundle& runtime) noexcept
{
  if (!CheckRuntimeOwnerThread() || CRenderSystemVulkan::RuntimeBundle() == &runtime ||
      (!runtime.IsLocallyQuiescent() &&
       !(m_finalShutdownRequested && runtime.IsFinalShutdownTerminal())) ||
      !RetiredRuntimeResourcesTerminal(runtime))
    return false;
  if (const auto candidateScope = GetVideoOutputPreparationAuthority().CandidateScope();
      candidateScope && candidateScope->runtimeCandidateOwner == runtime.OwnerInstanceIdentity() &&
      candidateScope->runtimeGeneration == runtime.Generation())
  {
    if (const auto gui = GetGuiCompositeParticipantSnapshot(); gui && gui->ready &&
        gui->ready->resource.generation == candidateScope->runtimeGeneration)
      static_cast<void>(RevokeGuiCompositeCandidate(*gui->ready));
    static_cast<void>(GetVideoOutputPreparationAuthority().RevokeCandidate(*candidateScope));
  }
  if (!runtime.IsFinalShutdownTerminal() &&
      (!runtime.BeginRetire() || !runtime.FinishRetire()))
    return false;
  Detach(runtime);
  return true;
}

void CWinSystemWaylandVulkan::Detach(VulkanRuntimeBundle& runtime) noexcept
{
  RetireActiveOutputPreparationFacts(runtime);
  if (CRenderSystemVulkan::RuntimeBundle() == &runtime)
  {
    DetachRuntimeBundle();
  }
}

bool CWinSystemWaylandVulkan::BeginBaseRender() noexcept
{
  if (m_beginBaseRenderForTesting)
    return true;
  return CRenderSystemVulkan::BeginRender();
}

VulkanRuntimeOutputRealizationResult CWinSystemWaylandVulkan::RealizeNativeOutput(
    const VulkanRuntimeBundle::OutputRealizationInput& input) noexcept
{
  auto* runtime = m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
  if (!runtime)
    return {VulkanRuntimeOutputRealizationStatus::INVALID_STATE};

  auto result = runtime->RealizeOutput(input);
  if (result.Succeeded())
    static_cast<void>(PublishActiveOutputPreparationFacts(*runtime));
  return result;
}

bool CWinSystemWaylandVulkan::AdmitNativeVideo(
    const VulkanLibplaceboProducerBundleRequest& request, CRenderManager& renderManager) noexcept
{
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-PREPARE phase=ADMISSION_ENTER");
  const bool ownerThread = CheckRuntimeOwnerThread();
  if (!ownerThread)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=ADMISSION status=REJECTED reason=WRONG_OWNER_THREAD");
    return false;
  }

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  auto* runtime = m_runtimeController && presentation.active
                      ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                            presentation.active->generation, presentation.active->identity)
                      : nullptr;
  if (!runtime)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 reason=NO_EXACT_ACTIVE_OWNER "
              "activePresent={} activeGeneration={} activeSurface={} activeDrawable={} "
              "controllerPresent={} controllerState={} controllerGeneration={} currentRuntimeGeneration={}",
              presentation.active.has_value(),
              presentation.active ? presentation.active->generation.value : 0,
              presentation.active ? presentation.active->identity.surface.generation : 0,
              presentation.active ? presentation.active->identity.drawable.value : 0,
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
              m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
                  ? m_runtimeController->CurrentExecutionRuntime()->Generation()
                  : 0);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=ADMISSION status=REJECTED reason=NO_ACTIVE_RUNTIME");
    return false;
  }

  const auto* foundation = runtime->Foundation();
  const auto execution = foundation
                             ? foundation->Device().ExecutionContext()
                             : KODI::RENDERING::GraphicsExecutionContextIdentity{};
  const auto realization = runtime->RealizationKey();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=1 state={} runtimeGeneration={} "
            "controllerState={} controllerGeneration={} executionGeneration={} "
            "presentationGeneration={} drawableGeneration={} ptaActiveGeneration={} "
            "ptaSurface={} ptaDrawable={} currentRuntimeGeneration={} exactOwner=1",
            RuntimeStateName(runtime->State()), runtime->Generation(),
            m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                : "NO_CONTROLLER",
            m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
            execution.contextGeneration, realization ? realization->presentation.value : 0,
            realization ? realization->drawable.value : 0,
            presentation.active->generation.value,
            presentation.active->identity.surface.generation,
            presentation.active->identity.drawable.value,
            m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
                ? m_runtimeController->CurrentExecutionRuntime()->Generation()
                : 0);

  // Install the physical output baseline before video-graph attachment can
  // lead to the first output-preparation command. The baseline is owned by
  // the already-active GUI/runtime/presentation tuple, not by the video graph.
  if (!runtime->RendererContext().vulkanVideoGraph)
  {
    const auto baseline = PublishActiveOutputPreparationFacts(*runtime);
    if (baseline != OutputPreparationFactsStatus::READY)
    {
      const bool waiting =
          baseline == OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          waiting ? LOGINFO : LOGWARNING,
          "VULKAN-VIDEO-PREPARE phase=BASELINE status={} reason={}",
          waiting ? "WAITING" : "REJECTED",
          waiting ? "ACTIVE_PRESENTATION_RUNTIME_NOT_AVAILABLE"
                  : "ACTIVE_PHYSICAL_BASELINE_UNAVAILABLE");
      return false;
    }
  }

  // Repeated preparation is an idempotent publication of the already-valid
  // active graph. The context is published only after the recipe is known to
  // be persisted, so callers cannot observe an unpersisted graph.
  if (runtime->RendererContext().vulkanVideoGraph)
  {
    if (!m_runtimeRecipe.videoRequest)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=REJECTED "
                "reason=ACTIVE_GRAPH_WITHOUT_VIDEO_REQUEST");
      return false;
    }
    if (!m_runtimeController)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=REJECTED "
                "reason=NO_RUNTIME_CONTROLLER");
      return false;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-PREPARE phase=RECIPE_ENTER mode=IDEMPOTENT");
    if (!m_runtimeController->SetRecipe(m_runtimeRecipe))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=REJECTED "
                "reason=CONTROLLER_REJECTED_IDEMPOTENT_RECIPE");
      return false;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status=ACCEPTED "
              "reason=IDEMPOTENT_RECIPE_PERSISTED");
    m_renderManager = &renderManager;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=CONTEXT_ENTER graph={} runtimeValidTokenPresent={}",
              static_cast<void*>(runtime->RendererContext().vulkanVideoGraph),
              runtime->RendererContext().vulkanVideoRuntimeValid != nullptr);
    runtime->PublishRendererContext(renderManager);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=CONTEXT_RESULT status=RETURNED "
              "reason=VOID_CONTEXT_ASSIGNMENT");
    return true;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=ATTACH_ENTER runtimeGeneration={} state={} "
            "existingVideoGraph=0",
            runtime->Generation(), RuntimeStateName(runtime->State()));
  const auto previousRecipe = m_runtimeRecipe;
  auto admittedRecipe = previousRecipe;
  admittedRecipe.videoRequest = request;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-PREPARE phase=RECIPE_ENTER mode=VIDEO_GRAPH_ADMISSION");
  const bool recipePublished =
      m_runtimeController && m_runtimeController->SetRecipe(admittedRecipe);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT status={} reason={}",
            recipePublished ? "ACCEPTED" : "REJECTED",
            recipePublished ? "VIDEO_REQUEST_PERSISTED_BEFORE_GRAPH_PUBLICATION" :
                              (m_runtimeController ? "CONTROLLER_REJECTED_RECIPE" : "NO_RUNTIME_CONTROLLER"));
  if (!recipePublished)
  {
    return false;
  }
  m_runtimeRecipe = admittedRecipe;

  const auto attachResult = runtime->AttachVideoGraph(request);
  const bool attached = attachResult.IsAccepted();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=ATTACH_RESULT status={} disposition={} reason={} "
            "graphPresent={} runtimeState={} controllerState={} controllerGeneration={}",
            attached ? "SUCCESS" : "FAILED",
            static_cast<int>(attachResult.disposition), attachResult.reason,
            runtime->RendererContext().vulkanVideoGraph != nullptr, RuntimeStateName(runtime->State()),
            m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                : "NO_CONTROLLER",
            m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0);
  if (!attached)
  {
    const bool recipeRolledBack = m_runtimeController->SetRecipe(previousRecipe);
    if (recipeRolledBack)
      m_runtimeRecipe = previousRecipe;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=ADMISSION status=REJECTED "
              "reason=ATTACH_VIDEO_GRAPH_FAILED recipeRollback={}", recipeRolledBack);
    return false;
  }

  m_renderManager = &renderManager;
  const auto context = runtime->RendererContext();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=CONTEXT_ENTER graph={} runtimeValidTokenPresent={}",
            static_cast<void*>(context.vulkanVideoGraph), context.vulkanVideoRuntimeValid != nullptr);
  runtime->PublishRendererContext(renderManager);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=CONTEXT_RESULT status=RETURNED "
            "reason=VOID_CONTEXT_ASSIGNMENT");
  return true;
}

bool CWinSystemWaylandVulkan::RequestSystemNeutralOutputPolicy(
    KODI::VIDEO::OutputSurfaceEncoding encoding,
    KODI::VIDEO::OutputColorPrimaries outputPrimaries) noexcept
{
  // Policy selection is frozen into the first runtime recipe. It cannot mutate an active
  // runtime or bypass the existing output activation coordinator.
  if (!CheckRuntimeOwnerThread() || m_runtimeController)
    return false;
  return m_outputPolicyAuthority.RequestSystemNeutral(encoding, outputPrimaries).Succeeded();
}

void CWinSystemWaylandVulkan::DetachVideoRenderManager(CRenderManager& renderManager)
{
  // The RenderManager publication is a non-owning borrow. Only the exact
  // manager that established the publication may revoke it.
  if (m_renderManager != &renderManager)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-FRAME-BRIDGE RENDER_MANAGER state=DETACH_IGNORED "
        "reason=OWNER_MISMATCH published={} requested={}",
        static_cast<void*>(m_renderManager),
        static_cast<void*>(&renderManager));
    return;
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-VIDEO-FRAME-BRIDGE RENDER_MANAGER state=REVOKED "
      "reason=RENDER_MANAGER_TERMINAL_DETACH");

  // UnInit joins all video producers before revoking this exact borrowed manager. Clear content
  // participation only at that owner-thread detach boundary, preserving the independent GUI
  // preference (SDR or HDR) in the application policy.
  {
    std::lock_guard lock(m_runtimeContentRequirementMutex);
    m_pendingRuntimeContentRequirement.reset();
  }
  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  if (applicationPolicy)
  {
    const auto update =
        applicationPolicy->SetContentRequirement(KODI::WINDOWING::RuntimeContentRequirement::NONE);
    OnRuntimeOutputRequestChanged(update.request);
  }

  m_renderManager = nullptr;
  {
    std::unique_lock lock(m_videoOutputPreparationMutex);
    m_pendingVideoOutputPreparation.reset();
  }

  // Video presentation is no longer expected after terminal RenderManager teardown. Revoke the
  // exact active presentation owner's graph, preserving its independent GUI/composition runtime.
  // If native work is still draining, retain only the exact target correlation and retry from the
  // owner-thread render progression path.
  if (m_runtimeController)
  {
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    if (presentation.active)
    {
      const KODI::VIDEO::PresentationTargetUseCorrelation exactTarget{
          presentation.active->generation, presentation.active->identity};
      auto* const owner = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          exactTarget.targetGeneration, exactTarget.targetIdentity);
      if (owner && owner->HasNativeGraph())
      {
        static_cast<void>(owner->SetPresentedVideoFrame(false, std::nullopt));
        if (owner->VideoGraph() && !owner->DetachVideoGraph())
          m_pendingVideoGraphDetach = exactTarget;
      }
    }
  }

  // The exact graph is detached immediately when quiescent, or by the owner-thread
  // progression retry above. Remove video-only desired state so later display/settings
  // refreshes are system-neutral GUI successors, not permanently gated video
  // environment successors.
  ClearVideoRuntimeIntentAfterRendererShutdown();

  // RenderManager is only a participant in the application-lifetime
  // color-policy authority. Its shutdown correctly revokes renderer-qualified
  // facts. Once that participant is detached, restore the window-system-owned
  // conservative GUI policy instead of leaving the current authority empty or
  // treating retained history as current authority.
  static_cast<void>(PublishInitialVideoColorPolicySnapshot());
}

bool CWinSystemWaylandVulkan::SetVideoOutput(const VideoPicture* videoPicture)
{
  // Native Vulkan does not use the legacy VideoPicture output selector.
  // RenderManager lifetime is handled explicitly by DetachVideoRenderManager().
  static_cast<void>(videoPicture);
  return false;
}

bool CWinSystemWaylandVulkan::PrepareVideoRenderer(CRenderManager& renderManager)
{
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-VIDEO-PREPARE phase=ENTER override=CWinSystemWaylandVulkan");
  const bool ownerThread = CheckRuntimeOwnerThread();
  if (!ownerThread)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RESULT success=0 reason=WRONG_OWNER_THREAD "
              "admissionAttempted=0");
    return false;
  }
  if (m_pendingVideoGraphDetach)
  {
    ProgressPendingVideoGraphDetach();
    if (m_pendingVideoGraphDetach)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-PREPARE phase=RESULT success=0 reason=PREVIOUS_GRAPH_DETACH_PENDING "
          "targetGeneration={}",
          m_pendingVideoGraphDetach->targetGeneration.value);
      return false;
    }
  }
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  auto* runtime = m_runtimeController && presentation.active
                      ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                            presentation.active->generation, presentation.active->identity)
                      : nullptr;
  if (!runtime)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 reason=NO_EXACT_ACTIVE_OWNER "
              "activePresent={} activeGeneration={} activeSurface={} activeDrawable={} "
              "controllerPresent={} controllerState={} controllerGeneration={} currentRuntimeGeneration={}",
              presentation.active.has_value(),
              presentation.active ? presentation.active->generation.value : 0,
              presentation.active ? presentation.active->identity.surface.generation : 0,
              presentation.active ? presentation.active->identity.drawable.value : 0,
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
              m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
                  ? m_runtimeController->CurrentExecutionRuntime()->Generation()
                  : 0);
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RESULT success=0 reason=NO_ACTIVE_RUNTIME "
              "admissionAttempted=0 attachAttempted=0");
    return false;
  }

  const auto* foundation = runtime->Foundation();
  const auto execution = foundation
                             ? foundation->Device().ExecutionContext()
                             : KODI::RENDERING::GraphicsExecutionContextIdentity{};
  const auto realization = runtime->RealizationKey();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=1 state={} runtimeGeneration={} "
            "controllerState={} controllerGeneration={} executionGeneration={} "
            "presentationGeneration={} drawableGeneration={} ptaActiveGeneration={} "
            "ptaSurface={} ptaDrawable={} currentRuntimeGeneration={} exactOwner=1",
            RuntimeStateName(runtime->State()), runtime->Generation(),
            m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                : "NO_CONTROLLER",
            m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
            execution.contextGeneration, realization ? realization->presentation.value : 0,
            realization ? realization->drawable.value : 0,
            presentation.active->generation.value,
            presentation.active->identity.surface.generation,
            presentation.active->identity.drawable.value,
            m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
                ? m_runtimeController->CurrentExecutionRuntime()->Generation()
                : 0);
  if (!runtime->IsActive())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RESULT success=0 reason=RUNTIME_NOT_ACTIVE "
              "runtimeState={} admissionAttempted=0 attachAttempted=0",
              RuntimeStateName(runtime->State()));
    return false;
  }

  const bool admitted =
      AdmitNativeVideo(VulkanLibplaceboProducerBundleRequest{}, renderManager);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=RESULT success={} reason={} admissionAttempted=1 "
            "runtimeGeneration={} graphPresent={}",
            admitted, admitted ? "VIDEO_GRAPH_AND_CONTEXT_PUBLISHED" : "ADMISSION_REJECTED",
            runtime->Generation(), runtime->RendererContext().vulkanVideoGraph != nullptr);
  return admitted;
}

void CWinSystemWaylandVulkan::OnVideoOutputTransitionRequested(
    const KODI::VIDEO::OutputCoordinatorResult& request,
    const KODI::VIDEO::OutputPresentationAuthorization& authorization,
    const KODI::VIDEO::VideoOutputColorState* desiredOutput,
    CRenderManager& renderManager)
{
  const auto correlation = request.correlation.value_or(
      KODI::VIDEO::OutputTransitionCorrelation{});
  if (!correlation.IsValid() || !CheckRuntimeOwnerThread())
    return;
  m_renderManager = &renderManager;

  if (m_runtimeController && request.code == KODI::VIDEO::OutputCoordinatorResultCode::REQUESTED)
  {
    const auto staged = m_runtimeController->StagedPreparationObservation();
    if (staged && staged->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
    {
      VulkanVideoOutputPresentationBinding binding;
      binding.intent = staged->intent;
      binding.authorization = authorization;
      binding.coordinatorRequest = request;
      binding.candidateOwner = staged->candidateOwner;
      binding.candidateRuntimeGeneration = staged->candidateRuntimeGeneration;
      binding.realizationKey = staged->realizationKey;
      const bool outputMatchesIntent =
          desiredOutput && KODI::VIDEO::IsVideoColorOutputStateValid(*desiredOutput) &&
          desiredOutput->encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
          desiredOutput->mode == KODI::VIDEO::VideoOutputMode::HDR_PQ &&
          m_runtimeRecipe.outputPolicy.authorityIdentity ==
              staged->intent.outputPolicyAuthorityIdentity &&
          m_runtimeRecipe.outputPolicy.generation == staged->intent.outputPolicyGeneration;
      bool candidateGuiReady{false};
      const auto candidateScope = GetVideoOutputPreparationAuthority().CandidateScope();
      auto* stagedRuntime = m_runtimeController->StagedExecutionRuntime();
      if (outputMatchesIntent && candidateScope && stagedRuntime &&
          candidateScope->intentGeneration == staged->intent.intentGeneration &&
          candidateScope->sourceIdentity.epoch == staged->intent.sourceIdentity.epoch &&
          candidateScope->sourceIdentity.sequence == staged->intent.sourceIdentity.sequence &&
          candidateScope->sourceIdentity.timelineGeneration ==
              staged->intent.sourceIdentity.timelineGeneration &&
          candidateScope->presentationGeneration.value ==
              staged->intent.presentationTargetGeneration.value &&
          candidateScope->presentationIdentity == staged->intent.presentationTargetIdentity &&
          candidateScope->runtimeCandidateOwner == staged->candidateOwner &&
          candidateScope->runtimeGeneration == staged->candidateRuntimeGeneration &&
          GetVideoOutputPreparationAuthority().CandidateCorrelation(*candidateScope) ==
              request.correlation &&
          stagedRuntime->CompositionGraph())
      {
        const auto guiTarget = stagedRuntime->CompositionGraph()->ObserveTargetPreparation();
        const auto& environment = stagedRuntime->OutputEnvironment();
        const auto guiRequest = environment && desiredOutput
                                    ? KODI::VIDEO::BuildGuiCompositePreparationRequest(
                                          authorization,
                                          KODI::VIDEO::VideoOutputPolicyContract{
                                              *desiredOutput,
                                              authorization.rendererGeneration,
                                              authorization.displayGeneration,
                                              authorization.settingsGeneration,
                                              *environment,
                                              KODI::VIDEO::ColorExecutionDisposition::REJECT,
                                              KODI::VIDEO::SafeFallbackExecution::NONE})
                                    : std::nullopt;
        if (guiTarget && guiTarget->IsValid() &&
            guiTarget->mode == KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::
                                   HDR_LINEAR_BT2020 &&
            guiTarget->poolGeneration != 0 && guiRequest)
        {
          const KODI::VIDEO::GuiCompositeResourceIdentity resource{
              candidateScope->runtimeGeneration, candidateScope->runtimeCandidateOwner};
          if (m_prepareGuiCompositeForTesting)
            candidateGuiReady = m_prepareGuiCompositeForTesting(*guiRequest, resource);
          else
          {
            const auto requestStatus = SubmitGuiCompositePreparationRequest(*guiRequest);
            const bool requestAccepted =
                requestStatus == KODI::VIDEO::GuiCompositeParticipantStatus::ACCEPTED ||
                requestStatus == KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE ||
                requestStatus == KODI::VIDEO::GuiCompositeParticipantStatus::REQUALIFIED;
            if (requestAccepted)
            {
              const auto reportStatus = ReportGuiCompositePreparation(
                  *guiRequest, KODI::VIDEO::GuiCompositeBackendPreparationResult::READY, resource);
              const auto guiSnapshot = GetGuiCompositeParticipantSnapshot();
              candidateGuiReady =
                  (reportStatus == KODI::VIDEO::GuiCompositeParticipantStatus::READY ||
                   reportStatus == KODI::VIDEO::GuiCompositeParticipantStatus::DUPLICATE) &&
                  guiSnapshot && guiSnapshot->ready &&
                  KODI::VIDEO::SameGuiCompositePreparationRequest(
                      guiSnapshot->ready->request, *guiRequest) &&
                  guiSnapshot->ready->resource.generation == candidateScope->runtimeGeneration;
            }
          }
        }
      }

      if (outputMatchesIntent && candidateGuiReady &&
          m_runtimeController->ArmStagedCandidateForPresentation(binding))
      {
        // ArmStagedCandidateForPresentation performs the controller recipe mutation atomically
        // with exact candidate binding. Mirror only the accepted correlation into the owner-side
        // recipe value; a second SetRecipe here would invalidate that exact binding.
        m_runtimeRecipe.outputTransitionCorrelation = correlation;
        m_runtimeRecipeUpdatePending = false;
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "VULKAN-VIDEO-PREPARE-INTENT result=ARMED candidate={} runtimeGeneration={} "
            "correlation={}:{} source={}:{}:{}",
            staged->candidateOwner.value, staged->candidateRuntimeGeneration,
            correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
            authorization.identity.epoch, authorization.identity.sequence,
            authorization.identity.timelineGeneration);
        return;
      }

      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGWARNING,
          "VULKAN-VIDEO-PREPARE-INTENT result=ARM_REJECTED candidate={} runtimeGeneration={} "
          "correlation={}:{} outputMatchesIntent={}",
          staged->candidateOwner.value, staged->candidateRuntimeGeneration,
          correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
          outputMatchesIntent);
      return;
    }
  }

  if (!UpdateRuntimeRecipeForVideoOutputTransition(correlation, desiredOutput))
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "WAYLAND-VULKAN output transition recipe remains pending coordinator_lifetime={} "
        "transition={}",
        correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration);
}
} // namespace KODI::WINDOWING::WAYLAND
