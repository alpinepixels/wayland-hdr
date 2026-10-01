#include "WinSystemWaylandVulkan.h"
#include "utils/VulkanDiagnosticControl.h"

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "ServiceBroker.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "WinEventsWayland.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <thread>
#include <utility>

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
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

std::optional<VulkanCompositionVideoPlacement> MakeVideoPlacement(const CRect& rect) noexcept
{
  const auto coordinate = [](float value) -> std::optional<int64_t> {
    if (!std::isfinite(value))
      return std::nullopt;
    const auto rounded = static_cast<int64_t>(std::lround(value));
    if (std::abs(value - static_cast<float>(rounded)) > 0.0001F)
      return std::nullopt;
    return rounded;
  };

  const auto x = coordinate(rect.x1);
  const auto y = coordinate(rect.y1);
  const auto right = coordinate(rect.x2);
  const auto bottom = coordinate(rect.y2);
  if (!x || !y || !right || !bottom || *x < 0 || *y < 0 || *right <= *x || *bottom <= *y ||
      *right > std::numeric_limits<int32_t>::max() ||
      *bottom > std::numeric_limits<int32_t>::max())
    return std::nullopt;

  const auto width = *right - *x;
  const auto height = *bottom - *y;
  if (width <= 0 || height <= 0 || width > std::numeric_limits<uint32_t>::max() ||
      height > std::numeric_limits<uint32_t>::max())
    return std::nullopt;

  return VulkanCompositionVideoPlacement{static_cast<int32_t>(*x), static_cast<int32_t>(*y),
                                         static_cast<uint32_t>(width),
                                         static_cast<uint32_t>(height)};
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
  using namespace KODI::VIDEO;
  if (!surface || !drawable)
    return GetPresentationTargetAuthority().ReconcileCandidate(
        {PresentationTargetCandidateAvailability::UNAVAILABLE, std::nullopt});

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
        {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt});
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
          {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt});
  }
  if (!output.IsValid())
    return GetPresentationTargetAuthority().ReconcileCandidate(
        {PresentationTargetCandidateAvailability::UNKNOWN, std::nullopt});

  const auto formatAlpha = BuildPresentationTargetFormatAlphaRequirements(output);
  if (!formatAlpha)
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;
  const auto identity = BuildPresentationTargetIdentity(surface, drawable, output, *formatAlpha);
  if (!identity)
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  // Geometry is only a candidate observation. Physical Vulkan readiness and activation are
  // published later by the runtime host after the exact WSI target has been realized.
  return GetPresentationTargetAuthority().ReconcileCandidate(
      {PresentationTargetCandidateAvailability::AVAILABLE, *identity});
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
    return true;
  UnregisterOutputEnvironmentSettingsCallback();
  return false;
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
  if (!m_runtimeRecipeUpdatePending &&
      m_runtimeRecipe.outputEnvironment.Identity() == identity)
    return;

  auto desiredRecipe = m_runtimeRecipe;
  desiredRecipe.outputEnvironment = published->outputEnvironment;
  if (m_runtimeController->SetRecipe(desiredRecipe))
    m_runtimeRecipeUpdatePending = false;
  else
    m_runtimeRecipeUpdatePending = true;
  // Keep the owner-side desired value even when SetRecipe is temporarily rejected by an
  // activation transaction. The controller's activation-time snapshot check will reject an
  // obsolete candidate; the next owner-thread progression retries this latest recipe.
  m_runtimeRecipe = std::move(desiredRecipe);
}

void CWinSystemWaylandVulkan::ClearVideoRuntimeIntentAfterRendererShutdown() noexcept
{
  if (!m_runtimeRecipe.videoRequest && !m_runtimeRecipe.outputTransitionCorrelation)
    return;

  auto idleRecipe = m_runtimeRecipe;
  idleRecipe.videoRequest.reset();
  idleRecipe.outputTransitionCorrelation.reset();
  const bool recipePublished =
      !m_runtimeController || m_runtimeController->SetRecipe(idleRecipe);
  m_runtimeRecipe = std::move(idleRecipe);
  m_runtimeRecipeUpdatePending = !recipePublished;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      recipePublished ? LOGINFO : LOGWARNING,
      "VULKAN-VIDEO-FRAME-BRIDGE RUNTIME_INTENT state=IDLE videoRequest=0 correlation=0 "
      "recipeStatus={}",
      recipePublished ? "ACCEPTED" : "RETRY_PENDING");
}

bool CWinSystemWaylandVulkan::UpdateRuntimeRecipeForVideoOutputTransition(
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    const KODI::VIDEO::VideoOutputColorState* desiredOutput) noexcept
{
  using namespace KODI::VIDEO;
  if (!correlation.IsValid() || !CheckRuntimeOwnerThread())
    return false;

  auto desiredRecipe = m_runtimeRecipe;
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
    const auto snapshot = GetVulkanNativeSurfaceSnapshot();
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
    m_runtimeController = std::make_unique<VulkanRuntimeGenerationController>(*this);
    if (!m_runtimeController->SetRecipe(m_runtimeRecipe))
      return false;
  }
  if (m_runtimeController->Progress() != VulkanRuntimeGenerationProgress::CURRENT ||
      !m_runtimeController->IsActive())
    return false;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "WAYLAND-VULKAN render-system active");
  return true;
}

bool CWinSystemWaylandVulkan::BeginRender()
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return false;
  PublishCurrentVideoFrame();
  CRenderSystemVulkan::SetGuiAdmissionDeferred(true);
  if (m_runtimeController->BeginRender())
    return true;
  CRenderSystemVulkan::SetGuiAdmissionDeferred(false);
  return false;
}

CWinSystemWaylandVulkan::PqFrameReadiness
CWinSystemWaylandVulkan::PreparePqSurfaceActivation(VulkanRuntimeBundle& runtime) noexcept
{
  using AttachmentState = WaylandCandidateImageDescriptionAttachmentState;
  using Phase = VulkanPqSurfaceActivationPhase;

  const auto policy = runtime.OutputPolicy();
  const bool pqSelected = policy && policy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
  const auto currentSurface = GetVulkanNativeSurfaceSnapshot();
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
  if (!authoritySnapshot.active || !currentTarget ||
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

  const auto authority = GetCandidateImageDescriptionAuthoritySnapshot();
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
  const bool destinationReady =
      output && presentation && presentation->CanPresent() && readyOutput &&
      readyOutput->candidate == runtime.OwnerInstanceIdentity() &&
      readyOutput->runtimeGeneration == runtime.Generation() &&
      readyOutput->executionContext == presentation->ExecutionContext() &&
      readyOutput->view.handle.targetGeneration == readyOutput->signalEnvelope.targetGeneration &&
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
    return destinationReady ? PqFrameReadiness::STEADY_STATE : PqFrameReadiness::WAITING;

  if (!hasTransition)
  {
    if (!m_pqSurfaceActivation.CanArm(
            *currentIdentity,
            snapshot.state == WaylandCandidateImageDescriptionState::READY, destinationReady))
      return PqFrameReadiness::WAITING;
    if (!m_pqSurfaceActivation.Arm(*currentIdentity))
      return PqFrameReadiness::WAITING;
    m_pqSurfaceActivationOwner = descriptionOwner;
    if (!SetCandidatePqAttachmentAuthority(currentIdentity->description))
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
      static_cast<void>(ClearCandidatePqAttachmentAuthority(currentIdentity->description));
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
      static_cast<void>(ClearCandidatePqAttachmentAuthority(currentIdentity->description));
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
  static_cast<void>(ClearCandidatePqAttachmentAuthority(transition->description));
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

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_RENDER rendered={} videoLayer={}",
            rendered, videoLayer);
  VulkanRuntimeBundle* runtime = nullptr;
  PqFrameReadiness pqReadiness = PqFrameReadiness::NOT_PQ;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (m_runtimeController)
  {
    PublishCurrentVideoFrame();
    if (presentation.active)
    {
      runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          presentation.active->generation, presentation.active->identity);
    }
  }
  if (runtime && presentation.active)
  {
    m_lastUnresolvedPresentationTargetGeneration = 0;
    pqReadiness = PreparePqSurfaceActivation(*runtime);
  }
  else if (presentation.active)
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
    static_cast<void>(PrepareFramePresentation(false, true));
  }
  else if (!pqSelected)
  {
    presentationFeedbackId = PrepareFramePresentation();
  }
  else
  {
    // Pacing is still driven by the Wayland frame callback, but presentation feedback is
    // created only after the exact activation identity has been revalidated below.
    static_cast<void>(PrepareFramePresentation(false, true));
    if (runtime)
      pqReadiness = PreparePqSurfaceActivation(*runtime);
    if (pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY ||
        pqReadiness == PqFrameReadiness::STEADY_STATE)
      presentationFeedbackId = PrepareFramePresentation(true, false);
  }

  VulkanRuntimeBundle::VulkanNativePresentationDisposition disposition =
      presentation.active && !runtime
          ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT
          : VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE;
  if (runtime)
  {
    if (pqReadiness == PqFrameReadiness::NOT_PQ ||
        pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY ||
        pqReadiness == PqFrameReadiness::STEADY_STATE)
    {
      disposition = runtime->PresentCompletedOutputForPresentationTarget(
          presentation.active->generation, presentation.active->identity,
          presentationFeedbackId).presentation;
      if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
          presentationFeedbackId != 0)
      {
        const bool associated = AssociateNativePresentationFeedback(presentationFeedbackId);
        KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                  "VULKAN-NATIVE-PRESENT phase=FEEDBACK_ASSOCIATION "
                  "presentationFeedbackId={} result={}",
                  presentationFeedbackId, associated ? "ASSOCIATED" : "NOT_FOUND");
      }

      if (pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY)
      {
        const auto transition = m_pqSurfaceActivation.Transition();
        if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
        {
          if (transition && m_pqSurfaceActivation.MarkFirstPresentationSubmitted(*transition))
          {
            static_cast<void>(ClearCandidatePqAttachmentAuthority(transition->description));
            m_pqSurfaceActivationOwner.reset();
            KODI_VULKAN_DIAGNOSTIC_LOG(
                LOGINFO,
                "VULKAN-PQ-ACTIVATION phase=PHYSICAL_CURRENT candidate={} runtimeGeneration={} "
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

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_DISPOSITION status={} "
            "presentationFeedbackId={} feedbackAvailable={}",
            static_cast<int>(disposition), presentationFeedbackId,
            presentationFeedbackId != 0);

  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE)
  {
    GetMainSurface().commit();
    GetConnection()->GetDisplay().flush();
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
              !runtime              ? "RUNTIME_UNAVAILABLE"
              : !runtime->IsActive() ? "RUNTIME_INACTIVE"
                                     : "NATIVE_GRAPH_UNAVAILABLE");
    return;
  }

  const bool videoExpected = m_renderManager->IsConfigured();
  if (!videoExpected)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-FRAME-BRIDGE EXPECTATION old=unknown new=0 "
              "reason=RENDERER_NOT_CONFIGURED");
    static_cast<void>(runtime->SetPresentedVideoFrame(false, std::nullopt));
    if (auto* staged = m_runtimeController->StagedExecutionRuntime();
        staged && staged != runtime && staged->HasNativeGraph())
      static_cast<void>(staged->SetPresentedVideoFrame(false, std::nullopt));
    return;
  }

  std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame;
  const auto presentation = m_renderManager->GetVideoPresentationInfo();
  std::optional<VulkanCompositionVideoPlacement> placement;
  if (presentation.IsCurrent() && presentation.geometry)
    placement = MakeVideoPlacement(presentation.geometry->destination);

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-FRAME-BRIDGE PUBLISH_ATTEMPT presentationAvailable={} "
            "source={}:{}:{} handle={} placementValid={} rendererGeneration={} "
            "runtimeGeneration={} geometry={} rendererGenerationValid={}",
            presentation.IsCurrent(), presentation.identity.epoch,
            presentation.identity.sequence, presentation.identity.timelineGeneration,
            presentation.handle.ToString(), placement.has_value(),
            presentation.rendererCapabilities.rendererExecutionGeneration, runtime->Generation(),
            presentation.geometry.has_value(),
            presentation.rendererCapabilities.rendererExecutionGeneration != 0);

  const bool haveExactVideoFrame = presentation.IsCurrent() && presentation.geometry && placement &&
                                   presentation.rendererCapabilities
                                           .rendererExecutionGeneration != 0;
  if (haveExactVideoFrame)
  {
    videoFrame = VulkanRuntimeFrameInput::VideoFrame{
        presentation.identity, *placement,
        presentation.rendererCapabilities.rendererExecutionGeneration, runtime->Generation()};
  }

  if (!runtime->SetPresentedVideoFrame(videoExpected, std::move(videoFrame)))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
              "WAYLAND-VULKAN current video frame rejected by runtime generation contract");
  }

  if (auto* staged = m_runtimeController->StagedExecutionRuntime();
      staged && staged != runtime && staged->HasNativeGraph())
  {
    std::optional<VulkanRuntimeFrameInput::VideoFrame> stagedFrame;
    if (haveExactVideoFrame && staged->VideoGraph())
    {
      stagedFrame = VulkanRuntimeFrameInput::VideoFrame{
          presentation.identity, *placement,
          presentation.rendererCapabilities.rendererExecutionGeneration, staged->Generation()};
    }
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
  ProcessRuntimeWaylandState();
  RefreshOutputEnvironmentOnOwnerThread();
}

std::optional<VulkanRuntimeBundle::OutputRealizationInput>
CWinSystemWaylandVulkan::BuildOutputRealizationInput(
    VulkanRuntimeBundle& runtime, const WaylandNativeSurfaceSnapshot& snapshot) noexcept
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
  const auto fail = [&](const char* reason, int detail = -1) {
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

  // PQ internal preparation is derived only from the candidate policy and its
  // HDR composition target. Do not require or publish Wayland presentation facts.
  if (outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    if (drawableGeneration != 0)
    {
      output.candidateImageDescription = PrepareCandidatePqImageDescription(
          runtime.OwnerInstanceIdentity(), runtime.Generation(),
          {outputPolicy->authorityIdentity, outputPolicy->generation}, snapshot.surfaceIdentity,
          KODI::WINDOWING::PresentationDrawableGeneration{drawableGeneration});
    }
    CLog::Log(LOGINFO,
              "VULKAN_OUTPUT_RESOLVE stage=PQ_INTERNAL status=SELECTED transfer=PQ "
              "primaries=BT2020 representation=VK_FORMAT_A2B10G10R10_UNORM_PACK32 "
              "presentation_format_status=NOT_YET_PREPARED attachment=UNREACHED "
              "authority={} policyGeneration={}",
              outputPolicy->authorityIdentity, outputPolicy->generation);
    output.presentationGeneration = runtime.RealizationKey()
                                       ? runtime.RealizationKey()->presentation.value
                                       : 0;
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
    const auto surfaceProducer = GetOutputPreparationSurfaceSnapshot();
    const auto guiProducer = GetOutputPreparationGuiSnapshot();
    const auto storedSurface =
        outputPreparationAuthority.StoredSurfacePreparation();
    const auto storedTargetExecution =
        outputPreparationAuthority.StoredRenderTargetExecutionContextGeneration();

    CLog::Log(
        LOGERROR,
        "R1-SG-DIAG prepareStatus={} collectorQualification={} "
        "collectorMask={} collectorCount={} "
        "producerSurfaceValid={} producerSurfaceGeneration={} "
        "producerGuiValid={} producerGuiGeneration={} "
        "collectorSurfacePresent={} collectorSurfaceGeneration={} "
        "collectorTargetExecution={} requestedExecution={}",
        static_cast<int>(prepared.status),
        outputPreparationAuthority.QualificationGeneration(),
        static_cast<unsigned int>(
            outputPreparationAuthority.StoredComponentMask()),
        outputPreparationAuthority.StoredComponentCount(),
        surfaceProducer.IsValid(),
        surfaceProducer.publicationGeneration,
        guiProducer.IsValid(),
        guiProducer.publicationGeneration,
        storedSurface.has_value(),
        storedSurface ? storedSurface->publicationGeneration : 0,
        storedTargetExecution.value_or(0),
        preparation->executionContext.contextGeneration);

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
    const auto surface = GetVulkanNativeSurfaceSnapshot();
    const auto authority = GetCandidateImageDescriptionAuthoritySnapshot();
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
    const auto result = authority.MarkTerminal(snapshot.preparing->generation);
    if (result != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed to terminalize preparing presentation target "
                "generation={} result={}",
                snapshot.preparing->generation.value, static_cast<int>(result));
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
  const auto snapshot = GetVulkanNativeSurfaceSnapshot();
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

VulkanNativeRuntimeBuilderResult CWinSystemWaylandVulkan::BuildCandidate(
    const VulkanNativeRuntimeRecipe& recipe,
    const VulkanNativeRuntimeSnapshot& snapshot,
    VulkanRuntimeBundle* predecessor) noexcept
{
  if (!m_outputPolicyAuthority.IsCurrent(recipe.outputPolicy))
  {
    VulkanNativeRuntimeBuilderResult result;
    result.status = VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS;
    return result;
  }
  const auto environment = GetVideoColorPolicyAuthority().GetPublished();
  if (!environment || !environment->hasOutputEnvironment ||
      environment->outputEnvironment.Identity() != recipe.outputEnvironment.Identity() ||
      snapshot.outputEnvironmentIdentity != recipe.outputEnvironment.Identity())
  {
    VulkanNativeRuntimeBuilderResult result;
    result.status = VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS;
    return result;
  }
  auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot,
      [this](VulkanRuntimeBundle& candidate, const VulkanNativeRuntimeSnapshot& fresh)
          -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
        const WaylandNativeSurfaceSnapshot waylandSnapshot{
            fresh.display, fresh.surface, fresh.surfaceIdentity, fresh.geometry, std::nullopt, 0};
        return BuildOutputRealizationInput(candidate, waylandSnapshot);
      }, {}, predecessor);
  return result;
}

bool CWinSystemWaylandVulkan::CanPrepareSuccessorWhileActive(
    const VulkanRuntimeBundle& active,
    const VulkanNativeRuntimeRecipe& desired,
    const VulkanNativeRuntimeSnapshot& snapshot) noexcept
{
  if (!CheckRuntimeOwnerThread() || !active.IsActive() || !active.CanAcceptNewWork() ||
      !active.Foundation() || !active.FoundationDomain() ||
      active.Foundation()->Device().Get() == VK_NULL_HANDLE || !active.PresentationGraph() ||
      !active.WaylandTarget() || !active.WaylandTarget()->Target().IsReady() ||
      !active.WaylandTarget()->SurfaceDomain() || !active.RealizationKey())
    return false;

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

  // Renderer shutdown revokes the producer and removes video intent from the
  // recipe. The current bundle may retain an idle video graph until its normal
  // runtime replacement/retirement boundary; that graph is not evidence of a
  // live producer and must not turn a system-neutral environment refresh into
  // an SDR video-environment successor.
  const bool existingNonVideoSuccessor =
      !desired.outputTransitionCorrelation && !desired.videoRequest &&
      (!active.VideoGraph() || m_renderManager == nullptr);
  if (!surface || !surface->IsValid() || surface->Display() != snapshot.display ||
      surface->WaylandSurface() != snapshot.surface ||
      surface->SurfaceIdentity() != snapshot.surfaceIdentity ||
      desired.foundation.display != snapshot.display || desired.surface != snapshot.surface ||
      desired.surfaceIdentity != snapshot.surfaceIdentity ||
      active.OutputTransitionProvenance() ||
      (!pqVideoSuccessor && !sdrEnvironmentVideoSuccessor &&
       !existingNonVideoSuccessor))
    return false;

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
    return false;

  // The active runtime must still be the current surface/drawable/presentation realization.
  // This is freshness needed to keep S1 render-admissible, not a successor-selection key.
  const auto activeSnapshotKey = MakeVulkanRuntimeRealizationKey(snapshot, physicalDevice);
  if (!activeSnapshotKey || *activeSnapshotKey != *active.RealizationKey())
    return false;

  // CreateFromRecipe shares these exact strong lifetime authorities when the device and
  // surface identities above match. Candidate graphs and image pools are then separately
  // allocated; their preparation path does not submit command-pool work or create a swapchain.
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
  if (!CheckRuntimeOwnerThread() || !m_renderManager || !runtime.IsPreparedForActivation() ||
      !targets || !wayland || !targets->IsValid() || targets->TargetCount() == 0 ||
      !wayland->IsCoreReady() || !wayland->SurfaceFacts().IsValid())
    return CandidatePublicationReadiness::FAILED;

  const auto status = m_renderManager->RegisterVulkanRuntimeOutputOwnersCandidate(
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
  if (!correlation || !m_renderManager || !CheckRuntimeOwnerThread())
    return;
  const auto status = m_renderManager->CancelVulkanRuntimeOutputOwnersCandidate(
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
  const auto staged = CRenderSystemVulkan::PrepareHostActivation(runtime, m_renderManager);
  if (!staged)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=VULKAN_HOST_STAGING prepared={} runtimeState={} nativeGraph={}",
                              runtime.IsPreparedForActivation(),
                              static_cast<int>(runtime.State()), runtime.HasNativeGraph());
    return std::nullopt;
  }

  auto& authority = GetPresentationTargetAuthority();
  auto presentation = authority.Snapshot();
  const auto& candidateIdentity = runtime.OutputPresentationTargetIdentity();
  if (!candidateIdentity.IsValid() || !runtime.RealizationKey() ||
      runtime.RealizationKey()->presentation.value == 0 ||
      candidateIdentity.drawable != runtime.RealizationKey()->drawable)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=CANDIDATE_IDENTITY_VALIDATION identityValid={} realizationKey={} presentation={} drawableMatch={}",
                              candidateIdentity.IsValid(), runtime.RealizationKey().has_value(),
                              runtime.RealizationKey() ? runtime.RealizationKey()->presentation.value : 0,
                              runtime.RealizationKey() && candidateIdentity.drawable == runtime.RealizationKey()->drawable);
    CRenderSystemVulkan::CancelHostActivation(*staged);
    return std::nullopt;
  }

  const bool alreadyPreparing = presentation.preparing &&
                                presentation.preparing->identity == candidateIdentity;
  const bool alreadyActive = presentation.active &&
                             presentation.active->identity == candidateIdentity &&
                             !presentation.preparing;
  if (!alreadyPreparing && !alreadyActive)
  {
    const auto reconciled = authority.ReconcileCandidate(
        {KODI::VIDEO::PresentationTargetCandidateAvailability::AVAILABLE,
         candidateIdentity});
    if (reconciled != KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                                "PRESENTATION-CONDUCTOR prepare rejected reason=CANDIDATE_RECONCILE result={}",
                                static_cast<int>(reconciled));
      CRenderSystemVulkan::CancelHostActivation(*staged);
      return std::nullopt;
    }
    presentation = authority.Snapshot();
  }

  const bool activeReaffirmed = presentation.active &&
                                presentation.active->identity == candidateIdentity &&
                                !presentation.preparing;
  const auto target = activeReaffirmed
                          ? presentation.active
                          : (presentation.preparing &&
                                     presentation.preparing->identity == candidateIdentity
                                 ? presentation.preparing
                                 : std::nullopt);
  if (!target)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                              "PRESENTATION-CONDUCTOR prepare rejected reason=NO_EXACT_TARGET preparing={} active={} candidateDrawable={} candidateSurface={}",
                              presentation.preparing.has_value(), presentation.active.has_value(),
                              candidateIdentity.drawable.value,
                              candidateIdentity.surface.generation);
    CRenderSystemVulkan::CancelHostActivation(*staged);
    return std::nullopt;
  }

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
  const auto& correlation = candidate.OutputTransitionProvenance();
  if (!correlation || !correlation->IsValid() || !CheckRuntimeOwnerThread() || !m_renderManager)
    return OutputActivationPreparation::FAILED;
  if (!preparation.IsValid())
    preparation.correlation = *correlation;
  if (preparation.correlation != *correlation)
    return OutputActivationPreparation::FAILED;

  if (!preparation.deferralBegun)
  {
    const auto deferral = m_renderManager->BeginVulkanOutputActivationDeferral(*correlation);
    if (deferral == CRenderManager::VulkanOutputActivationDeferralResult::STALE_CORRELATION)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "R1-OUTPUT-ACT-FAILED stage=STALE_COORDINATOR_CORRELATION "
          "candidateOwner={} coordinatorLifetime={} transition={}",
          candidate.OwnerInstanceIdentity().value,
          correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration);
      return OutputActivationPreparation::FAILED;
    }
    if (deferral ==
        CRenderManager::VulkanOutputActivationDeferralResult::WAITING_FOR_PENDING_READY)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=DEFERRAL");
      return OutputActivationPreparation::WAITING;
    }
    preparation.deferralBegun = true;
  }

  const bool destructiveActivation =
      m_renderManager->RequiresVulkanDestructiveActivation(*correlation);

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

  if (destructiveActivation)
  {
    preparation.destructiveAttemptBegun = true;
    if (!preparation.activationAttemptGeneration)
      preparation.activationAttemptGeneration =
          m_renderManager->VulkanDestructiveActivationAttempt(*correlation);
    if (!preparation.activationAttemptGeneration)
    {
      const auto begun = m_renderManager->BeginVulkanDestructiveActivation(*correlation);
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
        !m_renderManager->VulkanPreviousSurfaceDestroyed(*correlation))
    {
      PreviousSurfaceDisposition disposition{PreviousSurfaceDisposition::NOT_PRESENT};
      if (predecessor)
      {
        auto* oldWayland = predecessor->WaylandTarget();
        if (!predecessor->IsQuiescent() || !oldWayland ||
            !oldWayland->Target().IsReady())
        {
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGINFO,
              "R1-OUTPUT-ACT-WAIT stage=PREDECESSOR "
              "quiescent={} waylandPresent={} targetReady={}",
              predecessor->IsQuiescent(),
              oldWayland != nullptr,
              oldWayland && oldWayland->Target().IsReady());
          return OutputActivationPreparation::WAITING;
        }

        if (!oldWayland->DestroyForDestructiveActivation())
        {
          KODI_VULKAN_DIAGNOSTIC_LOG(
              LOGINFO,
              "R1-OUTPUT-ACT-WAIT stage=DESTROY_PREDECESSOR");
          return OutputActivationPreparation::WAITING;
        }
        preparation.previousSurfaceDestructionPerformed = true;
        disposition = PreviousSurfaceDisposition::DESTROYED;
      }
      const auto recorded = m_renderManager->RecordVulkanPreviousSurfaceDisposition(
          *correlation, *preparation.activationAttemptGeneration, disposition);
      if (recorded.code != OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
        return OutputActivationPreparation::FAILED;
      preparation.previousSurfaceDestroyed = true;
    }
    if (m_renderManager->VulkanPreviousSurfaceDestroyed(*correlation))
      preparation.previousSurfaceDestroyed = true;
    preparation.candidateSurfaceToken =
        m_renderManager->PreparedVulkanSurfaceOwnerToken(*correlation);
    if (!preparation.candidateSurfaceToken)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "R1-OUTPUT-ACT-WAIT stage=CANDIDATE_SURFACE_TOKEN");
      return OutputActivationPreparation::WAITING;
    }
  }

  const auto status = m_renderManager->PrepareVulkanOutputActivation(
      *correlation, preparation.candidateSurfaceToken,
      preparation.activationAttemptGeneration, reservation);
  if (status == OutputOwnerBindingStatus::BOUND)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "R1-OUTPUT-ACT-RESERVATION result=READY status={} valid={}",
        static_cast<int>(status),
        reservation.IsValid());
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

KODI::VIDEO::OutputActivationCommitGateResult CWinSystemWaylandVulkan::CommitOutputActivation(
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
    void* commitContext) noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_renderManager || !reservation.IsValid())
    return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  return m_renderManager->CommitVulkanOutputActivation(reservation, commitHostAndRuntime,
                                                        commitContext);
}

void CWinSystemWaylandVulkan::CancelOutputActivationTransaction(
    const VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept
{
  if (!preparation.IsValid() || !m_renderManager || !CheckRuntimeOwnerThread())
    return;
  m_renderManager->CancelVulkanOutputActivationReservation(preparation.correlation, reservation);
  if (preparation.destructiveAttemptBegun && preparation.activationAttemptGeneration &&
      !preparation.previousSurfaceDestroyed &&
      !preparation.previousSurfaceDestructionPerformed &&
      !m_renderManager->AbortVulkanDestructiveActivationBeforeDisposition(
          preparation.correlation, *preparation.activationAttemptGeneration))
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
              "WAYLAND-VULKAN could not abort destructive activation before surface disposition");
  if (preparation.previousSurfaceDestructionPerformed &&
      !preparation.previousSurfaceDestroyed && preparation.activationAttemptGeneration)
  {
    const auto disposition = m_renderManager->RecordVulkanPreviousSurfaceDisposition(
        preparation.correlation, *preparation.activationAttemptGeneration,
        KODI::VIDEO::PreviousSurfaceDisposition::DESTROYED);
    if (disposition.code != KODI::VIDEO::OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
                "WAYLAND-VULKAN failed to record already-destroyed predecessor surface");
  }
}

void CWinSystemWaylandVulkan::FinishOutputActivationCancellation(
    const VulkanRuntimeGenerationHost::OutputActivationPreparationTicket& preparation) noexcept
{
  if (!preparation.IsValid() || !preparation.deferralBegun || !m_renderManager ||
      !CheckRuntimeOwnerThread())
    return;
  if (!m_renderManager->EndVulkanOutputActivationDeferral(preparation.correlation))
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN activation cancellation lost its mailbox deferral");
}

void CWinSystemWaylandVulkan::OutputActivationCommitted(
    VulkanRuntimeBundle* predecessor,
    VulkanRuntimeBundle& candidate,
    const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket) noexcept
{
  const bool ownerThread = CheckRuntimeOwnerThread();

  if (!ownerThread || !hostTicket.presentation ||
      GetPresentationTargetAuthority().CommitActivation(*hostTicket.presentation) !=
          KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
  {
    CLog::Log(LOGFATAL,
              "WAYLAND-VULKAN conductor activation ticket failed after physical commit; "
              "requesting fail-closed shutdown");
    if (m_runtimeController)
      m_runtimeController->RequestShutdown();
    return;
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
    const auto& candidatePolicy = candidate.OutputPolicy();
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

  const auto activeOwner = runtime.ActiveOutputOwnerIdentity();
  const auto& correlation = runtime.OutputTransitionProvenance();
  if (!activeOwner.IsValid() && !correlation)
    return true;
  if (!m_renderManager || m_runtimeOwnerThread == std::thread::id{} ||
      m_runtimeOwnerThread != std::this_thread::get_id())
    return false;
  try
  {
    const auto bindings = activeOwner.IsValid()
                              ? m_renderManager->GetVulkanOutputOwnerBindings(activeOwner)
                              : m_renderManager->GetVulkanOutputOwnerBindings(*correlation);
    if (bindings.empty())
      return !runtime.HasOutputOwnerBindingsPublished();
    return std::all_of(bindings.begin(), bindings.end(),
                       [&runtime, &correlation, activeOwner](const auto& binding)
    {
      if (activeOwner.IsValid() ? binding.currentOwner != activeOwner
                                : binding.correlation != correlation)
        return false;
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
    const auto& realization = runtime.RealizationKey();
    return realization && realization->presentation.value == target->generation.value &&
           runtime.OutputPresentationTargetIdentity() == target->identity;
  };
  return requiredBy(presentation.active) || requiredBy(presentation.retiring);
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

  const bool terminalAuthority = HasFinalShutdownAuthority(runtime);
  if (!runtime.IsQuiescent() && !terminalAuthority)
    return Progress::PENDING;

  const auto activeOwner = runtime.ActiveOutputOwnerIdentity();
  const auto& correlation = runtime.OutputTransitionProvenance();
  if (!activeOwner.IsValid() && !correlation)
  {
    if (!candidateDescriptionTerminal)
      return Progress::PENDING;
    if (terminalAuthority && !runtime.IsFinalShutdownTerminal() &&
        !FinalizeRuntimeForFinalShutdown(runtime))
      return Progress::FAILED;
    return runtime.IsQuiescent() || runtime.IsFinalShutdownTerminal()
               ? Progress::COMPLETE
               : Progress::PENDING;
  }
  if (!m_renderManager)
    return Progress::FAILED;

  try
  {
    const auto getBindings = [&]()
    {
      return activeOwner.IsValid()
                 ? m_renderManager->GetVulkanOutputOwnerBindings(activeOwner)
                 : m_renderManager->GetVulkanOutputOwnerBindings(*correlation);
    };
    const auto complete = [&](const KODI::VIDEO::OutputOwnerResourceBinding& binding)
    {
      return activeOwner.IsValid()
                 ? m_renderManager->CompleteVulkanOutputOwnerResourceRetirement(
                       activeOwner, binding.kind, *binding.requirement.token,
                       KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS)
                 : m_renderManager->CompleteVulkanOutputOwnerResourceRetirement(
                       *correlation, binding.kind, *binding.requirement.token,
                       KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
    };
    const auto ownedByRuntime = [&](const auto& binding)
    {
      return activeOwner.IsValid() ? binding.currentOwner == activeOwner
                                   : binding.correlation == correlation;
    };
    auto bindings = getBindings();
    if (bindings.empty())
      return runtime.HasOutputOwnerBindingsPublished() ? Progress::FAILED : Progress::COMPLETE;

    if (terminalAuthority && !runtime.IsQuiescent() && !runtime.IsFinalShutdownTerminal())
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
            (!binding.ownerResourceGeneration ||
             !IsImageDescriptionResourceTerminal(*binding.ownerResourceGeneration)))
          return Progress::PENDING;
        if (binding.kind == KODI::VIDEO::OutputResourceKind::GUI_COMPOSITE &&
            (!binding.ownerResourceGeneration ||
             !IsGuiCompositeResourceTerminal(
                 {*binding.ownerResourceGeneration})))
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
        return Progress::FAILED;
      if (binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL)
        continue;
      if (binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::FAILED ||
          binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::RETIRING ||
          !binding.requirement.HasToken())
        return Progress::FAILED;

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
            else if (wayland->Target().CanDestroy())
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
          ownerTerminal = binding.ownerResourceGeneration &&
                          IsImageDescriptionResourceTerminal(*binding.ownerResourceGeneration);
          break;
        case KODI::VIDEO::OutputResourceKind::GUI_COMPOSITE:
          ownerTerminal = binding.ownerResourceGeneration &&
                          IsGuiCompositeResourceTerminal(
                              {*binding.ownerResourceGeneration});
          break;
      }
      if (!ownerTerminal)
        return Progress::PENDING;

      const auto completed = complete(binding);
      if (completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::UPDATED &&
          completed.status != KODI::VIDEO::OutputOwnerRetirementStatus::COMPLETE &&
          completed.status !=
              KODI::VIDEO::OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION)
        return Progress::FAILED;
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

  // A ready target is the committed physical realization from which S is derived. PQ remains
  // candidate-owned and outside the ordinary SDR S/I/T/G producer route.
  if (!identity.IsValid() || realization.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      realization.primaries != OutputColorPrimaries::BT709 ||
      realization.transfer != OutputColorTransfer::SDR || realization.channelDepth == 0 ||
      realization.executionContext != identity.executionContext ||
      realization.range != *environment->range)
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
            OutputSurfaceEncoding::SDR);
    const auto guiBegin =
        m_outputPreparationGuiOwner.BeginPhysicalLifetime(
            GuiCompositeEncoding::SDR_DIRECT);

    if (!accepted(surfaceBegin) || !accepted(guiBegin))
    {
      CLog::Log(
          LOGERROR,
          "WAYLAND-VULKAN failed to begin active SDR "
          "output-preparation producer lifetime");
      return OutputPreparationFactsStatus::REJECTED;
    }
  }

  const auto surface =
      m_outputPreparationSurfaceOwner.PublishAvailable(
          OutputSurfaceEncoding::SDR,
          realization.channelDepth,
          realization.range,
          OutputPreparationSupport::UNSUPPORTED);

  // SDR_DIRECT has no independently prepared HDR GUI resource. GUI policy
  // facts come from the authoritative output environment.
  const auto gui =
      m_outputPreparationGuiOwner.PublishAvailable(
          GuiCompositeEncoding::SDR_DIRECT,
          *environment->guiReferenceWhiteNits,
          *environment->range,
          OutputPreparationSupport::UNSUPPORTED,
          0);

  if (!accepted(surface) || !accepted(gui))
  {
      CLog::Log(
          LOGERROR,
          "WAYLAND-VULKAN failed to publish active SDR "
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
  if (m_renderManager && identity.IsValid())
  {
    CLog::Log(LOGINFO,
              "BASELINE-ADOPT stage=PHYSICAL_FACTS runtimePresent={} runtimeState={} "
              "runtimeOwner={} runtimeGeneration={} presentationActivePresent=checked "
              "surfacePresent={} surfaceGeneration={} drawableGeneration={} "
              "presentationGeneration={} runtimeOutputTargetPresent={} runtimeOutputTargetCount={} "
              "guiPresent={} metadataRequirement=NATIVE_SDR qualification={}",
              baselineRuntime->IsActive(), RuntimeStateName(baselineRuntime->State()),
              baselineRuntime->OwnerInstanceIdentity().value, baselineRuntime->Generation(),
              identity.surface.IsValid(), identity.swapchainGeneration,
              identity.drawable.value, identity.presentationGeneration,
              outputTargets->TargetCount() != 0, outputTargets->TargetCount(),
              guiSnapshot.IsValid(),
              m_renderManager->OutputPreparationCollectorQualificationGeneration());
    baselineAvailable = m_renderManager->StageVulkanExistingOutputBaseline(
        baselineRuntime->OwnerInstanceIdentity(), baselineRuntime->Generation(), identity.surface,
        identity.drawable, identity.presentationGeneration, identity.swapchainGeneration,
        identity.executionContext.contextGeneration, surfaceSnapshot.facts);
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
      (!runtime.IsQuiescent() &&
       !(m_finalShutdownRequested && runtime.IsFinalShutdownTerminal())) ||
      !RetiredRuntimeResourcesTerminal(runtime))
    return false;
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

  auto* runtime = m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
  if (!runtime)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 controllerPresent={} "
              "controllerState={} controllerGeneration={} reason=NO_ACTIVE_RUNTIME",
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0);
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
            "presentationGeneration={} drawableGeneration={}",
            RuntimeStateName(runtime->State()), runtime->Generation(),
            m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                : "NO_CONTROLLER",
            m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
            execution.contextGeneration, realization ? realization->presentation.value : 0,
            realization ? realization->drawable.value : 0);

  // Install the physical output baseline before video-graph attachment can
  // lead to the first output-preparation command. The baseline is owned by
  // the already-active GUI/runtime/presentation tuple, not by the video graph.
  m_renderManager = &renderManager;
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
    return false;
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

  m_renderManager = nullptr;

  // Video presentation is no longer expected after terminal RenderManager
  // teardown. This changes frame composition only; the runtime/video graph
  // remains reusable for a subsequent player instance.
  if (m_runtimeController)
  {
    auto* const active = m_runtimeController->CurrentExecutionRuntime();
    if (active && active->HasNativeGraph())
    {
      static_cast<void>(active->SetPresentedVideoFrame(false, std::nullopt));
    }

    if (auto* staged = m_runtimeController->StagedExecutionRuntime();
        staged && staged != active && staged->HasNativeGraph())
    {
      static_cast<void>(
          staged->SetPresentedVideoFrame(false, std::nullopt));
    }
  }

  // The graph object may remain attached to the active runtime until ordinary
  // runtime retirement, but the renderer/producer that could submit through it
  // is now gone. Remove video-only desired state so later display/settings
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
  auto* runtime = m_runtimeController ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
  if (!runtime)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 controllerPresent={} "
              "controllerState={} controllerGeneration={} reason=NO_ACTIVE_RUNTIME",
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0);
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
            "presentationGeneration={} drawableGeneration={}",
            RuntimeStateName(runtime->State()), runtime->Generation(),
            m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                : "NO_CONTROLLER",
            m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
            execution.contextGeneration, realization ? realization->presentation.value : 0,
            realization ? realization->drawable.value : 0);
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
    const KODI::VIDEO::OutputTransitionCorrelation& correlation,
    const KODI::VIDEO::VideoOutputColorState* desiredOutput,
    CRenderManager& renderManager)
{
  if (!correlation.IsValid() || !CheckRuntimeOwnerThread())
    return;
  m_renderManager = &renderManager;
  if (!UpdateRuntimeRecipeForVideoOutputTransition(correlation, desiredOutput))
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "WAYLAND-VULKAN output transition recipe remains pending coordinator_lifetime={} "
        "transition={}",
        correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration);
}
} // namespace KODI::WINDOWING::WAYLAND
