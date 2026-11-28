#include "windowing/wayland/PresentationFeedbackTiming.h"
#include "utils/RenderEligibilityDiagnostics.h"
#include "windowing/wayland/VulkanGamescopePresentedPredecessorPolicy.h"
#include "WinSystemWaylandVulkan.h"
#include "GamescopeHdrPolicyBridge.h"
#include "utils/VulkanDiagnosticControl.h"

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "application/AppInboundProtocol.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPresentationPolicy.h"
#include "application/ApplicationPlayer.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/VulkanGamescopePqActivation.h"
#include "rendering/vulkan/VulkanVideoDiagnosticMode.h"
#include "ServiceBroker.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "WinEventsWayland.h"
#include "utils/log.h"
#include "utils/FlightRecorder.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/StringUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/WindowSystemFactory.h"

#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include <chrono>
#include <atomic>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <thread>
#include <utility>
#include <string_view>

// Output-transition diagnostic probes (added during the Nov 2026 HDR<->SDR live-switch
// investigation, review item 5e). Each logs the first failing predicate on a path that
// otherwise fails silently, so one flight identifies the blocker. Compiled out by default;
// configure with -DKODI_OUTPUT_TRANSITION_DIAGNOSTICS to enable them for a diagnostic flight.
// Probes in this file:
//   VULKAN-SDR-UNSET-PROBE         per-present SDR image-description unset hook: no reservation,
//                                  reservation failed (and why), unset issued, reservation kept.
//   OUTPUT-TRANSITION-STALL        a pending output transition older than 250 ms: arm state,
//                                  candidate owner, controller state, LastProgressFailureReason
//                                  and candidate execution/output readiness (first look for any
//                                  live switch that never completes).
//   R1-ACTIVATION-PLAN-STALE-PROBE first failing predicate of IsPhysicalActivationPlanCurrent()
//                                  (via PhysicalActivationPlanStaleReason).
//   R1-ACTIVATION-PLAN-PREPARE-PROBE  coordinator result/rejection when a physical activation
//                                  plan cannot be prepared.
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


using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
uint16_t PreparationPredicateCode(const char* stage, const char* reason) noexcept
{
  using P = KODI::UTILS::FlightPreparationPredicate;
  const std::string_view s{stage ? stage : ""};
  const std::string_view r{reason ? reason : ""};
  if (s == "OWNER_THREAD") return static_cast<uint16_t>(P::OWNER_THREAD);
  if (r == "INVALID_INTENT") return static_cast<uint16_t>(P::INVALID_INTENT);
  if (r == "WAYLAND_TARGET_ABSENT") return static_cast<uint16_t>(P::WAYLAND_TARGET_ABSENT);
  if (r == "PQ_CONTRACT_ABSENT") return static_cast<uint16_t>(P::PQ_CONTRACT_ABSENT);
  if (r == "PQ_CONTRACT_INVALID") return static_cast<uint16_t>(P::PQ_CONTRACT_INVALID);
  if (r == "IMAGE_DESCRIPTION_OWNER_ABSENT") return static_cast<uint16_t>(P::IMAGE_DESCRIPTION_OWNER_ABSENT);
  if (r == "COMPOSITION_GRAPH_ABSENT") return static_cast<uint16_t>(P::COMPOSITION_GRAPH_ABSENT);
  if (r == "COMPOSITION_PREPARATION_ABSENT") return static_cast<uint16_t>(P::COMPOSITION_PREPARATION_ABSENT);
  if (r == "COMPOSITION_PREPARATION_INVALID") return static_cast<uint16_t>(P::COMPOSITION_PREPARATION_INVALID);
  if (r == "OUTPUT_ENVIRONMENT_ABSENT") return static_cast<uint16_t>(P::OUTPUT_ENVIRONMENT_ABSENT);
  if (r == "GUI_ENVIRONMENT_FACTS_NOT_AUTHORITATIVE") return static_cast<uint16_t>(P::GUI_ENVIRONMENT_FACTS_NOT_AUTHORITATIVE);
  if (r == "OUTPUT_RANGE_ABSENT") return static_cast<uint16_t>(P::OUTPUT_RANGE_ABSENT);
  if (r == "GUI_REFERENCE_WHITE_ABSENT") return static_cast<uint16_t>(P::GUI_REFERENCE_WHITE_ABSENT);
  if (r == "PREPARED_PQ_REPRESENTATION_ABSENT") return static_cast<uint16_t>(P::PREPARED_PQ_REPRESENTATION_ABSENT);
  if (r == "SURFACE_ENCODING_NOT_PQ") return static_cast<uint16_t>(P::SURFACE_ENCODING_NOT_PQ);
  if (r == "PRIMARIES_NOT_BT2020") return static_cast<uint16_t>(P::PRIMARIES_NOT_BT2020);
  if (r == "TRANSFER_NOT_PQ") return static_cast<uint16_t>(P::TRANSFER_NOT_PQ);
  if (r == "OUTPUT_RANGE_MISMATCH") return static_cast<uint16_t>(P::OUTPUT_RANGE_MISMATCH);
  if (r == "CHANNEL_DEPTH_MISMATCH") return static_cast<uint16_t>(P::CHANNEL_DEPTH_MISMATCH);
  if (r == "PREPARATION_MODE_NOT_HDR_LINEAR_BT2020") return static_cast<uint16_t>(P::PREPARATION_MODE_NOT_HDR_LINEAR_BT2020);
  if (r == "OUTPUT_POLICY_ABSENT") return static_cast<uint16_t>(P::OUTPUT_POLICY_ABSENT);
  if (r == "OUTPUT_POLICY_AUTHORITY_MISMATCH") return static_cast<uint16_t>(P::OUTPUT_POLICY_AUTHORITY_MISMATCH);
  if (r == "OUTPUT_POLICY_GENERATION_MISMATCH") return static_cast<uint16_t>(P::OUTPUT_POLICY_GENERATION_MISMATCH);
  if (r == "PRESENTATION_TARGET_GENERATION_MISMATCH") return static_cast<uint16_t>(P::PRESENTATION_TARGET_GENERATION_MISMATCH);
  if (r == "PRESENTATION_TARGET_IDENTITY_MISMATCH") return static_cast<uint16_t>(P::PRESENTATION_TARGET_IDENTITY_MISMATCH);
  if (r == "RESOURCE_PENDING") return static_cast<uint16_t>(P::RESOURCE_PENDING);
  if (r == "RESOURCE_NOT_READY") return static_cast<uint16_t>(P::RESOURCE_NOT_READY);
  if (r == "READY_RESOURCE_FACTS_ABSENT") return static_cast<uint16_t>(P::READY_RESOURCE_FACTS_ABSENT);
  if (r == "RUNTIME_OWNER_MISMATCH") return static_cast<uint16_t>(P::RUNTIME_OWNER_MISMATCH);
  if (r == "OUTPUT_POLICY_MISMATCH") return static_cast<uint16_t>(P::OUTPUT_POLICY_MISMATCH);
  if (r == "SURFACE_OR_DRAWABLE_MISMATCH") return static_cast<uint16_t>(P::SURFACE_OR_DRAWABLE_MISMATCH);
  if (r == "OUTPUT_DESCRIPTION_CONTRACT_MISMATCH") return static_cast<uint16_t>(P::OUTPUT_DESCRIPTION_CONTRACT_MISMATCH);
  if (r == "WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH") return static_cast<uint16_t>(P::WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH);
  if (r == "CANDIDATE_SCOPE_REJECTED") return static_cast<uint16_t>(P::CANDIDATE_SCOPE_REJECTED);
  return static_cast<uint16_t>(P::UNKNOWN);
}

uint16_t PreparationStageCode(const char* stage) noexcept
{
  const std::string_view value{stage ? stage : ""};
  if (value == "OWNER_THREAD") return 1;
  if (value == "INTENT") return 2;
  if (value == "CANDIDATE") return 3;
  if (value == "ENVIRONMENT") return 4;
  if (value == "REALIZATION") return 5;
  if (value == "COMPOSITION") return 6;
  if (value == "POLICY") return 7;
  if (value == "TARGET") return 8;
  if (value == "RESOURCE") return 9;
  if (value == "IDENTITY") return 10;
  if (value == "DESCRIPTION") return 11;
  if (value == "COLLECTOR") return 12;
  return 0;
}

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
      output.runtimeGeneration,
      output.fieldOutputOperation};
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
  facts.foundation.placement = ResolveVulkanDevicePlacement(
      std::getenv("DRI_PRIME"), std::getenv("__NV_PRIME_RENDER_OFFLOAD"));
  facts.foundation.expectedIdentity =
      RequiredRenderDeviceIdentity(facts.foundation.placement, snapshot.graphicsDeviceIdentity);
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

#if defined(HAVE_LIBVA)
class CVulkanVaapiProxy final : public VAAPI::IVaapiWinSystem
{
public:
  CVulkanVaapiProxy(KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity,
                    std::string renderNode)
    : m_identity(identity), m_renderNode(std::move(renderNode))
  {
  }

  VADisplay GetVADisplay() override { return nullptr; }
  std::string GetRenderNodePath() override { return m_renderNode; }
  KODI::RENDERING::GraphicsPhysicalDeviceIdentity GetGraphicsDeviceIdentity() const override
  {
    return m_identity;
  }

private:
  KODI::RENDERING::GraphicsPhysicalDeviceIdentity m_identity;
  std::string m_renderNode;
};

namespace
{
std::optional<std::string> FindExactRenderNode(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity expected)
{
  if (!expected.IsValid())
    return std::nullopt;
  DIR* const directory = opendir("/dev/dri");
  if (directory == nullptr)
    return std::nullopt;

  std::vector<DrmRenderNodeCandidate> candidates;
  while (auto* entry = readdir(directory))
  {
    if (std::strncmp(entry->d_name, "renderD", 7) != 0)
      continue;
    const std::string path = std::string("/dev/dri/") + entry->d_name;
    struct stat node{};
    if (stat(path.c_str(), &node) != 0 || !S_ISCHR(node.st_mode))
      continue;
    const auto identity = KODI::RENDERING::GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(
        static_cast<uint64_t>(major(node.st_rdev)),
        static_cast<uint64_t>(minor(node.st_rdev)));
    candidates.push_back({path, identity});
  }
  closedir(directory);
  return SelectExactRenderNodePath(expected, candidates);
}
} // namespace
#endif

#if !defined(HAVE_LIBVA)
class CVulkanVaapiProxy
{
};
#endif


CWinSystemWaylandVulkan::CWinSystemWaylandVulkan() = default;

bool CWinSystemWaylandVulkan::MessagePump()
{
  // Finish dispatching compositor/runtime events before asking RenderManager to consume any
  // activation-deferred mailbox head. In particular, do not drain from an invalidation or
  // activation callback while its platform transaction is still on the stack.
  const bool result = CWinSystemWayland::MessagePump();
  if (!result)
  {
    InvalidateGamescopeHdrConnection();
    m_lastGamescopeObservedCandidate.reset();
    m_lastGamescopeControlObservation.reset();
    m_gamescopePresentedSurface.reset();
    m_gamescopePresentedRuntimeOwner = 0;
    m_gamescopePresentedRuntimeGeneration = 0;
    PublishGamescopeHdrPolicyCandidate(std::nullopt);
  }
  if (m_renderManager && CheckRuntimeOwnerThread())
    m_renderManager->ServiceOutputShadowMailbox();

  // Observation only: do not change the selected output route or video eligibility.
  // No Vulkan surface query unless an event or an owned runtime/surface identity changed.
  if (result && CheckRuntimeOwnerThread())
  {
    // The controller may already select the staged HDR execution runtime while
    // the SDR predecessor still owns PTA::active. Source policy from the
    // physically presented surface owner, not that execution selection.
    const auto* runtime = GamescopePresentedSurfaceOwner();
    const bool presentedForRuntime = runtime && m_gamescopePresentedSurface;
    const auto surface = GetNativeSurfaceSnapshotForRuntime();

    // R3f-L: destructive activation can retire the SDR predecessor's native
    // swapchain before the HDR successor's first PRESENTED receipt. The normal
    // presented-owner lookup deliberately rejects a retired native target.
    // Retain its *policy-only* Gamescope observation only when the controller's
    // exact, still-current first-presentation transaction independently proves
    // the destructive retirement of the same accepted presented surface.
    const auto firstPresentation = m_runtimeController
        ? m_runtimeController->PendingFirstPresentationAuthority()
        : std::nullopt;
    const auto& priorPolicy = m_lastGamescopeObservedCandidate;
    const bool retiredPolicyHandoff =
        !presentedForRuntime && m_runtimeController && m_gamescopePresentedSurface &&
        priorPolicy && priorPolicy->IsValid() && surface && surface->IsValid() &&
        firstPresentation && firstPresentation->IsValid() &&
        firstPresentation->predecessorTarget &&
        firstPresentation->predecessorRetiredTarget &&
        m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstPresentation) &&
        m_runtimeController->IsExactRetiredPredecessorProvenanceCurrent(*firstPresentation) &&
        // The retired SDR surface and the live HDR successor are different
        // native identities. Validate each against its own sealed authority.
        firstPresentation->predecessorRetiredTarget->surface == *m_gamescopePresentedSurface &&
        firstPresentation->predecessorRetiredTarget->surface ==
            firstPresentation->predecessorTarget->identity.surface &&
        firstPresentation->candidateTarget.identity.surface == surface->surfaceIdentity &&
        surface->geometry.drawableGeneration &&
        *surface->geometry.drawableGeneration ==
            firstPresentation->candidateTarget.identity.drawable &&
        firstPresentation->predecessorRetiredTarget->drawable ==
            firstPresentation->predecessorTarget->identity.drawable &&
        priorPolicy->target.surfaceIdentity ==
            firstPresentation->predecessorRetiredTarget->surface.generation &&
        priorPolicy->target.drawableGeneration ==
            firstPresentation->predecessorTarget->identity.drawable.value &&
        priorPolicy->target.runtimeCandidate == m_gamescopePresentedRuntimeOwner &&
        priorPolicy->target.runtimeGeneration == m_gamescopePresentedRuntimeGeneration &&
        priorPolicy->target.executionContext ==
            firstPresentation->predecessorRetiredTarget->executionContext;

    // This remains a fresh compositor observation. Neither the historical
    // receipt nor this policy continuation can submit or promote a frame.
    const auto report = ObserveGamescopeHdrOutput(
        presentedForRuntime || retiredPolicyHandoff ? m_gamescopePresentedSurface : std::nullopt);
    const bool retiredPolicyStillCurrent =
        retiredPolicyHandoff && report.CanQualify() &&
        report.control.connectionGeneration == priorPolicy->control.connectionGeneration &&
        report.control.globalName == priorPolicy->control.globalName &&
        report.control.bindingGeneration == priorPolicy->control.bindingGeneration &&
        report.control.displayInfoGeneration == priorPolicy->control.displayInfoGeneration &&
        report.control.hdrSupported == priorPolicy->control.hdrSupported &&
        report.outputGeneration == priorPolicy->target.outputGeneration &&
        report.waylandColorAuthorityKnown == priorPolicy->control.waylandColorAuthorityKnown &&
        report.waylandColorAuthorityAvailable ==
            priorPolicy->control.waylandColorAuthorityAvailable;

    // R3f-M diagnostic only: no change to qualification or presentation authority.
    // The previously qualified witness is about to be revoked. Capture one
    // observation before the existing code resets it.
    if (priorPolicy && priorPolicy->IsValid() && !presentedForRuntime &&
        !retiredPolicyStillCurrent)
    {
      const bool fpa = firstPresentation && firstPresentation->IsValid();
      const bool predecessor = fpa && firstPresentation->predecessorTarget &&
                               firstPresentation->predecessorRetiredTarget;
      const bool pendingCurrent =
          fpa && m_runtimeController &&
          m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstPresentation);
      const bool retiredCurrent =
          fpa && m_runtimeController &&
          m_runtimeController->IsExactRetiredPredecessorProvenanceCurrent(*firstPresentation);
      const bool nativeValid = surface && surface->IsValid();
      const bool retiredMatchesReceipt =
          predecessor && m_gamescopePresentedSurface &&
          firstPresentation->predecessorRetiredTarget->surface ==
              *m_gamescopePresentedSurface;
      const bool candidateMatchesNative =
          fpa && nativeValid &&
          firstPresentation->candidateTarget.identity.surface ==
              surface->surfaceIdentity;
      const bool drawableMatches =
          fpa && nativeValid && surface->geometry.drawableGeneration &&
          *surface->geometry.drawableGeneration ==
              firstPresentation->candidateTarget.identity.drawable;
      const bool nativeMatchesReceipt =
          nativeValid && m_gamescopePresentedSurface &&
          surface->surfaceIdentity == *m_gamescopePresentedSurface;
      const bool priorOutputMatches =
          report.outputGeneration == priorPolicy->target.outputGeneration;
      const bool controlMatches =
          report.control.connectionGeneration == priorPolicy->control.connectionGeneration &&
          report.control.globalName == priorPolicy->control.globalName &&
          report.control.bindingGeneration == priorPolicy->control.bindingGeneration &&
          report.control.displayInfoGeneration == priorPolicy->control.displayInfoGeneration &&
          report.control.hdrSupported == priorPolicy->control.hdrSupported &&
          report.waylandColorAuthorityKnown == priorPolicy->control.waylandColorAuthorityKnown &&
          report.waylandColorAuthorityAvailable ==
              priorPolicy->control.waylandColorAuthorityAvailable;

      CLog::Log(LOGINFO,
                "GAMESCOPE-R3FM-HANDOFF-DIAG fpa={} predecessor={} pendingCurrent={} "
                "retiredCurrent={} nativeValid={} retiredMatchesReceipt={} "
                "candidateMatchesNative={} drawableMatches={} nativeMatchesReceipt={} "
                "handoff={} reportQualified={} outputMatches={} controlMatches={} "
                "stillCurrent={} reportOutput={} priorOutput={} "
                "nativeSurface={} receiptSurface={} candidateSurface={} retiredSurface={}",
                fpa, predecessor, pendingCurrent, retiredCurrent, nativeValid,
                retiredMatchesReceipt, candidateMatchesNative, drawableMatches,
                nativeMatchesReceipt, retiredPolicyHandoff, report.CanQualify(),
                priorOutputMatches, controlMatches, retiredPolicyStillCurrent,
                report.outputGeneration, priorPolicy->target.outputGeneration,
                nativeValid ? surface->surfaceIdentity.generation : 0,
                m_gamescopePresentedSurface ? m_gamescopePresentedSurface->generation : 0,
                fpa ? firstPresentation->candidateTarget.identity.surface.generation : 0,
                predecessor
                    ? firstPresentation->predecessorRetiredTarget->surface.generation : 0);
    }

    const uint64_t runtimeGeneration = runtime ? runtime->Generation() : 0;
    const uint64_t runtimeOwner = runtime ? runtime->OwnerInstanceIdentity().value : 0;
    const auto runtimeState = runtime ? runtime->State() : VulkanRuntimeState::UNINITIALIZED;
    const std::optional<KODI::RENDERING::GraphicsExecutionContextIdentity> executionContext =
        runtime && runtime->Foundation()
            ? std::optional{runtime->Foundation()->Device().ExecutionContext()}
            : std::nullopt;
    const uint64_t surfaceIdentity = surface ? surface->surfaceIdentity.generation : 0;
    const uint64_t drawableGeneration = surface && surface->geometry.drawableGeneration
                                            ? surface->geometry.drawableGeneration->value : 0;
    if (!m_lastGamescopeControlObservation ||
        *m_lastGamescopeControlObservation != report ||
        m_lastGamescopeProbeRuntimeGeneration != runtimeGeneration ||
        m_lastGamescopeProbeRuntimeOwner != runtimeOwner ||
        m_lastGamescopeProbeRuntimeState != runtimeState ||
        m_lastGamescopeProbeExecutionContext != executionContext ||
        m_lastGamescopeProbeSurfaceIdentity != surfaceIdentity ||
        m_lastGamescopeProbeDrawableGeneration != drawableGeneration)
    {
      // A compositor luminance update changes display policy facts without
      // necessarily changing the selected output or PQ authority candidate.
      // Rebuild the canonical output environment, never presentation authority.
      const bool controlReportChanged =
          !m_lastGamescopeControlObservation ||
          m_lastGamescopeControlObservation->control != report.control;
      if (controlReportChanged)
        m_outputEnvironmentRefreshRequested.store(true, std::memory_order_release);

      m_lastGamescopeControlObservation = report;
      m_lastGamescopeProbeRuntimeGeneration = runtimeGeneration;
      m_lastGamescopeProbeRuntimeOwner = runtimeOwner;
      m_lastGamescopeProbeRuntimeState = runtimeState;
      m_lastGamescopeProbeExecutionContext = executionContext;
      m_lastGamescopeProbeSurfaceIdentity = surfaceIdentity;
      m_lastGamescopeProbeDrawableGeneration = drawableGeneration;
      // A retired native target is not an eligible live presentation owner;
      // retain only the independently validated policy-only handoff witness.
      if (!retiredPolicyStillCurrent)
        m_lastGamescopeObservedCandidate.reset();
      // The last native PRESENTED receipt, not the predecessor's execution
      // admission state, remains the physical surface proof. During an exact
      // preparing handoff its owner may briefly be QUIESCING. An unrelated
      // runtime drain cannot make an unpresented successor authoritative.
      const auto presentation = GetPresentationTargetAuthority().Snapshot();
      const bool exactPreparingSuccessor =
          runtime && presentation.active && presentation.preparing &&
          presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
          presentation.preparing->identity.surface == presentation.active->identity.surface &&
          presentation.preparing->identity.drawable == presentation.active->identity.drawable &&
          runtime->OutputPresentationTargetGeneration() == presentation.active->generation.value &&
          runtime->OutputPresentationTargetIdentity() == presentation.active->identity;
      const GamescopePresentedPredecessorLifetime lifetime{
          runtime && runtime->IsActive(),
          runtime && runtime->State() == VulkanRuntimeState::QUIESCING,
          runtime && runtime->State() == VulkanRuntimeState::QUIESCENT,
          runtime && runtime->IsLocallyQuiescent(), exactPreparingSuccessor};
      if (CanPublishGamescopePresentedPqPolicy(report.CanQualify(), presentedForRuntime, lifetime))
      {
        // A locally-quiescent, previously presented predecessor may still
        // prove the shared surface association for policy preparation. It
        // grants no first PRESENTED receipt to the HDR successor.
        const auto decision = ProbeLiveGamescopePqAuthority();
        if (decision.Qualified())
          m_lastGamescopeObservedCandidate = decision.candidate;
        CLog::Log(LOGDEBUG, "GAMESCOPE-PQ-CANDIDATE status={} qualified={} control={} output={} runtime={}",
                  static_cast<int>(decision.status), decision.Qualified(),
                  report.control.displayInfoGeneration, report.outputGeneration, runtimeGeneration);
      }
      else if (report.control.bound)
      {
        CLog::Log(LOGDEBUG, "GAMESCOPE-PQ-CANDIDATE unavailable hdr={} report={} output={} colorKnown={} colorPresent={}",
                  report.control.hdrSupported, report.control.displayInfoReceived,
                  report.outputGeneration, report.waylandColorAuthorityKnown,
                  report.waylandColorAuthorityAvailable);
      }
    }
    // A stale policy-only witness must be revoked even when the diagnostic
    // observation keys have not otherwise changed on this pump iteration.
    if (!presentedForRuntime && !retiredPolicyStillCurrent)
      m_lastGamescopeObservedCandidate.reset();
    // After processing compositor events and exact runtime/presentation identities,
    // publish only a copied, qualified policy observation. The canonical output
    // environment owner then advances its generation on a real capability edge.
    PublishGamescopeHdrPolicyCandidate(m_lastGamescopeObservedCandidate);
  }
  return result;
}

VulkanRuntimeBundle* CWinSystemWaylandVulkan::GamescopePresentedSurfaceOwner() noexcept
{
  if (!m_gamescopePresentedSurface || !m_runtimeController)
    return nullptr;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  auto* owner = presentation.active
                    ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                          presentation.active->generation, presentation.active->identity)
                    : nullptr;
  if (!owner)
    owner = RuntimeBundle();
  // The exact accepted native PRESENTED feedback is the association source.
  // Never use a staged runtime merely because execution selected it.
  if (!owner || owner->OwnerInstanceIdentity().value != m_gamescopePresentedRuntimeOwner ||
      owner->Generation() != m_gamescopePresentedRuntimeGeneration ||
      !owner->WaylandTarget() || !owner->WaylandTarget()->SurfaceOwner() ||
      owner->WaylandTarget()->SurfaceOwner()->SurfaceIdentity() != *m_gamescopePresentedSurface)
    return nullptr;
  return owner;
}

VulkanGamescopePqAuthorityDecision CWinSystemWaylandVulkan::ProbeLiveGamescopePqAuthority() noexcept
{
  VulkanGamescopePqAuthorityDecision rejected;
  const auto* runtime = GamescopePresentedSurfaceOwner();
  return runtime ? ProbeLiveGamescopePqAuthority(*runtime) : rejected;
}

std::optional<VulkanGamescopePqAuthorityCandidate>
CWinSystemWaylandVulkan::RefreshGamescopePqAuthorityForCommit(
    const VulkanRuntimeBundle& candidate,
    const VulkanRuntimeBundle* commitPredecessor,
    bool predecessorSurfaceDestroyed) noexcept
{
  // Only the committing controller's exact owner thread is allowed to ask for
  // fresh native compositor evidence. No new protocol connection is created.
  if (!CheckRuntimeOwnerThread() || !candidate.IsPreparedForActivation() ||
      !candidate.PreparedGamescopePqStaticMetadata() ||
      !candidate.PreparedGamescopePqSignalCertificate() ||
      !candidate.PreparedGamescopePqSignalCertificate()->IsValid())
    return std::nullopt;
  const auto decision = ProbeLiveGamescopePqAuthority(
      candidate, commitPredecessor, predecessorSurfaceDestroyed);
  return decision.Qualified() ? decision.candidate : std::nullopt;
}

VulkanGamescopePqAuthorityDecision CWinSystemWaylandVulkan::ProbeLiveGamescopePqAuthority(
    const VulkanRuntimeBundle& candidate,
    const VulkanRuntimeBundle* commitPredecessor,
    bool predecessorSurfaceDestroyed) noexcept
{
  VulkanGamescopePqAuthorityDecision rejected;
  // A successor cannot have its own PRESENTED receipt before construction.
  // The current, physically PRESENTED predecessor may establish the *surface's*
  // Gamescope output association during successor preparation, but only when
  // both runtimes share its exact native surface and execution context. This
  // does not authorize successor presentation or physical promotion.
  const auto* const presentedOwner = GamescopePresentedSurfaceOwner();
  const auto* const predecessorSurface =
      presentedOwner && presentedOwner->WaylandTarget()
          ? presentedOwner->WaylandTarget()->SurfaceOwner()
          : nullptr;
  const auto* const candidateSurface = candidate.WaylandTarget()
                                            ? candidate.WaylandTarget()->SurfaceOwner()
                                            : nullptr;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const bool exactPreparingSuccessor =
      presentedOwner && presentation.active && presentation.preparing &&
      presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      presentation.preparing->identity.surface == presentation.active->identity.surface &&
      presentation.preparing->identity.drawable == presentation.active->identity.drawable &&
      presentedOwner->OutputPresentationTargetGeneration() == presentation.active->generation.value &&
      presentedOwner->OutputPresentationTargetIdentity() == presentation.active->identity;
  const GamescopePresentedPredecessorLifetime lifetime{
      presentedOwner && presentedOwner->IsActive(),
      presentedOwner && presentedOwner->State() == VulkanRuntimeState::QUIESCING,
      presentedOwner && presentedOwner->State() == VulkanRuntimeState::QUIESCENT,
      presentedOwner && presentedOwner->IsLocallyQuiescent(), exactPreparingSuccessor};
  const bool presentedForSharedSurface =
      m_gamescopePresentedSurface && presentedOwner &&
      CanReuseGamescopePresentedSurfaceForPqPreparation(lifetime) &&
      m_gamescopePresentedRuntimeOwner == presentedOwner->OwnerInstanceIdentity().value &&
      m_gamescopePresentedRuntimeGeneration == presentedOwner->Generation() &&
      presentedOwner->Foundation() && candidate.Foundation() &&
      predecessorSurface && candidateSurface &&
      presentedOwner->WaylandTarget()->SurfaceDomain() ==
          candidate.WaylandTarget()->SurfaceDomain() &&
      predecessorSurface->SurfaceIdentity() == candidateSurface->SurfaceIdentity() &&
      predecessorSurface->WaylandSurface() == candidateSurface->WaylandSurface() &&
      predecessorSurface->Display() == candidateSurface->Display() &&
      predecessorSurface->ExecutionContext() == candidateSurface->ExecutionContext() &&
      presentedOwner->Foundation()->Device().ExecutionContext() ==
          candidate.Foundation()->Device().ExecutionContext() &&
      *m_gamescopePresentedSurface == candidateSurface->SurfaceIdentity();
  // During destructive SDR-to-PQ activation the predecessor's VkSurfaceKHR
  // owner is retired before the successor's irreversible WSI commit.
  // Its exact retired target identity and accepted PRESENTED receipt may
  // still establish association with the same live wl_surface. Neither
  // grants the successor presentation authority.
  const auto& correlation = candidate.OutputTransitionProvenance();
  // The controller owns this exact predecessor until commit succeeds.
  // It is not rediscovered through current-presentation eligibility.
  const auto* const retiredOwner =
      predecessorSurfaceDestroyed && candidate.PresentationCommitEntered()
          ? commitPredecessor
          : nullptr;
  const auto* const retiredWayland =
      retiredOwner ? retiredOwner->WaylandTarget() : nullptr;
  const auto* const retiredIdentity =
      retiredWayland && retiredWayland->DestructivelyRetiredTargetIdentity()
          ? &*retiredWayland->DestructivelyRetiredTargetIdentity()
          : nullptr;

  // This probe executes inside the transition service's locked commit.
  // Do not query PreviousSurfaceDestroyed here: its mutex is already held.
  // The retired native identity, absent surface domain and exact
  // activation correlation provide the local destruction evidence.
  const bool exactRetiredPresentedAssociation =
      !presentedForSharedSurface && !presentedOwner &&
      candidate.PresentationCommitEntered() && correlation &&
      predecessorSurfaceDestroyed &&
      m_gamescopePresentedSurface && presentation.active && presentation.preparing &&
      retiredOwner && retiredWayland && retiredIdentity && candidateSurface &&
      retiredOwner->IsLocallyQuiescent() &&
      retiredOwner->OwnerInstanceIdentity().value == m_gamescopePresentedRuntimeOwner &&
      retiredOwner->Generation() == m_gamescopePresentedRuntimeGeneration &&
      retiredOwner->OutputPresentationTargetGeneration() ==
          presentation.active->generation.value &&
      retiredOwner->OutputPresentationTargetIdentity() == presentation.active->identity &&
      presentation.active->lifecycle ==
          KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      presentation.active->identity.surface == presentation.preparing->identity.surface &&
      presentation.active->identity.drawable == presentation.preparing->identity.drawable &&
      presentation.preparing->generation.value ==
          candidate.OutputPresentationTargetGeneration() &&
      presentation.preparing->identity == candidate.OutputPresentationTargetIdentity() &&
      !retiredWayland->SurfaceDomain() &&
      retiredIdentity->IsValid() &&
      retiredIdentity->surface == candidateSurface->SurfaceIdentity() &&
      retiredIdentity->executionContext == candidateSurface->ExecutionContext() &&
      retiredOwner->FoundationDomain() == candidate.FoundationDomain() &&
      *m_gamescopePresentedSurface == candidateSurface->SurfaceIdentity();

  if (candidate.PresentationCommitEntered())
    CLog::Log(LOGINFO,
              "GAMESCOPE-PQ-COMMIT-ASSOCIATION sharedProof={} retiredProof={} "
              "presentedOwner={} retiredOwner={} candidateOwner={} "
              "destroyed={} record={} activePta={} preparingPta={} retiredTarget={} "
              "locallyQuiescent={} absentOldDomain={}",
              presentedForSharedSurface, exactRetiredPresentedAssociation,
              presentedOwner != nullptr, retiredOwner != nullptr,
              candidate.OwnerInstanceIdentity().value,
              predecessorSurfaceDestroyed, m_gamescopePresentedSurface.has_value(),
              presentation.active.has_value(), presentation.preparing.has_value(),
              retiredIdentity != nullptr,
              retiredOwner && retiredOwner->IsLocallyQuiescent(),
              retiredWayland && !retiredWayland->SurfaceDomain());

  // A first-presentation readiness probe runs *after* destructive retirement,
  // outside the locked commit call. Its predecessor is no longer discoverable
  // through GamescopePresentedSurfaceOwner(), but the controller retains exact
  // retired-predecessor provenance until first PRESENTED feedback. Do not issue
  // an unproven observation here: that would revoke the otherwise-current
  // virtual output association and allocate a new output generation.
  //
  // The retained receipt is policy-only evidence of the same live wl_surface;
  // it does not authorize WSI submission, feedback or physical promotion.
  const auto pendingFirst = !commitPredecessor && !predecessorSurfaceDestroyed &&
                                    m_runtimeController
                                ? m_runtimeController->PendingFirstPresentationAuthority()
                                : std::nullopt;
  const auto& priorPolicy = m_lastGamescopeObservedCandidate;
  const bool exactRetiredFirstPresentationAssociation =
      !presentedForSharedSurface && !presentedOwner &&
      pendingFirst && pendingFirst->IsValid() &&
      pendingFirst->predecessorTarget && pendingFirst->predecessorRetiredTarget &&
      m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*pendingFirst) &&
      m_runtimeController->IsExactRetiredPredecessorProvenanceCurrent(*pendingFirst) &&
      pendingFirst->candidateTarget.generation.value ==
          candidate.OutputPresentationTargetGeneration() &&
      pendingFirst->candidateTarget.identity == candidate.OutputPresentationTargetIdentity() &&
      m_gamescopePresentedSurface && priorPolicy && priorPolicy->IsValid() &&
      candidateSurface && candidate.Foundation() &&
      pendingFirst->predecessorRetiredTarget->surface == *m_gamescopePresentedSurface &&
      pendingFirst->predecessorRetiredTarget->surface ==
          pendingFirst->predecessorTarget->identity.surface &&
      pendingFirst->predecessorRetiredTarget->drawable ==
          pendingFirst->predecessorTarget->identity.drawable &&
      pendingFirst->candidateTarget.identity.surface == candidateSurface->SurfaceIdentity() &&
      candidateSurface->SurfaceIdentity() == *m_gamescopePresentedSurface &&
      pendingFirst->candidateTarget.identity.drawable ==
          pendingFirst->predecessorTarget->identity.drawable &&
      priorPolicy->target.surfaceIdentity ==
          pendingFirst->predecessorRetiredTarget->surface.generation &&
      priorPolicy->target.drawableGeneration ==
          pendingFirst->predecessorTarget->identity.drawable.value &&
      priorPolicy->target.runtimeCandidate == m_gamescopePresentedRuntimeOwner &&
      priorPolicy->target.runtimeGeneration == m_gamescopePresentedRuntimeGeneration &&
      priorPolicy->target.executionContext ==
          pendingFirst->predecessorRetiredTarget->executionContext &&
      candidateSurface->ExecutionContext() ==
          pendingFirst->predecessorRetiredTarget->executionContext &&
      candidate.Foundation()->Device().ExecutionContext() ==
          pendingFirst->predecessorRetiredTarget->executionContext;

  // The association is only an input to the current output observation.
  // ObserveGamescopeHdrOutput rechecks live control, registry, surface
  // leave and output identities. Certified WSI activation remains mandatory.
  const auto report = ObserveGamescopeHdrOutput(
      (presentedForSharedSurface || exactRetiredPresentedAssociation ||
       exactRetiredFirstPresentationAssociation)
          ? m_gamescopePresentedSurface
          : std::nullopt);
  const auto native = GetNativeSurfaceSnapshotForRuntime();
  if (!report.CanQualify() || !native || !native->IsValid() ||
      !candidate.Foundation() || !candidate.WaylandTarget() ||
      candidate.WaylandTarget()->SurfaceOwner() == nullptr)
    return rejected;

  const auto* const surface = candidate.WaylandTarget()->SurfaceOwner();
  if (surface->SurfaceIdentity() != native->surfaceIdentity ||
      surface->Display() != native->display ||
      surface->WaylandSurface() != native->surface)
    return rejected;

  // Both connection and selected output identities come from Kodi's current owners;
  // neither is fabricated from an environment variable or Gamescope connector label.
  VulkanGamescopeHdrControlSnapshot control;
  control.connectionGeneration = report.control.connectionGeneration;
  control.globalName = report.control.globalName;
  control.bindingGeneration = report.control.bindingGeneration;
  control.displayInfoGeneration = report.control.displayInfoGeneration;
  control.outputGeneration = report.outputGeneration;
  control.bound = report.control.bound;
  control.displayInfoReceived = report.control.displayInfoReceived;
  control.hdrSupported = report.control.hdrSupported;
  control.waylandColorAuthorityKnown = report.waylandColorAuthorityKnown;
  control.waylandColorAuthorityAvailable = report.waylandColorAuthorityAvailable;

  VulkanGamescopePqTargetIdentity target;
  target.connectionGeneration = control.connectionGeneration;
  target.outputGeneration = report.outputGeneration;
  target.surfaceIdentity = native->surfaceIdentity.generation;
  target.drawableGeneration = native->geometry.drawableGeneration->value;
  target.runtimeCandidate = candidate.OwnerInstanceIdentity().value;
  target.runtimeGeneration = candidate.Generation();
  target.executionContext = candidate.Foundation()->Device().ExecutionContext();
  return candidate.WaylandTarget()->ProbeGamescopePqAuthority(target, control);
}

void CWinSystemWaylandVulkan::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland-vulkan");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandVulkan::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandVulkan>();
}

std::optional<KODI::VIDEO::VideoRealizedOutputObservation>
CWinSystemWaylandVulkan::GetVideoRealizedOutputObservation() const
{
  auto observation = CWinSystemWayland::GetVideoRealizedOutputObservation();
  if (!observation || !observation->IsActive() ||
      observation->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return observation;

  const auto surface = GetPresentationSurfaceIdentity();
  std::lock_guard evidenceLock(m_pqRpuObservationMutex);
  if (surface && surface->IsValid() && m_lastPresentedPqRpuEvidence &&
      m_lastPresentedPqRpuEvidence->surfaceGeneration == surface->generation &&
      m_lastPresentedPqRpuEvidence->evidence.IsValid())
  {
    const auto& evidence = m_lastPresentedPqRpuEvidence->evidence;
    observation->presentedRpuExecution = KODI::VIDEO::VideoPresentedRpuExecutionObservation{
        evidence.source, evidence.workTicket, evidence.qualifiedRpuRenderInputAttached};
  }
  return observation;
}

CWinSystemWaylandVulkan::~CWinSystemWaylandVulkan() noexcept
{
#if defined(HAVE_LIBVA)
  if (m_vaapiProxy)
    VAAPI::CDecoder::Unregister(m_vaapiProxy.get());
#endif
  // Unregister synchronizes with an in-flight signal invocation before the callback inbox and
  // runtime controller begin destruction.
  m_nativePresentationFeedbackRegistration.Unregister();
  m_pqRpuFeedbackJoin.Reset();
  {
    std::lock_guard evidenceLock(m_pqRpuObservationMutex);
    m_lastPresentedPqRpuEvidence.reset();
  }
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

    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGINFO,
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
  m_pqRpuFeedbackJoin.Reset();
  {
    std::lock_guard evidenceLock(m_pqRpuObservationMutex);
    m_lastPresentedPqRpuEvidence.reset();
  }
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
    SetVulkanRuntimeOwnsSurfaceTransaction(true);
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

  if (feedback.result == NativePresentationFeedback::Result::PRESENTED &&
      feedback.presentationClockKnown && feedback.refreshInterval != 0 &&
      feedback.timestamp.tv_sec >= 0)
  {
    // The clock id is published before the time it qualifies, and the time before the interval
    // the reader checks first, so a reader never pairs a fresh refresh with no presented time.
    m_presentedClockId.store(feedback.presentationClockId, std::memory_order_release);
    m_presentedVblankNs.store(static_cast<int64_t>(feedback.timestamp.tv_sec) * 1'000'000'000 +
                                  feedback.timestamp.tv_nsec,
                              std::memory_order_release);
    m_presentedRefreshNs.store(feedback.refreshInterval, std::memory_order_release);

    // Learn the compositor's latch from when this presentation was submitted and where it landed.
    const int64_t refreshNs = static_cast<int64_t>(feedback.refreshInterval);
    if (refreshNs != m_presentationLatchRefreshNs)
    {
      m_presentationLatchEstimator.Reset();
      m_presentationLatchRefreshNs = refreshNs;
      m_presentationLatchLoggedLeadNs = 0;
    }
    const int64_t submittedNs = static_cast<int64_t>(feedback.submissionTime.tv_sec) * 1'000'000'000 +
                                feedback.submissionTime.tv_nsec;
    const int64_t presentedNs = static_cast<int64_t>(feedback.timestamp.tv_sec) * 1'000'000'000 +
                                feedback.timestamp.tv_nsec;
    if (m_presentationLatchEstimator.Observe(submittedNs, presentedNs, refreshNs))
    {
      m_presentationLatchUpperLeadNs.store(
          m_presentationLatchEstimator.UpperBoundLeadNs().value_or(0), std::memory_order_release);
      const int64_t leadNs = m_presentationLatchEstimator.RequiredLeadNs(refreshNs).value_or(0);
      m_presentationLatchLeadNs.store(leadNs, std::memory_order_release);
      if (std::abs(leadNs - m_presentationLatchLoggedLeadNs) >= 250'000)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGINFO,
                  "PRESENTATION-LATCH leadMs={:.3f} upperMs={:.3f} missedSamples={} "
                  "hitSamples={} observations={} refreshMs={:.3f}",
                  static_cast<double>(leadNs) / 1'000'000.0,
                  static_cast<double>(
                      m_presentationLatchEstimator.UpperBoundLeadNs().value_or(0)) /
                      1'000'000.0,
                  m_presentationLatchEstimator.MissedSamples(),
                  m_presentationLatchEstimator.HitSamples(),
                  m_presentationLatchEstimator.Observations(),
                  static_cast<double>(refreshNs) / 1'000'000.0);
        m_presentationLatchLoggedLeadNs = leadNs;
      }
    }
  }

  std::lock_guard lock(m_firstPresentationFeedbackMutex);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      feedback.result == NativePresentationFeedback::Result::PRESENTED
          ? KODI::UTILS::FlightEvent::COMPLETE
          : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(feedback.result), 0,
      {feedback.feedbackId, feedback.authorityIdentity,
       feedback.callbackArrivalMonotonicNs,
       feedback.result == NativePresentationFeedback::Result::PRESENTED
           ? static_cast<uint64_t>(feedback.timestamp.tv_sec) * 1000000000ULL +
                 static_cast<uint64_t>(feedback.timestamp.tv_nsec)
           : 0,
       feedback.refreshInterval, feedback.compositorSequence, feedback.presentationFlags,
       feedback.presentationClockId,
       feedback.result == NativePresentationFeedback::Result::PRESENTED,
       1, KODI::UTILS::FlightRecorderMonotonicClockId(),
       feedback.presentationClockKnown});
  if (feedback.diagnosticOpportunityIdentity != 0)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        feedback.result == NativePresentationFeedback::Result::PRESENTED
            ? KODI::UTILS::FlightEvent::COMPLETE
            : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(feedback.result), 318,
        {feedback.diagnosticOpportunityIdentity, feedback.feedbackId,
         feedback.callbackArrivalMonotonicNs,
         feedback.result == NativePresentationFeedback::Result::PRESENTED
             ? static_cast<uint64_t>(feedback.timestamp.tv_sec) * 1000000000ULL +
                   static_cast<uint64_t>(feedback.timestamp.tv_nsec)
             : 0,
         feedback.refreshInterval, feedback.compositorSequence, feedback.presentationFlags,
         feedback.presentationClockId,
         feedback.result == NativePresentationFeedback::Result::PRESENTED,
         feedback.authorityIdentity, KODI::UTILS::FlightRecorderMonotonicClockId(),
         feedback.presentationClockKnown});
  try
  {
    m_pendingNativePresentationFeedback.push_back(feedback);
  }
  catch (...)
  {
    // Allocation failure is fail-closed: retain already queued evidence and never authorize
    // promotion from an event that could not be durably handed to the owner thread.
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGERROR,
        "PRESENTATION_FEEDBACK handoff=REJECTED reason=QUEUE_ALLOCATION_FAILURE "
        "incomingId={} incomingAuthority={}",
        feedback.feedbackId, feedback.authorityIdentity);
    return;
  }
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG,
      "PRESENTATION_FEEDBACK handoff=QUEUED depth={} feedbackId={} authority={} outcome={}",
      m_pendingNativePresentationFeedback.size(),
      feedback.feedbackId, feedback.authorityIdentity,
      feedback.result == NativePresentationFeedback::Result::PRESENTED ? "PRESENTED"
                                                                       : "DISCARDED");
  // The owner thread consumes this queue from its render pass. A pass that is waiting for this
  // feedback before it may submit again reports itself idle, so the handoff must wake it. Any
  // other owner, in particular one gated on a frame callback, consumes the queue on its next
  // pass and is not woken for it.
  if (m_ownerAwaitingPresentationFeedback.load(std::memory_order_acquire))
    if (const auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::PRESENTATION_FEEDBACK, feedback.feedbackId);
}

void CWinSystemWaylandVulkan::SetOwnerAwaitingPresentationFeedback(bool awaiting) noexcept
{
  if (!awaiting)
  {
    m_ownerAwaitingPresentationFeedback.store(false, std::memory_order_release);
    return;
  }

  uint64_t queuedFeedbackId{};
  {
    // Serialize arming the wait with the callback's inbox insertion and wake decision.
    // The application snapshots its wake generation before the pass, so a notification
    // here also covers feedback queued after the last consume but before the wait was armed.
    std::lock_guard lock(m_firstPresentationFeedbackMutex);
    m_ownerAwaitingPresentationFeedback.store(true, std::memory_order_release);
    if (!m_pendingNativePresentationFeedback.empty())
      queuedFeedbackId = m_pendingNativePresentationFeedback.front().feedbackId;
  }
  // Wake only; consumption and all presentation authority remain on the runtime owner.
  if (queuedFeedbackId != 0)
    if (const auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::PRESENTATION_FEEDBACK, queuedFeedbackId);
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
    if (feedback.sdrPresentationBinding)
    {
      const auto& sdrBinding = *feedback.sdrPresentationBinding;
      const bool exactSubmission = feedback.feedbackId == sdrBinding.feedbackId &&
                                   feedback.surfaceIdentityAtSubmission == sdrBinding.surface;
      const bool presented = exactSubmission &&
          feedback.result == NativePresentationFeedback::Result::PRESENTED;
      const bool reconciled = exactSubmission &&
          ReconcileVulkanOwnedSdrPresentation(sdrBinding, presented);
      if (presented && reconciled)
      {
        const VulkanSdrDescriptionSettlementIdentity settlement{
            sdrBinding.runtimeOwner, sdrBinding.runtimeGeneration, sdrBinding.surface,
            sdrBinding.targetIdentity.drawable, sdrBinding.targetGeneration.value,
            sdrBinding.swapchainGeneration, sdrBinding.feedbackId, sdrBinding.imageGeneration};
        // Nothing to clear when the unset was issued over an already-untagged surface.
        const bool trackedUnset = m_pqSurfaceActivation.SdrDescriptionSettlement().has_value();
        if (trackedUnset && !m_pqSurfaceActivation.MarkDescriptionUnset(settlement))
        {
          m_pqSurfaceActivation.PoisonSurface(sdrBinding.surface);
          CLog::LogF(LOGERROR,
                     "VULKAN-SDR-SURFACE-DESCRIPTION exact PRESENTED settlement rejected "
                     "feedback={} surface={} runtimeOwner={} runtimeGeneration={}",
                     sdrBinding.feedbackId, sdrBinding.surface.generation,
                     sdrBinding.runtimeOwner.value, sdrBinding.runtimeGeneration);
        }
      }
      else if (!reconciled)
      {
        CLog::LogF(LOGWARNING,
                   "VULKAN-SDR-SURFACE-DESCRIPTION feedback reconciliation rejected "
                   "feedback={} capturedSurface={} expectedSurface={} result={}",
                   feedback.feedbackId, feedback.surfaceIdentityAtSubmission.generation,
                   sdrBinding.surface.generation,
                   feedback.result == NativePresentationFeedback::Result::PRESENTED
                       ? "PRESENTED" : "DISCARDED");
      }
    }
    if (feedback.authorityIdentity == 0)
    {
      m_runtimeController->ObserveOrdinaryGuiPresentationFeedback(
          feedback.feedbackId, feedback.surfaceIdentityAtSubmission,
          feedback.result == NativePresentationFeedback::Result::PRESENTED);
      const bool permitFeedbackMatched =
          m_renderManager && m_renderManager->ObserveVideoPresentationFeedback(
                                 feedback.feedbackId, permitOutcome(feedback.result));
      const auto pqWitness = m_pqRpuFeedbackJoin.Consume(
          feedback.feedbackId, feedback.surfaceIdentityAtSubmission.generation,
          permitFeedbackMatched,
          feedback.result == NativePresentationFeedback::Result::PRESENTED);
      if (pqWitness)
      {
        std::lock_guard evidenceLock(m_pqRpuObservationMutex);
        m_lastPresentedPqRpuEvidence = *pqWitness;
      }
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          permitFeedbackMatched ? KODI::UTILS::FlightEvent::COMPLETE
                                : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(permitFeedbackMatched), 209,
          {feedback.feedbackId, 0, static_cast<uint64_t>(feedback.result), 0, 0, 0, 0, 0});
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG,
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
    const auto pendingFirstPresentation =
        m_runtimeController->PendingFirstPresentationAuthority();
    const bool accepted = m_runtimeController->RecordFirstPresentationFeedback(
        feedback.feedbackId, feedback.authorityIdentity, outcome);
    auto* const currentExecutionRuntime = m_runtimeController->CurrentExecutionRuntime();
    if (accepted && outcome ==
                        VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED &&
        pendingFirstPresentation &&
        pendingFirstPresentation->feedbackProvenanceIdentity == feedback.authorityIdentity &&
        currentExecutionRuntime &&
        pendingFirstPresentation->candidateRuntime ==
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                currentExecutionRuntime->OwnerInstanceIdentity(),
                currentExecutionRuntime->Generation()})
    {
      const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
          pendingFirstPresentation->hostTicket.value,
          pendingFirstPresentation->feedbackProvenanceIdentity,
          pendingFirstPresentation->candidateRuntime,
          pendingFirstPresentation->candidateTarget};
      static_cast<void>(currentExecutionRuntime->CancelFirstCandidateGuiOnlySdr(binding));
    }
    // Accepted compositor evidence proves this exact native surface was
    // presented. It does not authorize an HDR swapchain or physical promotion.
    if (accepted && outcome == VulkanRuntimeGenerationController::FirstPresentationOutcome::PRESENTED &&
        currentExecutionRuntime && feedback.surfaceIdentityAtSubmission.IsValid() &&
        GetPresentationSurfaceIdentity() == feedback.surfaceIdentityAtSubmission)
    {
      m_gamescopePresentedSurface = feedback.surfaceIdentityAtSubmission;
      m_gamescopePresentedRuntimeOwner = currentExecutionRuntime->OwnerInstanceIdentity().value;
      m_gamescopePresentedRuntimeGeneration = currentExecutionRuntime->Generation();
    }
    const bool permitFeedbackMatched =
        accepted && m_renderManager &&
        m_renderManager->ObserveVideoPresentationFeedback(feedback.feedbackId,
                                                          permitOutcome(feedback.result));
    const auto pqWitness = m_pqRpuFeedbackJoin.Consume(
        feedback.feedbackId, feedback.surfaceIdentityAtSubmission.generation,
        permitFeedbackMatched,
        feedback.result == NativePresentationFeedback::Result::PRESENTED);
    if (pqWitness)
    {
      std::lock_guard evidenceLock(m_pqRpuObservationMutex);
      m_lastPresentedPqRpuEvidence = *pqWitness;
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        accepted ? KODI::UTILS::FlightEvent::COMPLETE : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(feedback.result), accepted ? 0 : 1,
        {feedback.feedbackId, feedback.authorityIdentity, index, feedbacks.size(),
         static_cast<uint64_t>(permitFeedbackMatched), 0, 0, 0});
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION,
        accepted ? LOGDEBUG : LOGWARNING,
        "PRESENTATION_FEEDBACK ownerThread=CONSUMED index={} count={} feedbackId={} authority={} "
        "outcome={} accepted={} videoPermitMatched={}",
        index++, feedbacks.size(), feedback.feedbackId, feedback.authorityIdentity,
        feedback.result == NativePresentationFeedback::Result::PRESENTED ? "PRESENTED"
                                                                         : "DISCARDED",
        accepted, permitFeedbackMatched);
  }
}

void CWinSystemWaylandVulkan::PublishGamescopeHdrPolicyCandidate(
    std::optional<VulkanGamescopePqAuthorityCandidate> candidate)
{
  if (candidate && !candidate->IsValid())
    candidate.reset();

  bool changed = false;
  bool qualified = false;
  uint64_t outputGeneration = 0;
  {
    std::lock_guard lock(m_gamescopeHdrPolicyMutex);
    if (m_gamescopeHdrPolicyCandidate != candidate)
    {
      m_gamescopeHdrPolicyCandidate = std::move(candidate);
      changed = true;
      qualified = m_gamescopeHdrPolicyCandidate.has_value();
      if (qualified)
        outputGeneration = m_gamescopeHdrPolicyCandidate->target.outputGeneration;
    }
  }
  if (!changed)
    return;

  m_outputEnvironmentRefreshRequested.store(true, std::memory_order_release);
  CLog::Log(LOGDEBUG,
            "GAMESCOPE-PQ-POLICY state={} output={} refresh=REQUESTED authority=POLICY_ONLY",
            qualified ? "QUALIFIED" : "REVOKED", outputGeneration);
}

bool CWinSystemWaylandVulkan::HasQualifiedGamescopeHdrPolicyRoute() const noexcept
{
  std::lock_guard lock(m_gamescopeHdrPolicyMutex);
  return KODI::WINDOWING::WAYLAND::HasQualifiedGamescopeHdrPolicyRoute(
      m_gamescopeHdrPolicyCandidate);
}

DisplayCapabilityQuery CWinSystemWaylandVulkan::QueryDisplayCapabilities() const
{
  auto wayland = CWinSystemWayland::QueryDisplayCapabilities();
  const auto currentControl = GetCurrentGamescopeHdrControlReport();
  std::lock_guard lock(m_gamescopeHdrPolicyMutex);
  auto query =
      MergeQualifiedGamescopeHdrPolicyQuery(wayland, m_gamescopeHdrPolicyCandidate);
  return MergeQualifiedOutputTargetLuminance(
      query, m_gamescopeHdrPolicyCandidate,
      m_lastGamescopeControlObservation, currentControl);
}

KODI::VIDEO::VideoColorPolicySnapshots
CWinSystemWaylandVulkan::ResolveVideoColorPolicyEnvironment()
{
  // Resolve the ordinary settings and Wayland policy through the canonical
  // publisher. Gamescope supplies a *qualified pending HDR route*, although
  // the active GUI swapchain and GetOSHDRStatus() are still SDR. Never change
  // actual OS-HDR state or force the user's HDR-to-SDR preference.
  auto environment = CWinSystemBase::ResolveVideoColorPolicyEnvironment();
  if (HasQualifiedGamescopeHdrPolicyRoute() &&
      environment.display.capabilityQueryStatus == DisplayCapabilityQueryStatus::AVAILABLE &&
      environment.display.pqBt2020)
  {
    // Rebuild the complete HDR policy snapshot. Flipping hdrEnabled alone skips
    // the canonical luminance provenance and conservative peak fallback.
    environment.display = KODI::VIDEO::MakeConservativeDisplayColorCapabilities(
        environment.outputEnvironment.displayQuery, true);
  }
  return environment;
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

  // Gamescope supplies its own qualified WSI HDR10 signal/metadata route.
  // Do not require the unrelated wp_color_manager_v1 image-description path.
  // A qualified Gamescope candidate is still NOT permission to present frames.
  if (HasQualifiedGamescopeHdrPolicyRoute() && snapshots->display.hdrEnabled)
    return KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED;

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

bool CWinSystemWaylandVulkan::IsSdrVideoGuiCandidateCorrelationCurrent(
    const VulkanRuntimeBundle& candidate,
    const KODI::WINDOWING::RuntimeOutputRequest& request,
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  // TEMPORARY DIAGNOSTIC: name the first condition that rejects collector SDR VIDEO_GUI arming.
  static const char* lastRejection = nullptr;
  const auto reject = [&candidate](const char* reason) noexcept {
    if (reason != lastRejection)
    {
      lastRejection = reason;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-RUNTIME-EXECUTION route=COLLECTOR_SDR_VIDEO_GUI arm=REJECTED stage=HOST "
          "candidate={} runtimeGeneration={} reason={}",
          candidate.OwnerInstanceIdentity().value, candidate.Generation(), reason);
    }
    return false;
  };
  if (!CheckRuntimeOwnerThread())
    return reject("HOST: !CheckRuntimeOwnerThread()");
  if (!correlation.IsValid())
    return reject("HOST: !correlation.IsValid()");
  if (!request.IsValid())
    return reject("HOST: !request.IsValid()");
  if (request.domain != RuntimeOutputDomain::SDR)
    return reject("HOST: request.domain != RuntimeOutputDomain::SDR");
  if (request.participants != RuntimeOutputParticipants::VIDEO_GUI)
    return reject("HOST: request.participants != RuntimeOutputParticipants::VIDEO_GUI");
  if (!m_runtimeController)
    return reject("HOST: !m_runtimeController");
  if (m_runtimeRecipeUpdatePending)
    return reject("HOST: m_runtimeRecipeUpdatePending");
  if (m_runtimeRecipe.runtimeOutputRequest != request)
    return reject("HOST: m_runtimeRecipe.runtimeOutputRequest != request");
  if (m_runtimeRecipe.outputTransitionCorrelation != correlation)
    return reject("HOST: m_runtimeRecipe.outputTransitionCorrelation != correlation");
  if (m_runtimeRecipe.videoOutputPreparationIntent)
    return reject("HOST: m_runtimeRecipe.videoOutputPreparationIntent");
  if (!m_runtimeRecipe.videoRequest)
    return reject("HOST: !m_runtimeRecipe.videoRequest");
  if (candidate.RuntimeOutputRequestProvenance() != request)
    return reject("HOST: candidate.RuntimeOutputRequestProvenance() != request");
  if ((candidate.OutputTransitionProvenance() &&
       candidate.OutputTransitionProvenance() != correlation))
    return reject("HOST: (candidate.OutputTransitionProvenance() && candidate.OutputTransitionProvenance() != correlation)");
  if (!candidate.OutputPolicy())
    return reject("HOST: !candidate.OutputPolicy()");
  if (*candidate.OutputPolicy() != m_runtimeRecipe.outputPolicy)
    return reject("HOST: *candidate.OutputPolicy() != m_runtimeRecipe.outputPolicy");
  if (!m_outputPolicyAuthority.IsCurrent(m_runtimeRecipe.outputPolicy))
    return reject("HOST: !m_outputPolicyAuthority.IsCurrent(m_runtimeRecipe.outputPolicy)");
  if (m_runtimeRecipe.outputPolicy.encoding != OutputSurfaceEncoding::SDR)
    return reject("HOST: m_runtimeRecipe.outputPolicy.encoding != OutputSurfaceEncoding::SDR");
  if (m_runtimeRecipe.outputPolicy.outputPrimaries != OutputColorPrimaries::BT709)
    return reject("HOST: m_runtimeRecipe.outputPolicy.outputPrimaries != OutputColorPrimaries::BT709");
  if (!candidate.OutputEnvironment())
    return reject("HOST: !candidate.OutputEnvironment()");
  if (candidate.OutputEnvironment()->Identity() != m_runtimeRecipe.outputEnvironment.Identity())
    return reject("HOST: candidate.OutputEnvironment()->Identity() != m_runtimeRecipe.outputEnvironment.Identity()");
  if (!candidate.OutputEnvironment()->HasAuthoritativeGuiFacts())
    return reject("HOST: !candidate.OutputEnvironment()->HasAuthoritativeGuiFacts()");
  if (!candidate.OutputEnvironment()->range)
    return reject("HOST: !candidate.OutputEnvironment()->range");
  if (!candidate.OutputEnvironment()->guiReferenceWhiteNits)
    return reject("HOST: !candidate.OutputEnvironment()->guiReferenceWhiteNits");
  if (!candidate.OutputTransform().IsValid())
    return reject("HOST: !candidate.OutputTransform().IsValid()");
  if (candidate.OutputTransform().nativeSdrVideoPreparation)
    return reject("HOST: candidate.OutputTransform().nativeSdrVideoPreparation");
  if (candidate.OutputTransform().runtimeOutputRequest)
    return reject("HOST: candidate.OutputTransform().runtimeOutputRequest");
  if (!candidate.OutputTransform().HasValidVideoProvenance())
    return reject("HOST: !candidate.OutputTransform().HasValidVideoProvenance()");
  if (!candidate.IsPreparedWithoutPresentation())
    return reject("HOST: !candidate.IsPreparedWithoutPresentation()");
  if (!candidate.WaylandTarget())
    return reject("HOST: !candidate.WaylandTarget()");
  if (candidate.WaylandTarget()->Target().IsReady())
    return reject("HOST: candidate.WaylandTarget()->Target().IsReady()");
  if (candidate.PresentationGraph())
    return reject("HOST: candidate.PresentationGraph()");
  if (candidate.PresentationCommitEntered())
    return reject("HOST: candidate.PresentationCommitEntered()");
  if (!candidate.CompositionGraph())
    return reject("HOST: !candidate.CompositionGraph()");
  if (!candidate.OutputGraph())
    return reject("HOST: !candidate.OutputGraph()");
  if (!candidate.VideoGraph())
    return reject("HOST: !candidate.VideoGraph()");

  const auto& transform = candidate.OutputTransform();
  const auto& targetIdentity = candidate.OutputPresentationTargetIdentity();
  const auto targetGeneration = candidate.OutputPresentationTargetGeneration();
  const auto& wayland = candidate.WaylandTarget()->Realization();
  const auto& surfaceFacts = candidate.WaylandTarget()->SurfaceFacts();
  const auto* const surfaceOwner = candidate.WaylandTarget()->SurfaceOwner();
  const auto composition = candidate.CompositionGraph()->ObserveTargetPreparation();
  const auto environment = GetVideoColorPolicyAuthority().GetPublished();
  const auto snapshot = AcquireSnapshot();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  const auto staged = m_runtimeController->StagedOutputRequestObservation();
  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto currentApplicationRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
  if (!environment)
    return reject("HOST: !environment");
  if (!environment->hasOutputEnvironment)
    return reject("HOST: !environment->hasOutputEnvironment");
  if (!snapshot)
    return reject("HOST: !snapshot");
  if (!staged)
    return reject("HOST: !staged");
  if (currentApplicationRequest != request)
    return reject("HOST: currentApplicationRequest != request");
  if (!HasSameOutputEnvironmentSnapshot(environment->outputEnvironment,
                                        *candidate.OutputEnvironment()))
    return reject("HOST: !HasSameOutputEnvironmentSnapshot(environment->outputEnvironment, *candidate.OutputEnvironment())");
  if (snapshot->outputEnvironmentIdentity != candidate.OutputEnvironment()->Identity())
    return reject("HOST: snapshot->outputEnvironmentIdentity != candidate.OutputEnvironment()->Identity()");
  if (staged->request != request)
    return reject("HOST: staged->request != request");
  if (staged->candidateOwner != candidate.OwnerInstanceIdentity())
    return reject("HOST: staged->candidateOwner != candidate.OwnerInstanceIdentity()");
  if (staged->candidateRuntimeGeneration != candidate.Generation())
    return reject("HOST: staged->candidateRuntimeGeneration != candidate.Generation()");
  if (staged->realizationKey != candidate.RealizationKey())
    return reject("HOST: staged->realizationKey != candidate.RealizationKey()");
  if ((staged->armState != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION &&
       staged->armState != VulkanRuntimePresentationArmState::ARMED))
    return reject("HOST: (staged->armState != VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION && staged->armState != VulkanRuntimePresentationArmState::ARMED)");
  if ((staged->presentationCorrelation && staged->presentationCorrelation != correlation))
    return reject("HOST: (staged->presentationCorrelation && staged->presentationCorrelation != correlation)");
  if (!targetIdentity.IsValid())
    return reject("HOST: !targetIdentity.IsValid()");
  if (targetGeneration == 0)
    return reject("HOST: targetGeneration == 0");
  if (!snapshot->geometry.drawableGeneration)
    return reject("HOST: !snapshot->geometry.drawableGeneration");
  if (targetIdentity.surface != snapshot->surfaceIdentity)
    return reject("HOST: targetIdentity.surface != snapshot->surfaceIdentity");
  if (targetIdentity.drawable != *snapshot->geometry.drawableGeneration)
    return reject("HOST: targetIdentity.drawable != *snapshot->geometry.drawableGeneration");
  if (!candidate.RealizationKey())
    return reject("HOST: !candidate.RealizationKey()");
  if (candidate.RealizationKey()->surface != snapshot->surfaceIdentity)
    return reject("HOST: candidate.RealizationKey()->surface != snapshot->surfaceIdentity");
  if (candidate.RealizationKey()->drawable != *snapshot->geometry.drawableGeneration)
    return reject("HOST: candidate.RealizationKey()->drawable != *snapshot->geometry.drawableGeneration");
  if (!surfaceOwner)
    return reject("HOST: !surfaceOwner");
  if (surfaceOwner->SurfaceIdentity() != targetIdentity.surface)
    return reject("HOST: surfaceOwner->SurfaceIdentity() != targetIdentity.surface");
  if (!surfaceFacts.IsValid())
    return reject("HOST: !surfaceFacts.IsValid()");
  // Surface facts are stamped with the native Wayland geometry generation (see
  // QuerySurfaceFacts call sites), which advances independently of the surface identity
  // generation. Qualify them against the candidate's own geometry, exactly as the bundle's
  // pre-presentation SDR qualification does.
  if (!candidate.WaylandTarget()->Geometry().generation)
    return reject("HOST: !candidate.WaylandTarget()->Geometry().generation");
  if (surfaceFacts.generation != candidate.WaylandTarget()->Geometry().generation->value)
    return reject("HOST: surfaceFacts.generation != candidate geometry generation");
  if (!composition)
    return reject("HOST: !composition");
  if (!composition->IsValid())
    return reject("HOST: !composition->IsValid()");
  if (composition->extent.width != transform.outputWidth)
    return reject("HOST: composition->extent.width != transform.outputWidth");
  if (composition->extent.height != transform.outputHeight)
    return reject("HOST: composition->extent.height != transform.outputHeight");
  if (composition->executionContext != transform.inputExecutionContext)
    return reject("HOST: composition->executionContext != transform.inputExecutionContext");
  if (composition->mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709)
    return reject("HOST: composition->mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709");
  if (transform.inputExecutionContext.contextGeneration == 0)
    return reject("HOST: transform.inputExecutionContext.contextGeneration == 0");
  if (transform.surfaceEncoding != OutputSurfaceEncoding::SDR)
    return reject("HOST: transform.surfaceEncoding != OutputSurfaceEncoding::SDR");
  if (transform.primaries != OutputColorPrimaries::BT709)
    return reject("HOST: transform.primaries != OutputColorPrimaries::BT709");
  if (transform.transfer != OutputColorTransfer::SDR)
    return reject("HOST: transform.transfer != OutputColorTransfer::SDR");
  if (transform.encoding != OutputEncoding::SDR_BT709)
    return reject("HOST: transform.encoding != OutputEncoding::SDR_BT709");
  if (transform.range != *candidate.OutputEnvironment()->range)
    return reject("HOST: transform.range != *candidate.OutputEnvironment()->range");
  if (!std::isfinite(transform.sdrReferenceWhiteNits))
    return reject("HOST: !std::isfinite(transform.sdrReferenceWhiteNits)");
  if (transform.sdrReferenceWhiteNits != *candidate.OutputEnvironment()->guiReferenceWhiteNits)
    return reject("HOST: transform.sdrReferenceWhiteNits != *candidate.OutputEnvironment()->guiReferenceWhiteNits");
  if (wayland.surfaceEncoding != OutputSurfaceEncoding::SDR)
    return reject("HOST: wayland.surfaceEncoding != OutputSurfaceEncoding::SDR");
  if (wayland.primaries != OutputColorPrimaries::BT709)
    return reject("HOST: wayland.primaries != OutputColorPrimaries::BT709");
  if (wayland.transfer != OutputColorTransfer::SDR)
    return reject("HOST: wayland.transfer != OutputColorTransfer::SDR");
  if (wayland.range != transform.range)
    return reject("HOST: wayland.range != transform.range");
  if (wayland.channelDepth == 0)
    return reject("HOST: wayland.channelDepth == 0");
  if (wayland.executionContext != transform.inputExecutionContext)
    return reject("HOST: wayland.executionContext != transform.inputExecutionContext");




  const auto targetMatches = [&targetIdentity, targetGeneration](const auto& target) {
    return target && target->generation.value == targetGeneration &&
           target->identity == targetIdentity;
  };
  if (!targetMatches(presentation.active) && !targetMatches(presentation.preparing))
    return reject("HOST: !targetMatches(presentation.active) && !targetMatches(presentation.preparing)");

  std::optional<PendingOutputRecord> pending;
  std::optional<OutputTransitionCorrelation> pendingCorrelation;
  {
    auto& transitionService = GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    const auto& coordinator = transitionService.Observer().Coordinator();
    if (coordinator.HasPreparedActivation())
      return reject("HOST: coordinator.HasPreparedActivation()");
    const auto& currentPending = coordinator.GetPending();
    if (currentPending)
    {
      pending = currentPending;
      pendingCorrelation = coordinator.Correlate(currentPending->transitionGeneration);
    }
  }
  if (!pending)
    return reject("HOST: !pending");
  if (pendingCorrelation != correlation)
    return reject("HOST: pendingCorrelation != correlation");
  if (pending->destructiveActivation)
    return reject("HOST: pending->destructiveActivation");
  if ((pending->state != PendingOutputState::REQUESTED &&
       pending->state != PendingOutputState::READY))
    return reject("HOST: (pending->state != PendingOutputState::REQUESTED && pending->state != PendingOutputState::READY)");
  if (pending->authorization.owner != OutputAuthorizationOwner::PRESENTATION)
    return reject("HOST: pending->authorization.owner != OutputAuthorizationOwner::PRESENTATION");
  if (!pending->authorization.IsValid())
    return reject("HOST: !pending->authorization.IsValid()");
  if (!pending->authorization.targetUse)
    return reject("HOST: !pending->authorization.targetUse");
  if (pending->authorization.runtimeOutputRequest != request)
    return reject("HOST: pending->authorization.runtimeOutputRequest != request");
  if (pending->authorization.targetUse->targetGeneration.value != targetGeneration)
    return reject("HOST: pending->authorization.targetUse->targetGeneration.value != targetGeneration");
  if (pending->authorization.targetUse->targetIdentity != targetIdentity)
    return reject("HOST: pending->authorization.targetUse->targetIdentity != targetIdentity");

  const auto& contracts = pending->contracts;
  const auto& target = contracts.target;
  const auto noSdrStaticMetadata =
      !contracts.metadata.staticMetadata.masteringDisplay &&
      !contracts.metadata.staticMetadata.contentLight;
  if (!(contracts.participants == OutputParticipantComposition::VIDEO_GUI))
    return reject("HOST: !(contracts.participants == OutputParticipantComposition::VIDEO_GUI)");
  if (!(contracts.videoRenderTargetRequired))
    return reject("HOST: !(contracts.videoRenderTargetRequired)");
  if (!(contracts.surface.encoding == OutputSurfaceEncoding::SDR))
    return reject("HOST: !(contracts.surface.encoding == OutputSurfaceEncoding::SDR)");
  if (!(contracts.surface.channelDepth == wayland.channelDepth))
    return reject("HOST: !(contracts.surface.channelDepth == wayland.channelDepth)");
  if (!(contracts.surface.range == transform.range))
    return reject("HOST: !(contracts.surface.range == transform.range)");
  if (!(contracts.metadata.encoding == OutputSurfaceEncoding::SDR))
    return reject("HOST: !(contracts.metadata.encoding == OutputSurfaceEncoding::SDR)");
  if (!(contracts.metadata.primaries == OutputColorPrimaries::BT709))
    return reject("HOST: !(contracts.metadata.primaries == OutputColorPrimaries::BT709)");
  if (!(contracts.metadata.transfer == OutputColorTransfer::SDR))
    return reject("HOST: !(contracts.metadata.transfer == OutputColorTransfer::SDR)");
  if (!(contracts.metadata.range == transform.range))
    return reject("HOST: !(contracts.metadata.range == transform.range)");
  if (!(noSdrStaticMetadata))
    return reject("HOST: !(noSdrStaticMetadata)");
  if (!(target.encoding == OutputEncoding::SDR_BT709))
    return reject("HOST: !(target.encoding == OutputEncoding::SDR_BT709)");
  if (!(target.primaries == OutputColorPrimaries::BT709))
    return reject("HOST: !(target.primaries == OutputColorPrimaries::BT709)");
  if (!(target.transfer == OutputColorTransfer::SDR))
    return reject("HOST: !(target.transfer == OutputColorTransfer::SDR)");
  if (!(target.range == transform.range))
    return reject("HOST: !(target.range == transform.range)");
  if (!(target.minimumLuminanceNits == transform.minimumLuminanceNits))
    return reject("HOST: !(target.minimumLuminanceNits == transform.minimumLuminanceNits)");
  if (!(target.peakLuminanceNits == transform.peakLuminanceNits))
    return reject("HOST: !(target.peakLuminanceNits == transform.peakLuminanceNits)");
  if (!(target.luminanceSource == transform.luminanceSource))
    return reject("HOST: !(target.luminanceSource == transform.luminanceSource)");
  if (!(target.width == transform.outputWidth))
    return reject("HOST: !(target.width == transform.outputWidth)");
  if (!(target.height == transform.outputHeight))
    return reject("HOST: !(target.height == transform.outputHeight)");
  if (!(target.format == transform.targetFormat))
    return reject("HOST: !(target.format == transform.targetFormat)");
  if (!(target.executionContextGeneration == transform.inputExecutionContext.contextGeneration))
    return reject("HOST: !(target.executionContextGeneration == transform.inputExecutionContext.contextGeneration)");
  if (!(contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT))
    return reject("HOST: !(contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT)");
  if (!(contracts.gui.range == transform.range))
    return reject("HOST: !(contracts.gui.range == transform.range)");
  if (!(contracts.gui.sdrReferenceWhiteNits == transform.sdrReferenceWhiteNits))
    return reject("HOST: !(contracts.gui.sdrReferenceWhiteNits == transform.sdrReferenceWhiteNits)");
  if (!(contracts.outputWidth == transform.outputWidth))
    return reject("HOST: !(contracts.outputWidth == transform.outputWidth)");
  if (!(contracts.outputHeight == transform.outputHeight))
    return reject("HOST: !(contracts.outputHeight == transform.outputHeight)");
  if (!(contracts.executionContextGeneration ==
             transform.inputExecutionContext.contextGeneration))
    return reject("HOST: !(contracts.executionContextGeneration == transform.inputExecutionContext.contextGeneration)");
  lastRejection = nullptr;
  return true;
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
  CWinSystemWayland::OnOutputEnvironmentMayHaveChanged();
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
    const KODI::VIDEO::VideoOutputColorState* desiredOutput,
    std::optional<VideoPictureIdentity> authorizedSource) noexcept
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
  // A coordinator request for a different SDR source supersedes the old pre-correlation
  // preparation intent. That intent cannot be carried into SetRecipe with the new correlation;
  // only the candidate-arm path may publish an intent and its exact correlation together.
  // Keep the physical active target untouched and delegate cancellation of an exact PREPARING
  // target to the existing presentation-target owner.
  const bool staleSdrIntent =
      authorizedSource && authorizedSource->IsPresentationAdmissible() &&
      desiredOutput && IsVideoColorOutputStateValid(*desiredOutput) &&
      desiredOutput->encoding == OutputEncoding::SDR_BT709 &&
      desiredOutput->mode == VideoOutputMode::SDR &&
      desiredRecipe.videoOutputPreparationIntent &&
      desiredRecipe.videoOutputPreparationIntent->IsValid() &&
      desiredRecipe.videoOutputPreparationIntent->desiredEncoding == OutputEncoding::SDR_BT709 &&
      desiredRecipe.videoOutputPreparationIntent->desiredMode == VideoOutputMode::SDR &&
      desiredRecipe.videoOutputPreparationIntent->sourceIdentity != *authorizedSource;
  if (staleSdrIntent)
  {
    const auto& oldIntent = *desiredRecipe.videoOutputPreparationIntent;
    const AbandonedVideoPreparationTarget abandoned{oldIntent.presentationTargetGeneration,
                                                   oldIntent.presentationTargetIdentity};
    if (m_abandonedVideoPreparationTarget &&
        (m_abandonedVideoPreparationTarget->generation != abandoned.generation ||
         m_abandonedVideoPreparationTarget->identity != abandoned.identity))
      return false;
    m_abandonedVideoPreparationTarget = abandoned;
    desiredRecipe.videoOutputPreparationIntent.reset();
  }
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
  if (recipePublished && staleSdrIntent && !CompleteAbandonedVideoPreparationCancellation())
    m_runtimeRecipeUpdatePending = true;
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
#if defined(HAVE_LIBVA)
  RegisterVulkanVaapiForCurrentDevice();
#endif
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "WAYLAND-VULKAN render-system active");
  return true;
}

#if defined(HAVE_LIBVA)
void CWinSystemWaylandVulkan::RegisterVulkanVaapiForCurrentDevice() noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return;
  auto* const runtime = m_runtimeController->CurrentExecutionRuntime();
  const auto* const foundation = runtime ? runtime->Foundation() : nullptr;
  if (foundation == nullptr || !foundation->HasDevice())
    return;
  const auto identity = foundation->Device().ExecutionContext().physicalDevice;
  if (!identity.IsValid())
  {
    CLog::Log(LOGERROR,
              "VAAPI Vulkan registration unavailable: selected Vulkan device has no proven DRM identity");
    m_vaapiRegistrationAttempted = true;
    return;
  }

  if (m_vaapiProxy && m_vaapiDeviceIdentity && *m_vaapiDeviceIdentity != identity)
  {
    // VAAPI owns a process-wide display/context today. Do not carry that
    // decoder-device identity across a Vulkan device replacement.
    VAAPI::CDecoder::Unregister(m_vaapiProxy.get());
    m_vaapiProxy.reset();
    m_vaapiDeviceIdentity.reset();
    m_vaapiRegistrationAttempted = true;
    CLog::Log(LOGERROR,
              "VAAPI Vulkan disabled after graphics-device replacement; decoder context cannot be rebound safely");
    return;
  }
  if (m_vaapiRegistrationAttempted)
    return;
  m_vaapiRegistrationAttempted = true;

  const auto renderNode = FindExactRenderNode(identity);
  if (!renderNode)
  {
    CLog::Log(LOGERROR,
              "VAAPI Vulkan registration unavailable: no unique /dev/dri render node matches identity={}",
              identity.value);
    return;
  }

  auto proxy = std::make_unique<CVulkanVaapiProxy>(identity, *renderNode);
  if (!VAAPI::CDecoder::RegisterVulkan(proxy.get()))
  {
    VAAPI::CDecoder::Unregister(proxy.get());
    CLog::Log(LOGERROR,
              "VAAPI Vulkan registration rejected for exact device={} renderNode={}",
              identity.value, *renderNode);
    return;
  }
  m_vaapiDeviceIdentity = identity;
  m_vaapiProxy = std::move(proxy);
}
#endif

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
  const uint64_t ownerOpportunityIdentity = KODI::UTILS::FlightRecorderIsEnabled()
                                               ? KODI::UTILS::NextFlightDiagnosticIdentity()
                                               : 0;
  KODI::UTILS::FlightDiagnosticOpportunityScope opportunityScope(ownerOpportunityIdentity);
  KODI::UTILS::FlightDiagnosticSpan beginRenderSpan(
      KODI::UTILS::FlightGuiPathReason::BEGIN_RENDER,
      {static_cast<uint64_t>(CheckRuntimeOwnerThread()),
       m_runtimeController ? static_cast<uint64_t>(m_runtimeController->CurrentState()) : 0,
       m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
           ? m_runtimeController->CurrentExecutionRuntime()->OwnerInstanceIdentity().value : 0,
       m_runtimeController && m_runtimeController->CurrentExecutionRuntime()
           ? m_runtimeController->CurrentExecutionRuntime()->Generation() : 0,
       0, 0, 0, 0, 0});
  // A refused begin is a pass of its own: PresentRender() does not run for it, so this report
  // is the pass's only statement of what it was left waiting for.
  m_idlePresentRender = IdlePresentWait::NONE;
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return false;
  PublishCurrentVideoFrame();
  ProgressPresentationTargetRetirement();
  CRenderSystemVulkan::SetGuiAdmissionDeferred(true);
  if (m_runtimeController->BeginRender())
  {
    AdmitStagedRuntimeOutputCandidate();
    beginRenderSpan.SetResult(1);
    return true;
  }
  CRenderSystemVulkan::SetGuiAdmissionDeferred(false);
  beginRenderSpan.SetResult(0);
  // The controller has already progressed its owner work for this pass. In steady state (the
  // same conditions PresentRender() applies to an idle pass) what can change its answer is
  // backend progress on the GPU timeline, so report an output wait instead of letting the owner
  // re-enter at once. Activation, replacement and first presentation stay unpaced.
  const bool steadyStateRefusal =
      m_runtimeController->CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
      m_runtimeController->LatestRequestedGeneration() <=
          m_runtimeController->AdmittedGeneration() &&
      !m_runtimeController->ActivationPhase() && !m_runtimeController->IsFirstPresentationPending() &&
      m_runtimeController->StagedExecutionRuntime() == nullptr;
  if (steadyStateRefusal)
  {
    m_idlePresentRender = IdlePresentWait::OUTPUT;
    m_ownerAwaitingPresentationFeedback.store(false, std::memory_order_release);
  }
  return false;
}

bool CWinSystemWaylandVulkan::PrepareRenderFrame()
{
  uint64_t completedCallbackGeneration{};
  const bool ready = m_prepareFrameCallbackForTesting
                         ? m_prepareFrameCallbackForTesting(completedCallbackGeneration)
                         : QueryFrameCallbackForRender(completedCallbackGeneration);
  static_cast<void>(RecordRenderFrameCallbackPermission(ready, completedCallbackGeneration));
  // An owner gated on a frame callback waits for that callback, not for presentation feedback.
  if (!ready)
    m_ownerAwaitingPresentationFeedback.store(false, std::memory_order_release);

  // A previously committed frame callback may legitimately still be pending after a drawable
  // replacement request. Its draw hint cannot be a prerequisite for closing the obsolete
  // generation's ownership or realizing its successor. Progress only replacement states, on
  // the established owner thread, without admitting ordinary GUI or native presentation work.
  if (!ready && CheckRuntimeOwnerThread() && m_runtimeController)
  {
    const auto geometry = GetPresentationGeometry();
    const bool drawableSuperseded = geometry && geometry->drawableGeneration &&
        geometry->drawableGeneration->value != m_runtimeController->AdmittedGeneration();
    const bool replacementPending = drawableSuperseded ||
        m_runtimeController->CurrentState() == VulkanRuntimeGenerationState::State::QUIESCING ||
        m_runtimeController->CurrentState() == VulkanRuntimeGenerationState::State::REALIZING ||
        m_runtimeController->LatestRequestedGeneration() >
            m_runtimeController->AdmittedGeneration();
    if (replacementPending)
    {
      // Cancel only the frame pacing hint from an older drawable; exact WSI release and
      // compositor presentation feedback continue through their independent authorities.
      if (drawableSuperseded && !m_prepareFrameCallbackForTesting &&
          HasFrameCallbackTraceRequest())
        CancelSupersededDrawableFrameCallback();
      ProgressRuntimeStateBeforeRender();
      static_cast<void>(m_runtimeController->Progress());
    }
  }
  return ready;
}

namespace
{
// Shared by frame selection and its step timing; see GetFrameLatencyAdjustment().
constexpr int64_t SELECTION_MAXIMUM_SAMPLE_AGE_NS = 250'000'000;
constexpr int64_t SELECTION_SUBMIT_MARGIN_NS = 2'000'000;
constexpr int64_t SELECTION_DEFAULT_LATCH_LEAD_NS = 5'000'000;
} // namespace

int64_t CWinSystemWaylandVulkan::SelectionSubmitMarginNs(int64_t refreshNs) const noexcept
{
  // The margin is the time a selected frame needs before it can be submitted. A fixed 2 ms suits
  // the PQ path; the SDR path composes and runs its output pass first, which can take longer than
  // a refresh at high rates. Plan with the measured time, never less than the fixed floor.
  constexpr int64_t PREPARATION_GUARD_NS = 1'000'000;
  const int64_t learnedNs = m_selectionPreparationNs.load(std::memory_order_acquire);
  if (learnedNs <= 0)
    return SELECTION_SUBMIT_MARGIN_NS;
  return std::clamp(learnedNs + PREPARATION_GUARD_NS, SELECTION_SUBMIT_MARGIN_NS, 3 * refreshNs);
}

int64_t CWinSystemWaylandVulkan::SelectionLatchLeadNs(int64_t refreshNs) const noexcept
{
  const int64_t learnedLeadNs = m_presentationLatchLeadNs.load(std::memory_order_acquire);
  return learnedLeadNs > 0 ? learnedLeadNs
                           : std::min(SELECTION_DEFAULT_LATCH_LEAD_NS, refreshNs * 3 / 4);
}

std::optional<uint64_t> CWinSystemWaylandVulkan::NextSelectionStepDelayNs() const noexcept
{
  if (!m_frameLatencyRefreshAnchored.load(std::memory_order_relaxed))
    return std::nullopt;
  const int64_t refreshNs = m_presentedRefreshNs.load(std::memory_order_acquire);
  const int64_t presentedNs = m_presentedVblankNs.load(std::memory_order_acquire);
  const auto clockId = static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire));
  timespec now{};
  if (refreshNs <= 0 || presentedNs <= 0 || clock_gettime(clockId, &now) != 0)
    return std::nullopt;
  const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
  const auto stepNs = KODI::WINDOWING::WAYLAND::ComputeNextLatchTargetStepNs(
      {presentedNs, refreshNs}, nowNs, SelectionLatchLeadNs(refreshNs),
      SelectionSubmitMarginNs(refreshNs), SELECTION_MAXIMUM_SAMPLE_AGE_NS);
  if (!stepNs || *stepNs <= nowNs)
    return std::nullopt;
  return static_cast<uint64_t>(*stepNs - nowNs);
}

uint64_t CWinSystemWaylandVulkan::IdlePresentReleaseDelayNs() const noexcept
{
  const auto remaining = m_idlePresentReleaseDeadline - std::chrono::steady_clock::now();
  return remaining > std::chrono::steady_clock::duration::zero()
             ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         remaining).count())
             : 0;
}

uint64_t CWinSystemWaylandVulkan::IdleVideoSelectionDelayNs() const noexcept
{
  const auto remaining = m_idleVideoSelectionDeadline - std::chrono::steady_clock::now();
  return remaining > std::chrono::steady_clock::duration::zero()
             ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         remaining).count())
             : 0;
}

float CWinSystemWaylandVulkan::GetFrameLatencyAdjustment()
{
  // The render manager selects frames against media time plus display latency minus this
  // adjustment. The inherited value is the time since the last PresentRender, which assumes one
  // PresentRender per presented frame. This backend runs several render passes per refresh, so
  // that would make the selection depend on when each pass happened to run. Anchor the selection
  // to the presented vblank grid instead; fall back only while no recent feedback exists.
  //
  // The target is the vblank a submission made now can still reach: with FIFO and no commit-time
  // request, that is the first vblank whose compositor latch has not passed. The latch is learned
  // from feedback; until it is known, a conservative default lead is used.
  const int64_t refreshNs = m_presentedRefreshNs.load(std::memory_order_acquire);
  const int64_t presentedNs = m_presentedVblankNs.load(std::memory_order_acquire);
  const auto clockId = static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire));
  timespec now{};
  if (refreshNs > 0 && presentedNs > 0 && clock_gettime(clockId, &now) == 0)
  {
    // The same latency the render manager adds, so the two cancel and leave the anchored target.
    const float displayLatencyMs = GetGfxContext().GetDisplayLatency();
    const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    const auto targetVblankNs = KODI::WINDOWING::WAYLAND::ComputeLatchTargetedVblankNs(
        {presentedNs, refreshNs}, nowNs, SelectionLatchLeadNs(refreshNs),
        SelectionSubmitMarginNs(refreshNs), SELECTION_MAXIMUM_SAMPLE_AGE_NS);
    if (targetVblankNs)
    {
      m_selectedTargetVblankNs.store(*targetVblankNs, std::memory_order_relaxed);
      m_frameLatencyRefreshAnchored.store(true, std::memory_order_relaxed);
      // Select for the middle of the targeted vblank's display interval, as before.
      const int64_t anchoredNs = *targetVblankNs + refreshNs / 2 - nowNs;
      return displayLatencyMs - static_cast<float>(anchoredNs) / 1'000'000.0f;
    }
  }
  m_frameLatencyRefreshAnchored.store(false, std::memory_order_relaxed);
  return CWinSystemWayland::GetFrameLatencyAdjustment();
}

bool CWinSystemWaylandVulkan::ShouldHoldVideoOutputForLatchWindow(
    const VideoPictureIdentity& source) noexcept
{
  // Selection chose this frame for a target vblank. Without a commit-time request the compositor
  // shows a submission on the first vblank whose latch it precedes, and its latch moves by a
  // fraction of a millisecond between vblanks. A frame submitted near the latch ahead of its
  // target is therefore shown a refresh early or on time by chance. Release it just after the
  // vblank ahead of its target instead: that vblank's latch has certainly passed then, and the
  // target's own latch is most of a refresh away. The application owner waits for the release
  // (IdlePresentWait::PRESENTATION_RELEASE); no compositor event marks it.
  constexpr int64_t MAXIMUM_SAMPLE_AGE_NS = 250'000'000;
  constexpr int64_t RELEASE_AFTER_VBLANK_NS = 200'000;
  if (!m_latchWindowTarget || m_latchWindowTarget->submitted ||
      m_latchWindowTarget->source != source)
    return false;
  const int64_t refreshNs = m_presentedRefreshNs.load(std::memory_order_acquire);
  const int64_t presentedNs = m_presentedVblankNs.load(std::memory_order_acquire);
  const auto clockId = static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire));
  const auto monotonicBeforeSample = std::chrono::steady_clock::now();
  timespec now{};
  if (refreshNs <= 0 || presentedNs <= 0 || clock_gettime(clockId, &now) != 0)
    return false;
  const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
  // The first time this target's output is presentable measures how long preparation took.
  if (!m_latchWindowTarget->preparationSampled && m_latchWindowTarget->selectedNs > 0)
  {
    m_latchWindowTarget->preparationSampled = true;
    const int64_t sampleNs = nowNs - m_latchWindowTarget->selectedNs;
    if (sampleNs > 0 && sampleNs <= 4 * refreshNs)
    {
      const int64_t learnedNs = m_selectionPreparationNs.load(std::memory_order_relaxed);
      m_selectionPreparationNs.store(
          sampleNs >= learnedNs ? sampleNs : learnedNs - (learnedNs - sampleNs) / 32,
          std::memory_order_release);
    }
  }
  if (nowNs - presentedNs > MAXIMUM_SAMPLE_AGE_NS)
    return false;
  const int64_t releaseNs =
      m_latchWindowTarget->targetVblankNs - refreshNs + RELEASE_AFTER_VBLANK_NS;
  // Past the release, or a target too far ahead to be a current selection: submit now. Selection
  // plans targets its submit margin ahead, and the margin follows the learned preparation time,
  // which lags a drop in that time (closing the OSD shortens VIDEO_GUI preparation). Allow for
  // the margin, or every frame planned with the lagging margin is submitted unheld and lands a
  // vblank early.
  if (nowNs >= releaseNs || releaseNs - nowNs > SelectionSubmitMarginNs(refreshNs) + 2 * refreshNs)
    return false;
  ++m_latchWindowTarget->holds;
  m_latchWindowReleaseDeadline = monotonicBeforeSample + std::chrono::nanoseconds(releaseNs - nowNs);
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PRESENTATION-LATCH-HOLD source={}:{}:{} targetInMs={:.3f} releaseInMs={:.3f} holds={}",
      source.epoch, source.sequence, source.timelineGeneration,
      static_cast<double>(m_latchWindowTarget->targetVblankNs - nowNs) / 1'000'000.0,
      static_cast<double>(releaseNs - nowNs) / 1'000'000.0, m_latchWindowTarget->holds);
  return true;
}

std::optional<CWinSystemBase::PresentationRefreshPhase>
CWinSystemWaylandVulkan::GetPresentationRefreshPhase() const noexcept
{
  // The same presented-vblank sample that anchors frame selection, read without side effects.
  constexpr int64_t MAXIMUM_SAMPLE_AGE_NS = 250'000'000;
  const int64_t refreshNs = m_presentedRefreshNs.load(std::memory_order_acquire);
  const int64_t presentedNs = m_presentedVblankNs.load(std::memory_order_acquire);
  const auto clockId = static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire));
  timespec now{};
  if (refreshNs <= 0 || presentedNs <= 0 || clock_gettime(clockId, &now) != 0)
    return std::nullopt;
  const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
  const auto phase = KODI::WINDOWING::WAYLAND::ComputeRefreshPhaseNs(
      {presentedNs, refreshNs}, nowNs, MAXIMUM_SAMPLE_AGE_NS);
  if (!phase)
    return std::nullopt;
  return PresentationRefreshPhase{*phase, refreshNs};
}

std::optional<VulkanGpuCompletionDependency>
CWinSystemWaylandVulkan::PendingOwnerExecutionCompletion(const VulkanRuntimeBundle& runtime) noexcept
{
  // Preserve the current steady-state qualification. Lifecycle obligations will acquire
  // their own registration contract rather than being admitted through ordinary frame work.
  if (GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
      m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
      m_runtimeController->LatestRequestedGeneration() > m_runtimeController->AdmittedGeneration() ||
      m_runtimeController->ActivationPhase() || m_runtimeController->IsFirstPresentationPending() ||
      m_runtimeController->StagedExecutionRuntime() || m_pqSurfaceActivation.HasTransition())
    return std::nullopt;
  return runtime.ObservePendingExecutionCompletion();
}

namespace
{
VulkanCompletionObserver* RegisterOwnerExecutionCompletion(
    VulkanRuntimeFoundation& foundation,
    const VulkanGpuCompletionDependency& dependency,
    const std::shared_ptr<CAppInboundProtocol>& port) noexcept
{
  if (!port)
    return nullptr;
  try
  {
    return foundation.ObserveAcceptedCompletion(
        dependency, [weak = std::weak_ptr<CAppInboundProtocol>{port}](const auto& token)
        {
          if (const auto target = weak.lock())
            target->NotifyWorkAvailable(ApplicationWakeReason::GPU_COMPLETION, token.timelineValue);
        });
  }
  catch (...)
  {
    return nullptr;
  }
}
} // namespace

void CWinSystemWaylandVulkan::ArmOwnerExecutionCompletion() noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return;
  auto* const runtime = m_runtimeController->CurrentExecutionRuntime();
  auto* const foundation = runtime ? runtime->Foundation() : nullptr;
  if (!foundation)
    return;

  const auto dependency = PendingOwnerExecutionCompletion(*runtime);
  const auto exact = dependency ? std::optional{dependency->Token()} : std::nullopt;
  if (!m_idleExactCompletionWake.ShouldWaitForExact(exact))
  {
    foundation->CancelCompletionObservation();
    return;
  }

  // Registration is idempotent for an unchanged token, including one that has already
  // notified. Do not poll, acknowledge or cancel it merely because the presentation wait
  // category changes. The application wait uses its earlier work-generation snapshot.
  static_cast<void>(RegisterOwnerExecutionCompletion(*foundation, *dependency,
                                                     CServiceBroker::GetAppPort()));
}

IdlePresentProgressWait CWinSystemWaylandVulkan::WaitForIdlePresentProgress(
    uint64_t boundNanoseconds,
    IdlePresentProgressObservation* observation,
    uint64_t observedWorkGeneration) noexcept
{
  if (observation)
    *observation = {};
  // Runtime replacement and foundation retirement also run on the owner thread, so the
  // completion authority and its timeline semaphore cannot be destroyed during this wait.
  if (!CheckRuntimeOwnerThread() || !m_runtimeController)
    return IdlePresentProgressWait::UNAVAILABLE;
  // Accepted runtime commands share the foundation timeline. A runtime-qualified command
  // dependency can wake the owner regardless of GUI/video content or output encoding.
  auto* const runtime = m_runtimeController->CurrentExecutionRuntime();
  auto* const foundation = runtime ? runtime->Foundation() : nullptr;
  const auto* const completion = foundation ? foundation->CompletionIfPresent() : nullptr;
  if (!completion)
    return IdlePresentProgressWait::UNAVAILABLE;
  KODI::RENDERING::VULKAN::VulkanCompletionProgressObservation completionObservation;
  const auto waitStart = observation ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
  const auto dependency = PendingOwnerExecutionCompletion(*runtime);
  const auto exact = dependency ? std::optional{dependency->Token()} : std::nullopt;
  const bool exactWake = m_idleExactCompletionWake.ShouldWaitForExact(exact);
  auto status = VulkanCompletionPollStatus::PENDING;
  bool interrupted = false;
  if (exactWake)
  {
    // The token comes from an exact SUBMITTED_PENDING runtime command, never ReserveMarker.
    // Snapshot before polling/registering so completion during registration cannot be lost.
    const auto port = CServiceBroker::GetAppPort();
    if (!port)
      return IdlePresentProgressWait::UNAVAILABLE;
    auto& wake = port->WorkAvailable();
    const auto generation = wake.Snapshot();
    constexpr auto otherWork =
        ~CApplicationWakeSignal::ReasonBit(ApplicationWakeReason::GPU_COMPLETION);
    const bool competingWork =
        wake.IsClosed() || wake.SnapshotFor(otherWork) > observedWorkGeneration;
    completionObservation.awaitedCounter = exact->timelineValue;
    status = completion->Poll(*exact, completionObservation.counterAtEntry);
    completionObservation.counterObserved = status == VulkanCompletionPollStatus::PENDING ||
                                            status == VulkanCompletionPollStatus::COMPLETE;
    if (status == VulkanCompletionPollStatus::COMPLETE)
      foundation->CancelCompletionObservation();
    else if (status == VulkanCompletionPollStatus::PENDING)
    {
      auto* const observer = RegisterOwnerExecutionCompletion(*foundation, *dependency, port);
      if (!observer)
        return IdlePresentProgressWait::UNAVAILABLE;
      const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::nanoseconds(boundNanoseconds);
      auto result = observer->Result(*exact);
      if (!result && competingWork)
        interrupted = true;
      else if (!result)
      {
        completionObservation.waitIssued = true;
        const auto waited = wake.WaitForReasonsUntil(
            generation, ~CApplicationWakeSignal::ReasonMask{0}, deadline);
        interrupted = waited.notified;
        result = observer->Result(*exact);
      }
      if (result)
        status = *result == VulkanCompletionPollStatus::COMPLETE ? completion->Poll(*exact)
                                                                 : *result;
    }
  }
  else
  {
    foundation->CancelCompletionObservation();
    status = completion->WaitForProgress(boundNanoseconds,
                                         observation ? &completionObservation : nullptr);
  }
  if (exactWake && status == VulkanCompletionPollStatus::COMPLETE)
    m_idleExactCompletionWake.MarkCompleted(*exact);
  if (observation)
  {
    const auto elapsed = std::chrono::steady_clock::now() - waitStart;
    observation->runtimeOwner = runtime->OwnerInstanceIdentity().value;
    observation->runtimeGeneration = runtime->Generation();
    observation->executionContextGeneration =
        completion->ExecutionContext().contextGeneration;
    observation->queueFamily = completion->QueueCoordinate().family;
    observation->queueIndex = completion->QueueCoordinate().index;
    observation->completionCounterAtEntry = completionObservation.counterAtEntry;
    observation->awaitedCompletionCounter = completionObservation.awaitedCounter;
    observation->backendWaitDurationNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    observation->completionCounterObserved = completionObservation.counterObserved;
    observation->waitIssued = completionObservation.waitIssued;
    observation->exactCompletion = exactWake && status == VulkanCompletionPollStatus::COMPLETE;
  }
  switch (status)
  {
    case VulkanCompletionPollStatus::COMPLETE:
      return IdlePresentProgressWait::PROGRESSED;
    case VulkanCompletionPollStatus::PENDING:
      return interrupted ? IdlePresentProgressWait::INTERRUPTED : IdlePresentProgressWait::TIMED_OUT;
    default:
      return IdlePresentProgressWait::UNAVAILABLE;
  }
}

bool CWinSystemWaylandVulkan::ContinueIdlePresentProgress(
    const IdlePresentProgressObservation& observation) noexcept
{
  using Outcome = KODI::UTILS::FlightOwnerContinuationOutcome;
  const auto finish = [&observation](Outcome outcome, bool continued = false)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION,
          continued ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(outcome),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_OWNER_CONTINUATION),
          {KODI::UTILS::CurrentFlightApplicationIteration(), observation.runtimeOwner,
           observation.runtimeGeneration, observation.awaitedCompletionCounter});
    return continued;
  };
  if (!observation.exactCompletion || !CheckRuntimeOwnerThread() || IsFrameOpen() ||
      !m_runtimeController ||
      m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
      !m_runtimeController->IsActive() || m_runtimeController->ActivationPhase() ||
      m_runtimeController->IsFirstPresentationPending() ||
      m_runtimeController->PendingFirstPresentationAuthority() ||
      !m_runtimeController->FirstPresentationPromotionConsumed() ||
      m_runtimeController->StagedExecutionRuntime() ||
      m_runtimeController->LatestRequestedGeneration() != m_runtimeController->AdmittedGeneration() ||
      m_pqSurfaceActivation.HasTransition() || m_runtimeRecipeUpdatePending ||
      HasFrameCallbackTraceRequest())
    return finish(Outcome::RUNTIME_OR_CALLBACK_GUARD);

  const auto targets = GetPresentationTargetAuthority().Snapshot();
  if (!targets.active || targets.preparing || targets.retiring ||
      targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
    return finish(Outcome::TARGET_LIFECYCLE);
  const auto geometry = GetPresentationGeometry();
  const auto surface = GetPresentationSurfaceIdentity();
  if (!geometry || !geometry->drawableGeneration || !surface ||
      *geometry->drawableGeneration != targets.active->identity.drawable ||
      *surface != targets.active->identity.surface || HasOpenVulkanSdrReservation(*surface))
    return finish(Outcome::SURFACE_OR_RESERVATION);

  auto* const runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
      targets.active->generation, targets.active->identity);
  if (!runtime || runtime != m_runtimeController->CurrentExecutionRuntime() ||
      runtime->OutputPresentationTargetGeneration() != targets.active->generation.value ||
      runtime->OutputPresentationTargetIdentity() != targets.active->identity ||
      runtime->OwnerInstanceIdentity().value != observation.runtimeOwner ||
      runtime->Generation() != observation.runtimeGeneration || !runtime->PresentationGraph() ||
      runtime->PresentationGraph()->Coordinator().IsPending())
    return finish(Outcome::RUNTIME_OR_GRAPH_IDENTITY);

  const auto* coordinator = runtime->FrameCoordinator();
  const auto pending = coordinator ? coordinator->ObservePendingFrameExecutionCompletion()
                                   : std::nullopt;
  if (!pending || !m_idleExactCompletionWake.WasCompleted(*pending) ||
      pending->executionContext.contextGeneration != observation.executionContextGeneration ||
      pending->queue.family != observation.queueFamily || pending->queue.index != observation.queueIndex ||
      pending->timelineValue != observation.awaitedCompletionCounter)
    return finish(Outcome::EXACT_COMPLETION);

  // The latch controls native presentation release, not execution of an accepted composition.
  // An unsubmitted latch may coexist with GPU work only for its exact selected source.
  const auto requiredSource = m_latchWindowTarget && !m_latchWindowTarget->submitted
                                  ? std::optional{m_latchWindowTarget->source}
                                  : std::nullopt;
  if (requiredSource && runtime->PresentedVideoSourceIdentity() != requiredSource)
    return finish(Outcome::LATCH_SOURCE_MISMATCH);
  const auto progress = runtime->ProgressCompletedFrameForOwner(*pending, requiredSource);
  if (progress == VulkanOwnerFrameProgress::REJECTED)
    return finish(Outcome::COMPOSITION_OR_OUTPUT);
  if (progress == VulkanOwnerFrameProgress::DOWNSTREAM_PENDING)
    return finish(requiredSource ? Outcome::CONTINUED_WITH_EXACT_LATCH
                                 : Outcome::CONTINUED_WITHOUT_LATCH, true);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(Outcome::RECONCILIATION_ATTEMPTED),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_OWNER_CONTINUATION),
        {KODI::UTILS::CurrentFlightApplicationIteration(), observation.runtimeOwner,
         observation.runtimeGeneration, observation.awaitedCompletionCounter});
  return false; // Reconciliation grants no additional wait or native presentation authority.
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
      if (m_pqSurfaceActivation.MarkDescriptionMarshalled(*transition))
      {
        const auto& description = ownerSnapshot->identity;
        if (KODI::UTILS::FlightRecorderIsEnabled())
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
              static_cast<uint16_t>(description == transition->description),
              static_cast<uint16_t>(
                  KODI::UTILS::FlightWaylandOutputDiagnosticReason::IMAGE_DESCRIPTION_MARSHALLED),
              {description.runtimeCandidate.value, description.runtimeGeneration,
               description.outputPolicy.authorityIdentity, description.outputPolicy.generation,
               description.colorManagerOwnerIdentity, description.capabilityGlobalName,
               description.capabilityBindingGeneration, description.capabilityGeneration,
               description.surface.generation, description.drawable.value,
               transition->target.presentationGeneration, transition->target.swapchainGeneration});
      }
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
  {
    return PqFrameReadiness::NOT_PQ;
  }

  // This state machine records only PQ attachment/first-present protocol progress. Physical
  // currentness comes exclusively from PresentationTargetAuthority and the exact runtime owner
  // resolved by PresentRender().
  const auto authoritySnapshot = GetPresentationTargetAuthority().Snapshot();
  if (!currentTarget)
  {
    // R3f-M: diagnostic only; preserve the original WAITING decision.
    static thread_local uint64_t lastTargetMissingOwner = 0;
    if (lastTargetMissingOwner != runtime.OwnerInstanceIdentity().value)
    {
      lastTargetMissingOwner = runtime.OwnerInstanceIdentity().value;
      CLog::Log(LOGINFO,
                "R3FM-ATTACH-NATIVE reason=TARGET_NOT_READY owner={} runtime={} "
                "pq={} description={} surface={} target={} surfaceMatch={} drawableMatch={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(), pqSelected,
                descriptionOwner != nullptr, currentSurface.has_value(), currentTarget.has_value(),
                false, false);
    }
    return PqFrameReadiness::WAITING;
  }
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
    // The activation snapshot proves the candidate's physical output contract. Its composed
    // source is a qualification witness, not the frame selected for the later native attempt.
    // Select only the exact scheduler-current output here; RenderManager's permit and the PQ
    // executor subsequently seal and revalidate its source/ticket/output lifetime at issue.
    const auto currentVideo = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                             : KODI::VIDEO::VideoPresentationInfo{};
    const bool exactCompletedVideoOutput =
        !sealedVideoAuthority ||
        (completedPqOutput && completedPqOutput->IsValid() &&
         completedPqOutput->videoSourceIdentity && completedPqOutput->workTicket &&
         currentVideo.IsCurrent() && currentVideo.workTicket &&
         *completedPqOutput->videoSourceIdentity == currentVideo.identity &&
         *completedPqOutput->workTicket == *currentVideo.workTicket &&
         m_renderManager->ValidateVideoPresentationWorkTicket(*completedPqOutput->workTicket) &&
         completedPqOutput->videoSourceIdentity->epoch ==
             sealedVideoAuthority->candidatePreparation.composedVideoSourceIdentity.epoch &&
         completedPqOutput->videoSourceIdentity->timelineGeneration ==
             sealedVideoAuthority->candidatePreparation.composedVideoSourceIdentity
                 .timelineGeneration &&
         completedPqOutput->candidate == runtime.OwnerInstanceIdentity() &&
         completedPqOutput->runtimeGeneration == runtime.Generation() &&
         completedPqOutput->workTicket->presentationTargetGeneration ==
             firstPresentation->candidateTarget.generation.value &&
         completedPqOutput->workTicket->presentationTargetIdentity ==
             firstPresentation->candidateTarget.identity &&
         completedPqOutput->outputTransformGeneration == runtime.OutputTransformGeneration() &&
         completedPqOutput->executionContext == pqPresentation->ExecutionContext());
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
      {
        // R3f-M: diagnostic only. The original admission predicate is unchanged.
        const char* failure =
            !m_runtimeController ? "NO_CONTROLLER" :
            currentExecution != &runtime ? "EXECUTION_RUNTIME_MISMATCH" :
            !m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(
                *firstPresentation) ? "FIRST_PRESENT_AUTHORITY_STALE" :
            firstPresentation->candidateRuntime !=
                KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                    runtime.OwnerInstanceIdentity(), runtime.Generation()}
                ? "CANDIDATE_RUNTIME_MISMATCH" :
            !authoritySnapshot.preparing ? "NO_PREPARING_TARGET" :
            authoritySnapshot.preparing->identity !=
                firstPresentation->candidateTarget.identity
                ? "PREPARING_IDENTITY_MISMATCH" :
            authoritySnapshot.preparing->generation !=
                firstPresentation->candidateTarget.generation
                ? "PREPARING_GENERATION_MISMATCH" :
            currentTarget->presentationGeneration !=
                firstPresentation->candidateTarget.generation.value
                ? "NATIVE_PRESENTATION_GENERATION_MISMATCH" :
            currentTarget->surface !=
                firstPresentation->candidateTarget.identity.surface
                ? "NATIVE_SURFACE_MISMATCH" :
            currentTarget->drawable !=
                firstPresentation->candidateTarget.identity.drawable
                ? "NATIVE_DRAWABLE_MISMATCH" :
            !activePredecessorMatches ? "ACTIVE_PREDECESSOR_MISMATCH" :
            firstPresentation->predecessorTarget.has_value() !=
                firstPresentation->plan.predecessorRuntimeIdentity.has_value()
                ? "PREDECESSOR_CORRELATION_MISMATCH" :
            !sealedVideoAuthority ? "OTHER" :
            !completedPqOutput ? "COMPLETED_OUTPUT_ABSENT" :
            !completedPqOutput->IsValid() ? "COMPLETED_OUTPUT_INVALID" :
            !completedPqOutput->videoSourceIdentity ? "OUTPUT_SOURCE_ABSENT" :
            !completedPqOutput->workTicket ? "OUTPUT_TICKET_ABSENT" :
            !currentVideo.IsCurrent() ? "SCHEDULER_VIDEO_NOT_CURRENT" :
            !currentVideo.workTicket ? "SCHEDULER_TICKET_ABSENT" :
            *completedPqOutput->videoSourceIdentity != currentVideo.identity
                ? "VIDEO_SOURCE_MISMATCH" :
            *completedPqOutput->workTicket != *currentVideo.workTicket
                ? "VIDEO_TICKET_MISMATCH" :
            !m_renderManager->ValidateVideoPresentationWorkTicket(
                *completedPqOutput->workTicket)
                ? "VIDEO_TICKET_STALE" :
            completedPqOutput->videoSourceIdentity->epoch !=
                sealedVideoAuthority->candidatePreparation.composedVideoSourceIdentity.epoch
                ? "ACTIVATION_EPOCH_MISMATCH" :
            completedPqOutput->videoSourceIdentity->timelineGeneration !=
                sealedVideoAuthority->candidatePreparation.composedVideoSourceIdentity
                    .timelineGeneration
                ? "ACTIVATION_TIMELINE_MISMATCH" :
            completedPqOutput->candidate != runtime.OwnerInstanceIdentity()
                ? "OUTPUT_OWNER_MISMATCH" :
            completedPqOutput->runtimeGeneration != runtime.Generation()
                ? "OUTPUT_RUNTIME_GENERATION_MISMATCH" :
            completedPqOutput->workTicket->presentationTargetGeneration !=
                firstPresentation->candidateTarget.generation.value
                ? "OUTPUT_PTA_GENERATION_MISMATCH" :
            completedPqOutput->workTicket->presentationTargetIdentity !=
                firstPresentation->candidateTarget.identity
                ? "OUTPUT_PTA_IDENTITY_MISMATCH" :
            completedPqOutput->outputTransformGeneration !=
                runtime.OutputTransformGeneration()
                ? "OUTPUT_TRANSFORM_MISMATCH" :
            completedPqOutput->executionContext != pqPresentation->ExecutionContext()
                ? "OUTPUT_EXECUTION_CONTEXT_MISMATCH" :
                "UNCLASSIFIED";

        // Emit once per failure/owner combination rather than per render iteration.
        static thread_local const char* lastFailure = nullptr;
        static thread_local uint64_t lastOwner = 0;
        const uint64_t owner = runtime.OwnerInstanceIdentity().value;
        if (lastFailure != failure || lastOwner != owner)
        {
          lastFailure = failure;
          lastOwner = owner;
          const auto* outputSource =
              completedPqOutput && completedPqOutput->videoSourceIdentity
                  ? &*completedPqOutput->videoSourceIdentity : nullptr;
          CLog::Log(
              LOGINFO,
              "R3FM-FIRST-PRESENT-GATE reason={} owner={} runtime={} "
              "fpa=true sealedVideo={} completed={} current={} "
              "source={}:{}:{} scheduler={}:{}:{} "
              "outputTicket={}:{} currentTicket={}:{}",
              failure, owner, runtime.Generation(),
              sealedVideoAuthority != nullptr,
              completedPqOutput != nullptr,
              currentVideo.IsCurrent(),
              outputSource ? outputSource->epoch : 0,
              outputSource ? outputSource->sequence : 0,
              outputSource ? outputSource->timelineGeneration : 0,
              currentVideo.identity.epoch, currentVideo.identity.sequence,
              currentVideo.identity.timelineGeneration,
              completedPqOutput && completedPqOutput->workTicket
                  ? completedPqOutput->workTicket->identity.authorityGeneration : 0,
              completedPqOutput && completedPqOutput->workTicket
                  ? completedPqOutput->workTicket->identity.value : 0,
              currentVideo.workTicket
                  ? currentVideo.workTicket->identity.authorityGeneration : 0,
              currentVideo.workTicket
                  ? currentVideo.workTicket->identity.value : 0);
        }
        return PqFrameReadiness::WAITING;
      }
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
  // Gamescope HDR10 WSI owns PQ transport without a Kodi Wayland image description.
  // Route selection is based on the *prepared Gamescope authority*, never merely on a
  // missing description owner. The first-presentation/physical target gates above and
  // the exact native-issue, feedback and PRESENTED rules below remain authoritative.
  const auto* const gamescopeTarget = runtime.WaylandTarget();
  const auto* const gamescopePrepared =
      gamescopeTarget && gamescopeTarget->PreparedGamescopePqAuthority()
          ? &*gamescopeTarget->PreparedGamescopePqAuthority()
          : nullptr;
  const auto& gamescopeCertificate = runtime.PreparedGamescopePqSignalCertificate();
  if (pqSelected && (gamescopePrepared || gamescopeCertificate))
  {
    auto* const presentation = runtime.PqPresentationGraph();
    const auto* const readyOutput = presentation ? presentation->ReadyOutput() : nullptr;
    const auto* const output = runtime.PqOutputGraph();
    const auto currentRepresentation = gamescopeTarget
                                           ? gamescopeTarget->PreparedPqPresentationRepresentation()
                                           : std::nullopt;
    const bool targetMatches =
        currentTarget && currentTarget->IsValid() && currentSurface && currentSurface->IsValid() &&
        currentTarget->surface == currentSurface->surfaceIdentity &&
        currentTarget->drawable == currentSurface->geometry.drawableGeneration.value_or(
                                       PresentationDrawableGeneration{});
    const bool certificateMatches =
        gamescopePrepared && gamescopeCertificate && policy &&
        gamescopeCertificate->Matches(*gamescopePrepared, policy->authorityIdentity,
                                     policy->generation);
    const bool representationMatches =
        certificateMatches && targetMatches &&
        CheckGamescopePqVideoSignalPreparation(
            *gamescopePrepared, gamescopeTarget->SurfaceFacts(),
            gamescopePrepared->target, currentRepresentation) == VulkanGamescopePqVideoSignalCheck::READY;
    const bool exactReadyOutput =
        output && presentation && presentation->CanPresent() && readyOutput &&
        readyOutput->IsValid() &&
        readyOutput->candidate == runtime.OwnerInstanceIdentity() &&
        readyOutput->runtimeGeneration == runtime.Generation() &&
        readyOutput->executionContext == presentation->ExecutionContext() &&
        readyOutput->view.handle.targetGeneration == readyOutput->signalEnvelope.targetGeneration &&
        targetMatches;
    const auto outputIdentity = readyOutput ? MakeVideoOutputIdentity(*readyOutput) : std::nullopt;
    const auto disposition =
        m_renderManager && readyOutput && outputIdentity && readyOutput->workTicket
            ? std::optional{m_renderManager->GetVideoPresentationOutputDisposition(
                  *readyOutput->workTicket, *outputIdentity)}
            : std::nullopt;
    const bool videoEligible =
        firstPresentation || !runtime.IsVideoFrameExpected() ||
        (disposition &&
         disposition->state == KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE);
    // Never re-use a Kodi-owned attachment transaction as Gamescope readiness.
    const bool noDescriptionTransition =
        !descriptionOwner && !m_pqSurfaceActivation.HasTransition();
    const bool preparedReady =
        noDescriptionTransition && representationMatches && exactReadyOutput && videoEligible;
    // Re-observe current native compositor authority. This is a readiness witness only;
    // it does not replace the certified activation/metadata gate at native commit.
    const auto live = preparedReady ? ProbeLiveGamescopePqAuthority(runtime)
                                    : VulkanGamescopePqAuthorityDecision{};
    const bool liveReady =
        preparedReady && live.Qualified() && live.candidate &&
        *live.candidate == *gamescopePrepared;
    const char* reason =
        !noDescriptionTransition ? "DESCRIPTION_TRANSITION_CONFLICT" :
        !targetMatches ? "NATIVE_TARGET_MISMATCH" :
        !certificateMatches ? "CERTIFICATE_MISMATCH" :
        !representationMatches ? "REPRESENTATION_STALE" :
        !exactReadyOutput ? "OUTPUT_NOT_READY" :
        !videoEligible ? "VIDEO_INELIGIBLE" :
        !liveReady ? "LIVE_GAMESCOPE_AUTHORITY_UNAVAILABLE" : "READY";
    // Diagnostic deduplication is per reason and runtime; readiness remains reevaluated.
    static thread_local std::string lastGamescopeReadiness;
    const std::string signature = StringUtils::Format("{}:{}:{}", runtime.OwnerInstanceIdentity().value,
                                                       runtime.Generation(), reason);
    if (signature != lastGamescopeReadiness)
    {
      lastGamescopeReadiness = signature;
      CLog::Log(LOGINFO,
                "R3FM-GAMESCOPE-PQ-READINESS reason={} owner={} runtime={} first={} "
                "description={} certificate={} representation={} readyOutput={} live={} "
                "pta={} source={}:{}:{}",
                reason, runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                firstPresentation != nullptr, descriptionOwner != nullptr,
                certificateMatches, representationMatches, exactReadyOutput, liveReady,
                currentTarget ? currentTarget->presentationGeneration : 0,
                readyOutput && readyOutput->videoSourceIdentity
                    ? readyOutput->videoSourceIdentity->epoch : 0,
                readyOutput && readyOutput->videoSourceIdentity
                    ? readyOutput->videoSourceIdentity->sequence : 0,
                readyOutput && readyOutput->videoSourceIdentity
                    ? readyOutput->videoSourceIdentity->timelineGeneration : 0);
    }
    if (!liveReady)
      return PqFrameReadiness::WAITING;
    return firstPresentation ? PqFrameReadiness::FIRST_PRESENT_READY
                             : PqFrameReadiness::STEADY_STATE;
  }

  if (!currentIdentity || !descriptionOwner)
  {
    // R3f-M: report native/description identity construction without changing admission.
    static thread_local uint64_t lastNativeMissingOwner = 0;
    if (lastNativeMissingOwner != runtime.OwnerInstanceIdentity().value)
    {
      lastNativeMissingOwner = runtime.OwnerInstanceIdentity().value;
      const auto captured = descriptionOwner ? descriptionOwner->GetSnapshot() :
                                               WaylandCandidateImageDescriptionSnapshot{};
      const bool surfaceMatches = currentTarget && currentSurface &&
                                  currentTarget->surface == currentSurface->surfaceIdentity;
      const bool drawableMatches = currentTarget && currentSurface &&
                                   currentTarget->drawable ==
                                       currentSurface->geometry.drawableGeneration.value_or(
                                           PresentationDrawableGeneration{});
      CLog::Log(LOGINFO,
                "R3FM-ATTACH-NATIVE reason=IDENTITY_MISSING owner={} runtime={} pq={} "
                "description={} target={} surface={} surfaceMatch={} drawableMatch={} "
                "capturedValid={} capturedOwnerMatch={} capturedRuntimeMatch={} "
                "capturedPolicyMatch={} targetSurface={} targetDrawable={} "
                "nativeSurface={} nativeDrawable={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(), pqSelected,
                descriptionOwner != nullptr, currentTarget.has_value(), currentSurface.has_value(),
                surfaceMatches, drawableMatches, captured.identity.IsValid(),
                captured.identity.runtimeCandidate == runtime.OwnerInstanceIdentity(),
                captured.identity.runtimeGeneration == runtime.Generation(),
                policy && captured.identity.outputPolicy ==
                              KODI::VIDEO::OutputPolicyGenerationIdentity{
                                  policy->authorityIdentity, policy->generation},
                currentTarget ? currentTarget->surface.generation : 0,
                currentTarget ? currentTarget->drawable.value : 0,
                currentSurface ? currentSurface->surfaceIdentity.generation : 0,
                currentSurface ? currentSurface->geometry.drawableGeneration.value_or(
                                     PresentationDrawableGeneration{}).value : 0);
    }
    return PqFrameReadiness::WAITING;
  }

  const auto authority = m_candidateImageDescriptionAuthorityForTesting.value_or(
      GetCandidateImageDescriptionAuthoritySnapshot());
  if (!descriptionOwner->IsCurrent(
          runtime.OwnerInstanceIdentity(), runtime.Generation(),
          currentIdentity->description.outputPolicy, currentIdentity->target.surface,
          currentIdentity->target.drawable, authority))
  {
    // R3f-M: compare the captured immutable description key with current authority.
    // This is diagnostic-only; the actual IsCurrent() result above stays authoritative.
    static thread_local uint64_t lastAuthorityMismatchOwner = 0;
    if (lastAuthorityMismatchOwner != runtime.OwnerInstanceIdentity().value)
    {
      lastAuthorityMismatchOwner = runtime.OwnerInstanceIdentity().value;
      const auto captured = descriptionOwner->GetSnapshot();
      const auto& key = captured.identity;
      const auto& pub = authority.publication;
      CLog::Log(LOGINFO,
                "R3FM-ATTACH-AUTH owner={} runtime={} staleState={} pqSupported={} "
                "ownerMatch={} globalMatch={} bindingMatch={} capabilityMatch={} "
                "runtimeOwnerMatch={} runtimeGenerationMatch={} policyMatch={} "
                "surfaceMatch={} drawableMatch={} "
                "ownerCaptured={} ownerCurrent={} globalCaptured={} globalCurrent={} "
                "bindingCaptured={} bindingCurrent={} capabilityCaptured={} capabilityCurrent={} "
                "policyAuthorityCaptured={} policyGenerationCaptured={} "
                "policyAuthorityCurrent={} policyGenerationCurrent={} "
                "surfaceCaptured={} surfaceCurrent={} drawableCaptured={} drawableCurrent={} "
                "publicationStatus={} capabilityStatus={} lastUpdateStatus={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                static_cast<int>(captured.state), pub.SupportsPqImageDescription(),
                authority.colorManagerOwnerIdentity == key.colorManagerOwnerIdentity,
                pub.activeGlobalName == key.capabilityGlobalName,
                pub.activeBindingGeneration == key.capabilityBindingGeneration,
                pub.snapshot.generation == key.capabilityGeneration,
                key.runtimeCandidate == runtime.OwnerInstanceIdentity(),
                key.runtimeGeneration == runtime.Generation(),
                key.outputPolicy == currentIdentity->description.outputPolicy,
                key.surface == currentIdentity->target.surface,
                key.drawable == currentIdentity->target.drawable,
                key.colorManagerOwnerIdentity, authority.colorManagerOwnerIdentity,
                key.capabilityGlobalName, pub.activeGlobalName,
                key.capabilityBindingGeneration, pub.activeBindingGeneration,
                key.capabilityGeneration, pub.snapshot.generation,
                key.outputPolicy.authorityIdentity, key.outputPolicy.generation,
                currentIdentity->description.outputPolicy.authorityIdentity,
                currentIdentity->description.outputPolicy.generation,
                key.surface.generation, currentIdentity->target.surface.generation,
                key.drawable.value, currentIdentity->target.drawable.value,
                static_cast<int>(pub.publicationStatus),
                static_cast<int>(pub.snapshot.status),
                static_cast<int>(pub.lastUpdateStatus));
    }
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
      // VIDEO_GUI first-present outputs passed the exact CURRENT/ticket check above. Preserve
      // the independent GUI_ONLY first-presentation lane and ordinary retained-source policy.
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

  const auto* const published = output ? &output->Publication().Current() : nullptr;
  const auto publishedSource =
      published && *published ? (*published)->videoSourceIdentity : std::nullopt;
  std::optional<::VideoPictureIdentity> currentFrame;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> currentTicket;
  if (m_renderManager)
  {
    const auto current = m_renderManager->GetVideoPresentationInfo();
    if (current.valid && current.current)
    {
      currentFrame = current.identity;
      currentTicket = current.workTicket;
    }
  }
  const auto recordReadiness = [&](uint16_t readinessReason) {
    const auto outputSource = readyOutput && readyOutput->videoSourceIdentity
                                  ? readyOutput->videoSourceIdentity
                                  : publishedSource;
    const auto outputTicket = readyOutput && readyOutput->workTicket
                                  ? std::optional{readyOutput->workTicket->identity}
                                  : (published && *published && (*published)->workTicket
                                         ? std::optional{(*published)->workTicket->identity}
                                         : std::nullopt);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE, readinessReason,
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::PQ_PRESENT_READINESS),
        {outputSource ? outputSource->epoch : 0,
         outputSource ? outputSource->sequence : 0,
         outputSource ? outputSource->timelineGeneration : 0,
         outputTicket ? outputTicket->authorityGeneration : 0,
         outputTicket ? outputTicket->value : 0,
         currentFrame ? currentFrame->epoch : 0,
         currentFrame ? currentFrame->sequence : 0,
         currentFrame ? currentFrame->timelineGeneration : 0,
         currentTicket ? currentTicket->identity.authorityGeneration : 0,
         currentTicket ? currentTicket->identity.value : 0,
         runtime.OwnerInstanceIdentity().value, runtime.Generation()});
  };
  if (!hasTransition && m_pqSurfaceActivation.HasFirstPresentation(*currentIdentity))
  {
    if (destinationReady)
    {
      if (KODI::UTILS::FlightRecorderIsEnabled())
        recordReadiness(1);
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
    const uint16_t readinessReason =
        reason == std::string_view{"OUTPUT_GRAPH_MISSING"} ? 2 :
        reason == std::string_view{"PRESENTATION_GRAPH_MISSING"} ? 3 :
        reason == std::string_view{"PRESENTATION_GRAPH_NOT_READY"} ? 4 :
        reason == std::string_view{"COMPLETED_OUTPUT_NOT_READY"} ? 5 :
        reason == std::string_view{"EXPECTED_VIDEO_OUTPUT_NOT_CURRENT"} ? 6 :
        reason == std::string_view{"CANDIDATE_OWNER_MISMATCH"} ? 7 :
        reason == std::string_view{"RUNTIME_GENERATION_MISMATCH"} ? 8 :
        reason == std::string_view{"EXECUTION_CONTEXT_MISMATCH"} ? 9 :
        reason == std::string_view{"TARGET_GENERATION_MISMATCH"} ? 10 :
        reason == std::string_view{"PRESENTATION_TARGET_INVALID"} ? 11 :
        reason == std::string_view{"UNKNOWN"} ? 12 : 1;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      recordReadiness(readinessReason);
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
                                                                  bool waitForFrameCallback,
                                                                  uint64_t diagnosticOpportunityIdentity,
                                                                  bool reserveFeedbackOnly)
{
  uint64_t pacingCall{};
  std::array<uint64_t, 12> pacingFacts{};
  if (KODI::UTILS::FlightRecorderIsEnabled() && waitForFrameCallback)
  {
    pacingCall = ++m_framePacingTraceIdentity;
    const auto current = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                        : KODI::VIDEO::VideoPresentationInfo{};
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    const auto* const execution = m_runtimeController
                                      ? m_runtimeController->CurrentExecutionRuntime()
                                      : nullptr;
    const auto surface = GetPresentationSurfaceIdentity();
    const uint64_t targetPair =
        (targets.active ? targets.active->generation.value & 0xffffffffULL : 0) |
        ((targets.preparing ? targets.preparing->generation.value & 0xffffffffULL : 0) << 32U);
    pacingFacts = {
        pacingCall,
        current.valid ? current.identity.epoch : 0,
        current.valid ? current.identity.sequence : 0,
        current.valid ? current.identity.timelineGeneration : 0,
        current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
        current.workTicket ? current.workTicket->identity.value : 0,
        execution ? execution->OwnerInstanceIdentity().value : 0,
        execution ? execution->Generation() : 0,
        targetPair,
        FrameCallbackTraceGeneration(),
        surface ? surface->generation : 0,
        static_cast<uint64_t>(HasFrameCallbackTraceRequest()) |
            (static_cast<uint64_t>(requestFeedback) << 1U) |
            (static_cast<uint64_t>(m_runtimeController &&
                                   m_runtimeController->PendingFirstPresentationAuthority()) <<
             2U) |
            (static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 3U) |
            (static_cast<uint64_t>(GetPresentationGeometry().has_value()) << 4U) |
            (static_cast<uint64_t>(execution && execution->WaylandTarget() &&
                                   execution->WaylandTarget()->Target().IsReady()) << 5U) |
            (static_cast<uint64_t>(m_pqSurfaceActivation.Phase()) << 8U) |
            (static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()))
             << 32U)};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::ADMIT,
        static_cast<uint16_t>(waitForFrameCallback) | (static_cast<uint16_t>(requestFeedback) << 1U),
        121, pacingFacts);
  }
  if (m_prepareFramePresentationForTesting)
  {
    const auto feedback = m_prepareFramePresentationForTesting(requestFeedback, waitForFrameCallback);
    if (diagnosticOpportunityIdentity != 0 && KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto surface = GetPresentationSurfaceIdentity();
      const auto* const execution = m_runtimeController
                                        ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(feedback != 0),
          static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                    PRESENT_RENDER_FRAME_CALLBACK_LINK),
          {diagnosticOpportunityIdentity, pacingCall, static_cast<uint64_t>(requestFeedback),
           static_cast<uint64_t>(waitForFrameCallback), feedback,
           FrameCallbackTraceGeneration(), static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
           surface ? surface->generation : 0,
           execution ? execution->OwnerInstanceIdentity().value : 0,
           execution ? execution->Generation() : 0,
           0, 0});
    }
    if (pacingCall != 0)
    {
      const auto surface = GetPresentationSurfaceIdentity();
      const std::array<uint64_t, 12> resultFacts{
          pacingCall, feedback, FrameCallbackTraceGeneration(),
          surface ? surface->generation : 0, pacingFacts[1], pacingFacts[2], pacingFacts[3],
          pacingFacts[6], pacingFacts[7], pacingFacts[8], pacingFacts[9], pacingFacts[11]};
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                     KODI::UTILS::FlightEvent::COMPLETE, 1, 121, resultFacts);
    }
    return feedback;
  }
  const auto feedback = requestFeedback && reserveFeedbackOnly
                            ? ReserveFramePresentationFeedbackIdentity()
                            : PrepareFramePresentation(requestFeedback, waitForFrameCallback);
  if (diagnosticOpportunityIdentity != 0 && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto surface = GetPresentationSurfaceIdentity();
    const auto* const execution = m_runtimeController
                                      ? m_runtimeController->CurrentExecutionRuntime() : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(feedback != 0),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  PRESENT_RENDER_FRAME_CALLBACK_LINK),
        {diagnosticOpportunityIdentity, pacingCall, static_cast<uint64_t>(requestFeedback),
         static_cast<uint64_t>(waitForFrameCallback), feedback,
         FrameCallbackTraceGeneration(), static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
         surface ? surface->generation : 0,
         execution ? execution->OwnerInstanceIdentity().value : 0,
         execution ? execution->Generation() : 0,
         0, 0});
  }
  if (pacingCall != 0)
  {
    const auto surface = GetPresentationSurfaceIdentity();
    const std::array<uint64_t, 12> resultFacts{
        pacingCall, feedback, FrameCallbackTraceGeneration(), surface ? surface->generation : 0,
        pacingFacts[1], pacingFacts[2], pacingFacts[3], pacingFacts[6], pacingFacts[7],
        pacingFacts[8], pacingFacts[9], pacingFacts[11]};
    KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                   KODI::UTILS::FlightEvent::COMPLETE, 0, 121, resultFacts);
  }
  return feedback;
}

bool CWinSystemWaylandVulkan::AssociateRuntimePresentationFeedback(
    uint64_t feedbackId, uint64_t authorityIdentity, uint64_t diagnosticOpportunityIdentity)
{
  if (m_associatePresentationFeedbackForTesting)
    return m_associatePresentationFeedbackForTesting(feedbackId, authorityIdentity);
  return AssociateNativePresentationFeedback(
      feedbackId, authorityIdentity, diagnosticOpportunityIdentity);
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
  const bool targetMatches = matchesTarget(target.active) || matchesTarget(target.preparing);
  uint64_t observedOwner{};
  uint64_t observedGeneration{};
  uint16_t failedStage = !target.active && !target.preparing ? 1 : !targetMatches ? 2 : 0;
  bool result{};
  if (failedStage == 0)
  {
    auto* const execution = system->m_runtimeController->CurrentExecutionRuntime();
    observedOwner = execution ? execution->OwnerInstanceIdentity().value : 0;
    observedGeneration = execution ? execution->Generation() : 0;
    if (!execution)
      failedStage = 3;
    else if (observedOwner != permit.runtimeOwnerIdentity ||
             observedGeneration != permit.runtimeGeneration)
      failedStage = 4;
    else
    {
      result = system->m_renderManager->BeginVideoPresentationIssue(permit);
      if (!result)
        failedStage = 5;
    }
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    auto* const execution = system->m_runtimeController->CurrentExecutionRuntime();
    const auto current = system->m_renderManager->GetVideoPresentationInfo();
    const auto* const pq = execution ? execution->PqPresentationGraph() : nullptr;
    const auto* const output = pq ? pq->ReadyOutput() : nullptr;
    const auto* const fpa = system->m_claimedFirstPresentationAuthority
                                ? &*system->m_claimedFirstPresentationAuthority
                                : nullptr;
    const auto recipeCorrelation = system->m_runtimeRecipe.outputTransitionCorrelation;
    const bool recipeMatchesActivation = fpa && recipeCorrelation &&
        *recipeCorrelation == fpa->reservation.correlation;
    const bool pendingFpaCurrent = fpa &&
        system->m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*fpa);
    const auto targetMatches = [&permit](
                                   const std::optional<KODI::VIDEO::PresentationTargetInstance>& pta)
    {
      return pta && pta->identity == permit.presentationTargetIdentity &&
             pta->generation.value == permit.presentationTargetGeneration;
    };
    const bool executionMatches = execution &&
        execution->OwnerInstanceIdentity().value == permit.runtimeOwnerIdentity &&
        execution->Generation() == permit.runtimeGeneration;
    const uint64_t decisionIdentity = system->m_wsiEligibilityTraceIdentity;
    // This callback is invoked by the exact PQ graph invocation only after its own presentation
    // validation has admitted the request. Record that control-flow fact; do not infer it from a
    // non-null output or call CanPresent a second time for telemetry.
    constexpr bool canPresentGateAlreadyPassed = true;
    const uint64_t outputFlags =
        static_cast<uint64_t>(output != nullptr) |
        (static_cast<uint64_t>(output && output->IsValid()) << 1U) |
        (static_cast<uint64_t>(canPresentGateAlreadyPassed) << 2U) |
        (static_cast<uint64_t>(system->m_runtimeRecipeUpdatePending) << 3U) |
        (static_cast<uint64_t>(recipeMatchesActivation) << 4U) |
        (static_cast<uint64_t>(system->HasFrameCallbackTraceRequest()) << 5U) |
        (static_cast<uint64_t>(targetMatches(target.active)) << 6U) |
        (static_cast<uint64_t>(targetMatches(target.preparing)) << 7U) |
        (static_cast<uint64_t>(executionMatches) << 8U) |
        (static_cast<uint64_t>(pendingFpaCurrent) << 9U);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        result ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        failedStage, 290,
        {decisionIdentity, fpa ? fpa->feedbackProvenanceIdentity : 0,
         permit.runtimeOwnerIdentity, permit.runtimeGeneration,
         permit.presentationTargetGeneration, output ? output->publicationGeneration : 0,
         output ? output->lease.Handle().poolGeneration : 0,
         output ? output->lease.Handle().slot : 0,
         output ? output->lease.Handle().slotGeneration : 0,
         output ? output->lease.Handle().targetGeneration : 0,
         permit.identity.value, permit.feedbackId});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        result ? KODI::UTILS::FlightEvent::STATE : KODI::UTILS::FlightEvent::REJECT,
        failedStage, 291,
        {decisionIdentity, output && output->videoSourceIdentity
                               ? output->videoSourceIdentity->epoch : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
         output && output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration : 0,
         output && output->workTicket ? output->workTicket->identity.authorityGeneration : 0,
         output && output->workTicket ? output->workTicket->identity.value : 0,
         current.IsCurrent() ? current.identity.epoch : 0,
         current.IsCurrent() ? current.identity.sequence : 0,
         current.IsCurrent() ? current.identity.timelineGeneration : 0,
         current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
         current.workTicket ? current.workTicket->identity.value : 0,
         outputFlags});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        result ? 1 : 0, 295,
        {decisionIdentity, fpa ? fpa->feedbackProvenanceIdentity : 0,
         permit.identity.value, permit.feedbackId,
         system->FrameCallbackTraceGeneration(),
         recipeCorrelation ? recipeCorrelation->coordinatorLifetimeIdentity.value : 0,
         recipeCorrelation ? recipeCorrelation->transitionGeneration : 0,
         system->m_wsiEligibilityPqReadiness,
         static_cast<uint64_t>(system->m_pqSurfaceActivation.Phase()),
         static_cast<uint64_t>(pendingFpaCurrent),
         static_cast<uint64_t>(canPresentGateAlreadyPassed),
         static_cast<uint64_t>(system->m_runtimeController->StagedExecutionRuntime() != nullptr) |
             (static_cast<uint64_t>(system->m_runtimeRecipeUpdatePending) << 1U) |
             (static_cast<uint64_t>(recipeMatchesActivation) << 2U) |
             (uint64_t{1} << 3U) |
             (static_cast<uint64_t>(system->m_runtimeController->ActivationPhase()
                                       .has_value()
                                       ? static_cast<uint8_t>(
                                             *system->m_runtimeController->ActivationPhase()) + 1
                                       : 0)
              << 16U)}); // surface commit is delegated to this WSI call.
    const auto recipeEnvironment = system->m_runtimeRecipe.outputEnvironment.Identity();
    const auto recipeRequestGeneration = system->m_runtimeRecipe.runtimeOutputRequest
                                             ? system->m_runtimeRecipe.runtimeOutputRequest
                                                   ->generation
                                             : 0;
    const auto activationCorrelation = fpa ? fpa->reservation.correlation
                                           : KODI::VIDEO::OutputTransitionCorrelation{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        recipeMatchesActivation ? 1 : (recipeCorrelation ? 2 : 0), 296,
        {decisionIdentity,
         static_cast<uint64_t>(system->m_runtimeRecipeUpdatePending),
         recipeRequestGeneration, system->m_runtimeRecipe.outputPolicy.authorityIdentity,
         system->m_runtimeRecipe.outputPolicy.generation,
         recipeEnvironment.displayGeneration, recipeEnvironment.settingsGeneration,
         recipeCorrelation ? recipeCorrelation->coordinatorLifetimeIdentity.value : 0,
         recipeCorrelation ? recipeCorrelation->transitionGeneration : 0,
         activationCorrelation.coordinatorLifetimeIdentity.value,
         activationCorrelation.transitionGeneration,
         // This recipe owner has no separate refresh-request identity. Its exact identity is
         // the current request/correlation/policy/environment tuple above.
         1});
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        result ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        failedStage ? failedStage : (result ? 0 : 5), 288,
        {permit.identity.value,
         static_cast<uint64_t>(failedStage ? failedStage : (result ? 0 : 5)), result,
         permit.runtimeOwnerIdentity, observedOwner, permit.runtimeGeneration,
         observedGeneration, permit.presentationTargetGeneration,
         target.active ? target.active->generation.value : 0,
         target.preparing ? target.preparing->generation.value : 0,
         permit.source.sequence, permit.workTicket.identity.value});
  return result;
}

bool CWinSystemWaylandVulkan::ValidateVideoPresentationIssue(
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
  const bool targetMatches = matchesTarget(target.active) || matchesTarget(target.preparing);
  uint64_t observedOwner{};
  uint64_t observedGeneration{};
  uint16_t failedStage = targetMatches ? 0 : 2;
  if (failedStage == 0)
  {
    auto* const execution = system->m_runtimeController->CurrentExecutionRuntime();
    observedOwner = execution ? execution->OwnerInstanceIdentity().value : 0;
    observedGeneration = execution ? execution->Generation() : 0;
    if (!execution)
      failedStage = 3;
    else if (observedOwner != permit.runtimeOwnerIdentity ||
             observedGeneration != permit.runtimeGeneration)
      failedStage = 4;
  }
  if (failedStage == 0 && system->m_renderManager->GetVideoPresentationPermitState(permit) !=
                              KODI::VIDEO::VideoPresentationPermitState::RESERVED)
    failedStage = 5;
  if (failedStage == 0 &&
      !system->m_renderManager->ValidateVideoPresentationWorkTicket(permit.workTicket))
    failedStage = 6;
  if (failedStage == 0 &&
      system->m_renderManager
              ->GetVideoPresentationOutputDisposition(permit.workTicket, permit.output)
              .state != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE)
    failedStage = 7;
  const bool result = failedStage == 0;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        result ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        failedStage, 289,
        {permit.identity.value, failedStage, result, permit.runtimeOwnerIdentity, observedOwner,
         permit.runtimeGeneration, observedGeneration, permit.presentationTargetGeneration,
         target.active ? target.active->generation.value : 0,
         target.preparing ? target.preparing->generation.value : 0,
         permit.source.sequence, permit.workTicket.identity.value});
  return result;
}

void CWinSystemWaylandVulkan::CancelVideoPresentationIssue(
    void* context, const KODI::VIDEO::VideoPresentationPermit& permit) noexcept
{
  auto* const system = static_cast<CWinSystemWaylandVulkan*>(context);
  if (!system || !system->CheckRuntimeOwnerThread() || !system->m_renderManager ||
      !permit.IsValid())
    return;
  if (system->m_renderManager->GetVideoPresentationPermitState(permit) ==
      KODI::VIDEO::VideoPresentationPermitState::RESERVED)
    static_cast<void>(system->m_renderManager->CancelVideoPresentationPermit(permit));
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

bool CWinSystemWaylandVulkan::TryBeginRetainedGuiComposite()
{
  return TryBeginRetainedGuiCompositeForMode(true);
}

bool CWinSystemWaylandVulkan::TryBeginRetainedGuiOnlyComposite()
{
  return TryBeginRetainedGuiCompositeForMode(false);
}

bool CWinSystemWaylandVulkan::TryBeginRetainedGuiCompositeForMode(
    bool videoExpected)
{
  if (!CheckRuntimeOwnerThread() || !m_runtimeController ||
      m_guiCompositeAdmitted ||
      IsVideoOutputPresentationBlocked() ||
      m_runtimeController->CurrentState() !=
          VulkanRuntimeGenerationState::State::ACTIVE ||
      !m_runtimeController->IsActive() ||
      m_runtimeController->ActivationPhase() ||
      m_runtimeController->IsFirstPresentationPending() ||
      m_runtimeController->StagedExecutionRuntime() ||
      m_pqSurfaceActivation.HasTransition() ||
      m_runtimeController->PendingFirstPresentationAuthority() ||
      !m_runtimeController->FirstPresentationPromotionConsumed() ||
      m_runtimeController->LatestRequestedGeneration() !=
          m_runtimeController->AdmittedGeneration())
    return false;

  auto* runtime = m_runtimeController->CurrentExecutionRuntime();
  if (!runtime || runtime != CRenderSystemVulkan::RuntimeBundle())
    return false;

  const auto targets = GetPresentationTargetAuthority().Snapshot();
  if (!targets.active || targets.preparing || targets.retiring ||
      targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
      targets.active->identity != runtime->OutputPresentationTargetIdentity() ||
      targets.active->generation.value !=
          runtime->OutputPresentationTargetGeneration())
    return false;

  if (m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          targets.active->generation, targets.active->identity) != runtime)
    return false;

  const auto surface = GetPresentationSurfaceIdentity();
  if (!surface || *surface != targets.active->identity.surface)
    return false;

  const auto geometry = GetPresentationGeometry();
  if (!geometry || !geometry->drawableGeneration ||
      *geometry->drawableGeneration != targets.active->identity.drawable)
    return false;

  const bool reusable = videoExpected
                            ? CRenderSystemVulkan::CanReuseCurrentGuiPublication()
                            : CRenderSystemVulkan::CanReuseCurrentGuiOnlyPublication();
  if (!reusable)
    return false;

  // Native Vulkan composition consumes the existing GUI publication.
  // No GUI producer transaction or additional read lease is opened here.
  return BeginGuiComposite(false) == GuiCompositeRenderDisposition::DIRECT;
}

GuiCompositeRenderDisposition CWinSystemWaylandVulkan::BeginGuiComposite(bool guiWillRender)
{
  m_guiCompositeAdmitted = false;
  m_guiRenderExecuted = false;
  if (!guiWillRender)
    return GuiCompositeRenderDisposition::DIRECT;
  if (const auto* runtime = CRenderSystemVulkan::RuntimeBundle();
      runtime && runtime->IsVideoOnlyDiagnosticActive())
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
  // A clear is executable GUI work even when the window manager emitted no draw items.
  const auto status = (m_guiRenderExecuted || CRenderSystemVulkan::HasRecordedGuiClear())
                          ? CRenderSystemVulkan::EndGuiFrame()
                          : CRenderSystemVulkan::CancelGuiFrame();
  if (status != KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::SUCCESS &&
      status != KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::NO_WORK &&
      status != KODI::RENDERING::VULKAN::VulkanGuiFrameStatus::DEPENDENCY_REVOKED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR, "WAYLAND-VULKAN GUI frame finalization failed: status={}",
              static_cast<int>(status));
  }
  m_guiCompositeAdmitted = false;
  m_guiRenderExecuted = false;
}

bool CWinSystemWaylandVulkan::ShouldIssueVulkanSdrUnset(PqFrameReadiness readiness) noexcept
{
  return readiness == PqFrameReadiness::NOT_PQ;
}

bool CWinSystemWaylandVulkan::ShouldDeferSdrNonSubmissionCommit(
    bool reservationOpen,
    KODI::WINDOWING::PresentationSurfaceIdentity commitSurface,
    const std::optional<VulkanSdrDescriptionSettlementIdentity>& settlement) noexcept
{
  return reservationOpen && commitSurface.IsValid() && settlement && settlement->IsValid() &&
         settlement->surface == commitSurface;
}

void CWinSystemWaylandVulkan::PresentRender(bool rendered, bool videoLayer)
{
  // Every exit that does not reach the steady-state report below leaves the pass non-idle.
  m_idlePresentRender = IdlePresentWait::NONE;
  const bool genericSdrDiagnostics = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t presentOpportunityIdentity = genericSdrDiagnostics
      ? ++m_genericSdrPresentOpportunityIdentity : 0;
  KODI::UTILS::FlightDiagnosticOpportunityScope opportunityScope(presentOpportunityIdentity);
  const uint64_t presentOpportunityStartNs = genericSdrDiagnostics
      ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  uint64_t progressionCallsThisOpportunity{};
  if (genericSdrDiagnostics)
  {
    const auto opportunityTargets = GetPresentationTargetAuthority().Snapshot();
    const auto* const opportunityExecution = m_runtimeController
                                                 ? m_runtimeController->CurrentExecutionRuntime()
                                                 : nullptr;
    const auto surface = GetPresentationSurfaceIdentity();
    const auto callbackGeneration = FrameCallbackTraceGeneration();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        1, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                     PRESENT_RENDER_OWNER_ENTRY),
        {presentOpportunityIdentity, presentOpportunityStartNs,
         KODI::UTILS::CurrentFlightApplicationIteration(), static_cast<uint64_t>(rendered),
         static_cast<uint64_t>(videoLayer), callbackGeneration,
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
         m_runtimeController ? static_cast<uint64_t>(m_runtimeController->CurrentState()) + 1 : 0,
         opportunityExecution ? opportunityExecution->OwnerInstanceIdentity().value : 0,
         opportunityExecution ? opportunityExecution->Generation() : 0,
         opportunityTargets.active ? opportunityTargets.active->generation.value : 0,
         opportunityTargets.preparing ? opportunityTargets.preparing->generation.value : 0});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        1, 327,
        {presentOpportunityIdentity, surface ? surface->generation : 0,
         opportunityTargets.active ? opportunityTargets.active->identity.drawable.value : 0,
         opportunityExecution && opportunityExecution->WaylandTarget() &&
                 opportunityExecution->WaylandTarget()->Target().IsReady()
             ? opportunityExecution->WaylandTarget()->Target().Identity().swapchainGeneration
             : 0,
         static_cast<uint64_t>(m_runtimeController && m_runtimeController->ActivationPhase()),
         static_cast<uint64_t>(m_runtimeController && m_runtimeController->StagedExecutionRuntime()),
         static_cast<uint64_t>(m_pqSurfaceActivation.HasTransition()),
         static_cast<uint64_t>(m_runtimeController &&
                              m_runtimeController->PendingFirstPresentationAuthority()),
         static_cast<uint64_t>(m_runtimeController &&
                              m_runtimeController->FirstPresentationPromotionConsumed()),
         static_cast<uint64_t>(opportunityTargets.active.has_value()),
         static_cast<uint64_t>(opportunityTargets.preparing.has_value()),
         OutstandingNativePresentationFeedbackCount()});
  }
  KODI::UTILS::FlightDiagnosticSpan presentRenderSpan(
      KODI::UTILS::FlightGuiPathReason::PRESENT_RENDER,
      {rendered, videoLayer, static_cast<uint64_t>(m_pqSurfaceActivation.Phase()),
       FrameCallbackTraceGeneration(), presentOpportunityIdentity, 0, 0, 0, 0});
  if (!CheckRuntimeOwnerThread())
  {
    if (genericSdrDiagnostics)
    {
      const auto targets = GetPresentationTargetAuthority().Snapshot();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          255, 297,
          {presentOpportunityIdentity, presentOpportunityStartNs,
           KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0,
           targets.active ? targets.active->identity.surface.generation : 0,
           targets.active ? targets.active->identity.drawable.value : 0,
           targets.active ? targets.active->generation.value : 0, 0,
           FrameCallbackTraceGeneration(), OutstandingNativePresentationFeedbackCount(),
           0});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          7, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                       PRESENT_RENDER_OWNER_STOP),
          {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(), 0, 0,
           0, 0, 0, 0, 0, 0, 0, 0});
    }
    return;
  }

  // Production consumes the exact readiness observation taken before CApplication entered this
  // render pass. Direct joined presenter tests may install the test seam without the application
  // loop; they retain the same nonblocking gate but do not create production authority.
  uint64_t completedFrameCallbackGeneration{};
  bool frameCallbackReady{};
  if (!ConsumeRenderFrameCallbackPermission(frameCallbackReady,
                                            completedFrameCallbackGeneration) &&
      m_prepareFrameCallbackForTesting)
    frameCallbackReady =
        m_prepareFrameCallbackForTesting(completedFrameCallbackGeneration);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto callbackSurface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        frameCallbackReady ? KODI::UTILS::FlightEvent::COMPLETE
                           : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(frameCallbackReady),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  FRAME_CALLBACK_PRESENTATION_GATE),
        {presentOpportunityIdentity, completedFrameCallbackGeneration,
         KODI::UTILS::CurrentFlightApplicationIteration(),
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
         static_cast<uint64_t>(frameCallbackReady),
         callbackSurface ? callbackSurface->generation : 0, 0, 0, 0, 0, 0});
  }

  // Preserve diagnostic lineage before the presentation executor transfers its
  // single-consumer output. This snapshot has no authority over any decision.
  struct SelectedPqOutputLineage
  {
    bool available{};
    std::array<uint64_t, 12> facts{};
    uint64_t ticketIdentity{};
  } selectedPqOutput;

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_RENDER rendered={} videoLayer={}",
            rendered, videoLayer);
  VulkanRuntimeBundle* runtime = nullptr;
  PqFrameReadiness pqReadiness = PqFrameReadiness::NOT_PQ;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  std::optional<KODI::VIDEO::PresentationTargetInstance> presentationTarget;
  bool firstCandidatePresentation{};
  bool firstPresentationAlreadySubmitted{};
  bool reconciledCurrentT{};
  bool exactCurrentTPublished{};
  bool producerReconciliationAttempted{};
  uint64_t videoGuiCoordinatorStateAtOwnerEntry{std::numeric_limits<uint64_t>::max()};
  bool sdrPresentationAttemptedDuringProgression{};
  bool deferGuiOnlyReadyOutputCallbackPacing{};
  KODI::VIDEO::VideoPresentationInfo guiOnlyCallbackPacingVideo;
  const auto steadyStateVideoRuntimeForMode = [this](bool requireVideoOnly) -> VulkanRuntimeBundle* {
    if (!m_runtimeController ||
        m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !m_runtimeController->IsActive() || m_runtimeController->ActivationPhase() ||
        m_runtimeController->StagedExecutionRuntime() ||
        m_pqSurfaceActivation.HasTransition() ||
        m_runtimeController->PendingFirstPresentationAuthority() ||
        !m_runtimeController->FirstPresentationPromotionConsumed())
      return nullptr;

    const auto targets = GetPresentationTargetAuthority().Snapshot();
    if (!targets.active || targets.preparing ||
        targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
      return nullptr;

    auto* const activeRuntime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        targets.active->generation, targets.active->identity);
    if (!activeRuntime || activeRuntime != m_runtimeController->CurrentExecutionRuntime() ||
        !activeRuntime->IsActive() ||
        activeRuntime->IsVideoOnlyDiagnosticActive() != requireVideoOnly ||
        !activeRuntime->IsVideoFrameExpected() ||
        activeRuntime->OutputPresentationTargetGeneration() != targets.active->generation.value ||
        activeRuntime->OutputPresentationTargetIdentity() != targets.active->identity)
      return nullptr;
    return activeRuntime;
  };
  const auto steadyStateVideoRuntime = [&]() -> VulkanRuntimeBundle* {
    return steadyStateVideoRuntimeForMode(true);
  };
  const auto steadyStateNormalVideoGuiRuntime = [&]() -> VulkanRuntimeBundle* {
    if (GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL)
      return nullptr;
    auto* const activeRuntime = steadyStateVideoRuntimeForMode(false);
    if (!activeRuntime || activeRuntime->PqOutputContract() ||
        !activeRuntime->OutputGraph() || !activeRuntime->VideoGraph() ||
        !activeRuntime->CompositionGraph() || !activeRuntime->GuiGraph() ||
        !activeRuntime->FrameCoordinator())
      return nullptr;
    return activeRuntime;
  };
  const auto steadyStateGuiOnlyPqRuntime = [this]() -> VulkanRuntimeBundle* {
    if (!m_runtimeController ||
        m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !m_runtimeController->IsActive() || m_runtimeController->ActivationPhase() ||
        m_runtimeController->StagedExecutionRuntime() ||
        m_pqSurfaceActivation.HasTransition() ||
        m_runtimeController->PendingFirstPresentationAuthority() ||
        !m_runtimeController->FirstPresentationPromotionConsumed())
      return nullptr;
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    if (!targets.active || targets.preparing ||
        targets.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
      return nullptr;
    auto* const activeRuntime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        targets.active->generation, targets.active->identity);
    if (!activeRuntime || activeRuntime != m_runtimeController->CurrentExecutionRuntime() ||
        !activeRuntime->IsActive() || activeRuntime->IsVideoFrameExpected() ||
        activeRuntime->OutputPresentationTargetGeneration() != targets.active->generation.value ||
        activeRuntime->OutputPresentationTargetIdentity() != targets.active->identity ||
        !activeRuntime->PqOutputGraph() || !activeRuntime->PqPresentationGraph() ||
        !activeRuntime->FrameCoordinator() ||
        activeRuntime->FrameCoordinator()->LastAcceptedCompositionMode() !=
            KODI::RENDERING::VULKAN::VulkanCompositionMode::GUI_ONLY)
      return nullptr;
    return activeRuntime;
  };

  // Late-T reconciliation is a steady-state optimization only. During replacement the ordinary
  // controller/player owner path retains responsibility for producer reconciliation and
  // candidate progression; PresentRender must not create an extra predecessor/successor
  // progression opportunity between SDR and HDR authority domains.
  if (genericSdrDiagnostics && m_runtimeController && presentation.active &&
      !presentation.preparing &&
      GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::NORMAL)
  {
    auto* const entryRuntime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        presentation.active->generation, presentation.active->identity);
    if (entryRuntime && entryRuntime == m_runtimeController->CurrentExecutionRuntime() &&
        entryRuntime->IsActive() && entryRuntime->IsVideoFrameExpected() &&
        !entryRuntime->PqOutputContract() && entryRuntime->FrameCoordinator())
      videoGuiCoordinatorStateAtOwnerEntry =
          static_cast<uint64_t>(entryRuntime->FrameCoordinator()->State()) + 1;
  }
  auto* const lateTRuntimeBeforePublish = steadyStateVideoRuntime();
  auto* const normalVideoGuiRuntimeBeforePublish = steadyStateNormalVideoGuiRuntime();
  if (m_runtimeController)
  {
    producerReconciliationAttempted = true;
    if (lateTRuntimeBeforePublish)
      PublishCurrentVideoFrame(&reconciledCurrentT);
    else if (normalVideoGuiRuntimeBeforePublish)
      PublishCurrentVideoFrame(nullptr, true);
    else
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

  // A cached FPA claim is not authority after the controller revokes it. Cancel only the exact
  // runtime/target-bound candidate output; a submitted/uncertain attempt remains owned until its
  // authoritative feedback path resolves it.
  if (m_claimedFirstPresentationAuthority && m_runtimeController &&
      !m_runtimeController->HasFirstPresentationBeenSubmitted() &&
      !m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(
          *m_claimedFirstPresentationAuthority))
  {
    const auto& authority = *m_claimedFirstPresentationAuthority;
    auto* candidate = m_runtimeController->CurrentExecutionRuntime();
    if (!candidate || candidate->OwnerInstanceIdentity() != authority.candidateRuntime.owner ||
        candidate->Generation() != authority.candidateRuntime.runtimeGeneration)
      candidate = m_runtimeController->StagedExecutionRuntime();
    if (candidate && candidate->OwnerInstanceIdentity() == authority.candidateRuntime.owner &&
        candidate->Generation() == authority.candidateRuntime.runtimeGeneration)
    {
      const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
          authority.hostTicket.value, authority.feedbackProvenanceIdentity,
          authority.candidateRuntime, authority.candidateTarget};
      static_cast<void>(candidate->CancelFirstCandidateGuiOnlySdr(binding));
    }
    m_claimedFirstPresentationAuthority.reset();
  }

  // NORMAL SDR GUI_ONLY gets two bounded observation points around the existing callback wait:
  // the early check can catch already-visible completion, while the later check can observe
  // completion during callback pacing. Both use the same exact ACTIVE runtime/target authority.
  // Reconciliation itself is a single nonblocking coordinator call; publication never issues
  // WSI work from this helper.
  const auto reconcileActiveNormalSdrGuiOnly = [this, runtime, firstCandidatePresentation,
                                                 presentOpportunityIdentity]() {
    if (!runtime || firstCandidatePresentation || !m_runtimeController ||
        m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !m_runtimeController->IsActive() || m_runtimeController->ActivationPhase() ||
        m_runtimeController->StagedExecutionRuntime() ||
        m_runtimeController->PendingFirstPresentationAuthority() ||
        !m_runtimeController->FirstPresentationPromotionConsumed() ||
        m_pqSurfaceActivation.HasTransition() ||
        runtime != m_runtimeController->CurrentExecutionRuntime() || !runtime->IsActive() ||
        runtime->IsVideoFrameExpected() ||
        GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
        runtime->PqOutputContract() ||
        runtime->OutputTransform().surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
      return;

    const auto active = GetPresentationTargetAuthority().Snapshot();
    if (!active.active || active.preparing ||
        active.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        runtime->OutputPresentationTargetGeneration() != active.active->generation.value ||
        runtime->OutputPresentationTargetIdentity() != active.active->identity ||
        m_runtimeController->FindCommittedRuntimeForPresentationTarget(
            active.active->generation, active.active->identity) != runtime)
      return;

    static_cast<void>(runtime->ReconcilePendingGuiOnlySdrForPresentRender(
        presentOpportunityIdentity));
  };
  // Pre-callback opportunity: do not remove; it is useful when completion is already visible.
  reconcileActiveNormalSdrGuiOnly();

  // A steady-state GUI_ONLY PQ output may complete during an owner opportunity. Keep the
  // existing pre-callback observation and use the same exact gate after callback pacing on the
  // not-ready path. The runtime progression call is bounded and nonblocking; the existing PQ
  // readiness/feedback/native path below remains the sole presentation authority.
  const auto progressSteadyStateGuiOnlyPq = [this, runtime, firstCandidatePresentation,
                                              presentOpportunityIdentity]() {
    if (!m_runtimeController || !runtime || firstCandidatePresentation ||
        m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !m_runtimeController->IsActive() || m_runtimeController->ActivationPhase() ||
        m_runtimeController->StagedExecutionRuntime() ||
        m_runtimeController->PendingFirstPresentationAuthority() ||
        !m_runtimeController->FirstPresentationPromotionConsumed() ||
        m_pqSurfaceActivation.HasTransition() ||
        runtime != m_runtimeController->CurrentExecutionRuntime() || !runtime->IsActive() ||
        runtime->IsVideoFrameExpected() ||
        !runtime->PqOutputGraph() || !runtime->PqPresentationGraph() ||
        !runtime->FrameCoordinator() ||
        runtime->FrameCoordinator()->LastAcceptedCompositionMode() !=
            KODI::RENDERING::VULKAN::VulkanCompositionMode::GUI_ONLY ||
        runtime->PqOutputGraph()->Publication().HasCurrent() ||
        (runtime->PqOutputGraph()->Executor().State() !=
             KODI::RENDERING::VULKAN::VulkanPqOutputExecutorStatus::PENDING &&
         !runtime->PqOutputGraph()->Executor().HasCompletedResult()) ||
        !runtime->PqOutputGraph()->HasPublicationCapacity() ||
        runtime->PqPresentationGraph()->IsPending() ||
        runtime->PqPresentationGraph()->HasOutstandingOwnership())
      return;

    const auto active = GetPresentationTargetAuthority().Snapshot();
    if (!active.active || active.preparing ||
        active.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        runtime->OutputPresentationTargetGeneration() != active.active->generation.value ||
        runtime->OutputPresentationTargetIdentity() != active.active->identity ||
        m_runtimeController->FindCommittedRuntimeForPresentationTarget(
            active.active->generation, active.active->identity) != runtime)
      return;

    const auto runtimeOwner = runtime->OwnerInstanceIdentity();
    const uint64_t runtimeGeneration = runtime->Generation();
    static_cast<void>(runtime->ProgressNativeFrameWork(
        KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::WAYLAND_PRESENT_GUI_ONLY_PQ,
        presentOpportunityIdentity));
    const auto* const publication = runtime->PqOutputGraph()->Publication().Current()
                                        ? &*runtime->PqOutputGraph()->Publication().Current()
                                        : nullptr;
    if (publication && publication->IsValid() && !publication->videoSourceIdentity &&
        publication->candidate == runtimeOwner &&
        publication->runtimeGeneration == runtimeGeneration &&
        publication->executionContext == runtime->PqOutputGraph()->ExecutionContext())
    {
      const auto currentTargets = GetPresentationTargetAuthority().Snapshot();
      if (currentTargets.active && !currentTargets.preparing &&
          currentTargets.active->generation.value ==
              runtime->OutputPresentationTargetGeneration() &&
          currentTargets.active->identity == runtime->OutputPresentationTargetIdentity() &&
          currentTargets.active->lifecycle ==
              KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
            KODI::UTILS::FlightEvent::STATE, 1,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                      SAME_OWNER_PRESENT_REEVALUATION),
            {presentOpportunityIdentity, runtimeOwner.value, runtimeGeneration,
             publication->view.handle.poolGeneration, publication->view.handle.slot,
             publication->view.handle.slotGeneration,
             publication->view.handle.targetGeneration,
             publication->view.handle.imageGeneration,
             static_cast<uint64_t>(runtime->PqPresentationGraph()->IsPending()),
             static_cast<uint64_t>(runtime->PqPresentationGraph()->HasOutstandingOwnership()),
             currentTargets.active->generation.value,
             currentTargets.active->identity.drawable.value});
    }
  };
  progressSteadyStateGuiOnlyPq();

  if (genericSdrDiagnostics)
  {
    const auto opportunityTargets = GetPresentationTargetAuthority().Snapshot();
    const auto* const opportunityExecution = m_runtimeController
                                                 ? m_runtimeController->CurrentExecutionRuntime()
                                                 : nullptr;
    const auto committed = opportunityTargets.active && m_runtimeController
        ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
              opportunityTargets.active->generation, opportunityTargets.active->identity)
        : nullptr;
    uint64_t selectionFlags{};
    const auto flag = [&selectionFlags](unsigned bit, bool value) {
      if (value)
        selectionFlags |= uint64_t{1} << bit;
    };
    flag(0, m_runtimeController && m_runtimeController->CurrentState() ==
                VulkanRuntimeGenerationState::State::ACTIVE);
    flag(1, m_runtimeController && m_runtimeController->IsActive());
    flag(2, m_runtimeController && m_runtimeController->ActivationPhase().has_value());
    flag(3, m_runtimeController && m_runtimeController->StagedExecutionRuntime());
    flag(4, m_pqSurfaceActivation.HasTransition());
    flag(5, m_runtimeController && m_runtimeController->PendingFirstPresentationAuthority());
    flag(6, m_runtimeController && m_runtimeController->FirstPresentationPromotionConsumed());
    flag(7, opportunityTargets.active.has_value());
    flag(8, opportunityTargets.preparing.has_value());
    flag(9, opportunityTargets.active && opportunityTargets.active->lifecycle ==
                KODI::VIDEO::PresentationTargetLifecycle::ACTIVE);
    flag(10, committed != nullptr);
    flag(11, committed && committed == opportunityExecution);
    flag(12, runtime != nullptr);
    flag(13, runtime && runtime->IsActive());
    flag(14, runtime && runtime->IsVideoOnlyDiagnosticActive());
    flag(15, runtime && runtime->IsVideoFrameExpected());
    flag(16, runtime && presentationTarget &&
                 runtime->OutputPresentationTargetGeneration() == presentationTarget->generation.value);
    flag(17, runtime && presentationTarget &&
                 runtime->OutputPresentationTargetIdentity() == presentationTarget->identity);
    flag(18, firstCandidatePresentation);
    flag(19, presentationTarget.has_value());
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(runtime != nullptr),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  PRESENT_RENDER_RUNTIME_SELECTION),
        {presentOpportunityIdentity, static_cast<uint64_t>(selectionFlags),
         m_runtimeController ? static_cast<uint64_t>(m_runtimeController->CurrentState()) + 1 : 0,
         opportunityExecution ? opportunityExecution->OwnerInstanceIdentity().value : 0,
         opportunityExecution ? opportunityExecution->Generation() : 0,
         committed ? committed->OwnerInstanceIdentity().value : 0,
         committed ? committed->Generation() : 0,
         runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0,
         presentationTarget ? presentationTarget->generation.value : 0,
         presentationTarget ? presentationTarget->identity.drawable.value : 0,
         static_cast<uint64_t>(firstCandidatePresentation)});
  }

  // First-presentation authority seals the candidate/target qualification. Source advancement
  // does not revoke it: the actual output is selected and sealed by the presentation permit.
  // Record missing recovery only when the candidate/target authority itself has been revoked.
  if (KODI::UTILS::FlightRecorderIsEnabled() && m_claimedFirstPresentationAuthority &&
      m_runtimeController)
  {
    const auto& sealed = *m_claimedFirstPresentationAuthority;
    const auto* const candidate = m_runtimeController->CurrentExecutionRuntime();
    const auto* const replacement = candidate && candidate->PqPresentationGraph()
                                        ? candidate->PqPresentationGraph()->ReadyOutput()
                                        : nullptr;
    const auto current = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                         : KODI::VIDEO::VideoPresentationInfo{};
    const bool authorityCurrent =
        m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(sealed);
    const auto sealedVideo = sealed.videoOutputActivationAuthority
                                 ? std::optional{sealed.videoOutputActivationAuthority
                                                     ->candidatePreparation
                                                     .composedVideoSourceIdentity}
                                 : std::nullopt;
    const auto replacementVideo = replacement ? replacement->videoSourceIdentity : std::nullopt;
    const auto replacementTicket = replacement ? replacement->workTicket : std::nullopt;
    const bool sourceAdvanced = sealedVideo && current.IsCurrent() &&
                                current.identity != *sealedVideo;
    const bool outputMismatch = sealedVideo && replacementVideo &&
                                *replacementVideo != *sealedVideo;
    const std::array<uint64_t, 8> recoveryKey{
        sealed.feedbackProvenanceIdentity,
        current.IsCurrent() ? current.identity.epoch : 0,
        current.IsCurrent() ? current.identity.sequence : 0,
        current.IsCurrent() ? current.identity.timelineGeneration : 0,
        current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
        current.workTicket ? current.workTicket->identity.value : 0,
        replacement ? replacement->publicationGeneration : 0,
        static_cast<uint64_t>(authorityCurrent)};
    const bool recoveryStateChanged = recoveryKey != m_lastFirstPresentRecoveryDiagnosticKey;
    if (recoveryStateChanged && !authorityCurrent)
    {
      m_lastFirstPresentRecoveryDiagnosticKey = recoveryKey;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        1, 292,
        {sealed.feedbackProvenanceIdentity, sealed.candidateRuntime.owner.value,
         sealed.candidateRuntime.runtimeGeneration, sealed.candidateTarget.generation.value,
         sealed.candidateTarget.identity.drawable.value,
         sealedVideo ? sealedVideo->epoch : 0,
         sealedVideo ? sealedVideo->sequence : 0,
         sealedVideo ? sealedVideo->timelineGeneration : 0,
         sealed.videoOutputActivationAuthority
             ? sealed.videoOutputActivationAuthority->candidatePreparation.correlation
                   .coordinatorLifetimeIdentity.value
             : sealed.reservation.correlation.coordinatorLifetimeIdentity.value,
         sealed.videoOutputActivationAuthority
             ? sealed.videoOutputActivationAuthority->candidatePreparation.correlation
                   .transitionGeneration
             : sealed.reservation.correlation.transitionGeneration,
         static_cast<uint64_t>(m_runtimeController->ActivationPhase().value_or(
             static_cast<VulkanRuntimeGenerationController::ActivationTransactionPhase>(255))),
         static_cast<uint64_t>(authorityCurrent)});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::DEFER,
        1, 293,
        {sealed.feedbackProvenanceIdentity,
         replacementVideo ? replacementVideo->epoch : 0,
         replacementVideo ? replacementVideo->sequence : 0,
         replacementVideo ? replacementVideo->timelineGeneration : 0,
         replacementTicket ? replacementTicket->identity.authorityGeneration : 0,
         replacementTicket ? replacementTicket->identity.value : 0,
         current.IsCurrent() ? current.identity.epoch : 0,
         current.IsCurrent() ? current.identity.sequence : 0,
         current.IsCurrent() ? current.identity.timelineGeneration : 0,
         current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
         current.workTicket ? current.workTicket->identity.value : 0,
         // Candidate rebindingLegal=0, candidate bindingSealed=1, and
         // result=NO_RECOVERY_EDGE_AVAILABLE for revoked target authority only.
         uint64_t{0} | (uint64_t{1} << 1U) |
             (static_cast<uint64_t>(replacement && (sourceAdvanced || outputMismatch)) << 2U) |
             (uint64_t{1} << 3U) | (static_cast<uint64_t>(!sealedVideo) << 4U)});
    }
  }

  // A completion discovered by PublishCurrentVideoFrame(), or an exact completed
  // CURRENT T already published before this owner opportunity, can make
  // downstream work ready after BeginRender has progressed the ACTIVE runtime.
  // Give only that exact admitted frame one owner progression before output
  // readiness is evaluated. Missing/stale frames and the first-candidate lane
  // do not enter this continuation; it grants neither a native permit nor WSI submission.
  bool lateTContinuationInvoked{};
  std::optional<KODI::VIDEO::VideoPresentationInfo> lateTCurrent;
  std::optional<VideoPictureIdentity> lateTPresentedSource;
  bool lateTCurrentWasCurrent{};
  bool lateTTicketWasPresent{};
  bool lateTTicketWasValid{};
  bool lateTTicketValidationEvaluated{};
  bool lateTPresentedSourceEvaluated{};
  bool lateTPresentedSourceWasPresent{};
  bool lateTPresentedSourceMatched{};
  // Reconciliation is one way a current T becomes owner-visible, but it is not
  // the authority for the continuation: an exact completed publication may
  // already exist while the producer has advanced to a different ticket. In
  // that case leave the newer producer transaction untouched and qualify only
  // the exact RenderManager CURRENT ticket and its own published T.
  if (!reconciledCurrentT && lateTRuntimeBeforePublish &&
      lateTRuntimeBeforePublish == runtime && m_renderManager)
  {
    const auto current = m_renderManager->GetVideoPresentationInfo();
    if (current.IsCurrent() && current.workTicket &&
        m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket))
    {
      auto* const videoGraph = runtime ? runtime->VideoGraph() : nullptr;
      exactCurrentTPublished =
          videoGraph && videoGraph->ObserveExactCurrent(current).has_value();
    }
  }
  // Read-only NORMAL VIDEO_GUI eligibility evidence at the real PresentRender owner boundary.
  // These observations intentionally do not call Start/Poll/Reserve or acquire any resource.
  // The source/ticket and target-capacity facts are split across records but share this exact
  // PresentRender opportunity identity.
  if (genericSdrDiagnostics && runtime && m_renderManager &&
      GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::NORMAL &&
      runtime->IsVideoFrameExpected() && !runtime->PqOutputContract())
  {
    const auto current = m_renderManager->GetVideoPresentationInfo();
    const bool ticketPresent = current.workTicket.has_value();
    const bool ticketValid = current.IsCurrent() && ticketPresent &&
        m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket);
    auto* const videoGraph = runtime->VideoGraph();
    const bool exactT = videoGraph && videoGraph->ObserveExactCurrent(current).has_value();
    const bool exactGeometry = current.geometryPublication &&
        current.geometryPublication->IsStructurallyValid() &&
        current.geometryPublication->frame == current.identity;
    auto* const gui = runtime->GuiGraph();
    const auto* const composition = runtime->CompositionGraph();
    const auto* const output = runtime->OutputGraph();
    const auto* const coordinator = runtime->FrameCoordinator();
    const bool hasCurrentPublication = output && output->Publication().Current().has_value();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  VIDEO_GUI_OWNER_SOURCE_SNAPSHOT),
        {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
         current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
         ticketPresent ? current.workTicket->identity.value : 0,
         static_cast<uint64_t>(current.IsCurrent()), static_cast<uint64_t>(ticketPresent),
         static_cast<uint64_t>(ticketValid), static_cast<uint64_t>(exactT),
         static_cast<uint64_t>(exactGeometry), runtime->OwnerInstanceIdentity().value});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  VIDEO_GUI_OWNER_CAPACITY_SNAPSHOT),
        {presentOpportunityIdentity, runtime->Generation(),
         runtime->OutputPresentationTargetGeneration(),
         videoGuiCoordinatorStateAtOwnerEntry,
         coordinator ? static_cast<uint64_t>(coordinator->State()) + 1 : 0,
         composition ? static_cast<uint64_t>(composition->Executor().State()) + 1 : 0,
         composition ? static_cast<uint64_t>(composition->Targets().HasFreeTarget()) : 0,
         output ? static_cast<uint64_t>(output->Executor().State()) + 1 : 0,
         output ? static_cast<uint64_t>(output->Targets().HasFreeTarget()) : 0,
         output ? static_cast<uint64_t>(output->Executor().HasCompletedResult()) : 0,
         output ? static_cast<uint64_t>(output->Executor().HasOutputLease()) : 0,
         hasCurrentPublication ? output->Publication().ReaderCount() : 0});
    const auto guiContent = gui ? gui->Targets().CurrentContentIdentity() : std::nullopt;
    const auto guiFrameState = gui ? static_cast<uint64_t>(gui->Frame().State()) + 1 : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  VIDEO_GUI_OWNER_GENERATION_SNAPSHOT),
        {presentOpportunityIdentity, runtime->OutputTransformGeneration(),
         runtime->RealizationGeneration(), guiFrameState,
         static_cast<uint64_t>(gui && gui->Targets().HasDefinedContent()),
         static_cast<uint64_t>(guiContent.has_value()),
         guiContent ? guiContent->contentGeneration : 0,
         guiContent ? guiContent->target.poolGeneration : 0,
         guiContent ? guiContent->target.slot : 0,
         guiContent ? guiContent->target.slotGeneration : 0,
         guiContent ? guiContent->target.targetGeneration : 0,
         static_cast<uint64_t>(hasCurrentPublication)});
    const auto activeTargets = GetPresentationTargetAuthority().Snapshot();
    const bool exactCommittedRuntime = m_runtimeController &&
        runtime == m_runtimeController->CurrentExecutionRuntime();
    const bool activeTargetExact = activeTargets.active && !activeTargets.preparing &&
        activeTargets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
        runtime->OutputPresentationTargetGeneration() == activeTargets.active->generation.value &&
        runtime->OutputPresentationTargetIdentity() == activeTargets.active->identity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  VIDEO_GUI_OWNER_AUTHORITY_SNAPSHOT),
        {presentOpportunityIdentity,
         static_cast<uint64_t>(exactCommittedRuntime), static_cast<uint64_t>(runtime->IsActive()),
         static_cast<uint64_t>(runtime->IsVideoFrameExpected()),
         static_cast<uint64_t>(!runtime->PqOutputContract()),
         static_cast<uint64_t>(m_runtimeController && m_runtimeController->IsActive() &&
                               m_runtimeController->CurrentState() ==
                                   VulkanRuntimeGenerationState::State::ACTIVE),
         static_cast<uint64_t>(m_runtimeController && !m_runtimeController->ActivationPhase()),
         static_cast<uint64_t>(m_runtimeController &&
                               !m_runtimeController->StagedExecutionRuntime()),
         static_cast<uint64_t>(m_runtimeController &&
                               !m_runtimeController->PendingFirstPresentationAuthority()),
         static_cast<uint64_t>(m_runtimeController &&
                               m_runtimeController->FirstPresentationPromotionConsumed()),
         static_cast<uint64_t>(activeTargetExact),
         static_cast<uint64_t>(!m_pqSurfaceActivation.HasTransition())});
  }
  const bool currentTReadyForLateContinuation = reconciledCurrentT || exactCurrentTPublished;
  if (currentTReadyForLateContinuation && !firstCandidatePresentation && runtime &&
      steadyStateVideoRuntime() == runtime && presentation.active && presentationTarget &&
      presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      !presentation.preparing && presentationTarget->generation == presentation.active->generation &&
      presentationTarget->identity == presentation.active->identity)
  {
    const auto current = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                         : KODI::VIDEO::VideoPresentationInfo{};
    lateTCurrent = current;
    lateTCurrentWasCurrent = current.IsCurrent();
    lateTTicketWasPresent = current.workTicket.has_value();
    if (lateTCurrentWasCurrent && lateTTicketWasPresent)
    {
      lateTPresentedSourceEvaluated = true;
      lateTPresentedSource = runtime->PresentedVideoSourceIdentity();
      lateTPresentedSourceWasPresent = lateTPresentedSource.has_value();
      lateTPresentedSourceMatched = lateTPresentedSource &&
                                    *lateTPresentedSource == current.identity;
      if (lateTPresentedSourceMatched)
      {
        lateTTicketValidationEvaluated = true;
        lateTTicketWasValid =
            m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket);
      }
    }
    if (lateTCurrentWasCurrent && lateTTicketWasPresent && lateTPresentedSourceMatched &&
        lateTTicketWasValid)
    {
      lateTContinuationInvoked = true;
      KODI::UTILS::FlightDiagnosticSpan progressionSpan(
          KODI::UTILS::FlightGuiPathReason::PROGRESS_NATIVE_FRAME_WORK,
          {current.identity.epoch, current.identity.sequence,
           current.identity.timelineGeneration, current.workTicket->identity.value,
           runtime->OwnerInstanceIdentity().value, runtime->Generation(),
           static_cast<uint64_t>(KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::
                                    WAYLAND_PRESENT_LATE_T),
           presentation.active->generation.value, 1});
      sdrPresentationAttemptedDuringProgression = runtime->ProgressNativeFrameWork(
          KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::WAYLAND_PRESENT_LATE_T,
          presentOpportunityIdentity) || sdrPresentationAttemptedDuringProgression;
      ++progressionCallsThisOpportunity;
      progressionSpan.SetResult(1);
    }
  }

  // NORMAL's successful VIDEO_GUI path is canonically ticketless. When its exact source T is
  // already host-visible at this owner boundary, give that still-current source one existing
  // coordinator progression opportunity. This is deliberately narrower than producer
  // reconciliation: the dedicated origin leaves any newer producer ticket untouched, and it
  // never issues native presentation or bypasses the existing target-qualified presenter.
  auto* const normalLateRuntime = steadyStateNormalVideoGuiRuntime();
  if (normalLateRuntime && normalLateRuntime == runtime && !firstCandidatePresentation &&
      m_renderManager)
  {
    using Result = KODI::UTILS::FlightNormalVideoGuiContinuationResult;
    auto current = m_renderManager->GetVideoPresentationInfo();
    const auto initialCurrent = current;
    const auto activeTargets = GetPresentationTargetAuthority().Snapshot();
    auto* const videoGraph = normalLateRuntime->VideoGraph();
    const auto completedT = videoGraph ? videoGraph->ObserveExactCurrentSource(current)
                                       : std::nullopt;
    const auto presentedSource = normalLateRuntime->PresentedVideoSourceIdentity();
    auto* const gui = normalLateRuntime->GuiGraph();
    auto* const composition = normalLateRuntime->CompositionGraph();
    auto* const output = normalLateRuntime->OutputGraph();
    auto* const coordinator = normalLateRuntime->FrameCoordinator();
    const bool ticketValid = !current.workTicket ||
        m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket);
    const bool geometryValid = current.geometryPublication &&
        current.geometryPublication->IsStructurallyValid() &&
        current.geometryPublication->frame == current.identity;
    const bool activeTargetValid = activeTargets.active && !activeTargets.preparing &&
        activeTargets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
        normalLateRuntime->OutputPresentationTargetGeneration() ==
            activeTargets.active->generation.value &&
        normalLateRuntime->OutputPresentationTargetIdentity() == activeTargets.active->identity &&
        presentationTarget && presentation.active && !presentation.preparing &&
        presentationTarget->generation == activeTargets.active->generation &&
        presentationTarget->identity == activeTargets.active->identity;
    const bool guiAvailable = gui && gui->Targets().HasDefinedContent() &&
        gui->Targets().CurrentContentIdentity().has_value();
    const bool compositionAvailable = composition &&
        composition->Executor().State() ==
            KODI::RENDERING::VULKAN::VulkanCompositionFrameStatus::SUCCESS &&
        composition->Targets().HasFreeTarget();
    const bool outputAvailable = output &&
        output->Executor().State() ==
            KODI::RENDERING::VULKAN::VulkanSdrOutputExecutorStatus::COMPLETE &&
        !output->Executor().HasOutputLease() && output->Targets().HasFreeTarget();

    Result result = Result::ADMITTED;
    uint64_t passed{};
    const auto set = [&passed](unsigned bit, bool value)
    {
      if (value)
        passed |= uint64_t{1} << bit;
    };
    set(0, current.IsCurrent());
    set(1, completedT.has_value());
    set(2, ticketValid);
    set(3, geometryValid);
    set(4, presentedSource && *presentedSource == current.identity);
    set(5, activeTargetValid);
    set(6, coordinator && coordinator->State() ==
                               KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
    set(7, guiAvailable);
    set(8, compositionAvailable);
    set(9, outputAvailable);
    set(10, !firstCandidatePresentation);
    set(11, normalLateRuntime == normalVideoGuiRuntimeBeforePublish);

    if (!current.IsCurrent())
      result = Result::CURRENT_UNAVAILABLE;
    else if (!completedT)
      result = Result::EXACT_T_UNAVAILABLE;
    else if (!ticketValid)
      result = Result::TICKET_REVOKED;
    else if (!geometryValid)
      result = Result::GEOMETRY_INVALID;
    else if (!presentedSource || *presentedSource != current.identity)
      result = Result::PRESENTED_SOURCE_MISMATCH;
    else if (!activeTargetValid || !normalLateRuntime->IsActive() ||
             normalLateRuntime != m_runtimeController->CurrentExecutionRuntime())
      result = Result::STEADY_STATE_RUNTIME_UNAVAILABLE;
    else if (coordinator && coordinator->State() !=
                                 KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
      result = Result::COORDINATOR_NOT_COMPLETE;
    else if (!guiAvailable)
      result = Result::GUI_CONTENT_UNAVAILABLE;
    else if (!compositionAvailable)
      result = Result::COMPOSITION_TARGET_UNAVAILABLE;
    else if (!outputAvailable)
      result = Result::OUTPUT_TARGET_UNAVAILABLE;
    else if (firstCandidatePresentation)
      result = Result::FIRST_CANDIDATE;

    bool progressionInvoked{};
    if (result == Result::ADMITTED)
    {
      // Close the read-only decision against changes that may have occurred between initial
      // qualification and the call. No producer poll or lease acquisition is performed here.
      current = m_renderManager->GetVideoPresentationInfo();
      const auto revalidatedTargets = GetPresentationTargetAuthority().Snapshot();
      if (!current.IsCurrent() || current.identity != initialCurrent.identity ||
          current.workTicket != initialCurrent.workTicket)
        result = Result::CURRENT_CHANGED_BEFORE_ADMISSION;
      else if (current.workTicket &&
               !m_renderManager->ValidateVideoPresentationWorkTicket(*current.workTicket))
        result = Result::TICKET_REVOKED;
      else if (!videoGraph->ObserveExactCurrentSource(current))
        result = Result::EXACT_T_UNAVAILABLE;
      else if (steadyStateNormalVideoGuiRuntime() != normalLateRuntime ||
               normalLateRuntime != m_runtimeController->CurrentExecutionRuntime() ||
               !activeTargetValid || !revalidatedTargets.active ||
               revalidatedTargets.preparing ||
               revalidatedTargets.active->generation != activeTargets.active->generation ||
               revalidatedTargets.active->identity != activeTargets.active->identity ||
               revalidatedTargets.active->lifecycle !=
                   KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
        result = Result::RUNTIME_REPLACED;
      else
      {
        KODI::UTILS::FlightDiagnosticSpan progressionSpan(
            KODI::UTILS::FlightGuiPathReason::PROGRESS_NATIVE_FRAME_WORK,
            {current.identity.epoch, current.identity.sequence,
             current.identity.timelineGeneration,
             current.workTicket ? current.workTicket->identity.value : 0,
             normalLateRuntime->OwnerInstanceIdentity().value,
             normalLateRuntime->Generation(),
             static_cast<uint64_t>(KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::
                                      WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI),
             activeTargets.active->generation.value, 1});
        static_cast<void>(normalLateRuntime->ProgressNativeFrameWork(
            KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::
                WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI,
            presentOpportunityIdentity));
        progressionInvoked = true;
        ++progressionCallsThisOpportunity;
        progressionSpan.SetResult(1);
      }
    }

    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
          result == Result::ADMITTED ? KODI::UTILS::FlightEvent::STATE
                                     : KODI::UTILS::FlightEvent::DEFER,
          static_cast<uint16_t>(result),
          static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                    NORMAL_VIDEO_GUI_LATE_T_CONTINUATION),
          {current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
           current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
           current.workTicket ? current.workTicket->identity.value : 0, passed,
           static_cast<uint64_t>(result), normalLateRuntime->OwnerInstanceIdentity().value,
           normalLateRuntime->Generation(), activeTargets.active
               ? activeTargets.active->generation.value : 0,
           presentOpportunityIdentity, static_cast<uint64_t>(progressionInvoked)});
    }
  }

  // One compact record per source-correlated owner opportunity while flight recording is
  // enabled. Fact 5 is the passed-predicate mask; fact 6 is its complement over the documented
  // 28-bit set.
  // Remaining facts preserve exact source/ticket, runtime identity and whether producer
  // reconciliation and the extra owner progression actually occurred.
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    if (!lateTCurrent)
      lateTCurrent = m_renderManager ? m_renderManager->GetVideoPresentationInfo()
                                     : KODI::VIDEO::VideoPresentationInfo{};
    const auto& current = *lateTCurrent;
    const auto ticket = current.workTicket;
    // Complete the observational predicate mask even when reconciliation returned false. These
    // read-only authority snapshots answer whether the already-existing continuation's other
    // guards would pass; they never invoke ProgressNativeFrameWork or alter the real branch.
    if (current.IsCurrent() && ticket && !lateTTicketValidationEvaluated && m_renderManager)
    {
      lateTTicketValidationEvaluated = true;
      lateTTicketWasValid = m_renderManager->ValidateVideoPresentationWorkTicket(*ticket);
    }
    if (current.IsCurrent() && runtime && !lateTPresentedSourceEvaluated)
    {
      lateTPresentedSourceEvaluated = true;
      lateTPresentedSource = runtime->PresentedVideoSourceIdentity();
      lateTPresentedSourceWasPresent = lateTPresentedSource.has_value();
      lateTPresentedSourceMatched = lateTPresentedSource &&
                                    *lateTPresentedSource == current.identity;
    }
    const auto source = current.IsCurrent() ? current.identity
                         : ticket       ? ticket->source
                                        : current.identity;
    if (source.IsPresentationAdmissible())
    {
      constexpr uint64_t allPredicates = (uint64_t{1} << 28) - 1;
      uint64_t passed{};
      const auto set = [&passed](unsigned bit, bool value) {
        if (value)
          passed |= uint64_t{1} << bit;
      };

      auto* controller = m_runtimeController.get();
      const bool controllerActive =
          controller && controller->CurrentState() ==
                            VulkanRuntimeGenerationState::State::ACTIVE;
      const bool controllerExecuting = controller && controller->IsActive();
      const bool noActivation = controller && !controller->ActivationPhase();
      const bool noStagedSuccessor = controller && !controller->StagedExecutionRuntime();
      const bool noSurfaceTransition = !m_pqSurfaceActivation.HasTransition();
      const bool noPendingFpa = controller && !controller->PendingFirstPresentationAuthority();
      const bool promotionConsumed = controller && controller->FirstPresentationPromotionConsumed();
      const auto targets = GetPresentationTargetAuthority().Snapshot();
      const bool activeTarget = targets.active.has_value();
      const bool activeTargetLifecycle = activeTarget &&
          targets.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE;
      const bool noPreparingTarget = !targets.preparing;
      auto* const committed = activeTarget
          ? controller->FindCommittedRuntimeForPresentationTarget(
                targets.active->generation, targets.active->identity)
          : nullptr;
      const bool exactExecutionRuntime = committed && controller &&
          committed == controller->CurrentExecutionRuntime();
      const bool runtimeActive = runtime && runtime->IsActive();
      const bool videoOnly = runtime && runtime->IsVideoOnlyDiagnosticActive();
      const bool videoExpected = runtime && runtime->IsVideoFrameExpected();
      const bool targetGenerationMatches = runtime && activeTarget &&
          runtime->OutputPresentationTargetGeneration() == targets.active->generation.value;
      const bool targetIdentityMatches = runtime && activeTarget &&
          runtime->OutputPresentationTargetIdentity() == targets.active->identity;
      // `current` is the exact snapshot observed for this diagnostic, whether it was
      // captured by the continuation branch or fetched for observation alone.
      const bool currentValid = current.IsCurrent();
      const bool ticketPresent = ticket.has_value();
      const bool ticketValidationKnown = lateTTicketValidationEvaluated;
      const bool ticketValid = ticketValidationKnown && lateTTicketWasValid;
      const auto presentedSource = lateTPresentedSource;
      const bool presentedSourceMatches = lateTPresentedSourceMatched;
      set(0, currentTReadyForLateContinuation);
      set(1, !firstCandidatePresentation);
      set(2, runtime != nullptr);
      set(3, controllerActive);
      set(4, controllerExecuting);
      set(5, noActivation);
      set(6, noStagedSuccessor);
      set(7, noSurfaceTransition);
      set(8, noPendingFpa);
      set(9, promotionConsumed);
      set(10, activeTarget);
      set(11, activeTargetLifecycle);
      set(12, noPreparingTarget);
      set(13, exactExecutionRuntime);
      set(14, runtimeActive);
      set(15, videoOnly);
      set(16, videoExpected);
      set(17, targetGenerationMatches);
      set(18, targetIdentityMatches);
      set(19, currentValid);
      set(20, ticketPresent);
      set(21, ticketValid);
      set(22, lateTCurrent ? lateTPresentedSourceWasPresent : presentedSource.has_value());
      set(23, presentedSourceMatches);
      set(24, runtime && committed == runtime);
      set(25, m_renderManager != nullptr);
      set(26, presentation.active && presentationTarget && !presentation.preparing &&
                  presentation.active->lifecycle ==
                      KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
                  presentationTarget->generation == presentation.active->generation &&
                  presentationTarget->identity == presentation.active->identity);
      set(27, lateTRuntimeBeforePublish && lateTRuntimeBeforePublish == runtime);
      uint64_t unknown{};
      if (!ticketValidationKnown)
        unknown |= uint64_t{1} << 21;
      if (!lateTPresentedSourceEvaluated)
        unknown |= (uint64_t{1} << 22) | (uint64_t{1} << 23);
      const uint64_t failed = allPredicates & ~(passed | unknown);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
          KODI::UTILS::FlightEvent::STATE,
          lateTContinuationInvoked ? 1 : 0,
          static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                    PRESENT_RENDER_CONTINUATION),
          {source.epoch, source.sequence, source.timelineGeneration,
           ticket ? ticket->identity.authorityGeneration : 0,
           ticket ? ticket->identity.value : 0, passed, failed, unknown,
           runtime ? runtime->OwnerInstanceIdentity().value : 0,
           runtime ? runtime->Generation() : 0, producerReconciliationAttempted,
           static_cast<uint64_t>(reconciledCurrentT) |
               (static_cast<uint64_t>(lateTRuntimeBeforePublish != nullptr) << 1) |
               (static_cast<uint64_t>(lateTContinuationInvoked) << 2)});
    }
  }

  // Output terminalization belongs to the runtime that owns execution, which can
  // differ from the runtime selected by PTA's physically ACTIVE target. Query
  // only the exact output still in that execution runtime's publication; a
  // transferred/presentation-owned output remains under its existing consumer
  // lifetime and is never reclaimed here.
  if (m_runtimeController && m_renderManager)
  {
    auto* const executionRuntime = m_runtimeController->CurrentExecutionRuntime();
    auto* const pqOutput = executionRuntime ? executionRuntime->PqOutputGraph() : nullptr;
    auto* const pqPresentation = executionRuntime ? executionRuntime->PqPresentationGraph() : nullptr;
    const auto* const publication = pqOutput && pqOutput->Publication().Current()
                                        ? &*pqOutput->Publication().Current()
                                        : nullptr;
    if (executionRuntime && executionRuntime->IsActive() && publication &&
        publication->workTicket && pqPresentation &&
        !pqPresentation->IsPending() && !pqPresentation->HasOutstandingOwnership())
    {
      const auto outputIdentity = MakeVideoOutputIdentity(*publication);
      if (outputIdentity)
      {
        auto disposition = m_renderManager->GetVideoPresentationOutputDisposition(
            *publication->workTicket, *outputIdentity);
        if (disposition.state ==
            KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE)
        {
          KODI::UTILS::FlightDiagnosticSpan progressionSpan(
              KODI::UTILS::FlightGuiPathReason::PROGRESS_NATIVE_FRAME_WORK,
              {publication->videoSourceIdentity ? publication->videoSourceIdentity->epoch : 0,
               publication->videoSourceIdentity ? publication->videoSourceIdentity->sequence : 0,
               publication->videoSourceIdentity ? publication->videoSourceIdentity->timelineGeneration : 0,
               publication->workTicket->identity.value, executionRuntime->OwnerInstanceIdentity().value,
               executionRuntime->Generation(),
               static_cast<uint64_t>(KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::
                                        WAYLAND_PRESENT_OUTPUT_DISPOSITION),
               publication->lease.Handle().targetGeneration, 2});
          executionRuntime->SetVideoPresentationOutputDisposition(std::move(disposition));
          sdrPresentationAttemptedDuringProgression =
              executionRuntime->ProgressNativeFrameWork(
              KODI::RENDERING::VULKAN::VulkanNativeProgressOrigin::
                  WAYLAND_PRESENT_OUTPUT_DISPOSITION,
              presentOpportunityIdentity) || sdrPresentationAttemptedDuringProgression;
          ++progressionCallsThisOpportunity;
          progressionSpan.SetResult(1);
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
    if (selectedOutput && selectedOutput->IsValid() && !selectedOutput->videoSourceIdentity &&
        selectedOutput->candidate == runtime->OwnerInstanceIdentity() &&
        selectedOutput->runtimeGeneration == runtime->Generation())
    {
      // Observe the shared presenter input without creating another readiness or presentation
      // authority. Publication provenance stays on the owner-transition event; this identifies
      // the first exact PresentRender decision that saw this ReadyOutput.
      const auto* const pqPresentation = runtime->PqPresentationGraph();
      const auto* const waylandTarget = runtime->WaylandTarget();
      const auto* const nativeTarget =
          waylandTarget && waylandTarget->Target().IsReady()
              ? &waylandTarget->Target().Identity()
              : nullptr;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::SELECT, static_cast<uint16_t>(pqReadiness),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                    READYOUTPUT_PRESENTER_OBSERVATION),
          {presentOpportunityIdentity, runtime->OwnerInstanceIdentity().value,
           runtime->Generation(), selectedOutput->view.handle.poolGeneration,
           selectedOutput->view.handle.slot, selectedOutput->view.handle.slotGeneration,
           selectedOutput->view.handle.targetGeneration,
           selectedOutput->view.handle.imageGeneration, static_cast<uint64_t>(pqReadiness),
           static_cast<uint64_t>(m_pqSurfaceActivation.Phase()),
           static_cast<uint64_t>(pqPresentation && pqPresentation->IsPending()),
           static_cast<uint64_t>(pqPresentation && pqPresentation->HasOutstandingOwnership())});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::STATE, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                    READYOUTPUT_PRESENTER_WSI_STATE),
          {presentOpportunityIdentity, FrameCallbackTraceGeneration(),
           static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
           OutstandingNativePresentationFeedbackCount(),
           static_cast<uint64_t>(nativeTarget != nullptr),
           nativeTarget ? nativeTarget->swapchainGeneration : 0,
           nativeTarget ? nativeTarget->presentationGeneration : 0,
           selectedOutput->view.handle.targetGeneration,
           static_cast<uint64_t>(firstCandidatePresentation),
           static_cast<uint64_t>(runtime->IsActive()),
           static_cast<uint64_t>(m_runtimeController->CurrentExecutionRuntime() == runtime),
           0});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::STATE, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                    READYOUTPUT_RUNTIME_PROGRESS_STATE),
          {presentOpportunityIdentity, runtime->OwnerInstanceIdentity().value,
           runtime->Generation(),
           runtime->FrameCoordinator()
               ? static_cast<uint64_t>(runtime->FrameCoordinator()->State()) + 1
               : 0,
           runtime->PqOutputGraph()
               ? static_cast<uint64_t>(runtime->PqOutputGraph()->Executor().State()) + 1
               : 0,
           static_cast<uint64_t>(pqPresentation && pqPresentation->IsPending()),
           static_cast<uint64_t>(pqPresentation && pqPresentation->HasPendingAcquire()),
           static_cast<uint64_t>(pqPresentation && pqPresentation->IsWaitingForPresentRelease()),
           static_cast<uint64_t>(pqPresentation && pqPresentation->HasSubmittedPresentationWork()),
           static_cast<uint64_t>(runtime->IsActive()),
           static_cast<uint64_t>(m_runtimeController->CurrentExecutionRuntime() == runtime),
           0});
    }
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
  std::optional<KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding>
      firstCandidateSdrBinding;
  std::optional<VulkanRuntimeFrameCoordinatorStatus> firstCandidateSdrObservation;
  const auto& firstAuthority = m_claimedFirstPresentationAuthority;
  if (firstCandidatePresentation && firstAuthority && runtime &&
      !firstAuthority->videoOutputActivationAuthority &&
      runtime->OutputTransform().surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      runtime->FrameCoordinator() &&
      runtime->FrameCoordinator()->LastAcceptedCompositionMode() ==
          KODI::RENDERING::VULKAN::VulkanCompositionMode::GUI_ONLY)
  {
    firstCandidateSdrBinding.emplace(
        KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding{
            firstAuthority->hostTicket.value, firstAuthority->feedbackProvenanceIdentity,
            firstAuthority->candidateRuntime, firstAuthority->candidateTarget});
    // Observe the exact candidate output before creating feedback that would otherwise be
    // attached to a surface commit without a presentable buffer. This is one nonblocking
    // reconciliation of already-issued SDR work; it does not publish or grant authority.
    firstCandidateSdrObservation = runtime->ObserveFirstCandidateGuiOnlySdr(
        *firstCandidateSdrBinding, presentOpportunityIdentity);
  }
  const bool firstCandidateSdrOutputPending =
      firstCandidatePresentation && firstCandidateSdrBinding &&
      firstCandidateSdrObservation == VulkanRuntimeFrameCoordinatorStatus::PENDING && runtime &&
      runtime->FrameCoordinator() && runtime->FrameCoordinator()->HasPendingGuiOnlySdr() &&
      m_runtimeController && firstAuthority &&
      m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstAuthority) &&
      m_runtimeController->CurrentExecutionRuntime() == runtime && runtime->IsActive() &&
      presentation.preparing && presentationTarget &&
      presentation.preparing->generation == presentationTarget->generation &&
      presentation.preparing->identity == presentationTarget->identity &&
      presentation.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
      !m_pqSurfaceActivation.HasTransition();
  // This is a bounded, exact retry edge for the initial SDR GUI candidate only. It does not
  // create presentation feedback or call the native presenter until the held output exists.
  // What it waits for is GPU completion of that output, so the application owner waits on the
  // foundation timeline (IdlePresentWait::OUTPUT) and retries. It must not request a frame
  // callback: the surface has never shown a buffer, and a compositor sends the callback of a
  // buffer-less commit to an unmapped surface only when something else repaints the output. On a
  // still screen it never arrives, the render gate then refuses every later pass, and startup
  // stalls before the first frame.
  const bool retryFirstCandidateAfterFrameCallback =
      frameCallbackReady && firstCandidateSdrOutputPending;
  const bool frameCallbackCanBeArmed = runtime && presentationTarget &&
                                       (!m_prepareFramePresentationForTesting ||
                                        m_armFrameCallbackForTesting) &&
                                       GetPresentationSurfaceIdentity().has_value();
  // A pass that reaches the first candidate without callback permission has not been through
  // the render gate (the startup splash, or a pass whose permission a surface replacement
  // revoked). It only defers. It must not request a callback to obtain permission: with none
  // outstanding the gate is already open for the next application pass, and the callback of a
  // buffer-less commit to the never-shown surface may never be delivered, which would close the
  // gate for good and stall startup before the first frame.
  if (KODI::UTILS::FlightRecorderIsEnabled() && (pqSelected || firstCandidatePresentation))
  {
    const auto descriptionOwner = runtime
                                      ? runtime->CandidateImageDescription()
                                      : decltype(runtime->CandidateImageDescription()){};
    const auto description = descriptionOwner
                                ? std::optional{descriptionOwner->GetSnapshot()}
                                : std::nullopt;
    const auto* const target = runtime && runtime->WaylandTarget() &&
                                       runtime->WaylandTarget()->Target().IsReady()
                                   ? &runtime->WaylandTarget()->Target().Identity()
                                   : nullptr;
    const auto policy = runtime ? runtime->OutputPolicy() : std::nullopt;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(pqReadiness), 122,
        {runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0,
         presentationTarget ? presentationTarget->generation.value : 0,
         target ? target->surface.generation : 0,
         target ? target->drawable.value : 0,
         target ? target->swapchainGeneration : 0,
         policy ? policy->authorityIdentity : 0, policy ? policy->generation : 0,
         description ? static_cast<uint64_t>(description->attachmentState) : 0,
         description ? description->identity.capabilityGeneration : 0,
         static_cast<uint64_t>(m_runtimeController &&
                               m_runtimeController->PendingFirstPresentationAuthority()),
         static_cast<uint64_t>(m_pqSurfaceActivation.Phase()) |
             (static_cast<uint64_t>(runtime && runtime->IsActive()) << 8U) |
             (static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 9U) |
             (static_cast<uint64_t>(firstCandidatePresentation) << 10U)});
  }
  // A settled ordinary SDR publication cannot create a native presentation opportunity.
  // Keep this certificate owner-local; no recorder facts or inferred feedback IDs grant it.
  // All other paths retain their existing feedback, callback and progression contracts.
  const bool settledOrdinaryGui = [&]() {
    if (!frameCallbackReady || rendered || videoLayer || firstCandidatePresentation ||
        pqSelected || !runtime || sdrPresentationAttemptedDuringProgression ||
        retryFirstCandidateAfterFrameCallback || !m_runtimeController ||
        m_runtimeRecipeUpdatePending || m_runtimeController->ActivationPhase() ||
        m_runtimeController->IsFirstPresentationPending() ||
        m_runtimeController->StagedExecutionRuntime() ||
        m_runtimeController->PendingFirstPresentationAuthority() ||
        !m_runtimeController->FirstPresentationPromotionConsumed() ||
        m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::ACTIVE ||
        !m_runtimeController->IsActive() ||
        m_runtimeController->LatestRequestedGeneration() != m_runtimeController->AdmittedGeneration() ||
        runtime != m_runtimeController->CurrentExecutionRuntime() ||
        m_pqSurfaceActivation.HasTransition() ||
        GetVulkanVideoDiagnosticMode() != VulkanVideoDiagnosticMode::NORMAL ||
        !presentation.active || presentation.preparing || presentation.retiring ||
        !presentationTarget ||
        presentation.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        presentationTarget->identity != presentation.active->identity ||
        presentationTarget->generation != presentation.active->generation ||
        runtime->OutputPresentationTargetIdentity() != presentation.active->identity ||
        runtime->OutputPresentationTargetGeneration() != presentation.active->generation.value ||
        runtime->OutputTransform().surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
        !runtime->IsCurrentOrdinaryGuiDemandSettled() ||
        OutstandingNativePresentationFeedbackCount() != 0 || HasFrameCallbackTraceRequest())
      return false;

    const auto surface = GetPresentationSurfaceIdentity();
    const auto geometry = GetPresentationGeometry();
    if (!surface || *surface != presentation.active->identity.surface ||
        !geometry || !geometry->drawableGeneration ||
        *geometry->drawableGeneration != presentation.active->identity.drawable ||
        HasOpenVulkanSdrReservation(*surface))
      return false;

    const auto* coordinator = runtime->FrameCoordinator();
    auto* gui = runtime->GuiGraph();
    auto* presenter = runtime->PresentationGraph();
    const auto* lifecycle = runtime->WaylandTarget()->Target().Lifecycle();
    if (!coordinator || !gui || !presenter || !lifecycle ||
        coordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
        coordinator->LastAcceptedCompositionMode() != VulkanCompositionMode::GUI_ONLY ||
        coordinator->HasQueuedVideoGuiTransaction() || coordinator->HasPendingSdrOutputFlight() ||
        coordinator->HasPendingVideoGraphAttachment() ||
        coordinator->RetainedGuiOnlySdrHandleForDiagnostics() ||
        gui->Frame().State() != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE ||
        !gui->Frame().MaterializationComplete() ||
        !gui->Targets().HasQualifiedGuiOnlyContent() || presenter->Coordinator().IsPending() ||
        !runtime->IsSharedFoundationQuiescent())
      return false;

    const auto ownership = runtime->ObserveOutstandingOwnership();
    // Retained GUI content and exact already-enqueued WSI release ownership are not new
    // presentation demand. Do not suppress any unissued or uncertain native operation.
    return !ownership.composition && !ownership.output && !ownership.video &&
           (!ownership.presentation || lifecycle->HasOnlyKnownQueuedPresentReleases());
  }();

  if (!runtime)
  {
    // Keep frame-callback pacing, but do not attach presentation feedback or submit without the
    // exact runtime that backs the active physical target.
    static_cast<void>(PrepareRuntimeFramePresentation(false, false, presentOpportunityIdentity));
  }
  else if (!pqSelected)
  {
    if (frameCallbackReady && !retryFirstCandidateAfterFrameCallback && !settledOrdinaryGui)
      presentationFeedbackId = PrepareRuntimeFramePresentation(true, false,
                                                               presentOpportunityIdentity,
                                                               !firstCandidatePresentation);
    // Give exact NORMAL SDR GUI_ONLY work one bounded nonblocking observation before the ordinary
    // presenter selects the publication and performs its existing WSI/native checks.
    if (!settledOrdinaryGui)
      reconcileActiveNormalSdrGuiOnly();
  }
  else
  {
    // An already-published GUI_ONLY output is presentation work, not new GUI production. Do not
    // wait for the prior frame callback before submitting that output: keep every exact target,
    // publication, WSI and authority gate below, then perform the same callback pacing after a
    // successful commit so it still governs subsequent GUI work.
    const auto* const readyPqOutput = runtime->PqPresentationGraph()
                                          ? runtime->PqPresentationGraph()->ReadyOutput()
                                          : nullptr;
    deferGuiOnlyReadyOutputCallbackPacing =
        !firstCandidatePresentation && m_runtimeController &&
        m_runtimeController->CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
        m_runtimeController->IsActive() && !m_runtimeController->ActivationPhase() &&
        !m_runtimeController->StagedExecutionRuntime() &&
        !m_runtimeController->PendingFirstPresentationAuthority() &&
        m_runtimeController->FirstPresentationPromotionConsumed() &&
        !m_pqSurfaceActivation.HasTransition() &&
        runtime == m_runtimeController->CurrentExecutionRuntime() && runtime->IsActive() &&
        !runtime->IsVideoFrameExpected() && runtime->FrameCoordinator() &&
        runtime->FrameCoordinator()->LastAcceptedCompositionMode() ==
            KODI::RENDERING::VULKAN::VulkanCompositionMode::GUI_ONLY &&
        runtime->PqOutputContract().has_value() && runtime->PqPresentationGraph() &&
        presentation.active && !presentation.preparing && presentationTarget &&
        presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
        presentation.active->generation == presentationTarget->generation &&
        presentation.active->identity == presentationTarget->identity && readyPqOutput &&
        readyPqOutput->IsValid() && !readyPqOutput->videoSourceIdentity &&
        readyPqOutput->candidate == runtime->OwnerInstanceIdentity() &&
        readyPqOutput->runtimeGeneration == runtime->Generation() &&
        runtime->Foundation() &&
        readyPqOutput->executionContext == runtime->Foundation()->Device().ExecutionContext() &&
        runtime->OutputPresentationTargetGeneration() == presentation.active->generation.value &&
        runtime->OutputPresentationTargetIdentity() == presentation.active->identity;
    if (deferGuiOnlyReadyOutputCallbackPacing)
      guiOnlyCallbackPacingVideo = m_renderManager
                                       ? m_renderManager->GetVideoPresentationInfo()
                                       : KODI::VIDEO::VideoPresentationInfo{};
    else
    {
      static_cast<void>(PrepareRuntimeFramePresentation(false, false,
                                                        presentOpportunityIdentity));
      // A ready GUI_ONLY PQ publication uses its separate pre-issue path above. This owner call
      // never waits for callback completion; the next owner opportunity may observe it.
      if (GetVulkanVideoDiagnosticMode() == VulkanVideoDiagnosticMode::NORMAL &&
          runtime->PqOutputContract() && runtime->FrameCoordinator() &&
          runtime->FrameCoordinator()->LastAcceptedCompositionMode() ==
              KODI::RENDERING::VULKAN::VulkanCompositionMode::GUI_ONLY)
        progressSteadyStateGuiOnlyPq();
    }

    if (runtime)
      pqReadiness = PreparePqSurfaceActivation(
          *runtime, firstCandidatePresentation ? &*m_claimedFirstPresentationAuthority : nullptr);
    if (frameCallbackReady &&
        (pqReadiness == PqFrameReadiness::FIRST_PRESENT_READY ||
        pqReadiness == PqFrameReadiness::STEADY_STATE)
       )
      presentationFeedbackId = PrepareRuntimeFramePresentation(true, false,
                                                               presentOpportunityIdentity,
                                                               !firstCandidatePresentation);
  }

  // The render gate merely consumed the preceding committed callback (if any). A new
  // callback is requested only for a real presentation opportunity, just before the native
  // presenter can commit its surface. If the attempt is deferred without a commit, cancel
  // this exact request below instead of waiting forever for a nonexistent wl_surface.commit.
  const bool armNativeFrameCallback =
      frameCallbackReady && frameCallbackCanBeArmed && !retryFirstCandidateAfterFrameCallback &&
      !settledOrdinaryGui;
  if (armNativeFrameCallback)
  {
    if (m_armFrameCallbackForTesting)
      m_armFrameCallbackForTesting();
    else
      ArmFrameCallbackForNativePresentation();
  }

  VulkanRuntimeBundle::VulkanNativePresentationDisposition disposition =
      !frameCallbackReady || (presentation.active && !runtime)
          ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT
          : VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE;
  bool firstFeedbackAssociatedForTrace{};
  bool latchWindowHeld{};
  if (retryFirstCandidateAfterFrameCallback)
  {
    // Nothing is committed until the candidate output exists; see the retry edge above.
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }
  else if (firstCandidatePresentation && presentationFeedbackId == 0)
  {
    // A first candidate present is not submitted unless the exact Wayland feedback object exists
    // before the native attempt, so the asynchronous result cannot be orphaned.
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }
  else if (frameCallbackReady && runtime && presentationTarget &&
           !retryFirstCandidateAfterFrameCallback && !settledOrdinaryGui &&
           !(sdrPresentationAttemptedDuringProgression && !firstCandidatePresentation &&
             !pqSelected))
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
        firstFeedbackAssociatedForTrace = firstFeedbackAssociated;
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
        if (firstCandidateSdrBinding && firstFeedbackAssociated &&
            m_runtimeController && m_claimedFirstPresentationAuthority &&
            m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(
                *m_claimedFirstPresentationAuthority))
        {
          const auto exactTarget = GetPresentationTargetAuthority().Snapshot();
          if (exactTarget.preparing && presentationTarget &&
              exactTarget.preparing->generation == presentationTarget->generation &&
              exactTarget.preparing->identity == presentationTarget->identity &&
              exactTarget.preparing->lifecycle ==
                  KODI::VIDEO::PresentationTargetLifecycle::PREPARING)
          {
            // The exact candidate feedback has been associated before this publication becomes
            // visible to generic presenter continuations. Physical promotion still requires the
            // matching asynchronous PRESENTED result.
          {
            const bool finalizedHeld = runtime->FinalizeFirstCandidateGuiOnlySdr(
                *firstCandidateSdrBinding, presentOpportunityIdentity);
            if (!finalizedHeld)
              static_cast<void>(runtime->AdoptPublishedFirstCandidateGuiOnlySdr(
                  *firstCandidateSdrBinding));
          }
          }
        }
        const auto* const selectedOutput = runtime->PqPresentationGraph()
                                               ? runtime->PqPresentationGraph()->ReadyOutput()
                                               : nullptr;
        const auto retainedPermit = runtime->PqPresentationGraph()
                                        ? runtime->PqPresentationGraph()->ActivePermit()
                                        : std::nullopt;
        if (!firstCandidatePresentation && selectedOutput && retainedPermit &&
            selectedOutput->workTicket && retainedPermit->workTicket == *selectedOutput->workTicket &&
            m_renderManager && m_renderManager->GetVideoPresentationPermitState(*retainedPermit) ==
                                   KODI::VIDEO::VideoPresentationPermitState::RESERVED)
          presentationFeedbackId = retainedPermit->feedbackId;
        if (KODI::UTILS::FlightRecorderIsEnabled())
        {
          const auto selectedSource = selectedOutput ? selectedOutput->videoSourceIdentity
                                                     : std::nullopt;
          const auto selectedTicket = selectedOutput ? selectedOutput->workTicket : std::nullopt;
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
              selectedOutput ? KODI::UTILS::FlightEvent::SELECT
                             : KODI::UTILS::FlightEvent::DEFER,
              static_cast<uint16_t>(selectedOutput != nullptr),
              selectedOutput ? 258 : 259,
              {runtime->OwnerInstanceIdentity().value, runtime->Generation(),
               presentationTarget->generation.value,
               selectedSource ? selectedSource->epoch : 0,
               selectedSource ? selectedSource->sequence : 0,
               selectedSource ? selectedSource->timelineGeneration : 0,
               selectedTicket ? selectedTicket->identity.value : 0,
               selectedOutput ? selectedOutput->publicationGeneration : 0,
               selectedOutput ? selectedOutput->view.handle.slot : 0,
               selectedOutput ? selectedOutput->view.handle.slotGeneration : 0,
               selectedOutput ? selectedOutput->view.handle.targetGeneration : 0,
               presentationFeedbackId});
        }
        if (selectedOutput)
        {
          const auto& handle = selectedOutput->view.handle;
          selectedPqOutput.available = true;
          selectedPqOutput.ticketIdentity = selectedOutput->workTicket
                                                ? selectedOutput->workTicket->identity.value : 0;
          selectedPqOutput.facts = {
              selectedOutput->videoSourceIdentity ? selectedOutput->videoSourceIdentity->epoch : 0,
              selectedOutput->videoSourceIdentity ? selectedOutput->videoSourceIdentity->sequence : 0,
              selectedOutput->videoSourceIdentity
                  ? selectedOutput->videoSourceIdentity->timelineGeneration : 0,
              handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
              selectedOutput->candidate.value, selectedOutput->runtimeGeneration,
              selectedOutput->executionContext.contextGeneration,
              selectedOutput->completion.timelineValue, presentationFeedbackId};
          KODI::UTILS::RecordFlightEventDeduplicated(
              m_pqOutputSelectionFlightDiagnostics, 0,
              KODI::UTILS::FlightComponent::OUTPUT_SLOT,
              KODI::UTILS::FlightEvent::SELECT, 1, 208, selectedPqOutput.facts);
          // A video frame held for its release takes no permit this pass; the application owner
          // runs the next pass at the release.
          latchWindowHeld = !firstCandidatePresentation && selectedOutput->videoSourceIdentity &&
                            pqReadiness == PqFrameReadiness::STEADY_STATE &&
                            !m_pqSurfaceActivation.HasTransition() &&
                            ShouldHoldVideoOutputForLatchWindow(
                                *selectedOutput->videoSourceIdentity);
          if (!latchWindowHeld && selectedOutput->videoSourceIdentity &&
              selectedOutput->workTicket && m_renderManager && presentationFeedbackId != 0)
          {
            const auto& outputHandle = selectedOutput->view.handle;
            const KODI::VIDEO::VideoPresentationOutputIdentity outputIdentity{
                selectedOutput->workTicket->identity, *selectedOutput->videoSourceIdentity,
                selectedOutput->publicationGeneration, outputHandle.poolGeneration,
                static_cast<uint64_t>(outputHandle.slot), outputHandle.slotGeneration,
                outputHandle.targetGeneration, outputHandle.imageGeneration,
                outputHandle.executionContext.contextGeneration,
                selectedOutput->candidate.value, selectedOutput->runtimeGeneration,
                selectedOutput->fieldOutputOperation};
            if (KODI::UTILS::FlightRecorderIsEnabled())
            {
              const auto currentInfo = m_renderManager->GetVideoPresentationInfo();
              KODI::UTILS::RecordFlightEvent(
                  KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                  KODI::UTILS::FlightEvent::STATE, 1, 263,
                  {presentationFeedbackId,
                   selectedOutput->videoSourceIdentity->epoch,
                   selectedOutput->videoSourceIdentity->sequence,
                   selectedOutput->videoSourceIdentity->timelineGeneration,
                   selectedOutput->workTicket->identity.value,
                   currentInfo.IsCurrent() ? currentInfo.identity.epoch : 0,
                   currentInfo.IsCurrent() ? currentInfo.identity.sequence : 0,
                   currentInfo.IsCurrent() ? currentInfo.identity.timelineGeneration : 0,
                   currentInfo.workTicket ? currentInfo.workTicket->identity.value : 0,
                   runtime->OwnerInstanceIdentity().value, runtime->Generation(),
                   presentationTarget->generation.value});
            }
            if (KODI::UTILS::FlightRecorderIsEnabled())
              KODI::UTILS::RecordFlightEvent(
                  KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                  KODI::UTILS::FlightEvent::SELECT, 1, 260,
                  {selectedOutput->candidate.value, selectedOutput->runtimeGeneration,
                   selectedOutput->videoSourceIdentity->epoch,
                   selectedOutput->videoSourceIdentity->sequence,
                   selectedOutput->videoSourceIdentity->timelineGeneration,
                   selectedOutput->workTicket->identity.value,
                   selectedOutput->publicationGeneration, outputHandle.poolGeneration,
                   outputHandle.slot, outputHandle.slotGeneration,
                   outputHandle.targetGeneration, presentationFeedbackId});
            const auto& acceptedPermit = runtime->PqPresentationGraph()->ActivePermit();
            if (!firstCandidatePresentation && acceptedPermit &&
                acceptedPermit->workTicket == *selectedOutput->workTicket &&
                acceptedPermit->output == outputIdentity &&
                m_renderManager->GetVideoPresentationPermitState(*acceptedPermit) ==
                    KODI::VIDEO::VideoPresentationPermitState::RESERVED)
            {
              presentationFeedbackId = acceptedPermit->feedbackId;
              videoPermit = acceptedPermit;
            }
            else if (firstCandidatePresentation || !acceptedPermit)
              videoPermit = m_renderManager->ReserveVideoPresentationPermit(
                  *selectedOutput->workTicket, outputIdentity, presentationFeedbackId);
            if (KODI::UTILS::FlightRecorderIsEnabled())
              KODI::UTILS::RecordFlightEvent(
                  KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                  videoPermit ? KODI::UTILS::FlightEvent::ADMIT
                              : KODI::UTILS::FlightEvent::REJECT,
                  static_cast<uint16_t>(videoPermit.has_value()), 261,
                  {selectedOutput->candidate.value, selectedOutput->runtimeGeneration,
                   selectedOutput->videoSourceIdentity->epoch,
                   selectedOutput->videoSourceIdentity->sequence,
                   selectedOutput->videoSourceIdentity->timelineGeneration,
                   selectedOutput->workTicket->identity.value,
                   selectedOutput->publicationGeneration, outputHandle.targetGeneration,
                   presentationFeedbackId,
                   videoPermit ? videoPermit->identity.value : 0,
                   videoPermit ? videoPermit->identity.authorityGeneration : 0,
                   static_cast<uint64_t>(firstCandidatePresentation)});
          }
        }
        CLog::Log(LOGDEBUG,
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
      if (KODI::UTILS::FlightRecorderIsEnabled())
      {
        const auto activation = m_pqSurfaceActivation.Transition();
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
            KODI::UTILS::FlightEvent::SELECT, 0, 272,
            {runtime->OwnerInstanceIdentity().value, runtime->Generation(),
             activation ? activation->description.runtimeCandidate.value : 0,
             activation ? activation->target.presentationGeneration : 0,
             selectedPqOutput.facts[0], selectedPqOutput.facts[1],
             selectedPqOutput.facts[2], selectedPqOutput.ticketIdentity,
             videoPermit ? videoPermit->identity.value : 0,
             presentationFeedbackId, static_cast<uint64_t>(pqReadiness),
             static_cast<uint64_t>(m_pqSurfaceActivation.Phase())});
      }
      // SDR video is presented from the completed SDR output publication by the same
      // target-qualified call below. Hold a newly selected source there exactly as for PQ, so it
      // lands on the vblank its selection targeted rather than wherever its output completes.
      const auto sdrVideoSource = [&]() -> std::optional<VideoPictureIdentity> {
        if (selectedPqOutput.available || pqReadiness != PqFrameReadiness::NOT_PQ ||
            firstCandidatePresentation || !runtime->HasCompletedVideoSdrOutputForPresentation())
          return std::nullopt;
        const auto& current = runtime->OutputGraph()->Publication().Current();
        return current ? current->videoSourceIdentity : std::nullopt;
      }();
      if (!latchWindowHeld && sdrVideoSource)
        latchWindowHeld = ShouldHoldVideoOutputForLatchWindow(*sdrVideoSource);
      const auto latchWindowSource =
          selectedPqOutput.available && runtime->PqPresentationGraph() &&
                  runtime->PqPresentationGraph()->ReadyOutput()
              ? runtime->PqPresentationGraph()->ReadyOutput()->videoSourceIdentity
              : sdrVideoSource;
      disposition = firstCandidatePresentation && !firstFeedbackAssociated
                        ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                              DEFER_SURFACE_COMMIT
                        : latchWindowHeld
                        ? VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE
                        : ([&] {
                            m_wsiEligibilityTraceIdentity +=
                                KODI::UTILS::FlightRecorderIsEnabled() ? 1 : 0;
                            const uint64_t decisionIdentity = m_wsiEligibilityTraceIdentity;
                            m_wsiEligibilityPqReadiness = static_cast<uint16_t>(pqReadiness);
                            const auto nativeTarget = runtime->WaylandTarget() &&
                                                              runtime->WaylandTarget()->Target().IsReady()
                                                          ? std::optional{
                                                                runtime->WaylandTarget()->Target().Identity()}
                                                          : std::nullopt;
                            std::optional<WaylandSdrPresentationBinding> sdrPresentationBinding;
                            std::optional<KODI::RENDERING::VULKAN::VulkanPqSurfaceActivationIdentity>
                                descriptionTransitionForPresent;
                            std::optional<WaylandCandidateImageDescriptionIdentity>
                                attachedDescriptionForPresent;
                            std::optional<bool> descriptionMarshalledForPresent;
                            std::optional<
                                KODI::RENDERING::VULKAN::VulkanWaylandPresentOperationIdentity>
                                descriptionPresentOperation;
                            const auto prepareSdrForIssue =
                                [this, runtimeOwner = runtime->OwnerInstanceIdentity(),
                                 runtimeGeneration = runtime->Generation(),
                                 presentationTarget = *presentationTarget, nativeTarget,
                                 presentationFeedbackId, pqReadiness](
                                    const VulkanWaylandPresentOperationIdentity& presentOperation,
                                    std::optional<WaylandSdrPresentationBinding>& sdrPresentationBinding)
                                {
                                  const auto surface = presentationTarget.identity.surface;
                                  if (!HasOpenVulkanSdrReservation(surface))
                                  {
                                    if (m_pqSurfaceActivation.SurfaceCarriesCommittedDescription(
                                            surface))
                                    {
                                      static std::atomic<uint64_t> loggedSurface{0};
                                      if (loggedSurface.exchange(surface.generation + 1) !=
                                          surface.generation + 1)
                                        KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                                                  "VULKAN-SDR-UNSET-PROBE result=NO_RESERVATION "
                                                  "surface={} feedback={}",
                                                  surface.generation, presentationFeedbackId);
                                    }
                                    return true;
                                  }
                                  // Only an SDR frame may carry the unset. A PQ predecessor
                                  // still presenting leaves the unissued reservation for the
                                  // SDR successor's first present.
                                  if (!ShouldIssueVulkanSdrUnset(pqReadiness))
                                    return true;
                                  // Keep the first submitted SDR image as the immutable witness
                                  // for this reservation. Later frames may still present, but
                                  // cannot replace its feedback identity while the compositor
                                  // has not yet reported PRESENTED or DISCARDED.
                                  if (HasPendingVulkanOwnedSdrPresentation(surface))
                                    return true;
                                  const auto failUnissuedReservation = [this, surface](
                                                                           const char* reason)
                                  {
                                    KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                                              "VULKAN-SDR-UNSET-PROBE result=RESERVATION_FAILED "
                                              "reason={} surface={}",
                                              reason, surface.generation);
                                    static_cast<void>(FailVulkanOwnedSdrReservation(surface));
                                    return false;
                                  };
                                  if (!nativeTarget || presentationFeedbackId == 0)
                                    return failUnissuedReservation("NO_TARGET_OR_FEEDBACK");
                                  const WaylandSdrPresentationBinding binding{
                                      presentationFeedbackId,
                                      surface,
                                      runtimeOwner,
                                      runtimeGeneration,
                                      presentationTarget.generation,
                                      presentationTarget.identity,
                                      nativeTarget->swapchainGeneration,
                                      presentOperation.imageGeneration};
                                  if (!binding.IsValid())
                                    return failUnissuedReservation("BINDING_INVALID");
                                  if (!AssociateVulkanSdrPresentationFeedback(
                                          presentationFeedbackId, binding))
                                    return failUnissuedReservation("FEEDBACK_ASSOCIATION_REJECTED");
                                  const VulkanSdrDescriptionSettlementIdentity settlement{
                                      runtimeOwner, runtimeGeneration,
                                      nativeTarget->surface, nativeTarget->drawable,
                                      nativeTarget->presentationGeneration,
                                      nativeTarget->swapchainGeneration, presentationFeedbackId,
                                      presentOperation.imageGeneration};
                                  // A surface without a committed PQ description is already
                                  // untagged: the unset is a protocol no-op, but the reservation
                                  // still needs this exact SDR present to settle on PRESENTED.
                                  const bool carriesDescription =
                                      m_pqSurfaceActivation.SurfaceCarriesCommittedDescription(
                                          surface);
                                  if (carriesDescription &&
                                      !m_pqSurfaceActivation.CanRecordDescriptionUnsetIssued(
                                          settlement))
                                  {
                                    static_cast<void>(CancelVulkanSdrPresentationFeedback(
                                        presentationFeedbackId, binding));
                                    return failUnissuedReservation("CANNOT_RECORD_UNSET");
                                  }
                                  if (!IssueVulkanOwnedSdrUnset(binding))
                                  {
                                    static_cast<void>(CancelVulkanSdrPresentationFeedback(
                                        presentationFeedbackId, binding));
                                    return failUnissuedReservation("ISSUE_REJECTED");
                                  }
                                  const auto prior = m_pqSurfaceActivation.SdrDescriptionSettlement();
                                  const bool recorded = !carriesDescription && !prior
                                      ? true
                                      : prior
                                      ? m_pqSurfaceActivation.RebindDescriptionUnsetFeedback(settlement)
                                      : m_pqSurfaceActivation.RecordDescriptionUnsetIssued(settlement);
                                  if (!recorded)
                                  {
                                    m_pqSurfaceActivation.PoisonSurface(settlement.surface);
                                    return false;
                                  }
                                  sdrPresentationBinding = binding;
                                  KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO,
                                            "VULKAN-SDR-UNSET-PROBE result=ISSUED surface={} "
                                            "feedback={} rebind={}",
                                            surface.generation, presentationFeedbackId,
                                            prior.has_value());
                                  return true;
                                };
                            const auto beforeNativePresent =
                                [this, firstCandidatePresentation, prepareSdrForIssue,
                                 &sdrPresentationBinding, &descriptionTransitionForPresent,
                                 &attachedDescriptionForPresent,
                                 &descriptionMarshalledForPresent,
                                 &descriptionPresentOperation](
                                    const KODI::RENDERING::VULKAN::VulkanWaylandPresentOperationIdentity&
                                        presentOperation)
                                {
                                  const auto descriptionTransition =
                                      m_pqSurfaceActivation.Transition();
                                  if (descriptionTransition &&
                                      m_pqSurfaceActivation.Phase() ==
                                          VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED &&
                                      m_pqSurfaceActivationOwner)
                                  {
                                    const auto descriptionSnapshot =
                                        m_pqSurfaceActivationOwner->GetSnapshot();
                                    descriptionTransitionForPresent = *descriptionTransition;
                                    attachedDescriptionForPresent = descriptionSnapshot.identity;
                                    descriptionMarshalledForPresent =
                                        descriptionSnapshot.attachmentState ==
                                        WaylandCandidateImageDescriptionAttachmentState::MARSHALLED;
                                    descriptionPresentOperation = presentOperation;
                                  }
                                  return !firstCandidatePresentation ||
                                         prepareSdrForIssue(presentOperation, sdrPresentationBinding);
                                };
                            VulkanWaylandNativeFeedbackOwner feedbackOwner;
                            if (!firstCandidatePresentation)
                            {
                              feedbackOwner.beginIssue =
                                  [this, nativeTarget, presentationFeedbackId,
                                   presentOpportunityIdentity, genericSdrDiagnostics,
                                   pqReadiness, prepareSdrForIssue](const VulkanWaylandPresentOperationIdentity& operation,
                                                       bool& feedbackCreated)
                                  {
                                    if (!CheckRuntimeOwnerThread() || !nativeTarget ||
                                        !operation.IsValid() ||
                                        operation.surfaceGeneration != nativeTarget->surface.generation ||
                                        operation.swapchainGeneration != nativeTarget->swapchainGeneration ||
                                        operation.executionContext != nativeTarget->executionContext)
                                      return false;
                                    if (presentationFeedbackId != 0)
                                    {
                                      if (!m_prepareFramePresentationForTesting &&
                                          (GetPresentationSurfaceIdentity() != nativeTarget->surface ||
                                           PrepareFramePresentation(true, false, presentationFeedbackId) !=
                                               presentationFeedbackId))
                                        return false;
                                      feedbackCreated = true;
                                      const bool associated = AssociateRuntimePresentationFeedback(
                                          presentationFeedbackId, 0, presentOpportunityIdentity);
                                      if (genericSdrDiagnostics)
                                        KODI::UTILS::RecordFlightEvent(
                                            KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                            associated ? KODI::UTILS::FlightEvent::STATE : KODI::UTILS::FlightEvent::REJECT,
                                            associated ? 1 : 0,
                                            static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::FEEDBACK_ASSOCIATION_RESULT),
                                            {presentOpportunityIdentity, presentationFeedbackId, associated, 0});
                                      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                                          "VULKAN-NATIVE-PRESENT phase=FEEDBACK_ASSOCIATION "
                                          "presentationFeedbackId={} authority={} result={}",
                                          presentationFeedbackId, uint64_t{0}, associated ? "ASSOCIATED" : "NOT_FOUND");
                                      if (!associated)
                                        return false;
                                    }
                                    if (!ShouldIssueVulkanSdrUnset(pqReadiness))
                                      return true;
                                    std::optional<WaylandSdrPresentationBinding> binding;
                                    return prepareSdrForIssue(operation, binding);
                                  };
                              const auto* pqOutput = runtime->PqPresentationGraph()
                                                         ? runtime->PqPresentationGraph()->ReadyOutput()
                                                         : nullptr;
                              const auto rpuEvidence = pqOutput && videoPermit &&
                                                               videoPermit->feedbackId == presentationFeedbackId
                                                           ? MakeVulkanPqPresentationRpuEvidence(
                                                                 *pqOutput, presentationFeedbackId)
                                                           : std::nullopt;
                              feedbackOwner.finishIssue =
                                  [this, nativeTarget, presentationFeedbackId, rpuEvidence,
                                   presentationTarget = *presentationTarget,
                                   runtimeOwner = runtime->OwnerInstanceIdentity(),
                                   runtimeGeneration = runtime->Generation()](
                                      const VulkanWaylandPresentOperationIdentity& attempted,
                                      const VulkanWaylandPresentOperation& operation)
                                  {
                                    if (presentationFeedbackId == 0 || !attempted.IsValid() ||
                                        (operation.identity.IsValid() && operation.identity != attempted))
                                      return;
                                    if (rpuEvidence && operation.identity == attempted &&
                                        (operation.result == VK_SUCCESS || operation.result == VK_SUBOPTIMAL_KHR))
                                      static_cast<void>(m_pqRpuFeedbackJoin.RecordSubmitted(
                                          *rpuEvidence, attempted.surfaceGeneration));
                                    // A failed VkResult is not proof of non-enqueue. Preserve
                                    // enqueued and uncertain obligations for their exact feedback.
                                    if (operation.enqueue != VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED)
                                      return;
                                    if (nativeTarget)
                                    {
                                      const WaylandSdrPresentationBinding binding{
                                          presentationFeedbackId, nativeTarget->surface,
                                          runtimeOwner, runtimeGeneration, presentationTarget.generation,
                                          presentationTarget.identity, nativeTarget->swapchainGeneration,
                                          attempted.imageGeneration};
                                      if (CancelVulkanSdrPresentationFeedback(presentationFeedbackId, binding))
                                        static_cast<void>(ReconcileVulkanOwnedSdrPresentation(binding, false));
                                    }
                                    static_cast<void>(CancelRuntimePresentationFeedback(presentationFeedbackId, 0));
                                    if (!m_prepareFramePresentationForTesting)
                                      static_cast<void>(CancelUncommittedPresentationFeedback(presentationFeedbackId));
                                  };
                            }
                            auto outcome = runtime->PresentCompletedOutputForPresentationTarget(
                              presentationTarget->generation, presentationTarget->identity,
                              presentationFeedbackId, videoPermit,
                              {this, &CWinSystemWaylandVulkan::BeginVideoPresentationIssue,
                               &CWinSystemWaylandVulkan::FinishVideoPresentationIssue,
                               &CWinSystemWaylandVulkan::ValidateVideoPresentationIssue,
                               &CWinSystemWaylandVulkan::CancelVideoPresentationIssue,
                               decisionIdentity, static_cast<uint16_t>(pqReadiness)},
                              presentOpportunityIdentity,
                              firstCandidatePresentation && firstCandidateSdrBinding
                                  ? &*firstCandidateSdrBinding
                                  : nullptr,
                              beforeNativePresent, {}, feedbackOwner, !firstCandidatePresentation);
                            if (outcome.presentation ==
                                    VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
                                descriptionTransitionForPresent && attachedDescriptionForPresent &&
                                descriptionMarshalledForPresent &&
                                descriptionPresentOperation)
                            {
                              const auto& transition = *descriptionTransitionForPresent;
                              const auto& description = *attachedDescriptionForPresent;
                              const auto& operation = *descriptionPresentOperation;
                              const bool identityMatches =
                                  *descriptionMarshalledForPresent &&
                                  description == transition.description && transition.IsValid() &&
                                  transition.target.surface == presentationTarget->identity.surface &&
                                  transition.target.drawable == presentationTarget->identity.drawable &&
                                  operation.IsValid() &&
                                  operation.surfaceGeneration == transition.target.surface.generation &&
                                  operation.swapchainGeneration ==
                                      transition.target.swapchainGeneration &&
                                  operation.executionContext == transition.target.executionContext &&
                                  nativeTarget &&
                                  nativeTarget->surface == transition.target.surface &&
                                  nativeTarget->drawable == transition.target.drawable &&
                                  nativeTarget->presentationGeneration ==
                                      transition.target.presentationGeneration &&
                                  nativeTarget->swapchainGeneration ==
                                      transition.target.swapchainGeneration &&
                                  presentationFeedbackId != 0;
                              // This witness is emitted after the attempt returns. Join it to
                              // reason 100 by (surface generation, swapchain generation,
                              // present serial); a successful vkQueuePresentKHR is the WSI commit
                              // edge that consumes the Wayland surface's pending description.
                              if (KODI::UTILS::FlightRecorderIsEnabled())
                              {
                                KODI::UTILS::RecordFlightEvent(
                                    KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                    KODI::UTILS::FlightEvent::STATE,
                                    static_cast<uint16_t>(identityMatches),
                                    static_cast<uint16_t>(KODI::UTILS::FlightWaylandOutputDiagnosticReason::
                                                             IMAGE_DESCRIPTION_PRESENT_BINDING),
                                    {operation.serial, presentationFeedbackId,
                                     operation.surfaceGeneration, operation.swapchainGeneration,
                                     transition.description.runtimeCandidate.value,
                                     transition.description.runtimeGeneration,
                                     transition.description.outputPolicy.authorityIdentity,
                                     transition.description.outputPolicy.generation,
                                     transition.description.capabilityGeneration,
                                     transition.target.surface.generation,
                                     transition.target.drawable.value,
                                     transition.target.presentationGeneration});
                                KODI::UTILS::RecordFlightEvent(
                                    KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                                    KODI::UTILS::FlightEvent::STATE,
                                    static_cast<uint16_t>(identityMatches),
                                    static_cast<uint16_t>(KODI::UTILS::FlightWaylandOutputDiagnosticReason::
                                                             IMAGE_DESCRIPTION_PRESENT_BINDING_DETAILS),
                                    {operation.serial, presentationFeedbackId,
                                     operation.surfaceGeneration, operation.swapchainGeneration,
                                     description.colorManagerOwnerIdentity,
                                     description.capabilityGlobalName,
                                     description.capabilityBindingGeneration,
                                     description.capabilityGeneration,
                                     description.surface.generation, description.drawable.value,
                                     transition.target.presentationGeneration,
                                     transition.target.swapchainGeneration});
                              }
                            }
                            if (sdrPresentationBinding &&
                                outcome.presentation !=
                                    VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
                            {
                              static_cast<void>(CancelVulkanSdrPresentationFeedback(
                                  sdrPresentationBinding->feedbackId, *sdrPresentationBinding));
                              static_cast<void>(ReconcileVulkanOwnedSdrPresentation(
                                  *sdrPresentationBinding, false));
                            }
                            else if (!sdrPresentationBinding &&
                                     outcome.presentation !=
                                         VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
                                     HasOpenVulkanSdrReservation(
                                         presentationTarget->identity.surface))
                            {
                              // The native-present hook did not issue an unset for this attempt.
                              // An unissued reservation has no native side effect, so keep it
                              // for the next SDR submission; supersession and surface teardown
                              // remain its terminal boundaries.
                              KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGINFO,
                                        "VULKAN-SDR-UNSET-PROBE result=RESERVATION_KEPT "
                                        "reason=PRESENT_NOT_SUBMITTED disposition={} surface={}",
                                        static_cast<int>(outcome.presentation),
                                        presentationTarget->identity.surface.generation);
                            }
                            if (outcome.presentation ==
                                    VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                                        SUBMITTED &&
                                outcome.submittedSourceLessPqOutput &&
                                steadyStateGuiOnlyPqRuntime() == runtime)
                            {
                              const auto currentTargets =
                                  GetPresentationTargetAuthority().Snapshot();
                              if (currentTargets.active && !currentTargets.preparing &&
                                  currentTargets.active->generation ==
                                      presentationTarget->generation &&
                                  currentTargets.active->identity ==
                                      presentationTarget->identity &&
                                  currentTargets.active->lifecycle ==
                                      KODI::VIDEO::PresentationTargetLifecycle::ACTIVE)
                                static_cast<void>(runtime->ProgressGuiOnlyCompositionAfterPqTake(
                                    outcome.submittedPqOutputHandle,
                                    outcome.submittedPqPublicationGeneration,
                                    currentTargets.active->generation.value,
                                    currentTargets.active->identity,
                                    presentOpportunityIdentity));
                            }
                            return outcome.presentation;
                          })();
      if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
          m_latchWindowTarget && latchWindowSource &&
          m_latchWindowTarget->source == *latchWindowSource)
        m_latchWindowTarget->submitted = true;
      // Report the result against the exact source-less publication selected by the shared
      // target-qualified presenter, regardless of which legitimate owner route published it.
      // A PresentRender identity here identifies this presentation decision only; publication
      // provenance is recorded separately by ProgressNativeFrameWork and is never synthesized.
      const auto* const sourceLessPresentedOutput =
          runtime->PqPresentationGraph() ? runtime->PqPresentationGraph()->ReadyOutput() : nullptr;
      if (sourceLessPresentedOutput && sourceLessPresentedOutput->IsValid() &&
          !sourceLessPresentedOutput->videoSourceIdentity &&
          sourceLessPresentedOutput->candidate == runtime->OwnerInstanceIdentity() &&
          sourceLessPresentedOutput->runtimeGeneration == runtime->Generation())
      {
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
            KODI::UTILS::FlightEvent::STATE,
            static_cast<uint16_t>(disposition),
            static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::
                                      PUBLICATION_TARGET_PRESENTER_RESULT),
            {presentOpportunityIdentity, runtime->OwnerInstanceIdentity().value,
             runtime->Generation(), sourceLessPresentedOutput->view.handle.poolGeneration,
             sourceLessPresentedOutput->view.handle.slot,
             sourceLessPresentedOutput->view.handle.slotGeneration,
             sourceLessPresentedOutput->view.handle.targetGeneration,
             sourceLessPresentedOutput->view.handle.imageGeneration,
             presentationFeedbackId, static_cast<uint64_t>(pqReadiness),
             static_cast<uint64_t>(m_pqSurfaceActivation.Phase()),
             static_cast<uint64_t>(runtime->PqPresentationGraph() &&
                                   runtime->PqPresentationGraph()->IsPending())});

      }
      if (KODI::UTILS::FlightRecorderIsEnabled())
      {
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
            disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED
                ? KODI::UTILS::FlightEvent::SUBMIT
                : disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED
                      ? KODI::UTILS::FlightEvent::REJECT
                      : KODI::UTILS::FlightEvent::DEFER,
            static_cast<uint16_t>(disposition), 273,
            {runtime->OwnerInstanceIdentity().value, runtime->Generation(),
             selectedPqOutput.facts[0], selectedPqOutput.facts[1],
             selectedPqOutput.facts[2], selectedPqOutput.ticketIdentity,
             selectedPqOutput.facts[6],
             videoPermit ? videoPermit->identity.value : 0,
             presentationFeedbackId, static_cast<uint64_t>(pqReadiness),
             static_cast<uint64_t>(m_pqSurfaceActivation.Phase()),
             static_cast<uint64_t>(runtime->WaylandTarget() &&
                                   runtime->WaylandTarget()->Target().IsReady())});
      }
      // Snapshot the already-submitted PQ output before the presentation executor
      // can retire its lease. Feedback remains the only physical-presentation evidence.
      if (firstCandidatePresentation &&
          disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
          presentationFeedbackId != 0 && runtime->PqPresentationGraph())
      {
        const auto witness = runtime->PqPresentationGraph()->SubmittedRpuEvidence();
        const auto surface = GetPresentationSurfaceIdentity();
        if (witness && surface && surface->IsValid() &&
            witness->feedbackId == presentationFeedbackId)
          static_cast<void>(m_pqRpuFeedbackJoin.RecordSubmitted(*witness, surface->generation));
      }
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
          // Gamescope PQ is certified by the native WSI transport, not by a Kodi-owned
          // Wayland image description. FIRST_PRESENT_READY already checked the live
          // Gamescope certificate, target, video output and exact FPA before the native
          // issue. Reconcile that route with its actual submitted feedback authority;
          // do not manufacture an image-description transition or physical PRESENTED.
          const auto* const waylandTarget = runtime->WaylandTarget();
          const auto* const preparedGamescope =
              waylandTarget && waylandTarget->PreparedGamescopePqAuthority()
                  ? &*waylandTarget->PreparedGamescopePqAuthority()
                  : nullptr;
          const auto& gamescopeCertificate = runtime->PreparedGamescopePqSignalCertificate();
          const bool gamescopeFirstPresentSubmitted =
              !transition && !m_pqSurfaceActivation.HasTransition() &&
              !m_pqSurfaceActivationOwner && firstCandidatePresentation &&
              firstFeedbackAssociated && firstAttemptRecorded && presentationFeedbackId != 0 &&
              m_claimedFirstPresentationAuthority && preparedGamescope && gamescopeCertificate &&
              m_runtimeController &&
              m_claimedFirstPresentationAuthority->candidateRuntime.runtimeGeneration ==
                  runtime->Generation() &&
              m_claimedFirstPresentationAuthority->candidateTarget.generation ==
                  presentationTarget->generation &&
              m_claimedFirstPresentationAuthority->candidateTarget.identity ==
                  presentationTarget->identity;
          if (gamescopeFirstPresentSubmitted)
          {
            // MarkFirstPresentationSubmitted above retains the FPA and its exact feedback
            // provenance until genuine compositor feedback; there is no Kodi description
            // owner or activation transition to settle for Gamescope.
            CLog::Log(LOGINFO,
                      "VULKAN-PQ-ACTIVATION phase=GAMESCOPE_FIRST_PRESENT_SUBMITTED "
                      "candidate={} runtimeGeneration={} feedbackId={} "
                      "presentationGeneration={} next=WAYLAND_PRESENTATION_FEEDBACK",
                      runtime->OwnerInstanceIdentity().value, runtime->Generation(),
                      presentationFeedbackId, presentationTarget->generation.value);
          }
          else if (transition && m_pqSurfaceActivation.MarkFirstPresentationSubmitted(*transition))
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
            // vkQueuePresentKHR already accepted this image. Preserve SUBMITTED as the
            // factual native result; FailPqSurfaceActivation requests terminal shutdown.
            // Rewriting it as DEFER_SURFACE_COMMIT would imply no commit took place and
            // could incorrectly cancel or reassign its outstanding feedback.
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

  const bool hasPendingFpa = m_runtimeController &&
                             m_runtimeController->PendingFirstPresentationAuthority().has_value();
  // A nonblocking WSI acquire that returns NO_IMAGE has no buffer commit to complete a newly
  // requested callback. In exact steady state only, retain that callback and commit callback
  // state without a buffer. This schedules one compositor-paced retry opportunity; it does not
  // submit, publish, or grant authority. First presentation and replacement remain fail-closed.
  // The callback just armed by this exact native opportunity is enough to schedule the
  // first no-image retry. Requiring a *previously completed* callback here makes the
  // retry unreachable after an ordinary NONE path canceled the prior callback.
  const bool exactSteadyStateNativeCallback =
      armNativeFrameCallback && !firstCandidatePresentation && !hasPendingFpa &&
      m_runtimeController &&
      m_runtimeController->CurrentState() ==
          VulkanRuntimeGenerationState::State::ACTIVE &&
      m_runtimeController->IsActive() && !m_runtimeController->ActivationPhase() &&
      !m_runtimeController->StagedExecutionRuntime() &&
      m_runtimeController->FirstPresentationPromotionConsumed() && runtime && runtime->IsActive() &&
      runtime == m_runtimeController->CurrentExecutionRuntime() && presentation.active &&
      !presentation.preparing && presentationTarget &&
      presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      presentation.active->generation == presentationTarget->generation &&
      presentation.active->identity == presentationTarget->identity &&
      runtime->OutputPresentationTargetGeneration() == presentation.active->generation.value &&
      runtime->OutputPresentationTargetIdentity() == presentation.active->identity &&
      runtime->WaylandTarget() && runtime->WaylandTarget()->Target().IsReady() &&
      runtime->WaylandTarget()->Target().Identity().presentationGeneration ==
          presentation.active->generation.value &&
      runtime->WaylandTarget()->Target().Identity().surface == presentation.active->identity.surface &&
      runtime->WaylandTarget()->Target().Identity().drawable ==
          presentation.active->identity.drawable &&
      !m_pqSurfaceActivation.HasTransition();
  bool retryAfterFrameCallback =
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                         WAITING_FOR_FRAME_CALLBACK && exactSteadyStateNativeCallback;
  bool presentationFeedbackCancelledForCallbackRetry{};
  if (retryAfterFrameCallback && presentationFeedbackId != 0 &&
      !(m_cancelUncommittedPresentationFeedbackForTesting
            ? m_cancelUncommittedPresentationFeedbackForTesting(presentationFeedbackId)
            : !firstCandidatePresentation || CancelUncommittedPresentationFeedback(presentationFeedbackId)))
  {
    // Ordinary feedback is still only a reserved ID at this boundary. First-present
    // requests retain their existing exact uncommitted-request cancellation contract.
    // The injected test seam also observes retirement of the no-image opportunity.
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "WAYLAND-VULKAN callback-only retry rejected: uncommitted presentation feedback {} "
        "could not be cancelled",
        presentationFeedbackId);
    retryAfterFrameCallback = false;
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
  }
  else if (retryAfterFrameCallback && presentationFeedbackId != 0)
    presentationFeedbackCancelledForCallbackRetry = true;
  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                         WAITING_FOR_FRAME_CALLBACK && !retryAfterFrameCallback &&
      !retryFirstCandidateAfterFrameCallback)
  {
    // First-present, candidate and replacement paths cannot borrow the steady-state retry edge.
    // Retain the old fail-closed no-submission behaviour for those cases.
    disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE;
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
  const char* presenterReason =
      retryFirstCandidateAfterFrameCallback ? "WAITING_FOR_FIRST_CANDIDATE_OUTPUT" :
      latchWindowHeld ? "HOLDING_FOR_LATCH_WINDOW" :
      retryAfterFrameCallback ? "WAITING_FOR_WSI_IMAGE_FRAME_CALLBACK" :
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

  // Emit a compact causal decision only for the first-presentation/deferred boundary. The
  // result names the first observed caller gate; reason 119 separately records whether the
  // exact runtime actually entered its PQ presentation owner.
  if (genericSdrDiagnostics &&
      (firstCandidatePresentation || retryAfterFrameCallback ||
       retryFirstCandidateAfterFrameCallback ||
       disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                         WAITING_FOR_FRAME_CALLBACK ||
       disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT))
  {
    using Decision = KODI::UTILS::FlightWaylandPresenterDecision;
    Decision decision = Decision::OTHER;
    if (!runtime && presentation.active)
      decision = Decision::ACTIVE_RUNTIME_MISSING;
    else if (retryFirstCandidateAfterFrameCallback)
      decision = Decision::FIRST_CANDIDATE_OUTPUT_CALLBACK_RETRY;
    else if (retryAfterFrameCallback)
      decision = Decision::WSI_ACQUIRE_NO_IMAGE_CALLBACK_RETRY;
    else if (pqReadiness == PqFrameReadiness::WAITING)
      decision = Decision::PQ_READINESS_WAITING;
    else if (pqReadiness == PqFrameReadiness::FAILED_CLOSED)
      decision = Decision::PQ_READINESS_FAILED_CLOSED;
    else if (firstCandidatePresentation && presentationFeedbackId == 0)
      decision = Decision::FIRST_FEEDBACK_MISSING;
    else if (firstCandidatePresentation && !firstFeedbackAssociatedForTrace)
      decision = Decision::FIRST_FEEDBACK_ASSOCIATION_REJECTED;
    else if (disposition ==
             VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
      decision = Decision::NATIVE_SUBMITTED;
    else if (disposition ==
             VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED)
      decision = Decision::RUNTIME_PRESENTATION_FAILED;
    else if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::
                 WAITING_FOR_FRAME_CALLBACK)
      decision = Decision::OTHER;
    else if (disposition ==
                 VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT &&
             m_pqSurfaceActivation.ShouldDeferSurfaceCommit(
                 GetPresentationSurfaceIdentity().value_or(PresentationSurfaceIdentity{})))
      decision = Decision::ACTIVATION_COMMIT_BARRIER;
    else if (disposition ==
             VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT)
      decision = Decision::RUNTIME_PRESENTATION_DEFERRED;

    const uint64_t callbackRequestId = FrameCallbackTraceGeneration();
    const auto transition = m_pqSurfaceActivation.Transition();
    const auto activePermit = pqPresentation ? pqPresentation->ActivePermit()
                                             : std::optional<KODI::VIDEO::VideoPresentationPermit>{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        decision == Decision::ACTIVATION_COMMIT_BARRIER
            ? KODI::UTILS::FlightEvent::DEFER : KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(decision), 264,
        {runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0,
         transition ? transition->target.surface.generation : target.surface.generation,
         transition ? transition->target.drawable.value : target.drawable.value,
         transition ? transition->target.presentationGeneration : targetGeneration,
         static_cast<uint64_t>(m_pqSurfaceActivation.Phase()), callbackRequestId,
         presentationFeedbackId, selectedPqOutput.facts[0],
         selectedPqOutput.facts[1],
         activePermit ? activePermit->identity.value : 0,
         static_cast<uint64_t>(m_pqSurfaceActivation.IsPoisonedSurface(target.surface))});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED
            ? KODI::UTILS::FlightEvent::SUBMIT
            : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(decision), 117,
        {videoPresentation.valid ? videoPresentation.identity.epoch : 0,
         videoPresentation.valid ? videoPresentation.identity.sequence : 0,
         videoPresentation.valid ? videoPresentation.identity.timelineGeneration : 0,
         videoPresentation.workTicket
             ? videoPresentation.workTicket->identity.authorityGeneration : 0,
         videoPresentation.workTicket ? videoPresentation.workTicket->identity.value : 0,
         runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0, targetGeneration, swapchainGeneration,
         presentationFeedbackId, callbackRequestId,
         static_cast<uint64_t>(pqReadiness) |
             (static_cast<uint64_t>(disposition) << 8U) |
             (static_cast<uint64_t>(firstCandidatePresentation) << 16U) |
             (static_cast<uint64_t>(HasFrameCallbackTraceRequest()) << 17U) |
             (static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 18U) |
             (static_cast<uint64_t>(firstFeedbackAssociatedForTrace) << 19U)});
  }
  // Correlate the WSI-owned surface commit with the exact native present feedback/target. This
  // Kodi-local ID is not a compositor wl_surface commit serial (Vulkan WSI does not expose one).
  if (KODI::UTILS::FlightRecorderIsEnabled() &&
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
      presentationFeedbackId != 0)
  {
    const auto surface = GetPresentationSurfaceIdentity();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT, 2,
        118,
        {NextSurfaceCommitTraceIdentity(), surface ? surface->generation : 0,
         targetGeneration, swapchainGeneration, presentationFeedbackId,
         runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0, selectedPqOutput.facts[0],
         selectedPqOutput.facts[1], selectedPqOutput.facts[2],
         FrameCallbackTraceGeneration(),
         KODI::UTILS::CurrentFlightApplicationIteration()});
  }
  if (KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG))
  {
    std::string presenterKey =
        std::to_string(videoPresentation.valid) + ":" +
        std::to_string(videoPresentation.identity.epoch) + ":" +
        std::to_string(videoPresentation.identity.sequence) + ":" +
        std::to_string(videoPresentation.identity.timelineGeneration) + ":" +
        videoPresentation.handle.ToString() + ":" +
        std::to_string(runtime ? runtime->OwnerInstanceIdentity().value : 0) + ":" +
        std::to_string(runtime ? runtime->Generation() : 0) + ":" +
        std::to_string(targetGeneration) + ":" + std::to_string(target.drawable.value) + ":" +
        std::to_string(swapchainGeneration) + ":" + std::to_string(static_cast<int>(pqReadiness)) +
        ":" + std::to_string(static_cast<int>(disposition)) + ":" +
        std::to_string(selectedPqOutput.facts[6]) + ":" + std::to_string(selectedPqOutput.facts[1]);
    if (presenterKey != m_lastPresentRenderDiagnostic)
    {
      const bool activePhysicalTarget =
          presentation.active && selectedTarget &&
          presentation.active->identity == selectedTarget->identity &&
          presentation.active->generation == selectedTarget->generation;
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::PRESENTATION, LOGDEBUG,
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
          runtime ? runtime->OwnerInstanceIdentity().value : 0, runtime ? runtime->Generation() : 0,
          exactExecution, activePhysicalTarget,
          presentation.active ? presentation.active->generation.value : 0,
          presentation.preparing ? presentation.preparing->generation.value : 0,
          target.surface.generation, target.drawable.value, targetGeneration, swapchainGeneration,
          runtime && runtime->VideoGraphForExecution(), runtime && runtime->GuiGraph(),
          selectedPqOutput.available, selectedPqOutput.facts[0], selectedPqOutput.facts[1],
          selectedPqOutput.facts[2], selectedPqOutput.facts[6],
          pqPresentation && pqPresentation->IsPending(), hasPendingFpa, presentationFeedbackId,
          firstCandidatePresentation ? "EXACT_FPA" : "NONE", static_cast<int>(disposition),
          presenterReason);
      m_lastPresentRenderDiagnostic = std::move(presenterKey);
    }
  }

  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH WAYLAND_PRESENT_DISPOSITION status={} "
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

  // Only a native WSI submission attaches a new presentable buffer. A NONE result may
  // commit unrelated surface state below, but that does not establish a frame-callback
  // pacing obligation. Revoke the newly armed hint before that metadata-only commit.
  // Never replace native presentation feedback or WSI-release ownership with this hint.
  if (armNativeFrameCallback &&
      disposition != VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
      !retryAfterFrameCallback && !retryFirstCandidateAfterFrameCallback)
  {
    if (m_cancelFrameCallbackForTesting)
      m_cancelFrameCallbackForTesting();
    else
      CancelUncommittedNativeFrameCallback();
  }

  if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE ||
      retryAfterFrameCallback)
  {
    const auto commitSurface = GetPresentationSurfaceIdentity();
    const auto issuedUnset = m_pqSurfaceActivation.SdrDescriptionSettlement();
    if (ShouldDeferSdrNonSubmissionCommit(
            commitSurface && HasOpenVulkanSdrReservation(*commitSurface),
            commitSurface.value_or(PresentationSurfaceIdentity{}), issuedUnset))
    {
      // Only an issued, unsettled unset is buffered surface state. A callback-only/retry commit
      // here could consume it without its SDR frame, so skip the commit. An unissued
      // reservation buffers nothing and must not block retry commits (shutdown drains on them).
      disposition = VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT;
    }
    else
    {
      if (m_commitMainSurfaceForTesting)
        m_commitMainSurfaceForTesting();
      else
      {
        GetMainSurface().commit();
        GetConnection()->GetDisplay().flush();
        if (KODI::UTILS::FlightRecorderIsEnabled())
        {
          const auto surface = GetPresentationSurfaceIdentity();
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT,
              retryFirstCandidateAfterFrameCallback ? 4 : retryAfterFrameCallback ? 3 : 1,
              118, {NextSurfaceCommitTraceIdentity(), surface ? surface->generation : 0,
                    FrameCallbackTraceGeneration(), HasFrameCallbackTraceRequest(),
                    KODI::UTILS::CurrentFlightApplicationIteration(),
                    presentOpportunityIdentity});
        }
      }
    }
  }

  if (deferGuiOnlyReadyOutputCallbackPacing &&
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
  {
    // The native output/surface commit above is now independent of the outstanding callback.
    // Consume/re-arm the callback afterward; this preserves its production-pacing role without
    // inserting a refresh interval before an already-ready publication can be presented.
    const uint64_t callbackPacingStartNs = KODI::UTILS::FlightRecorderIsEnabled()
                                               ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                                               : 0;
    static_cast<void>(PrepareRuntimeFramePresentation(false, false,
                                                      presentOpportunityIdentity));
    if (callbackPacingStartNs != 0 && guiOnlyCallbackPacingVideo.IsCurrent())
    {
      const uint64_t callbackPacingEndNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
          KODI::UTILS::FlightEvent::SPAN_END, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::PQ_FRAME_CALLBACK_PACING),
          {guiOnlyCallbackPacingVideo.identity.epoch,
           guiOnlyCallbackPacingVideo.identity.sequence,
           guiOnlyCallbackPacingVideo.identity.timelineGeneration,
           guiOnlyCallbackPacingVideo.workTicket
               ? guiOnlyCallbackPacingVideo.workTicket->identity.authorityGeneration : 0,
           guiOnlyCallbackPacingVideo.workTicket
               ? guiOnlyCallbackPacingVideo.workTicket->identity.value : 0,
           runtime ? runtime->OwnerInstanceIdentity().value : 0,
           runtime ? runtime->Generation() : 0,
           callbackPacingEndNs - callbackPacingStartNs, 1, 0, 0, 0});
    }
  }

  // A steady-state pass that submitted nothing is waiting on an event this owner does not
  // produce: the next output publication or the previous submission's presentation feedback.
  // Report it so the application owner can wait for work instead of re-running the render path.
  // Activation, replacement, first presentation and callback retries are excluded: those
  // advance owner-thread state on every pass and must not be slowed.
  const bool steadyStateIdlePass =
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::NONE &&
      runtime != nullptr && !firstCandidatePresentation && !retryAfterFrameCallback &&
      !retryFirstCandidateAfterFrameCallback && m_runtimeController &&
      m_runtimeController->CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
      m_runtimeController->LatestRequestedGeneration() <=
          m_runtimeController->AdmittedGeneration();
  // A pass that reached native submission creates a presentation-feedback request; when that
  // submission is refused the output is ready and only the previous feedback is outstanding.
  // Without one, the pass never had an output to submit and is waiting for it to be published.
  // A held output is ready and released at a known time, which nothing else signals.
  // SDR output still executing under its lease is not ready, whatever the feedback request says:
  // it becomes presentable when the GPU completes it, well before the next feedback. Waiting for
  // feedback there defers its reconcile and submission by a refresh, and with one output target
  // the next composition with it, which halves the frame rate until the pass order shifts back.
  const bool sdrOutputInFlight = pqReadiness == PqFrameReadiness::NOT_PQ && runtime &&
                                 runtime->OutputGraph() &&
                                 runtime->OutputGraph()->Executor().HasOutputLease();
  // The earlier composition stage has exactly the same GPU-progress dependency.
  // A reserved feedback ID does not turn that dependency into compositor feedback.
  // Preserve all activation/replacement and non-SDR scheduling paths.
  const bool sdrCompositionInFlight = steadyStateIdlePass &&
      pqReadiness == PqFrameReadiness::NOT_PQ && videoLayer && steadyStateNormalVideoGuiRuntime() == runtime &&
      runtime->CompositionGraph()->Executor().HasPendingCompletionToken();
  // A missing video publication alone is not a producer-wait certificate.
  // Require an empty scheduler and exclude all independently owned runtime work.
  KODI::UTILS::RenderEligibilityProbe probe;
  uint64_t producerObservationStatus = 0;
  KODI::UTILS::FlightVideoWorkIdentity producerWorkIdentity{};
  bool producerFactsObserved = false;
  uint64_t producerFactFlags = 0;
  uint64_t producerPendingTicketAuthority = 0;
  uint64_t producerPendingTicketValue = 0;
  const bool videoAdmissionIdle = [&]()
  {
    using Predicate = KODI::UTILS::FlightProducerWaitPredicate;
    if (!probe.Check(steadyStateIdlePass, "not-steady-idle", Predicate::STEADY_STATE_RUNTIME) ||
        !probe.Check(!rendered, "rendered-this-pass", Predicate::NO_GUI_RENDER) ||
        !probe.Check(videoLayer, "no-video-layer", Predicate::VIDEO_LAYER) ||
        !probe.Check(!latchWindowHeld, "latch-held", Predicate::NO_RELEASE_LATCH) ||
        !probe.Check(!sdrOutputInFlight, "output-in-flight", Predicate::NO_SDR_OUTPUT_IN_FLIGHT) ||
        !probe.Check(presentationFeedbackId == 0, "feedback-pending",
                     Predicate::NO_PRESENTATION_FEEDBACK_PENDING) ||
        !probe.Check(progressionCallsThisOpportunity == 0, "progression-performed",
                     Predicate::NO_PROGRESSION_PERFORMED) ||
        !probe.Check(m_renderManager != nullptr, "no-render-manager",
                     Predicate::RENDER_MANAGER_PRESENT) ||
        !probe.Check(steadyStateNormalVideoGuiRuntime() == runtime, "runtime-mismatch",
                     Predicate::QUALIFIED_RUNTIME_MATCH) ||
        !probe.Check(m_renderManager->CanWaitForVideoProducer(), "scheduler-refused",
                     Predicate::SCHEDULER_PERMITS_WAIT) ||
        !probe.Check(!runtime->HasPresentedVideoFrame(), "video-already-presented",
                     Predicate::VIDEO_NOT_ALREADY_PRESENTED))
      return false;

    const auto targets = GetPresentationTargetAuthority().Snapshot();
    if (!probe.Check(!targets.preparing, "target-preparing", Predicate::NO_TARGET_PREPARING) ||
        !probe.Check(!targets.retiring, "target-retiring", Predicate::NO_TARGET_RETIRING))
      return false;

    const auto producer = runtime->VideoGraph()->ObserveProducerState();
    producerObservationStatus = static_cast<uint64_t>(producer.status);
    if (!probe.Check(
            producer.status ==
                KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED,
            "producer-observation-unavailable", Predicate::PRODUCER_OBSERVATION_ACQUIRED) ||
        !probe.Check(producer.facts.has_value(), "producer-facts-unavailable",
                     Predicate::PRODUCER_FACTS_AVAILABLE))
      return false;

    const auto& facts = *producer.facts;
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      producerFactsObserved = true;
      producerWorkIdentity = facts.flightIdentity;
      producerFactFlags = static_cast<uint64_t>(facts.producerTransactionActive) |
                          (static_cast<uint64_t>(facts.outstandingPreparationResource) << 1) |
                          (static_cast<uint64_t>(facts.pendingSubmission) << 2) |
                          (static_cast<uint64_t>(facts.pendingBobOperation) << 3) |
                          (static_cast<uint64_t>(facts.preparedRead) << 4) |
                          (static_cast<uint64_t>(facts.outstandingReadOwnership) << 5) |
                          (static_cast<uint64_t>(facts.pendingWorkTicket.has_value()) << 6) |
                          (static_cast<uint64_t>(facts.preparedCandidateTicket.has_value()) << 7);
      if (facts.pendingWorkTicket)
      {
        producerPendingTicketAuthority = facts.pendingWorkTicket->identity.authorityGeneration;
        producerPendingTicketValue = facts.pendingWorkTicket->identity.value;
      }
    }
    if (!probe.Check(!facts.producerTransactionActive, "producer-transaction",
                     Predicate::NO_PRODUCER_TRANSACTION) ||
        !probe.Check(!facts.pendingSubmission, "pending-submission",
                     Predicate::NO_PENDING_SUBMISSION) ||
        !probe.Check(!facts.pendingBobOperation, "pending-bob", Predicate::NO_PENDING_BOB) ||
        !probe.Check(!facts.preparedRead, "prepared-read", Predicate::NO_PREPARED_READ) ||
        !probe.Check(!facts.pendingWorkTicket, "pending-work-ticket",
                     Predicate::NO_PENDING_WORK_TICKET) ||
        !probe.Check(!facts.preparedCandidateTicket, "prepared-candidate",
                     Predicate::NO_PREPARED_CANDIDATE_TICKET) ||
        !probe.Check(!facts.outstandingReadOwnership, "read-ownership",
                     Predicate::NO_OUTSTANDING_READ_OWNERSHIP) ||
        !probe.Check(!facts.outstandingPreparationResource, "preparation-resource",
                     Predicate::NO_OUTSTANDING_PREPARATION_RESOURCE))
      return false;

    const auto* coordinator = runtime->FrameCoordinator();
    if (!probe.Check(coordinator != nullptr, "no-coordinator", Predicate::COORDINATOR_PRESENT) ||
        !probe.Check(coordinator->State() ==
                         KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::COMPLETE,
                     "coordinator-incomplete", Predicate::COORDINATOR_COMPLETE) ||
        !probe.Check(!coordinator->HasQueuedVideoGuiTransaction(), "queued-composition",
                     Predicate::NO_QUEUED_VIDEO_GUI_TRANSACTION) ||
        !probe.Check(!coordinator->HasPendingSdrOutputFlight(), "pending-sdr-flight",
                     Predicate::NO_PENDING_SDR_FLIGHT))
      return false;

    return probe.Check(static_cast<bool>(runtime->Foundation()), "no-foundation",
                       Predicate::FOUNDATION_PRESENT) &&
           probe.Check(runtime->IsSharedFoundationQuiescent(), "foundation-busy",
                       Predicate::FOUNDATION_QUIESCENT) &&
           probe.Check(runtime->ObserveOutstandingOwnership().Empty(), "outstanding-ownership",
                       Predicate::NO_OUTSTANDING_OWNERSHIP) &&
           probe.Check(!runtime->OutputGraph()->Publication().Current().has_value(),
                       "output-publication-present", Predicate::NO_OUTPUT_PUBLICATION);
  }();

  static thread_local KODI::UTILS::RenderEligibilityCounters
      runtimeEligibility{"producer-runtime"};
  runtimeEligibility.Record(probe.Reason());

  if (steadyStateIdlePass && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto appIteration = KODI::UTILS::CurrentFlightApplicationIteration();
    const auto runtimeOwner = runtime ? runtime->OwnerInstanceIdentity().value : 0;
    const auto runtimeGeneration = runtime ? runtime->Generation() : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION,
        videoAdmissionIdle ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        videoAdmissionIdle ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY),
        {KODI::UTILS::NextFlightDiagnosticIdentity(), appIteration, runtimeOwner,
         runtimeGeneration, probe.EvaluatedMask(), probe.PassedMask(),
         probe.FirstFailedPredicate(), presentationFeedbackId, progressionCallsThisOpportunity,
         producerObservationStatus,
         producerFactsObserved ? producerWorkIdentity.workGeneration : 0,
         producerFactsObserved ? producerWorkIdentity.sourceSequence : 0});
    if (producerFactsObserved)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
          producerObservationStatus,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_SCHEDULER_ELIGIBILITY),
          {appIteration, runtimeOwner, runtimeGeneration, producerWorkIdentity.sourceEpoch,
           producerWorkIdentity.sourceSequence, producerWorkIdentity.timelineGeneration,
           producerPendingTicketAuthority, producerPendingTicketValue,
           producerWorkIdentity.workGeneration, producerFactFlags,
           producerWorkIdentity.executionContextGeneration,
           producerWorkIdentity.targetGeneration});
  }

  // A reserved feedback ID is not an issued request. Only replace the historical
  // wait when the exact current picture was presented, the next selection was
  // accepted as EARLY, and all independently owned GPU work is accounted for.
  using SelectionQualification = KODI::UTILS::FlightVideoSelectionWaitQualification;
  SelectionQualification selectionQualification = SelectionQualification::NOT_ELIGIBLE_PASS;
  auto selectionDeadlineFailure =
      KODI::WINDOWING::WAYLAND::EarlyVideoSelectionDelayFailure::NONE;
  const bool earlyVideoSelectionIdle = [&]()
  {
    if (!steadyStateIdlePass || rendered || !videoLayer || !frameCallbackReady ||
        latchWindowHeld || sdrOutputInFlight || sdrCompositionInFlight ||
        sdrPresentationAttemptedDuringProgression || !m_renderManager ||
        steadyStateNormalVideoGuiRuntime() != runtime || m_runtimeRecipeUpdatePending ||
        presentation.preparing || presentation.retiring ||
        (m_latchWindowTarget && !m_latchWindowTarget->submitted))
      return false;

    // Only an issued request is a feedback obligation. The reservation's
    // presence or absence is irrelevant to the early-selection certificate.
    selectionQualification = SelectionQualification::COMPOSITOR_WORK_PENDING;
    if (OutstandingNativePresentationFeedbackCount() != 0 || HasFrameCallbackTraceRequest())
      return false;

    selectionQualification = SelectionQualification::NO_EXACT_EARLY_SELECTION;
    const auto source = runtime->PresentedVideoSourceIdentity();
    if (!source)
      return false;
    const auto timing = m_renderManager->ConsumeEarlyVideoSelectionWindow(*source);
    if (!timing)
      return false;
    selectionQualification = SelectionQualification::COORDINATOR_OR_FOUNDATION_BUSY;
    const auto* coordinator = runtime->FrameCoordinator();
    const auto* lifecycle = runtime->WaylandTarget()
                                ? runtime->WaylandTarget()->Target().Lifecycle() : nullptr;
    if (!coordinator || !lifecycle || !runtime->PresentationGraph() ||
        coordinator->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
        coordinator->HasQueuedVideoGuiTransaction() || coordinator->HasPendingSdrOutputFlight() ||
        coordinator->HasPendingVideoGraphAttachment() ||
        runtime->PresentationGraph()->Coordinator().IsPending() ||
        !runtime->IsSharedFoundationQuiescent())
      return false;

    selectionQualification = SelectionQualification::OUTSTANDING_OWNERSHIP;
    const auto ownership = runtime->ObserveOutstandingOwnership();
    if (ownership.composition || ownership.output || ownership.video ||
        (ownership.presentation && !lifecycle->HasOnlyKnownQueuedPresentReleases()) ||
        (ownership.gui && !runtime->GuiGraph()->ObserveRetainableCurrentContent()))
      return false;
    selectionQualification = SelectionQualification::PRODUCER_BUSY;
    const auto producer = runtime->VideoGraph()->ObserveProducerState();
    if (producer.status != VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED ||
        !producer.facts || producer.facts->pendingWorkTicket ||
        producer.facts->preparedCandidateTicket || producer.facts->preparedRead ||
        producer.facts->producerTransactionActive || producer.facts->pendingSubmission ||
        producer.facts->pendingBobOperation || producer.facts->outstandingReadOwnership ||
        producer.facts->outstandingPreparationResource)
      return false;

    selectionQualification = SelectionQualification::CLOCK_UNQUALIFIED;
    const int64_t refreshNs = m_presentedRefreshNs.load(std::memory_order_acquire);
    const int64_t presentedNs = m_presentedVblankNs.load(std::memory_order_acquire);
    const auto clockId = static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire));
    const auto monotonicBeforeSample = std::chrono::steady_clock::now();
    timespec now{};
    if (!m_frameLatencyRefreshAnchored.load(std::memory_order_relaxed) || refreshNs <= 0 ||
        clock_gettime(clockId, &now) != 0)
      return false;
    const int64_t nowNs = static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    selectionQualification = SelectionQualification::DEADLINE_UNQUALIFIED;
    const auto delay = KODI::WINDOWING::WAYLAND::ComputeEarlyVideoSelectionDelayNs(
        {presentedNs, refreshNs}, nowNs,
        m_selectedTargetVblankNs.load(std::memory_order_relaxed),
        SelectionLatchLeadNs(refreshNs), SelectionSubmitMarginNs(refreshNs),
        SELECTION_MAXIMUM_SAMPLE_AGE_NS, timing->distanceToNearDueUs, timing->displayPeriodUs,
        &selectionDeadlineFailure);
    if (!delay)
      return false;
    m_idleVideoSelectionDeadline = monotonicBeforeSample + std::chrono::nanoseconds(*delay);
    selectionQualification = SelectionQualification::QUALIFIED;
    return true;
  }();
  if (steadyStateIdlePass && videoLayer && !rendered &&
      KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(selectionQualification),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::APPLICATION_VIDEO_SELECTION_WAIT),
        {KODI::UTILS::CurrentFlightApplicationIteration(), presentOpportunityIdentity,
         presentationFeedbackId, OutstandingNativePresentationFeedbackCount(),
         static_cast<uint64_t>(sdrCompositionInFlight), static_cast<uint64_t>(sdrOutputInFlight),
         earlyVideoSelectionIdle ? IdleVideoSelectionDelayNs() : 0,
         static_cast<uint64_t>(selectionDeadlineFailure)});

  // The first candidate's retry waits for its GPU output, the same event as an output wait.
  m_idlePresentRender = retryFirstCandidateAfterFrameCallback ? IdlePresentWait::OUTPUT
                        : !steadyStateIdlePass ? IdlePresentWait::NONE
                        : latchWindowHeld    ? IdlePresentWait::PRESENTATION_RELEASE
                        : (sdrOutputInFlight || sdrCompositionInFlight) ? IdlePresentWait::OUTPUT
                        : videoAdmissionIdle ? IdlePresentWait::VIDEO_ADMISSION
                        : settledOrdinaryGui ? IdlePresentWait::SETTLED_GUI
                        : earlyVideoSelectionIdle ? IdlePresentWait::VIDEO_SELECTION
                        : presentationFeedbackId != 0 ? IdlePresentWait::PRESENTATION_FEEDBACK
                                                      : IdlePresentWait::OUTPUT;
  m_idlePresentReleaseDeadline =
      m_idlePresentRender == IdlePresentWait::PRESENTATION_RELEASE
          ? m_latchWindowReleaseDeadline
          : std::chrono::steady_clock::time_point{};
  // Only an exact, completed ordinary SDR output may defer queue replenishment.
  // Release timing alone does not qualify a PQ or transitioning runtime.
  m_idlePresentReleaseMayDeferQueueReplenishment =
      m_idlePresentRender == IdlePresentWait::PRESENTATION_RELEASE &&
      pqReadiness == PqFrameReadiness::NOT_PQ && videoLayer && runtime &&
      steadyStateNormalVideoGuiRuntime() == runtime && !m_runtimeRecipeUpdatePending &&
      !presentation.preparing && !presentation.retiring &&
      !sdrCompositionInFlight && !sdrOutputInFlight &&
      runtime->HasCompletedVideoSdrOutputForPresentation() &&
      m_latchWindowTarget && !m_latchWindowTarget->submitted &&
      videoPresentation.IsCurrent() &&
      videoPresentation.identity == m_latchWindowTarget->source &&
      runtime->OutputGraph()->Publication().Current() &&
      runtime->OutputGraph()->Publication().Current()->videoSourceIdentity ==
          std::optional{videoPresentation.identity};
  const bool ordinaryGuiFeedbackPending = steadyStateIdlePass && runtime &&
      runtime->FrameCoordinator() &&
      runtime->FrameCoordinator()->GuiPresentationDemand().CurrentState() ==
          VulkanGuiPresentationDemand::State::AWAITING_FEEDBACK;
  SetOwnerAwaitingPresentationFeedback(
      m_idlePresentRender == IdlePresentWait::PRESENTATION_FEEDBACK ||
      m_idlePresentRender == IdlePresentWait::VIDEO_SELECTION || ordinaryGuiFeedbackPending);

  // CRenderSystemVulkan::PresentRender only forwards the legacy callback now;
  // NORMAL native progression is owned by this Wayland pacing boundary.
  CRenderSystemVulkan::PresentRender(rendered, videoLayer);
  FinishFramePresentation();
  if (genericSdrDiagnostics)
  {
    const uint64_t outputOwner = runtime ? runtime->OwnerInstanceIdentity().value : 0;
    const uint64_t outputRuntime = runtime ? runtime->Generation() : 0;
    const auto* const sdrOutput = runtime ? runtime->OutputGraph() : nullptr;
    const auto* const sdrCoordinator = runtime && runtime->PresentationGraph()
                                           ? &runtime->PresentationGraph()->Coordinator()
                                           : nullptr;
    const uint16_t route = !runtime ? 1 : !presentationTarget ? 2
                           : runtime->PqOutputContract() ? 3
                           : !sdrOutput ? 4
                           : !sdrOutput->Publication().Current().has_value() ? 5 : 6;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        route, 320,
        {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
         outputOwner, outputRuntime, static_cast<uint64_t>(runtime != nullptr),
         static_cast<uint64_t>(presentationTarget.has_value()),
         static_cast<uint64_t>(runtime && runtime->PqOutputContract().has_value()),
         static_cast<uint64_t>(sdrOutput != nullptr),
         static_cast<uint64_t>(sdrOutput && sdrOutput->Publication().Current().has_value()),
         static_cast<uint64_t>(sdrCoordinator != nullptr),
         static_cast<uint64_t>(sdrCoordinator && sdrCoordinator->IsPending()),
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()) |
             (static_cast<uint64_t>(rendered) << 1U) |
             (static_cast<uint64_t>(videoLayer) << 2U)});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(disposition), 297,
        {presentOpportunityIdentity,
         presentOpportunityStartNs,
         KODI::UTILS::CurrentFlightApplicationIteration(),
         outputOwner,
         outputRuntime,
         target.surface.generation,
         target.drawable.value,
         targetGeneration,
         presentationFeedbackId,
         FrameCallbackTraceGeneration(),
         OutstandingNativePresentationFeedbackCount(),
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()) |
             (static_cast<uint64_t>(rendered) << 1U) |
             (static_cast<uint64_t>(videoLayer) << 2U)});
  }
  presentRenderSpan.SetResult(static_cast<uint16_t>(disposition));
  presentRenderSpan.SetFact(4, runtime ? runtime->OwnerInstanceIdentity().value : 0);
  presentRenderSpan.SetFact(5, runtime ? runtime->Generation() : 0);
  presentRenderSpan.SetFact(6, targetGeneration);
  presentRenderSpan.SetFact(7, presentationFeedbackId);
  presentRenderSpan.SetFact(8, static_cast<uint64_t>(pqReadiness));

  const auto postTargets = GetPresentationTargetAuthority().Snapshot();
  // Native submission already committed the callback. In a clean ordinary
  // SDR video pass the next PrepareRenderFrame would only discover the closed
  // callback gate. Report that exact obligation after servicing Wayland state,
  // without consuming a callback or granting a render permit. The application
  // independently bounds the first wait by its current GUI observation.
  if (exactSteadyStateNativeCallback && !rendered && videoLayer &&
      disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED &&
      !presentation.retiring && !postTargets.preparing && !postTargets.retiring &&
      postTargets.active && presentation.active &&
      postTargets.active->identity == presentation.active->identity &&
      postTargets.active->generation == presentation.active->generation &&
      !m_runtimeRecipeUpdatePending && steadyStateNormalVideoGuiRuntime() == runtime &&
      m_runtimeController->LatestRequestedGeneration() == m_runtimeController->AdmittedGeneration() &&
      HasFrameCallbackTraceRequest() && IsFrameCallbackWakeImminent())
  {
    const auto geometry = GetPresentationGeometry();
    const auto surface = GetPresentationSurfaceIdentity();
    if (geometry && geometry->drawableGeneration && surface &&
        *geometry->drawableGeneration == postTargets.active->identity.drawable &&
        *surface == postTargets.active->identity.surface &&
        !HasOpenVulkanSdrReservation(*surface))
      m_idlePresentRender = IdlePresentWait::POST_PRESENTATION_CALLBACK;
  }
  if (genericSdrDiagnostics)
  {
    uint64_t pendingFlags{};
    if (m_runtimeRecipeUpdatePending)
      pendingFlags |= uint64_t{1} << 0;
    if (m_runtimeController && m_runtimeController->StagedExecutionRuntime())
      pendingFlags |= uint64_t{1} << 1;
    if (runtime && runtime->PqPresentationGraph() && runtime->PqPresentationGraph()->IsPending())
      pendingFlags |= uint64_t{1} << 2;
    if (HasFrameCallbackTraceRequest())
      pendingFlags |= uint64_t{1} << 3;
    if (presentationFeedbackId != 0 && !presentationFeedbackCancelledForCallbackRetry)
      pendingFlags |= uint64_t{1} << 4;
    if (postTargets.retiring)
      pendingFlags |= uint64_t{1} << 5;
    if (m_runtimeController && m_runtimeController->PendingFirstPresentationAuthority())
      pendingFlags |= uint64_t{1} << 6;
    if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT)
      pendingFlags |= uint64_t{1} << 7;
    uint16_t firstBlocker{};
    uint16_t nextEdge{};
    if (disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::DEFER_SURFACE_COMMIT)
    {
      firstBlocker = 1; // exact surface-commit defer decision is recorded separately as reason 117
      nextEdge = HasFrameCallbackTraceRequest() ? 1 : 2;
    }
    else if (pqReadiness == PqFrameReadiness::WAITING)
    {
      firstBlocker = 2;
      nextEdge = 3;
    }
    else if (m_runtimeRecipeUpdatePending)
    {
      firstBlocker = 3;
      nextEdge = 4;
    }
    else if (pendingFlags & (uint64_t{1} << 5))
    {
      firstBlocker = 4;
      nextEdge = 5;
    }
    else if (retryAfterFrameCallback)
    {
      firstBlocker = 6; // exact callback completion schedules the next acquire opportunity
      nextEdge = 1;
    }
    else if (pendingFlags & (uint64_t{1} << 3))
    {
      firstBlocker = 5;
      nextEdge = 1;
    }
    const auto* const gui = runtime ? runtime->GuiGraph() : nullptr;
    const auto* const composition = runtime ? runtime->CompositionGraph() : nullptr;
    const auto* const outputGraph = runtime ? runtime->OutputGraph() : nullptr;
    const auto* const presenter = runtime && runtime->PresentationGraph()
                                      ? &runtime->PresentationGraph()->Coordinator()
                                      : nullptr;
    const auto* const currentSdr = outputGraph && outputGraph->Publication().Current()
                                       ? &*outputGraph->Publication().Current() : nullptr;
    const auto& lastSdr = runtime ? runtime->LastPresentedOutputForDiagnostics()
                                  : std::optional<KODI::RENDERING::VULKAN::VulkanOutputTargetHandle>{};
    const auto& currentHandle = currentSdr
                                    ? currentSdr->view.handle
                                    : KODI::RENDERING::VULKAN::VulkanOutputTargetHandle{};
    const auto& lastHandle = lastSdr
                                 ? *lastSdr
                                 : KODI::RENDERING::VULKAN::VulkanOutputTargetHandle{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(currentSdr != nullptr),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  PRESENT_RENDER_OUTPUT_OWNER_SNAPSHOT),
        {presentOpportunityIdentity, static_cast<uint64_t>(currentSdr != nullptr),
         currentHandle.poolGeneration, currentHandle.slot, currentHandle.slotGeneration,
         currentHandle.targetGeneration, currentHandle.imageGeneration,
         static_cast<uint64_t>(lastSdr.has_value()), lastHandle.poolGeneration,
         lastHandle.slot, lastHandle.slotGeneration, lastHandle.targetGeneration});
    const auto postOwnerTargets = GetPresentationTargetAuthority().Snapshot();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        1, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                     PRESENT_RENDER_STOP_DEPENDENCIES),
        {presentOpportunityIdentity, FrameCallbackTraceGeneration(),
         static_cast<uint64_t>(HasFrameCallbackTraceRequest()),
         OutstandingNativePresentationFeedbackCount(),
         runtime && runtime->FrameCoordinator()
             ? static_cast<uint64_t>(runtime->FrameCoordinator()->State()) + 1 : 0,
         outputGraph ? static_cast<uint64_t>(outputGraph->Executor().State()) + 1 : 0,
         static_cast<uint64_t>(currentSdr != nullptr),
         static_cast<uint64_t>(m_runtimeRecipeUpdatePending),
         postOwnerTargets.active ? postOwnerTargets.active->generation.value : 0,
         postOwnerTargets.preparing ? postOwnerTargets.preparing->generation.value : 0,
         presenter ? static_cast<uint64_t>(presenter->IsPending()) : 0,
         static_cast<uint64_t>(disposition)});
    uint64_t stopFlags{};
    stopFlags |= static_cast<uint64_t>(HasFrameCallbackTraceRequest()) << 0U;
    stopFlags |= static_cast<uint64_t>(OutstandingNativePresentationFeedbackCount() != 0) << 1U;
    stopFlags |= static_cast<uint64_t>(disposition ==
        VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED) << 2U;
    stopFlags |= static_cast<uint64_t>(pqReadiness == PqFrameReadiness::WAITING) << 3U;
    stopFlags |= static_cast<uint64_t>(m_runtimeRecipeUpdatePending) << 4U;
    const uint16_t stopReason = disposition ==
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED ? 1
        : disposition == VulkanRuntimeBundle::VulkanNativePresentationDisposition::FAILED ? 2
        : pqReadiness == PqFrameReadiness::WAITING ? 3
        : !runtime ? 4
        : !presentationTarget ? 5
        : HasFrameCallbackTraceRequest() ? 6
        : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        stopReason, static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                              PRESENT_RENDER_OWNER_STOP),
        {presentOpportunityIdentity, KODI::UTILS::CurrentFlightApplicationIteration(),
         progressionCallsThisOpportunity,
         static_cast<uint64_t>(disposition ==
             VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED),
         stopFlags, runtime ? runtime->OwnerInstanceIdentity().value : 0,
         runtime ? runtime->Generation() : 0,
         runtime && runtime->FrameCoordinator()
             ? static_cast<uint64_t>(runtime->FrameCoordinator()->State()) + 1 : 0,
         gui ? static_cast<uint64_t>(gui->Frame().State()) + 1 : 0,
         composition ? static_cast<uint64_t>(composition->Executor().State()) + 1 : 0,
         outputGraph ? static_cast<uint64_t>(outputGraph->Executor().State()) + 1 : 0,
         presenter ? static_cast<uint64_t>(presenter->IsPending()) : 0});
    if (pendingFlags != 0)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::DEFER, firstBlocker,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::BLOCKED_WORK),
          {KODI::UTILS::NextFlightDiagnosticIdentity(),
           KODI::UTILS::CurrentFlightApplicationIteration(),
           runtime ? runtime->OwnerInstanceIdentity().value : 0,
           runtime ? runtime->Generation() : 0,
           postTargets.active ? postTargets.active->generation.value : 0,
           postTargets.preparing ? postTargets.preparing->generation.value : 0,
           pendingFlags, static_cast<uint64_t>(pqReadiness), static_cast<uint64_t>(disposition),
           FrameCallbackTraceGeneration(), presentationFeedbackId, nextEdge});
    }
  }
}

void CWinSystemWaylandVulkan::PublishCurrentVideoFrame(
    bool* reconciledCurrentT, bool recordCurrentTReconciliation) noexcept
{
  if (reconciledCurrentT)
    *reconciledCurrentT = false;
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

  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  // Native Vulkan composition is not tied to the currently active GUI window. RenderManager
  // configuration is the normal participant signal; the player's playback state keeps VIDEO_GUI
  // requested across a renderer reconfiguration while the video remains active. Exact current
  // frame and work-ticket validation in the frame coordinator still decides whether video may
  // actually be composed.
  const bool videoExpected = IsVideoCompositionExpected(
      m_renderManager->IsConfigured(), player && player->IsPlayingVideo());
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
  auto* const videoGraph = runtime->VideoGraph();
  if (videoGraph)
  {
    const auto reconciliationRequest = presentation;
    static_cast<void>(videoGraph->ProgressPreparedRead(*m_renderManager));

    // The render body may select CURRENT after BeginRender's normal runtime
    // progression. If the producer's exact in-flight ticket is now that
    // CURRENT ticket, consume only its already-available completion here so
    // the ordinary selected-source path below can publish the exact T in this
    // owner turn. Reconciliation uses the existing nonblocking completion poll;
    // this does not wait for GPU completion, select a source, or admit a
    // non-current ticket.
    const bool recordReconciliation = (reconciledCurrentT || recordCurrentTReconciliation) &&
                                      KODI::UTILS::FlightRecorderIsEnabled();
    const auto producerStateBefore = videoGraph->ObserveProducerState();
    const bool producerStateKnown =
        producerStateBefore.status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED &&
        producerStateBefore.facts.has_value();
    const auto pendingTicket = producerStateKnown ? producerStateBefore.facts->pendingWorkTicket
                                                   : std::nullopt;
    const auto preparedTicketBefore =
        recordReconciliation && producerStateKnown
            ? producerStateBefore.facts->preparedCandidateTicket
            : std::nullopt;
    const bool producerTransactionBefore = recordReconciliation && producerStateKnown &&
                                           producerStateBefore.facts->producerTransactionActive;
    const bool graphSubmissionBefore = recordReconciliation && producerStateKnown &&
                                       producerStateBefore.facts->pendingSubmission;
    const auto exactTAvailable = [&](const KODI::VIDEO::VideoPresentationInfo& info) {
      return videoGraph->ObserveExactCurrentSource(info).has_value();
    };
    const bool exactTBefore = recordReconciliation && exactTAvailable(reconciliationRequest);
    const bool producerTicketMatches = reconciliationRequest.workTicket && pendingTicket &&
                                       *pendingTicket == *reconciliationRequest.workTicket;
    bool renderManagerTicketValid{};
    if (recordReconciliation && reconciliationRequest.IsCurrent() &&
        reconciliationRequest.workTicket)
      renderManagerTicketValid =
          m_renderManager->ValidateVideoPresentationWorkTicket(*reconciliationRequest.workTicket);
    const bool reconciliationAttempted = reconciledCurrentT && reconciliationRequest.IsCurrent() &&
                                         reconciliationRequest.workTicket && pendingTicket &&
                                         producerStateKnown &&
                                         producerTicketMatches && renderManagerTicketValid;
    auto completion = KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult{};
    auto stillCurrent = reconciliationRequest;
    if (reconciliationAttempted)
    {
      completion = videoGraph->ReconcilePendingSubmission();
      stillCurrent = m_renderManager->GetVideoPresentationInfo();
      if (!stillCurrent.IsCurrent() ||
          stillCurrent.workTicket != reconciliationRequest.workTicket ||
          stillCurrent.identity != reconciliationRequest.identity)
        presentation = stillCurrent;
      else if (completion.status ==
                   KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS &&
               reconciledCurrentT)
      {
        const auto completed = videoGraph->ObserveExactPublication(
            stillCurrent.identity, std::nullopt,
            stillCurrent.workTicket ? stillCurrent.workTicket->rendererExecutionGeneration
                                    : stillCurrent.rendererExecution
                                          ? stillCurrent.rendererExecution->rendererExecutionGeneration
                                          : 0);
        *reconciledCurrentT = completed && completed->IsStructurallyValid() &&
                              completed->key.workTicket == stillCurrent.workTicket;
      }
    }

    // Record every steady-state PresentRender reconciliation opportunity, including a
    // non-attempt. This is a snapshot of the exact production guard and returned completion
    // result; it performs no additional poll and does not affect the branch above.
    if (recordReconciliation)
    {
      using ReconcileStatus =
          KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
      using ReconcileReason = KODI::UTILS::FlightCurrentTReconcileReason;
      ReconcileReason reason = ReconcileReason::NO_CURRENT_SOURCE;
      if (reconciliationAttempted)
      {
        if (stillCurrent.identity != reconciliationRequest.identity ||
            stillCurrent.workTicket != reconciliationRequest.workTicket || !stillCurrent.IsCurrent())
          reason = ReconcileReason::CURRENT_CHANGED_DURING_RECONCILE;
        else if (completion.status == ReconcileStatus::SUCCESS)
          reason = exactTAvailable(stillCurrent)
                       ? ReconcileReason::SUCCESS_EXACT_T_AVAILABLE
                       : ReconcileReason::SUCCESS_EXACT_T_UNAVAILABLE;
        else if (completion.status == ReconcileStatus::PENDING)
          reason = ReconcileReason::RECONCILE_PENDING;
        else if (completion.status == ReconcileStatus::CONTAINED)
          reason = ReconcileReason::RECONCILE_CONTAINED;
        else if (completion.status == ReconcileStatus::STALE_CONTEXT)
          reason = ReconcileReason::RECONCILE_STALE_CONTEXT;
        else if (completion.status == ReconcileStatus::STALE_IDENTITY)
          reason = ReconcileReason::RECONCILE_STALE_IDENTITY;
        else
          reason = ReconcileReason::RECONCILE_INVALID_RESULT;
      }
      else if (!reconciliationRequest.IsCurrent())
        reason = ReconcileReason::NO_CURRENT_SOURCE;
      else if (exactTBefore)
        reason = ReconcileReason::EXACT_T_ALREADY_AVAILABLE;
      else if (!reconciliationRequest.workTicket)
        reason = ReconcileReason::NO_CURRENT_TICKET;
      else if (!producerStateKnown)
        reason = ReconcileReason::RECONCILE_GRAPH_OPERATION_BUSY;
      else if (!pendingTicket)
        reason = exactTBefore ? ReconcileReason::EXACT_T_ALREADY_AVAILABLE
                              : ReconcileReason::NO_PENDING_PRODUCER_TICKET;
      else if (!producerTicketMatches)
        reason = ReconcileReason::PRODUCER_TICKET_MISMATCH;
      else
        reason = ReconcileReason::RENDER_MANAGER_TICKET_INVALID;

      uint64_t flags{};
      const auto setFlag = [&flags](unsigned bit, bool value) {
        if (value)
          flags |= uint64_t{1} << bit;
      };
      setFlag(0, reconciliationAttempted);
      setFlag(1, producerTransactionBefore);
      const auto producerStateAfter = videoGraph->ObserveProducerState();
      const bool producerStateAfterKnown =
          producerStateAfter.status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED &&
          producerStateAfter.facts.has_value();
      setFlag(2, producerStateAfterKnown &&
                     producerStateAfter.facts->producerTransactionActive);
      setFlag(3, graphSubmissionBefore);
      setFlag(4, producerStateAfterKnown && producerStateAfter.facts->pendingSubmission);
      setFlag(5, exactTBefore);
      setFlag(6, exactTAvailable(stillCurrent));
      setFlag(7, renderManagerTicketValid);
      setFlag(8, producerTicketMatches);
      setFlag(9, reconciliationAttempted && stillCurrent.IsCurrent() &&
                     stillCurrent.identity == reconciliationRequest.identity &&
                     stillCurrent.workTicket == reconciliationRequest.workTicket);
      setFlag(10, preparedTicketBefore && reconciliationRequest.workTicket &&
                      *preparedTicketBefore == *reconciliationRequest.workTicket);
      setFlag(11, reconciledCurrentT && *reconciledCurrentT);
      setFlag(12, producerStateKnown);
      setFlag(13, producerStateAfterKnown);
      const uint16_t resultStatus = reconciliationAttempted
                                        ? static_cast<uint16_t>(completion.status)
                                        : 0xff;
      const uint64_t packedResult = resultStatus |
                                    (static_cast<uint64_t>(completion.pending) << 8);
      const auto& requested = reconciliationRequest.workTicket;
      const auto& observedProducerTicket = pendingTicket ? pendingTicket : preparedTicketBefore;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
          KODI::UTILS::FlightEvent::STATE, static_cast<uint16_t>(reason),
          static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                    CURRENT_T_RECONCILIATION),
          {reconciliationRequest.identity.epoch, reconciliationRequest.identity.sequence,
           reconciliationRequest.identity.timelineGeneration,
           requested ? requested->identity.authorityGeneration : 0,
           requested ? requested->identity.value : 0,
           observedProducerTicket ? observedProducerTicket->source.epoch : 0,
           observedProducerTicket ? observedProducerTicket->source.sequence : 0,
           observedProducerTicket ? observedProducerTicket->source.timelineGeneration : 0,
           observedProducerTicket ? observedProducerTicket->identity.authorityGeneration : 0,
           observedProducerTicket ? observedProducerTicket->identity.value : 0, packedResult,
           flags});
    }
  }
  if (runtime->FrameCoordinator())
    static_cast<void>(runtime->FrameCoordinator()->ProgressQueuedVideoGuiPreparation(
        *m_renderManager));
  const auto recordQueuedPreparation = [&](const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                           KODI::UTILS::FlightEvent event,
                                           uint16_t result,
                                           KODI::UTILS::FlightQueuedPreparationReason reason,
                                           uint64_t targetGeneration = 0) {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::FlightVideoWorkIdentity identity{ticket.source.epoch,
                                                  ticket.source.sequence,
                                                  ticket.source.timelineGeneration,
                                                  ticket.identity.authorityGeneration,
                                                  ticket.identity.value,
                                                  static_cast<uint64_t>(ticket.handle.index),
                                                  ticket.handle.generation,
                                                  ticket.rendererExecutionGeneration,
                                                  ticket.runtimeGeneration,
                                                  ticket.executionContextGeneration,
                                                  targetGeneration,
                                                  0};
    if (videoGraph)
    {
      const auto observed = videoGraph->ObservePreparedRead();
      if (observed.status == KODI::RENDERING::VULKAN::VulkanPreparedReadAccessStatus::ACQUIRED &&
          observed.facts && observed.facts->workTicket == ticket)
      {
        if (identity.targetGeneration == 0)
          identity.targetGeneration = observed.facts->targetGeneration;
      }
    }
    KODI::UTILS::FlightRecorderTransitionDeduplicator::Key key{};
    const auto identityFacts = identity.Facts();
    std::copy(identityFacts.begin(), identityFacts.end(), key.begin());
    key[12] = runtime->OwnerInstanceIdentity().value;
    key[13] = static_cast<uint16_t>(event);
    key[14] = result;
    key[15] = static_cast<uint16_t>(reason);
    const auto reasonIndex = key[15] >= 210 && key[15] <= 227 ? key[15] - 210 : 0;
    if (!m_queuedPreparationFlightDiagnostics.ShouldRecord(reasonIndex, key))
      return;
    KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_PRODUCER, event, result,
                                   static_cast<uint16_t>(reason), identityFacts);
  };
  const auto producerTicket = videoGraph ? videoGraph->PreparationCandidateTicket() : std::nullopt;
  if (!producerTicket)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      // This is an empty producer-candidate state, not a ticket. Its reason-specific tuple
      // records only the current owner context; source/ticket/slot fields remain zero rather
      // than borrowing CURRENT's ticket and implying candidate authority. Fact 12 of the
      // flight record carries the runtime owner (no work generation exists in this state).
      KODI::UTILS::FlightVideoWorkIdentity context{};
      context.runtimeGeneration = runtime->Generation();
      context.executionContextGeneration =
          videoGraph ? videoGraph->ExecutionContext().contextGeneration : 0;
      context.targetGeneration = runtime->OutputPresentationTargetGeneration();
      auto facts = context.Facts();
      facts[11] = runtime->OwnerInstanceIdentity().value;
      KODI::UTILS::FlightRecorderTransitionDeduplicator::Key key{};
      std::copy(facts.begin(), facts.end(), key.begin());
      key[12] = runtime->OwnerInstanceIdentity().value;
      key[13] = static_cast<uint16_t>(KODI::UTILS::FlightEvent::STATE);
      key[14] = 0;
      key[15] = static_cast<uint16_t>(
          KODI::UTILS::FlightQueuedPreparationReason::NO_PRODUCER_CANDIDATE);
      if (m_queuedPreparationFlightDiagnostics.ShouldRecord(0, key))
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::VIDEO_PRODUCER,
            KODI::UTILS::FlightEvent::STATE, 0,
            static_cast<uint16_t>(
                KODI::UTILS::FlightQueuedPreparationReason::NO_PRODUCER_CANDIDATE),
            facts);
      for (std::size_t index = 1;
           index < KODI::UTILS::FlightRecorderTransitionDeduplicator::SLOT_COUNT; ++index)
        m_queuedPreparationFlightDiagnostics.Reset(index);
    }
  }
  else
    m_queuedPreparationFlightDiagnostics.Reset(0);
  if (producerTicket && presentation.valid && presentation.current && presentation.workTicket &&
           *producerTicket != *presentation.workTicket &&
           presentation.identity.epoch == producerTicket->source.epoch &&
           presentation.identity.timelineGeneration == producerTicket->source.timelineGeneration &&
           presentation.identity.sequence > producerTicket->source.sequence)
  {
    // Observe the ordering boundary, but preserve the original producer/snapshot
    // gates below: a scheduler-advanced ticket may still have valid retained authority.
    recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::STATE, 0,
                            KODI::UTILS::FlightQueuedPreparationReason::SOURCE_SELECTION_ADVANCED);
  }
  if (producerTicket && (!presentation.valid || !presentation.current || !presentation.workTicket))
  {
    recordQueuedPreparation(
        *producerTicket, KODI::UTILS::FlightEvent::DEFER, 0,
        KODI::UTILS::FlightQueuedPreparationReason::CURRENT_SELECTION_UNAVAILABLE);
  }
  else if (producerTicket && *producerTicket == *presentation.workTicket)
  {
    // The selected-source adoption path below owns this transition. Do not keep
    // emitting it after adoption has consumed the preparation lease/result.
    const auto preparedRead = videoGraph->ObservePreparedRead();
    if ((preparedRead.status == KODI::RENDERING::VULKAN::VulkanPreparedReadAccessStatus::ACQUIRED &&
         preparedRead.facts && preparedRead.facts->workTicket == *producerTicket) ||
        (runtime->FrameCoordinator() &&
         runtime->FrameCoordinator()->HasQueuedVideoGuiTransaction()))
      recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::STATE, 1,
                              KODI::UTILS::FlightQueuedPreparationReason::SOURCE_ALREADY_CURRENT);
    else
    {
      if (KODI::UTILS::FlightRecorderIsEnabled())
        m_queuedPreparationFlightDiagnostics.ResetAll();
    }
  }
  else if (producerTicket && runtime->FrameCoordinator() &&
           runtime->FrameCoordinator()->HasQueuedVideoGuiTransaction())
  {
    const auto preparedOutput = runtime->FrameCoordinator()->HasPreparedVideoGuiOutput();
    const auto ownedTicket = runtime->FrameCoordinator()->QueuedVideoGuiWorkTicket();
    recordQueuedPreparation(
        ownedTicket ? *ownedTicket : *producerTicket,
        preparedOutput ? KODI::UTILS::FlightEvent::STATE : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(runtime->FrameCoordinator()->State()),
        preparedOutput ? KODI::UTILS::FlightQueuedPreparationReason::COMPOSITION_COMPLETED
                       : KODI::UTILS::FlightQueuedPreparationReason::PREPARATION_ALREADY_OWNED);
  }
  else if (producerTicket && videoGraph && presentation.valid && presentation.current && presentation.workTicket &&
           runtime->FrameCoordinator())
  {
    const auto candidateSnapshot =
        m_renderManager->GetVideoPresentationPreparationSnapshot(*producerTicket);
    if (!candidateSnapshot)
    {
      recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::DEFER, 0,
                              KODI::UTILS::FlightQueuedPreparationReason::SNAPSHOT_UNAVAILABLE);
    }
    else if (!m_renderManager->ValidateVideoPresentationPreparationSnapshot(*candidateSnapshot))
    {
      recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::REJECT, 0,
                              KODI::UTILS::FlightQueuedPreparationReason::AUTHORITY_INVALIDATED);
    }
    else
    {
      const auto prepared = videoGraph->ReconcilePendingSubmissionForPreparation(
          *m_renderManager, *candidateSnapshot);
      if (prepared.status !=
          KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS)
      {
        const auto reason =
            prepared.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED
                ? KODI::UTILS::FlightQueuedPreparationReason::PRODUCER_COMPLETION_CONTAINED
            : prepared.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING
                ? KODI::UTILS::FlightQueuedPreparationReason::T_COMPLETION_PENDING
            : prepared.status ==
                    KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY
                ? KODI::UTILS::FlightQueuedPreparationReason::GRAPH_OPERATION_BUSY
                : KODI::UTILS::FlightQueuedPreparationReason::AUTHORITY_INVALIDATED;
        recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::DEFER,
                                static_cast<uint16_t>(prepared.status), reason);
      }
      else
      {
        const auto read = videoGraph->RetainPreparedRead(*m_renderManager, *candidateSnapshot);
        if (read != KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetReadStatus::ACQUIRED)
        {
          const auto reason =
              read == KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetReadStatus::PENDING
                  ? KODI::UTILS::FlightQueuedPreparationReason::T_COMPLETION_PENDING
              : read == KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetReadStatus::CPU_BUSY
                  ? KODI::UTILS::FlightQueuedPreparationReason::GRAPH_OPERATION_BUSY
                  : KODI::UTILS::FlightQueuedPreparationReason::PREPARATION_READ_UNAVAILABLE;
          recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::DEFER,
                                  static_cast<uint16_t>(read), reason);
        }
        else
        {
          auto transfer = videoGraph->TakePreparedRead(*producerTicket);
          if (transfer.status != KODI::RENDERING::VULKAN::VulkanPreparedReadAccessStatus::ACQUIRED)
          {
            const auto reason =
                transfer.status == KODI::RENDERING::VULKAN::VulkanPreparedReadAccessStatus::BUSY
                    ? KODI::UTILS::FlightQueuedPreparationReason::GRAPH_OPERATION_BUSY
                    : KODI::UTILS::FlightQueuedPreparationReason::PREPARATION_READ_UNAVAILABLE;
            recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::DEFER,
                                    static_cast<uint16_t>(transfer.status), reason);
          }
          else
          {
            auto preparedLease = std::move(transfer.lease);
            const auto* const composition = runtime->CompositionGraph();
            const auto preparedView =
                preparedLease ? preparedLease->View()
                              : KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetView{};
            const auto outputExtent = composition ? composition->Targets().Extent() : VkExtent2D{};
            const KODI::VIDEO::CompositionResourceGeometry resource{
                {preparedView.targetGeneration, preparedView.imageGeneration},
                {preparedView.extent.width, preparedView.extent.height}};
            const auto queuedFrame =
                composition && preparedLease
                    ? KODI::RENDERING::VULKAN::ResolveVulkanRuntimeVideoFrame(
                          candidateSnapshot->geometry, producerTicket->rendererExecutionGeneration,
                          runtime->Generation(), runtime->OutputPresentationTargetIdentity(),
                          {runtime->OutputPresentationTargetGeneration()},
                          {outputExtent.width, outputExtent.height}, resource, *producerTicket,
                          candidateSnapshot->fieldOutputOperation)
                    : std::nullopt;
            if (!preparedLease || !queuedFrame)
            {
              recordQueuedPreparation(
                  *producerTicket, KODI::UTILS::FlightEvent::REJECT, 0,
                  KODI::UTILS::FlightQueuedPreparationReason::GEOMETRY_OR_TARGET_UNAVAILABLE,
                  preparedView.targetGeneration);
            }
            else
            {
              KODI::RENDERING::VULKAN::VulkanRuntimeFrameInput queuedInput;
              queuedInput.videoExpected = true;
              queuedInput.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                                      KODI::VIDEO::GuiColorPrimaries::BT709,
                                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
              queuedInput.guiReferenceWhiteIsSdr = true;
              queuedInput.guiPremultipliedAlpha = true;
              queuedInput.guiReferenceWhiteNits = runtime->GuiReferenceWhiteNits();
              queuedInput.outputTransform = runtime->OutputTransform();
              queuedInput.outputTransformGeneration = runtime->OutputTransformGeneration();
              queuedInput.realizationGeneration = runtime->RealizationGeneration();
              queuedInput.compositionMode =
                  KODI::RENDERING::VULKAN::VulkanCompositionMode::VIDEO_GUI;
              queuedInput.videoFrame = *queuedFrame;
              const auto status = runtime->FrameCoordinator()->PrepareQueuedVideoGui(
                  *m_renderManager, *candidateSnapshot, queuedInput, std::move(*preparedLease));
              const bool accepted =
                  status == KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::PENDING &&
                  runtime->FrameCoordinator()->HasQueuedVideoGuiTransaction();
              if (accepted)
              {
                recordQueuedPreparation(
                    *producerTicket, KODI::UTILS::FlightEvent::SUBMIT,
                    static_cast<uint16_t>(status),
                    KODI::UTILS::FlightQueuedPreparationReason::COMPOSITION_SUBMITTED,
                    preparedView.targetGeneration);
              }
              else
              {
                const auto* const pool = composition ? &composition->Targets() : nullptr;
                bool hasFreeTarget = false;
                if (pool)
                {
                  for (std::size_t slot = 0; slot < pool->SlotCount(); ++slot)
                    hasFreeTarget |=
                        pool->State(slot) ==
                        KODI::RENDERING::VULKAN::VulkanCompositionTargetSlotState::FREE;
                }
                const auto reason =
                    status == KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::
                                  GUI_UNAVAILABLE
                        ? KODI::UTILS::FlightQueuedPreparationReason::GUI_CONTENT_UNAVAILABLE
                    : status == KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::
                                    INVALID_INPUT
                        ? KODI::UTILS::FlightQueuedPreparationReason::GEOMETRY_OR_TARGET_UNAVAILABLE
                    : status == KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::
                                    COMPOSITION_FAILED &&
                            !hasFreeTarget
                        ? KODI::UTILS::FlightQueuedPreparationReason::COMPOSITION_RESOURCE_OCCUPIED
                        : KODI::UTILS::FlightQueuedPreparationReason::COMPOSITION_FAILED;
                recordQueuedPreparation(*producerTicket, KODI::UTILS::FlightEvent::REJECT,
                                        static_cast<uint16_t>(status), reason,
                                        preparedView.targetGeneration);
              }
            }
          }
        }
      }
    }
  }
  const auto previousRuntimeSource = runtime->PresentedVideoSourceIdentity();
  bool retainedNearDueSelected{};
  // A completed source-bearing T may outlive the scheduler-current role of its
  // frame. Prefer that exact retained near-due source before allowing a newer
  // frame to occupy the single PQ publication, but only while the normal
  // coordinator and output graph are idle and have genuine capacity, and only
  // while that source is not already the runtime's presented source. The
  // scheduler keeps every superseded frame as its retained (PRESENT_PAST) frame;
  // re-selecting the one just presented produces no new output and keeps the
  // newly selected frame from adopting its prepared T until a later pass.
  if (runtime->FrameCoordinator() && runtime->PqOutputGraph() && runtime->VideoGraph() &&
      runtime->PqOutputGraph()->CanAcceptComposition() &&
      !runtime->PqOutputGraph()->Publication().Current() &&
      runtime->FrameCoordinator()->State() ==
          KODI::RENDERING::VULKAN::VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      (!runtime->PqPresentationGraph() || (!runtime->PqPresentationGraph()->ActivePermit() &&
                                           !runtime->PqPresentationGraph()->ReadyOutput() &&
                                           !runtime->PqPresentationGraph()->IsPending())))
  {
    const auto retained = m_renderManager->GetRetainedVideoPresentationInfo();
    const auto exactTarget = retained && retained->workTicket
                                 ? runtime->VideoGraph()->ObserveExactPublication(
                                       retained->identity, std::nullopt,
                                       retained->workTicket->rendererExecutionGeneration)
                                 : std::nullopt;
    const bool retainedAlreadyPresented =
        retained && previousRuntimeSource == std::optional{retained->identity};
    if (retained && retained->workTicket && !retainedAlreadyPresented &&
        retained->presentationEligibility ==
            KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE &&
        retained->presentationEligibilityReason ==
            KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE &&
        exactTarget && exactTarget->IsStructurallyValid() &&
        exactTarget->key.workTicket == retained->workTicket &&
        exactTarget->key.executionContext == runtime->VideoGraph()->ExecutionContext())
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

  // A queued source's completed T intentionally lives in the producer's
  // preparation record, not in semantic CURRENT publication. Once the real
  // RenderManager selection makes that exact ticket CURRENT, adopt the
  // retained T before selected-source geometry resolution. Resolving only via
  // FindExact() and adopting later (after frameAccepted) forms a cycle: the
  // prepared T cannot be found until adoption, while adoption was gated on a
  // frame that requires that T.
  if (presentation.IsCurrent() && presentation.workTicket && runtime->VideoGraph())
  {
    const auto preparedTicket = runtime->VideoGraph()->PreparedCandidateTicket();
    if (preparedTicket && *preparedTicket == *presentation.workTicket)
    {
      const auto preparedSnapshot =
          m_renderManager->GetVideoPresentationPreparationSnapshot(*preparedTicket);
      if (!preparedSnapshot)
      {
        recordQueuedPreparation(*preparedTicket, KODI::UTILS::FlightEvent::DEFER, 0,
                                KODI::UTILS::FlightQueuedPreparationReason::SNAPSHOT_UNAVAILABLE);
      }
      else if (!m_renderManager->ValidateVideoPresentationPreparationSnapshot(*preparedSnapshot))
      {
        recordQueuedPreparation(*preparedTicket, KODI::UTILS::FlightEvent::REJECT, 0,
                                KODI::UTILS::FlightQueuedPreparationReason::AUTHORITY_INVALIDATED);
      }
      else
      {
        const auto adopted =
            runtime->VideoGraph()->AdoptPrepared(*m_renderManager, *preparedSnapshot);
        const bool adoptedSuccessfully =
            adopted ==
            KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
        const bool adoptionBusy =
            adopted ==
            KODI::RENDERING::VULKAN::VulkanCompletedVideoTargetPublicationStatus::CPU_BUSY;
        recordQueuedPreparation(
            *preparedTicket,
            adoptedSuccessfully ? KODI::UTILS::FlightEvent::TRANSFER
            : adoptionBusy      ? KODI::UTILS::FlightEvent::DEFER
                                : KODI::UTILS::FlightEvent::REJECT,
            static_cast<uint16_t>(adopted),
            adoptedSuccessfully
                ? KODI::UTILS::FlightQueuedPreparationReason::PREPARED_RESULT_ADOPTED
            : adoptionBusy ? KODI::UTILS::FlightQueuedPreparationReason::GRAPH_OPERATION_BUSY
                           : KODI::UTILS::FlightQueuedPreparationReason::AUTHORITY_INVALIDATED);
        KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
            "VULKAN-VIDEO-PREPARATION selected_target_adoption source={}:{}:{} ticket={} "
            "status={} currentSelection=true presentationPermit=false",
            preparedTicket->source.epoch, preparedTicket->source.sequence,
            preparedTicket->source.timelineGeneration, preparedTicket->identity.value,
            static_cast<int>(adopted));
      }
    }
  }
  auto videoFrameResolutionReason =
      KODI::UTILS::FlightVideoFrameResolutionReason::RESOLVED;
  const auto logGeometryResolutionRejection = [&](const char* reason,
                                                  VulkanRuntimeBundle& owner)
  {
    using ResolutionReason = KODI::UTILS::FlightVideoFrameResolutionReason;
    if (std::strcmp(reason, "PRESENTATION_INVALID") == 0)
      videoFrameResolutionReason = ResolutionReason::PRESENTATION_INVALID;
    else if (std::strcmp(reason, "RETAINED_WORK_NOT_ELIGIBLE") == 0)
      videoFrameResolutionReason = ResolutionReason::RETAINED_WORK_NOT_ELIGIBLE;
    else if (std::strcmp(reason, "GEOMETRY_PUBLICATION_ABSENT") == 0)
      videoFrameResolutionReason = ResolutionReason::GEOMETRY_PUBLICATION_ABSENT;
    else if (std::strcmp(reason, "GEOMETRY_PUBLICATION_INVALID") == 0)
      videoFrameResolutionReason = ResolutionReason::GEOMETRY_PUBLICATION_INVALID;
    else if (std::strcmp(reason, "PUBLICATION_FRAME_IDENTITY_MISMATCH") == 0)
      videoFrameResolutionReason = ResolutionReason::PUBLICATION_FRAME_IDENTITY_MISMATCH;
    else if (std::strcmp(reason, "RENDERER_EXECUTION_GENERATION_ABSENT") == 0)
      videoFrameResolutionReason = ResolutionReason::RENDERER_EXECUTION_GENERATION_ABSENT;
    else if (std::strcmp(reason, "COMPOSITION_GRAPH_ABSENT") == 0)
      videoFrameResolutionReason = ResolutionReason::COMPOSITION_GRAPH_ABSENT;
    else if (std::strcmp(reason, "EXACT_COMPLETED_VIDEO_TARGET_ABSENT") == 0)
      videoFrameResolutionReason = ResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_ABSENT;
    else if (std::strcmp(reason, "EXACT_COMPLETED_VIDEO_TARGET_INVALID") == 0)
      videoFrameResolutionReason = ResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_INVALID;
    else if (std::strcmp(reason, "RUNTIME_TARGET_IDENTITY_INVALID") == 0)
      videoFrameResolutionReason = ResolutionReason::RUNTIME_TARGET_IDENTITY_INVALID;
    else if (std::strcmp(reason, "RUNTIME_TARGET_GENERATION_ABSENT") == 0)
      videoFrameResolutionReason = ResolutionReason::RUNTIME_TARGET_GENERATION_ABSENT;
    else if (std::strcmp(reason, "RENDER_MANAGER_WORK_TICKET_REVOKED") == 0)
      videoFrameResolutionReason = ResolutionReason::RENDER_MANAGER_WORK_TICKET_REVOKED;
    else if (std::strcmp(reason, "CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED") == 0)
      videoFrameResolutionReason = ResolutionReason::CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED;
    if (!KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
            KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG))
      return;
    const auto key = std::string(reason) + ":" +
                     std::to_string(presentation.identity.epoch) + ":" +
                     std::to_string(presentation.identity.sequence) + ":" +
                     std::to_string(presentation.identity.timelineGeneration) + ":" +
                     std::to_string(owner.OwnerInstanceIdentity().value) + ":" +
                     std::to_string(owner.Generation());
    if (key == m_lastVideoGeometryResolutionDiagnostic)
      return;
    const auto completedTarget = owner.VideoGraph()
                                     ? owner.VideoGraph()->ObserveExactPublication(
                                           presentation.identity, std::nullopt,
                                           presentation.rendererCapabilities
                                               .rendererExecutionGeneration)
                                     : std::nullopt;
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGINFO,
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
              completedTarget.has_value(),
              completedTarget && completedTarget->IsStructurallyValid() &&
                  completedTarget->key.source == presentation.identity,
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
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation;
    if (sourcePresentation.selectedFieldSample)
    {
      fieldOperation = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
          sourcePresentation.fieldRequirement, sourcePresentation.identity,
          sourcePresentation.rendererCapabilities.rendererExecutionGeneration,
          owner.Generation(), sourcePresentation.selectedFieldSample->identity.ordinal);
      if (!fieldOperation || fieldOperation->sample != *sourcePresentation.selectedFieldSample)
      {
        logGeometryResolutionRejection("FIELD_OPERATION_NOT_CURRENT", owner);
        return std::nullopt;
      }
    }
    const bool bobRequired = sourcePresentation.fieldRequirement.deinterlace ==
                             KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB;
    if (bobRequired && !fieldOperation)
    {
      logGeometryResolutionRejection("BOB_FIELD_SELECTION_UNAVAILABLE", owner);
      return std::nullopt;
    }
    const auto completedVideo = ownerVideo
                                    ? ownerVideo->ObserveExactPublication(
                                          sourcePresentation.identity, fieldOperation,
                                          sourcePresentation.rendererCapabilities
                                              .rendererExecutionGeneration)
                                    : std::nullopt;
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
        {completedVideo->key.targetGeneration, completedVideo->key.imageGeneration},
        processedExtent};
    auto resolved = ResolveVulkanRuntimeVideoFrame(
        *sourcePresentation.geometryPublication,
        sourcePresentation.rendererCapabilities.rendererExecutionGeneration, owner.Generation(),
        targetIdentity, {targetGeneration}, {outputExtent.width, outputExtent.height}, resource,
        sourcePresentation.workTicket, fieldOperation);
    if (!resolved)
      logGeometryResolutionRejection("CANONICAL_GEOMETRY_OR_PLACEMENT_REJECTED", owner);
    else
    {
      if (KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
              KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG))
      {
        const auto key = "ACCEPTED:" + std::to_string(resolved->source.epoch) + ":" +
                         std::to_string(resolved->source.sequence) + ":" +
                         std::to_string(resolved->source.timelineGeneration) + ":" +
                         std::to_string(owner.OwnerInstanceIdentity().value) + ":" +
                         std::to_string(owner.Generation()) + ":" +
                         std::to_string(resolved->geometry->targetGeneration.value);
        if (key != m_lastVideoGeometryResolutionDiagnostic)
        {
          KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
              KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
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
    }
    return resolved;
  };

  const auto currentFrame = resolveForRuntime(presentation, *runtime);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto ticket = presentation.workTicket;
    const bool ticketValid = ticket &&
        m_renderManager->ValidateVideoPresentationWorkTicket(*ticket);
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> selectedFieldOperation;
    bool selectedFieldOperationValid = true;
    if (presentation.selectedFieldSample)
    {
      selectedFieldOperation = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
          presentation.fieldRequirement, presentation.identity,
          presentation.rendererCapabilities.rendererExecutionGeneration,
          runtime->Generation(), presentation.selectedFieldSample->identity.ordinal);
      selectedFieldOperationValid = selectedFieldOperation &&
                                    selectedFieldOperation->sample ==
                                        *presentation.selectedFieldSample;
    }
    const auto exactT = runtime->VideoGraph() && presentation.IsCurrent() && ticket &&
                                selectedFieldOperationValid
                            ? runtime->VideoGraph()->ObserveExactPublication(
                                  presentation.identity, selectedFieldOperation,
                                  presentation.rendererCapabilities.rendererExecutionGeneration)
                            : std::nullopt;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(videoFrameResolutionReason),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                  VIDEO_FRAME_INPUT_RESOLUTION),
        {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
         runtime->OwnerInstanceIdentity().value, runtime->Generation(),
         presentation.identity.epoch, presentation.identity.sequence,
         presentation.identity.timelineGeneration,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0,
         exactT && exactT->IsStructurallyValid() && exactT->key.workTicket == ticket
             ? exactT->key.targetGeneration
             : 0,
         exactT && exactT->IsStructurallyValid() && exactT->key.workTicket == ticket
             ? exactT->key.imageGeneration
             : 0,
         runtime->OutputPresentationTargetGeneration(),
         runtime->VideoGraph() ? runtime->VideoGraph()->ExecutionContext().contextGeneration : 0});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(videoFrameResolutionReason),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                  VIDEO_FRAME_INPUT_STATE),
        {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
         static_cast<uint64_t>(videoExpected), static_cast<uint64_t>(presentation.IsCurrent()),
         static_cast<uint64_t>(ticketValid),
         static_cast<uint64_t>(exactT && exactT->IsStructurallyValid() &&
                               exactT->key.workTicket == ticket),
         static_cast<uint64_t>(currentFrame.has_value()),
         runtime->FrameCoordinator()
             ? static_cast<uint64_t>(runtime->FrameCoordinator()->State())
             : 0,
         static_cast<uint64_t>(runtime->CompositionGraph() != nullptr),
         static_cast<uint64_t>(runtime->VideoGraph() != nullptr),
         static_cast<uint64_t>(runtime->IsActive()),
         runtime->OutputPresentationTargetGeneration(), runtime->Generation()});
  }
  std::optional<VulkanCompositionVideoPlacement> placement;
  std::optional<KODI::VIDEO::ResolvedPresentationGeometry> resolvedGeometry;
  if (currentFrame)
  {
    placement = currentFrame->placement;
    resolvedGeometry = currentFrame->geometry;
  }

  if (resolvedGeometry && presentation.geometryPublication &&
      KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG))
  {
    const auto& source = presentation.geometryPublication->source;
    const auto& layout = source.layout;
    const auto& semantic = presentation.geometryPublication->semantic;
    const auto key = KODI::UTILS::MakeVideoGeometryDiagnosticKey(
        runtime->OwnerInstanceIdentity().value, runtime->Generation(),
        *presentation.geometryPublication, *resolvedGeometry);
    if (!m_lastVideoGeometryDiagnosticKey || *m_lastVideoGeometryDiagnosticKey != key)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VIDEO-GEOMETRY-SOURCE frame={}:{}:{} decoded={}x{} visible={}x{} "
          "coded={}x{} crop={},{},{},{} sar={}/{} orientation={} origin={}",
          presentation.identity.epoch, presentation.identity.sequence,
          presentation.identity.timelineGeneration, layout.decodedWidth, layout.decodedHeight,
          layout.visibleWidth, layout.visibleHeight, layout.codedWidth, layout.codedHeight,
          layout.cropLeft, layout.cropTop, layout.cropRight, layout.cropBottom,
          source.sampleAspectRatio.numerator, source.sampleAspectRatio.denominator,
          source.orientationDegrees, static_cast<int>(source.orientationOrigin));
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VIDEO-GEOMETRY-SEMANTIC identity={} source=({},{},{},{}) "
          "destination=({},{},{},{}) view=({},{},{},{}) rotation={} warp={}",
          semantic.identity.value, semantic.source.x1, semantic.source.y1, semantic.source.x2,
          semantic.source.y2, semantic.destination.x1, semantic.destination.y1,
          semantic.destination.x2, semantic.destination.y2, semantic.view.x1, semantic.view.y1,
          semantic.view.x2, semantic.view.y2, static_cast<int>(semantic.rotation),
          static_cast<int>(semantic.warp));
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VIDEO-GEOMETRY-TARGET surface={} drawable={} targetGeneration={} "
          "physical={}x{} logical=UNAVAILABLE platformScale=UNUSED",
          key.surfaceGeneration, key.drawableGeneration, key.targetGeneration, key.targetWidth,
          key.targetHeight);
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VIDEO-GEOMETRY-RESOURCE runtimeOwner={} runtimeGeneration={} frame={}:{}:{} "
          "resourceTargetGeneration={} resourceImageGeneration={} expectedExtent={}x{} "
          "actualExtent={}x{} decodedSample=({},{},{},{}) compositionSample=({},{},{},{})",
          key.runtimeOwner, key.runtimeGeneration, presentation.identity.epoch,
          presentation.identity.sequence, presentation.identity.timelineGeneration,
          resolvedGeometry->compositionResourceIdentity.targetGeneration,
          resolvedGeometry->compositionResourceIdentity.imageGeneration,
          KODI::VIDEO::ExpectedCompositionResourceExtent(source).width,
          KODI::VIDEO::ExpectedCompositionResourceExtent(source).height,
          resolvedGeometry->compositionResourceExtent.width,
          resolvedGeometry->compositionResourceExtent.height,
          resolvedGeometry->decodedSampleProvenance.x1,
          resolvedGeometry->decodedSampleProvenance.y1,
          resolvedGeometry->decodedSampleProvenance.x2,
          resolvedGeometry->decodedSampleProvenance.y2, resolvedGeometry->sample.x1,
          resolvedGeometry->sample.y1, resolvedGeometry->sample.x2, resolvedGeometry->sample.y2);
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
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
      const bool exactVideoTargetPending =
          videoFrameResolutionReason ==
          KODI::UTILS::FlightVideoFrameResolutionReason::EXACT_COMPLETED_VIDEO_TARGET_ABSENT;
      CLog::Log(reason <= 2 || reason == 5 || exactVideoTargetPending ? LOGDEBUG : LOGWARNING,
                "VIDEO-GEOMETRY-REJECT reason={} frame={}:{}:{} semantic={} targetGeneration={}",
                exactVideoTargetPending ? "EXACT_COMPLETED_VIDEO_TARGET_ABSENT" : reasons[reason],
                presentation.identity.epoch, presentation.identity.sequence,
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
    // The vblank this selection targeted belongs to the newly selected frame. A retained near-due
    // frame is already late, and an unanchored selection has no target: neither is held.
    const int64_t selectedTargetVblankNs = m_selectedTargetVblankNs.load(std::memory_order_relaxed);
    if (selectedSource && !retainedNearDueSelected &&
        m_frameLatencyRefreshAnchored.load(std::memory_order_relaxed) && selectedTargetVblankNs > 0)
    {
      m_latchWindowTarget = LatchWindowTarget{*selectedSource, selectedTargetVblankNs};
      timespec selectedAt{};
      if (clock_gettime(static_cast<clockid_t>(m_presentedClockId.load(std::memory_order_acquire)),
                        &selectedAt) == 0)
        m_latchWindowTarget->selectedNs =
            static_cast<int64_t>(selectedAt.tv_sec) * 1'000'000'000 + selectedAt.tv_nsec;
    }
    else
      m_latchWindowTarget.reset();
    const auto selectedTarget =
        selectedSource && runtime->VideoGraph() && videoFrame && videoFrame->workTicket &&
                videoFrame->runtimeGeneration == runtime->Generation()
            ? runtime->VideoGraph()->ObserveExactPublication(
                  *selectedSource, videoFrame->fieldOperation,
                  videoFrame->rendererExecutionGeneration)
            : std::nullopt;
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
        selectedTarget.has_value(),
        selectedTarget ? selectedTarget->key.targetGeneration : 0,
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

  const auto selectedVideoFrame = videoFrame;
  const bool frameAccepted = runtime->SetPresentedVideoFrame(videoExpected, std::move(videoFrame));
  if (frameAccepted && selectedVideoFrame && runtime->FrameCoordinator())
  {
    KODI::RENDERING::VULKAN::VulkanRuntimeFrameInput selectedInput;
    selectedInput.videoExpected = true;
    selectedInput.videoFrame = selectedVideoFrame;
    selectedInput.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                              KODI::VIDEO::GuiColorPrimaries::BT709,
                              KODI::VIDEO::GuiColorTransfer::LINEAR,
                              KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    selectedInput.guiReferenceWhiteIsSdr = true;
    selectedInput.guiPremultipliedAlpha = true;
    selectedInput.guiReferenceWhiteNits = runtime->GuiReferenceWhiteNits();
    selectedInput.outputTransform = runtime->OutputTransform();
    selectedInput.outputTransformGeneration = runtime->OutputTransformGeneration();
    selectedInput.realizationGeneration = runtime->RealizationGeneration();
    selectedInput.compositionMode =
        KODI::RENDERING::VULKAN::VulkanCompositionMode::VIDEO_GUI;
    static_cast<void>(runtime->FrameCoordinator()->AdoptPreparedVideoGui(
        *m_renderManager, selectedInput));
  }
  if (resolvedGeometry)
  {
    const uint8_t disposition = !placement ? 3 : frameAccepted ? 1 : 2;
    const int diagnosticLevel = disposition == 1 ? LOGDEBUG : LOGWARNING;
    if (KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory(
            KODI::UTILS::VulkanDiagnosticCategory::VIDEO, diagnosticLevel))
    {
      const VideoGeometryConsumeDiagnosticKey key{
          resolvedGeometry->frameIdentity.epoch,
          resolvedGeometry->frameIdentity.sequence,
          resolvedGeometry->frameIdentity.timelineGeneration,
          resolvedGeometry->semanticIdentity.value,
          resolvedGeometry->targetIdentity,
          resolvedGeometry->targetGeneration,
          disposition};
      if (!m_lastVideoGeometryConsumeDiagnosticKey ||
          *m_lastVideoGeometryConsumeDiagnosticKey != key)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VulkanDiagnosticCategory::VIDEO, diagnosticLevel,
            "VIDEO-GEOMETRY-{} frame={}:{}:{} semantic={} surface={} drawable={} "
            "targetGeneration={} backend=VULKAN result={} reason={}",
            disposition == 1 ? "CONSUME" : "REJECT", key.frameEpoch, key.frameSequence,
            key.frameTimelineGeneration, key.semanticIdentity, key.target.surface.generation,
            key.target.drawable.value, key.targetGeneration.value,
            disposition == 1 ? "ACCEPTED" : "REJECTED",
            disposition == 2   ? "RUNTIME_FRAME_CONTRACT"
            : disposition == 3 ? "UNSUPPORTED_NONLINEAR_WARP"
                               : "NONE");
        m_lastVideoGeometryConsumeDiagnosticKey = key;
      }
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
    const auto stagedPreparation = m_runtimeController->StagedPreparationObservation();
    const bool sourceMismatch = stagedFrame && staged->RequiresCandidateVideoExecution() &&
                                stagedPreparation &&
                                stagedPreparation->intent.sourceIdentity != presentation.identity;
    const auto& candidateFrameAuthorization =
        presentation.candidateFrameExecutionAuthorization;
    const bool admittedFrameStillQualified =
        sourceMismatch && candidateFrameAuthorization && presentation.workTicket &&
        candidateFrameAuthorization->frameIdentity == presentation.identity &&
        candidateFrameAuthorization->frameHandle == presentation.handle &&
        candidateFrameAuthorization->executionBinding.owner == staged->OwnerInstanceIdentity() &&
        candidateFrameAuthorization->executionBinding.runtimeGeneration == staged->Generation() &&
        candidateFrameAuthorization->executionBinding.presentationIdentity ==
            staged->OutputPresentationTargetIdentity() &&
        candidateFrameAuthorization->executionBinding.presentationGeneration.value ==
            staged->OutputPresentationTargetGeneration() &&
        m_renderManager->ValidateVideoPresentationWorkTicket(*presentation.workTicket) &&
        m_renderManager->GetVideoPresentationWorkTicketState(*presentation.workTicket) ==
            KODI::VIDEO::VideoPresentationWorkTicketState::VALID &&
        IsOutputPreparationCandidateFrameCurrent(*candidateFrameAuthorization);
    if (sourceMismatch && !admittedFrameStillQualified)
      stagedFrame.reset();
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
#if defined(KODI_OUTPUT_TRANSITION_DIAGNOSTICS)
  {
    // Stall diagnostic: one line when an output transition stays pending for >250 ms.
    static std::optional<uint64_t> stallTransition;
    static std::chrono::steady_clock::time_point stallStart;
    static int stallLogged{0};
    std::optional<KODI::VIDEO::PendingOutputRecord> stallPending;
    {
      auto& service = GetVideoOutputTransitionService();
      std::scoped_lock lock(service.Mutex());
      stallPending = service.Observer().Coordinator().GetPending();
    }
    const auto now = std::chrono::steady_clock::now();
    if (!stallPending)
    {
      stallTransition.reset();
      stallLogged = 0;
    }
    else if (stallTransition != stallPending->transitionGeneration)
    {
      stallTransition = stallPending->transitionGeneration;
      stallStart = now;
      stallLogged = 0;
    }
    else if (stallLogged < 3 &&
             now - stallStart > std::chrono::milliseconds(250 + 1000 * stallLogged))
    {
      ++stallLogged;
      const auto staged =
          m_runtimeController ? m_runtimeController->StagedPreparationObservation() : std::nullopt;
      const auto* stagedRuntime =
          m_runtimeController ? m_runtimeController->StagedExecutionRuntime() : nullptr;
      KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                "OUTPUT-TRANSITION-STALL transition={} state={} destructive={} staged={} arm={} "
                "candidateOwner={} stagedRuntime={} preparedForActivation={} controllerState={} "
                "lastFailure={} elapsedMs={} requiresVideoExec={} videoExecReady={} "
                "sdrOutput={} videoSdrOutput={} videoPqOutput={}",
                stallPending->transitionGeneration, static_cast<int>(stallPending->state),
                stallPending->destructiveActivation.has_value(), staged.has_value(),
                staged ? static_cast<int>(staged->armState) : -1,
                staged ? staged->candidateOwner.value : 0, stagedRuntime != nullptr,
                stagedRuntime && stagedRuntime->IsPreparedForActivation(),
                m_runtimeController ? static_cast<int>(m_runtimeController->CurrentState()) : -1,
                m_runtimeController ? m_runtimeController->LastProgressFailureReason() : "NONE",
                std::chrono::duration_cast<std::chrono::milliseconds>(now - stallStart).count(),
                stagedRuntime && stagedRuntime->RequiresCandidateVideoExecution(),
                stagedRuntime && stagedRuntime->IsCandidateVideoExecutionReady(),
                stagedRuntime && stagedRuntime->HasCompletedSdrOutputForPresentation(),
                stagedRuntime && stagedRuntime->HasCompletedVideoSdrOutputForPresentation(),
                stagedRuntime && stagedRuntime->HasCompletedVideoPqOutputForPresentation());
    }
  }
#endif
  ConsumeRuntimeContentRequirement();
  ConsumeVideoOutputPreparationRequest();
  RefreshOutputEnvironmentOnOwnerThread();
  // Requalify persistent output facts against the accepted environment while its exact pending
  // environment observation still names the active physical runtime. Consuming a queued
  // VIDEO_GUI participant request first can legitimately replace the GUI_ONLY request used to
  // identify that environment-only successor; the active runtime then no longer matches that
  // observation even though its surface and GUI producers still own the same facts. This step
  // publishes only S/I/GUI preparation and grants no frame, target, ticket or presentation
  // authority. The queued participant request is applied immediately afterward, before candidate
  // progression, so readiness is evaluated against the latest accepted recipe.
  RequalifyPersistentPreparationForPendingEnvironmentSuccessor();
  ConsumeRuntimeOutputRequest();
  ReconcileReadyStagedVideoCandidatePreparation();
  ProgressTerminalVideoProducerBaseline();
  // Publish the exact terminal physical baseline while its committed runtime identity is still
  // available to resolve. This operation grants only GUI-only logical baseline facts; it does
  // not release or replace the VideoGraph's outstanding GPU/producer ownership. The following
  // detach progression remains responsible for that exact lifetime.
  ProgressPendingVideoGraphDetach();
}

void CWinSystemWaylandVulkan::OnOutputPreparationReady() noexcept
{
  // The app-message dispatcher invokes this on Kodi's main/runtime-owner thread. The Wayland
  // callback only posts the message; all exact candidate reconciliation remains owner-thread work.
  if (!CheckRuntimeOwnerThread())
    return;
  ProgressRuntimeStateBeforeRender();
  // This is also the owner wake after renderer reconfiguration. Progress the accepted recipe
  // immediately after its persistent S/I/GUI facts have been revalidated; candidate construction
  // must not wait for a video picture or GUI redraw to call BeginRender().
  if (m_runtimeController)
    static_cast<void>(m_runtimeController->Progress());
}

void CWinSystemWaylandVulkan::RequalifyPersistentPreparationForPendingEnvironmentSuccessor()
    noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;

  if (!CheckRuntimeOwnerThread() || !m_runtimeController || !m_renderManager ||
      m_runtimeRecipeUpdatePending)
    return;

  const auto pending = m_runtimeController->ObservePendingEnvironmentTransition();
  if (!pending || !pending->activeOwner.IsValid() || pending->activeRuntimeGeneration == 0 ||
      !pending->activeTargetGeneration.IsValid() || !pending->activeTargetIdentity.IsValid() ||
      !pending->outputPolicy.IsValid() || !pending->runtimeOutputRequest.IsValid() ||
      !m_runtimeRecipe.videoRequest || m_runtimeRecipe.outputTransitionCorrelation ||
      m_runtimeRecipe.videoOutputPreparationIntent ||
      m_runtimeRecipe.runtimeOutputRequest != pending->runtimeOutputRequest ||
      m_runtimeRecipe.outputPolicy != pending->outputPolicy ||
      m_runtimeRecipe.outputEnvironment.Identity() != pending->desiredEnvironment.Identity())
    return;

  const auto published = GetVideoColorPolicyAuthority().GetPublished();
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (!published || !published->hasOutputEnvironment || !published->HasValidGenerations() ||
      !pending->desiredEnvironment.IsValidForDisplay(published->display.generation) ||
      published->outputEnvironment.Identity() != pending->desiredEnvironment.Identity() ||
      !HasSameOutputEnvironmentSnapshot(published->outputEnvironment,
                                        pending->desiredEnvironment) ||
      !pending->desiredEnvironment.HasAuthoritativeGuiFacts() || !presentation.active ||
      !presentation.active->AdmitsNewUse() ||
      presentation.active->generation != pending->activeTargetGeneration ||
      presentation.active->identity != pending->activeTargetIdentity)
    return;

  auto* const active = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
      pending->activeTargetGeneration, pending->activeTargetIdentity);
  const auto activeOutputPolicy = active ? active->OutputPolicy() : std::nullopt;
  const auto activeEnvironment = active ? active->OutputEnvironment() : std::nullopt;
  const auto activeRuntimeOutputRequest =
      active ? active->OutputTransform().runtimeOutputRequest : std::nullopt;
  const auto* const wayland = active ? active->WaylandTarget() : nullptr;
  const auto* const surface = wayland ? &wayland->Target() : nullptr;
  const bool activeOutputRequestStillExact =
      activeRuntimeOutputRequest &&
      *activeRuntimeOutputRequest == pending->activeRuntimeOutputRequest &&
      pending->activeRuntimeOutputRequest.IsValid() &&
      (pending->runtimeOutputRequest == pending->activeRuntimeOutputRequest ||
       (pending->runtimeOutputRequest.IsValid() &&
        pending->runtimeOutputRequest.domain == RuntimeOutputDomain::SDR &&
        pending->runtimeOutputRequest.participants == RuntimeOutputParticipants::VIDEO_GUI &&
        pending->activeRuntimeOutputRequest.domain == RuntimeOutputDomain::SDR &&
        pending->activeRuntimeOutputRequest.participants == RuntimeOutputParticipants::GUI_ONLY &&
        pending->activeRuntimeOutputRequest.generation < pending->runtimeOutputRequest.generation &&
        m_runtimeRecipe.videoRequest.has_value() && active && active->VideoGraph()));
  if (!active || active != m_runtimeController->CurrentExecutionRuntime() || !active->IsActive() ||
      !active->VideoGraph() || active->OwnerInstanceIdentity() != pending->activeOwner ||
      active->Generation() != pending->activeRuntimeGeneration || !activeOutputPolicy ||
      *activeOutputPolicy != pending->outputPolicy || !activeEnvironment ||
      activeEnvironment->Identity() != pending->activeEnvironment ||
      !activeEnvironment->HasAuthoritativeGuiFacts() ||
      active->OutputPresentationTargetGeneration() != pending->activeTargetGeneration.value ||
      active->OutputPresentationTargetIdentity() != pending->activeTargetIdentity || !surface ||
      !surface->IsReady() ||
      surface->Identity().surface != pending->activeTargetIdentity.surface ||
      surface->Identity().presentationGeneration != pending->activeTargetGeneration.value ||
      surface->Identity().drawable != pending->activeTargetIdentity.drawable ||
      surface->Identity().swapchainGeneration == 0 ||
      surface->Identity().executionContext != wayland->Realization().executionContext ||
      wayland->Realization().surfaceEncoding != OutputSurfaceEncoding::SDR ||
      wayland->Realization().primaries != OutputColorPrimaries::BT709 ||
      wayland->Realization().transfer != OutputColorTransfer::SDR ||
      wayland->Realization().channelDepth != 8 ||
      wayland->Realization().range != pending->activeTargetIdentity.output.range ||
      !HasSameOutputEnvironmentPolicyFacts(*activeEnvironment,
                                           pending->desiredEnvironment) ||
      !activeOutputRequestStillExact ||
      m_outputPreparationRuntimeOwner != pending->activeOwner ||
      m_outputPreparationSwapchainGeneration != surface->Identity().swapchainGeneration)
    return;

  const auto surfaceSnapshot = GetOutputPreparationSurfaceSnapshot();
  const auto guiSnapshot = GetOutputPreparationGuiSnapshot();
  const auto domain = ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                                      VideoOutputMode::SDR);
  if (!domain || !surfaceSnapshot.IsValid() || !guiSnapshot.IsValid() ||
      surfaceSnapshot.facts.availability != OutputPreparationAvailability::AVAILABLE ||
      surfaceSnapshot.facts.encoding != wayland->Realization().surfaceEncoding ||
      surfaceSnapshot.facts.channelDepth != wayland->Realization().channelDepth ||
      surfaceSnapshot.facts.range != wayland->Realization().range ||
      guiSnapshot.facts.availability != OutputPreparationAvailability::AVAILABLE ||
      guiSnapshot.facts.encoding != domain->guiEncoding ||
      guiSnapshot.facts.range != pending->desiredEnvironment.range ||
      guiSnapshot.facts.sdrReferenceWhiteNits !=
          *pending->desiredEnvironment.guiReferenceWhiteNits ||
      guiSnapshot.facts.preparedResourceGeneration != 0)
    return;

  constexpr uint8_t persistentMask =
      static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
      static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
      static_cast<uint8_t>(OutputPreparationComponentMask::GUI);
  const auto qualification =
      m_renderManager->OutputPreparationCollectorQualificationGeneration();
  const auto storedMask = static_cast<uint8_t>(GetVideoOutputPreparationAuthority().StoredComponentMask());
  if ((storedMask & persistentMask) == persistentMask)
    return;

  const auto result = m_renderManager->RequalifyPersistentNativeSdrPreparation(
      qualification, pending->desiredEnvironment, pending->activeTargetGeneration,
      pending->activeTargetIdentity, surfaceSnapshot, guiSnapshot);
  if (result.status == OutputPreparationPublicationStatus::PUBLISHED ||
      result.status == OutputPreparationPublicationStatus::UNCHANGED)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "OUTPUT-PREPARATION-REQUALIFICATION result=READY qualification={} environment={}:{} "
        "activeOwner={} runtimeGeneration={} targetGeneration={} surfacePublication={} "
        "guiPublication={} frameAuthority=NONE ticket=NONE permit=NONE",
        qualification, pending->desiredEnvironment.Identity().displayGeneration,
        pending->desiredEnvironment.Identity().settingsGeneration,
        pending->activeOwner.value, pending->activeRuntimeGeneration,
        pending->activeTargetGeneration.value, surfaceSnapshot.publicationGeneration,
        guiSnapshot.publicationGeneration);
  }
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
      intent.desiredOutputState,
      std::nullopt};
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

void CWinSystemWaylandVulkan::ProgressTerminalVideoProducerBaseline() noexcept
{
  if (!CheckRuntimeOwnerThread() || !m_terminalVideoProducerBaselineHandoff ||
      !m_runtimeController || m_renderManager)
    return;

  const auto handoff = *m_terminalVideoProducerBaselineHandoff;
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (!presentation.active || !presentation.active->AdmitsNewUse() ||
      presentation.active->generation != handoff.target.targetGeneration ||
      presentation.active->identity != handoff.target.targetIdentity)
  {
    // The terminal proof names one physical target only. It cannot follow a replacement target.
    m_terminalVideoProducerBaselineHandoff.reset();
    return;
  }

  auto* const runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
      handoff.target.targetGeneration, handoff.target.targetIdentity);
  if (!runtime)
    return;
  if (runtime->OwnerInstanceIdentity() != handoff.runtimeOwner ||
      runtime->Generation() != handoff.runtimeGeneration)
  {
    m_terminalVideoProducerBaselineHandoff.reset();
    return;
  }

  // This terminal handoff may coexist with an exact GPU reader that still owns the old producer
  // target. The runtime and graph remain alive under their existing retirement owner; only the
  // GUI-only logical baseline is adopted. A producer transaction, pending submission, live frame,
  // or open graph admission is still an unconditional blocker.
  if (const auto* video = runtime->VideoGraph();
      video && (video->RuntimeGeneration() != handoff.runtimeGeneration ||
                video->IsAcceptingNewWork() || video->HasPendingSubmission() ||
                video->ProducerTransactionMayBeActive() || runtime->IsVideoFrameExpected() ||
                runtime->PresentedVideoSourceIdentity()))
    return;

  const auto status = PublishActiveOutputPreparationFacts(*runtime);
  if (status == OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME)
    return;

  if (status == OutputPreparationFactsStatus::READY)
  {
    m_terminalVideoProducerBaselineHandoff.reset();
    CLog::Log(LOGINFO,
              "VIDEO-PRODUCER-PHYSICAL-BASELINE result=ADOPTED targetGeneration={} "
              "runtimeOwner={} runtimeGeneration={} qualification={} outstandingVideoGraph={} "
              "presentationAuthority=UNCHANGED",
              handoff.target.targetGeneration.value, handoff.runtimeOwner.value,
              handoff.runtimeGeneration, handoff.producerQualificationGeneration,
              runtime->VideoGraph() && runtime->VideoGraph()->HasOutstandingOwnership());
    return;
  }

  // Rejected physical identity/contract is terminal for this exact handoff. Retrying it could
  // only turn stale teardown evidence into authority for a later output.
  m_terminalVideoProducerBaselineHandoff.reset();
  CLog::Log(LOGWARNING,
            "VIDEO-PRODUCER-PHYSICAL-BASELINE result=REJECTED targetGeneration={} "
            "runtimeOwner={} runtimeGeneration={} reason={}",
            handoff.target.targetGeneration.value, handoff.runtimeOwner.value,
            handoff.runtimeGeneration, m_outputPreparationFactsDiagnostic.reason);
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
    return;
  }

  // SDR VIDEO_GUI after a physically active PQ output (HDR -> SDR live switch). The SDR source's
  // first pictures are refused by the active PQ runtime, so AddVideoPicture() cannot be relied on
  // to emit the native SDR preparation request before this changed application request reaches
  // runtime replacement. Publish it here, on the same owner pass and before
  // ConsumeVideoOutputPreparationRequest(), from the exact publication and application request,
  // so the successor gate sees an SDR preparation intent instead of a non-stageable change.
  // Physical PQ can be established either by a Wayland image description or by a compositor WSI
  // transport such as Gamescope. Therefore the proof is the common active presentation target
  // together with its exact committed runtime, not the presence of a Kodi-owned description.
  if (publication.requirement == KODI::WINDOWING::RuntimeContentRequirement::SDR &&
      currentRequest && currentRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      currentRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      m_renderManager)
  {
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    if (!presentation.active || presentation.active->identity.output.surfaceEncoding !=
                                    KODI::VIDEO::OutputSurfaceEncoding::PQ)
      return;

    const auto nativeSnapshot = GetNativeSurfaceSnapshotForRuntime();
    const auto* activeRuntime =
        m_runtimeController ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                  presentation.active->generation, presentation.active->identity)
                            : nullptr;
    const auto activeOutputPolicy = activeRuntime ? activeRuntime->OutputPolicy() : std::nullopt;
    const auto* activeWaylandTarget = activeRuntime ? activeRuntime->WaylandTarget() : nullptr;
    const auto activeWaylandIdentity =
        activeWaylandTarget ? activeWaylandTarget->Target().Identity()
                            : KODI::RENDERING::VULKAN::VulkanWaylandPresentationTargetIdentity{};
    const bool exactActivePqPresentation =
        nativeSnapshot && nativeSnapshot->geometry.drawableGeneration &&
        presentation.active->identity.output.primaries ==
            KODI::VIDEO::OutputColorPrimaries::BT2020 &&
        presentation.active->identity.output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
        presentation.active->identity.output.targetEncoding ==
            KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
        presentation.active->identity.surface == nativeSnapshot->surfaceIdentity &&
        presentation.active->identity.drawable == *nativeSnapshot->geometry.drawableGeneration &&
        activeRuntime && activeOutputPolicy &&
        activeRuntime->OutputPresentationTargetGeneration() ==
            presentation.active->generation.value &&
        activeRuntime->OutputPresentationTargetIdentity() == presentation.active->identity &&
        activeOutputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
        activeOutputPolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
        activeWaylandTarget && activeWaylandTarget->Target().IsReady() &&
        activeWaylandIdentity.IsValid() &&
        activeWaylandIdentity.surface == presentation.active->identity.surface &&
        activeWaylandIdentity.drawable == presentation.active->identity.drawable;
    if (!exactActivePqPresentation)
      return;

    const auto snapshots = GetVideoColorPolicyAuthority().GetPublished();
    if (!snapshots || !snapshots->HasValidGenerations() ||
        snapshots->display.generation != publication.displayPolicyGeneration ||
        !snapshots->outputEnvironment.IsValidForDisplay(publication.displayPolicyGeneration) ||
        !snapshots->outputEnvironment.HasAuthoritativeGuiFacts() ||
        !snapshots->outputEnvironment.range)
    {
      CLog::Log(LOGWARNING, "NATIVE-SDR-PREPARATION result=SNAPSHOT_UNAVAILABLE");
      return;
    }

    KODI::VIDEO::VideoOutputColorState outputState;
    outputState.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
    outputState.mode = KODI::VIDEO::VideoOutputMode::SDR;
    outputState.renderTarget.mode = snapshots->renderer.renderTargetMode;
    outputState.outputSignal.decision = KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
    if (!KODI::VIDEO::IsVideoColorOutputStateValid(outputState))
    {
      CLog::Log(LOGWARNING, "NATIVE-SDR-PREPARATION result=OUTPUT_STATE_INVALID");
      return;
    }
    const auto outputDescription = KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
        outputState, *snapshots->outputEnvironment.range);
    if (!outputDescription)
    {
      CLog::Log(LOGWARNING, "NATIVE-SDR-PREPARATION result=DESCRIPTION_UNAVAILABLE");
      return;
    }
    const auto preparation = m_renderManager->CreateVideoOutputPreparationRequestForOutput(
        publication, *currentRequest, snapshots->outputEnvironment, outputState, *outputDescription);
    CLog::Log(preparation ? LOGDEBUG : LOGWARNING,
              "NATIVE-SDR-PREPARATION result={} requestGeneration={} source={}:{}",
              preparation ? "REQUESTED" : "REJECTED", currentRequest->generation,
              publication.sourceEpoch, publication.sourceSequence);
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

    // A native SDR VIDEO_GUI preparation intent (HDR -> SDR live switch) owns this request in the
    // same way the PQ intent owns an HDR request above: it was published for this exact
    // application request together with its SDR PREPARING target. Do not treat it as an
    // abandoned PQ preparation and cancel the target it just nominated.
    {
      const auto& intent = m_runtimeRecipe.videoOutputPreparationIntent;
      if (m_runtimeRecipe.runtimeOutputRequest == request && intent && intent->IsValid() &&
          intent->desiredEncoding == OutputEncoding::SDR_BT709 &&
          intent->desiredMode == VideoOutputMode::SDR &&
          m_runtimeRecipe.outputPolicy.encoding == OutputSurfaceEncoding::SDR &&
          m_runtimeRecipe.outputPolicy.outputPrimaries == OutputColorPrimaries::BT709)
      {
        CLog::Log(LOGINFO,
                  "RUNTIME-OUTPUT-REQUEST result=OWNED_BY_NATIVE_SDR_INTENT generation={} intent={}",
                  request->generation, intent->intentGeneration);
        clearRequest();
        return;
      }
    }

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
        "RUNTIME-OUTPUT-CANDIDATE admission=REJECTED reason={} coordinatorCode={} "
        "request={} runtimeOwner={} runtimeGeneration={} ptaPreparing={}",
        static_cast<int>(observation.reason),
        observation.coordinatorRequest ? static_cast<int>(observation.coordinatorRequest->code)
                                       : -1,
        scope.request.generation, scope.runtimeCandidateOwner.value, scope.runtimeGeneration,
        scope.presentationGeneration.value);
    return;
  }
  const auto& coordinator = transitionService.Observer().Coordinator();
  const auto& pending = coordinator.GetPending();
  const bool pendingReady = pending && pending->state == PendingOutputState::READY;
  const bool correlationMatches = pendingReady &&
      coordinator.Correlate(pending->transitionGeneration) == observation.correlation;
  const bool armed = pendingReady && correlationMatches &&
      m_runtimeController->ArmStagedRuntimeOutputCandidate(scope, *observation.correlation);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        armed ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        armed ? 1 : (!pendingReady ? 2 : !correlationMatches ? 3 : 4),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::CANDIDATE_ARM),
        {KODI::UTILS::NextFlightDiagnosticIdentity(), scope.request.generation,
         scope.runtimeCandidateOwner.value, scope.runtimeGeneration,
         scope.presentationGeneration.value, scope.presentationIdentity.drawable.value,
         observation.correlation->coordinatorLifetimeIdentity.value,
         observation.correlation->transitionGeneration,
         pending ? static_cast<uint64_t>(pending->state) : 0,
         pending ? pending->transitionGeneration : 0,
         static_cast<uint64_t>(observation.classification),
         static_cast<uint64_t>(pendingReady && correlationMatches)});
  if (!armed)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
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

bool CWinSystemWaylandVulkan::OnVideoOutputPreparationRequested(
    const KODI::VIDEO::VideoOutputPreparationRequest& request)
{
  const auto recordRequest = [this, &request](uint16_t result) noexcept
  {
    if (request.desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709)
      CLog::Log(LOGDEBUG,
                "VULKAN-VIDEO-PREPARE-MAILBOX result={} intent={} source={}:{}:{} pending={} "
                "pendingIntent={} pendingSource={}:{}:{} pendingEncoding={}",
                result, request.intentGeneration, request.sourceIdentity.epoch,
                request.sourceIdentity.sequence, request.sourceIdentity.timelineGeneration,
                m_pendingVideoOutputPreparation.has_value(),
                m_pendingVideoOutputPreparation ? m_pendingVideoOutputPreparation->intentGeneration
                                                : 0,
                m_pendingVideoOutputPreparation
                    ? m_pendingVideoOutputPreparation->sourceIdentity.epoch : 0,
                m_pendingVideoOutputPreparation
                    ? m_pendingVideoOutputPreparation->sourceIdentity.sequence : 0,
                m_pendingVideoOutputPreparation
                    ? m_pendingVideoOutputPreparation->sourceIdentity.timelineGeneration : 0,
                m_pendingVideoOutputPreparation
                    ? static_cast<int>(m_pendingVideoOutputPreparation->desiredEncoding) : -1);
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        result == 1 ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        result, static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::PREPARATION_REQUEST),
        {KODI::UTILS::NextFlightDiagnosticIdentity(), request.intentGeneration,
         request.sourceIdentity.epoch, request.sourceIdentity.sequence,
         request.sourceIdentity.timelineGeneration, request.rendererLifecycleGeneration,
         request.rendererExecutionGeneration, request.rendererPolicyGeneration,
         request.displayPolicyGeneration, request.settingsPolicyGeneration,
         static_cast<uint64_t>(request.desiredEncoding),
         static_cast<uint64_t>(request.desiredMode)});
  };
  if (!request.IsValid())
  {
    recordRequest(0);
    return false;
  }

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
    {
      recordRequest(2);
      return false;
    }
    if (pending == request && pending.sourceIdentity == request.sourceIdentity)
    {
      recordRequest(3);
      return true;
    }
  }
  m_pendingVideoOutputPreparation = request;
  recordRequest(1);
  return true;
}

bool CWinSystemWaylandVulkan::IsPendingVideoOutputEnvironmentTransition(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const KODI::VIDEO::RendererOutputEnvironmentMismatchObservation& activeRuntime,
    const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest) const
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::RuntimeOutputParticipants;

  if (!m_runtimeController || !request.IsGenerationQualified() ||
      request.disposition != PolicyDisposition::SUPPORTED ||
      request.execution != ColorExecutionDisposition::DIRECT ||
      request.scanMode != SourceScanMode::INTERLACED ||
      request.fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::RENDER_BOB ||
      !request.fieldRequirement.fieldPairRequired || !request.outputEnvironment ||
      !applicationRequest.IsValid())
    return false;

  const auto pending = m_runtimeController->ObservePendingEnvironmentTransition();
  const auto published = GetVideoColorPolicyAuthority().GetPublished();
  const auto domain = ExpectedVideoGuiDomainContract(request.desiredOutput.encoding,
                                                     request.desiredOutput.mode);
  const bool applicationRequestMatchesActiveSdrTransition =
      pending && applicationRequest == pending->runtimeOutputRequest &&
      ((pending->runtimeOutputRequest == pending->activeRuntimeOutputRequest &&
        pending->runtimeOutputRequest.participants == RuntimeOutputParticipants::GUI_ONLY) ||
       (pending->runtimeOutputRequest.domain == RuntimeOutputDomain::SDR &&
        pending->runtimeOutputRequest.participants == RuntimeOutputParticipants::VIDEO_GUI &&
        pending->activeRuntimeOutputRequest.domain == RuntimeOutputDomain::SDR &&
        pending->activeRuntimeOutputRequest.participants == RuntimeOutputParticipants::GUI_ONLY &&
        pending->activeRuntimeOutputRequest.generation <
            pending->runtimeOutputRequest.generation));
  if (!pending || !published || !published->hasOutputEnvironment || !domain ||
      !applicationRequestMatchesActiveSdrTransition ||
      request.rendererGeneration != published->renderer.generation ||
      request.displayGeneration != published->display.generation ||
      request.settingsGeneration != published->settings.generation ||
      !HasSameOutputEnvironmentSnapshot(*request.outputEnvironment,
                                        published->outputEnvironment) ||
      request.outputEnvironment->Identity() != pending->desiredEnvironment.Identity() ||
      !HasSameOutputEnvironmentSnapshot(*request.outputEnvironment,
                                        pending->desiredEnvironment) ||
      request.desiredOutput.encoding != domain->targetEncoding ||
      request.desiredOutput.mode != domain->outputMode ||
      pending->outputPolicy.encoding != domain->surfaceEncoding ||
      pending->outputPolicy.outputPrimaries != domain->primaries ||
      request.outputEnvironment->Identity() == activeRuntime.runtimeEnvironment ||
      activeRuntime.runtimeOwner != pending->activeOwner ||
      activeRuntime.runtimeGeneration != pending->activeRuntimeGeneration ||
      activeRuntime.outputPolicy !=
          OutputPolicyGenerationIdentity{pending->outputPolicy.authorityIdentity,
                                         pending->outputPolicy.generation} ||
      activeRuntime.runtimeEnvironment != pending->activeEnvironment ||
      activeRuntime.presentationGeneration != pending->activeTargetGeneration ||
      activeRuntime.presentationIdentity != pending->activeTargetIdentity)
    return false;

  return true;
}

bool CWinSystemWaylandVulkan::IsRoutineSuccessorOfArmedVideoCandidate(
    const KODI::VIDEO::VideoOutputPreparationRequest& request,
    const VulkanVideoOutputPreparationIntent& armedIntent,
    VulkanRuntimePresentationArmState armState,
    std::optional<KODI::VIDEO::OutputTransitionCorrelation> candidateCorrelation,
    std::optional<KODI::VIDEO::OutputTransitionCorrelation> currentCorrelation,
    bool transitionStillPending) noexcept
{
  using namespace KODI::VIDEO;
  if (!request.IsValid() || !armedIntent.IsValid() ||
      armState != VulkanRuntimePresentationArmState::ARMED || !candidateCorrelation ||
      !currentCorrelation || *candidateCorrelation != *currentCorrelation ||
      !transitionStillPending ||
      request.sourceIdentity.epoch != armedIntent.sourceIdentity.epoch ||
      request.sourceIdentity.timelineGeneration != armedIntent.sourceIdentity.timelineGeneration ||
      request.sourceIdentity.sequence <= armedIntent.sourceIdentity.sequence)
    return false;

  VideoOutputPreparationRequest armedRequest;
  armedRequest.sourceIdentity = armedIntent.sourceIdentity;
  armedRequest.intentGeneration = armedIntent.intentGeneration;
  armedRequest.rendererLifecycleGeneration = armedIntent.rendererLifecycleGeneration;
  armedRequest.rendererExecutionGeneration = armedIntent.rendererExecutionGeneration;
  armedRequest.rendererPolicyGeneration = armedIntent.rendererPolicyGeneration;
  armedRequest.displayPolicyGeneration = armedIntent.displayPolicyGeneration;
  armedRequest.settingsPolicyGeneration = armedIntent.settingsPolicyGeneration;
  armedRequest.desiredOutputState = armedIntent.desiredOutputState;
  armedRequest.desiredEncoding = armedIntent.desiredEncoding;
  armedRequest.desiredMode = armedIntent.desiredMode;
  armedRequest.outputImageDescription = armedIntent.outputImageDescription;
  armedRequest.outputProcessingIntent = armedIntent.outputProcessingIntent;
  // A request without a PQ processing intent carries its application output request instead;
  // the runtime intent does not store it. That is true of native SDR and equally of a direct
  // PQ source (HDR10/DV), whose AddVideoPicture() request is always stamped with the current
  // VIDEO_GUI request. The consumer already qualified the armed intent against that exact
  // request when it published it, the caller re-checks it against the armed output request,
  // and a changed SDR/HDR domain would differ in the desired output fields compared below.
  // Carry it so routine pictures of the armed candidate are recognised as the same preparation
  // and do not reset its correlation through SetRecipe(). Leaving it empty for direct PQ made
  // every successor picture compare unequal, so a picture submitted between arm and promotion
  // revoked the armed candidate (RECIPE_REPLACEMENT_NOT_EXECUTION_COMPATIBLE).
  if (const auto domain = ExpectedVideoGuiDomainContract(armedIntent.desiredEncoding,
                                                         armedIntent.desiredMode);
      domain && !armedIntent.outputProcessingIntent)
    armedRequest.applicationOutputRequest = request.applicationOutputRequest;
  return request.SamePreparationContract(armedRequest);
}


void CWinSystemWaylandVulkan::ConsumeVideoOutputPreparationRequest() noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;
  if (!CheckRuntimeOwnerThread())
    return;

  std::optional<VideoOutputPreparationRequest> request;
  {
    std::lock_guard lock(m_videoOutputPreparationMutex);
    request = m_pendingVideoOutputPreparation;
  }
  if (!request)
    return;
  const auto consumeExactPendingRequest = [this, &request]()
  {
    std::lock_guard lock(m_videoOutputPreparationMutex);
    if (m_pendingVideoOutputPreparation && request &&
        m_pendingVideoOutputPreparation->sourceIdentity == request->sourceIdentity &&
        m_pendingVideoOutputPreparation->intentGeneration == request->intentGeneration &&
        *m_pendingVideoOutputPreparation == *request)
      m_pendingVideoOutputPreparation.reset();
  };
  if (!request->IsValid())
  {
    consumeExactPendingRequest();
    return;
  }
  if (!m_runtimeController || !m_renderManager || !m_runtimeRecipe.videoRequest)
  {
    consumeExactPendingRequest();
    return;
  }

  if (!m_renderManager->IsVideoOutputPreparationRequestCurrent(*request))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "VULKAN-VIDEO-PREPARE-INTENT result=STALE reason=RENDERER_OR_TIMELINE_AUTHORITY_CHANGED "
        "intent={} source={}:{}:{} lifecycle={} execution={}",
        request->intentGeneration, request->sourceIdentity.epoch, request->sourceIdentity.sequence,
        request->sourceIdentity.timelineGeneration, request->rendererLifecycleGeneration,
        request->rendererExecutionGeneration);
    consumeExactPendingRequest();
    return;
  }

  // Routine frames advance the exact source identity while keeping the same preparation
  // contract. Once a candidate has armed a physical output transition, do not feed those frames
  // back through SetRecipe(): that would clear the sealed correlation and revoke the candidate.
  // Keep the mailbox as a bounded latest-wins successor slot until the exact transition finishes,
  // fails, or is revoked. The physical transaction and its candidate remain immutable.
  const auto armedPreparation = m_runtimeController->StagedPreparationObservation();
  const auto armedOutput = m_runtimeController->StagedOutputRequestObservation();
  const auto currentCorrelation = m_runtimeRecipe.outputTransitionCorrelation;
  const auto* const armedRuntime = m_runtimeController->StagedExecutionRuntime();
  if (armedPreparation && armedOutput && armedRuntime && currentCorrelation &&
      armedRuntime->OutputTransitionProvenance() == currentCorrelation)
  {
    bool transitionStillPending = false;
    PendingOutputState pendingState{PendingOutputState::REQUESTED};
    auto& transitionService = GetVideoOutputTransitionService();
    {
      std::lock_guard lock(transitionService.Mutex());
      const auto& coordinator = transitionService.Observer().Coordinator();
      const auto& pending = coordinator.GetPending();
      if (pending)
      {
        pendingState = pending->state;
        transitionStillPending =
            coordinator.Correlate(pending->transitionGeneration) == currentCorrelation &&
            pendingState != PendingOutputState::ACTIVATION_FAILED_PRESERVED;
      }
    }
    // The armed intent does not store the application request, so bind the incoming one to
    // the exact request the armed candidate was staged for before treating it as routine.
    const bool sameArmedApplicationRequest =
        !request->applicationOutputRequest ||
        *request->applicationOutputRequest == armedOutput->request;
    if (sameArmedApplicationRequest &&
        IsRoutineSuccessorOfArmedVideoCandidate(
            *request, armedPreparation->intent, armedPreparation->armState,
            armedOutput->presentationCorrelation, currentCorrelation, transitionStillPending))
    {
      // The request was only observed above; leave the mailbox intact so the latest source
      // survives until this exact physical transaction reaches a terminal owner state.
      return;
    }
  }

  // This request is no longer deferred behind the armed transaction. Claim only the exact
  // mailbox value inspected above: a newer source arriving concurrently remains for the next
  // owner pass instead of being cleared by this older reconciliation.
  {
    std::lock_guard lock(m_videoOutputPreparationMutex);
    if (!m_pendingVideoOutputPreparation ||
        m_pendingVideoOutputPreparation->sourceIdentity != request->sourceIdentity ||
        m_pendingVideoOutputPreparation->intentGeneration != request->intentGeneration ||
        *m_pendingVideoOutputPreparation != *request)
      return;
    m_pendingVideoOutputPreparation.reset();
  }

  const auto policySnapshots = GetVideoColorPolicyAuthority().GetPublished();
  if (!policySnapshots || request->rendererPolicyGeneration != policySnapshots->renderer.generation ||
      request->displayPolicyGeneration != policySnapshots->display.generation ||
      request->settingsPolicyGeneration != policySnapshots->settings.generation)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGDEBUG,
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
  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto runtimeOutputRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
  const auto domain = ExpectedVideoGuiDomainContract(request->desiredEncoding,
                                                     request->desiredMode);
  if (!domain || !runtimeOutputRequest || !runtimeOutputRequest->IsValid() ||
      runtimeOutputRequest->participants != RuntimeOutputParticipants::VIDEO_GUI)
    return;

  const bool nativeSdrRequest = !domain->imageDescriptionResourceRequired;
  if (!nativeSdrRequest)
  {
    m_currentNativeSdrVideoPreparationRequest.reset();
    m_parkedNativeSdrVideoPreparation.reset();
  }
  const auto requiredApplicationDomain = nativeSdrRequest ? RuntimeOutputDomain::SDR
                                                          : RuntimeOutputDomain::HDR;
  if (runtimeOutputRequest->domain != requiredApplicationDomain)
    return;
  if ((request->applicationOutputRequest &&
       request->applicationOutputRequest != runtimeOutputRequest) ||
      (!nativeSdrRequest && request->outputProcessingIntent &&
       request->outputProcessingIntent->applicationRequest != *runtimeOutputRequest))
    return;

  if (!activeOutputPolicy)
    return;

  const auto nativeSnapshot = GetNativeSurfaceSnapshotForRuntime();
  if (!nativeSnapshot || !nativeSnapshot->geometry.drawableGeneration)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-VIDEO-PREPARE-INTENT result=REJECTED "
        "reason=DOMAIN_PRESENTATION_SNAPSHOT_UNAVAILABLE");
    return;
  }
  if (nativeSdrRequest && m_parkedNativeSdrVideoPreparation)
  {
    const auto& parked = *m_parkedNativeSdrVideoPreparation;
    if (request->intentGeneration == parked.request.intentGeneration &&
        request->SamePreparationContract(parked.request) &&
        nativeSnapshot->surfaceIdentity == parked.surface &&
        *nativeSnapshot->geometry.drawableGeneration == parked.drawable)
    {
      consumeExactPendingRequest();
      return;
    }
    // A new intent, output contract or physical drawable is a legitimate retry boundary.
    m_parkedNativeSdrVideoPreparation.reset();
  }

  // The active runtime is current for this request only if it was realized for the output
  // environment the request was qualified against. A display mode change (for example a 50 Hz
  // switch for interlaced content) publishes a new environment that the active SDR runtime
  // cannot execute; that case takes the same successor route as a PQ predecessor.
  const auto activeOutputEnvironment = active ? active->OutputEnvironment() : std::nullopt;
  const bool activeOutputEnvironmentCurrent =
      activeOutputEnvironment && policySnapshots->hasOutputEnvironment &&
      activeOutputEnvironment->Identity() == policySnapshots->outputEnvironment.Identity();
  const auto targetNomination = ClassifyVideoGuiTargetNomination(
      *domain, *runtimeOutputRequest, activeOutputPolicy->encoding,
      activeOutputPolicy->outputPrimaries, activeOutputEnvironmentCurrent);
  // Same-domain SDR playback in the current environment reuses the existing physical output.
  // A PQ predecessor, or an SDR predecessor realized for an older environment, needs a new
  // target for the native-SDR VIDEO_GUI successor.
  if (targetNomination == VideoGuiTargetNomination::REUSE_ACTIVE_DOMAIN)
  {
    consumeExactPendingRequest();
    return;
  }
  if (targetNomination != VideoGuiTargetNomination::NOMINATE_SUCCESSOR)
    return;

  const auto policy = m_outputPolicyAuthority.RequestSystemNeutral(domain->surfaceEncoding,
                                                                    domain->primaries);
  if (!policy.Succeeded() || policy.snapshot.encoding != domain->surfaceEncoding ||
      policy.snapshot.outputPrimaries != domain->primaries)
    return;

  const auto nomination = PublishGuiPresentationTarget(
      nativeSnapshot->surfaceIdentity, nativeSnapshot->geometry.drawableGeneration, true);
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (nomination != PresentationTargetCoordinatorResult::ACCEPTED ||
      !presentation.preparing || presentation.preparing->identity.surface !=
                                     nativeSnapshot->surfaceIdentity ||
      presentation.preparing->identity.drawable !=
          *nativeSnapshot->geometry.drawableGeneration ||
      presentation.preparing->identity.output.surfaceEncoding != domain->surfaceEncoding ||
      presentation.preparing->identity.output.primaries != domain->primaries ||
      presentation.preparing->identity.output.transfer != domain->transfer ||
      presentation.preparing->identity.output.targetEncoding != domain->targetEncoding)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-VIDEO-PREPARE-INTENT result=REJECTED "
        "reason=DOMAIN_PTA_NOMINATION_FAILED "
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

  // A newer exact source must reach SetRecipe even while the old recipe carries a transition
  // correlation. The controller keeps a COMMITTING activation transaction immutable and records
  // the new recipe as its successor; before that edge, it revokes the exact staged candidate
  // through its normal quiescence and retirement path. Returning here would discard the request.
  const auto staged = m_runtimeController->StagedPreparationObservation();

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
  if (published && nativeSdrRequest)
    m_currentNativeSdrVideoPreparationRequest = *request;
  CLog::Log(published ? LOGDEBUG : LOGWARNING,
            "VULKAN-VIDEO-PREPARE-INTENT result=SET_RECIPE published={} intent={} desired={}/{} "
            "target={} request={}/{}/{} oldScope={}",
            published, intent.intentGeneration, static_cast<int>(intent.desiredEncoding),
            static_cast<int>(intent.desiredMode), intent.presentationTargetGeneration.value,
            runtimeOutputRequest->generation, static_cast<int>(runtimeOutputRequest->domain),
            static_cast<int>(runtimeOutputRequest->participants), oldScope.has_value());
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
      LOGDEBUG,
      "VULKAN-VIDEO-PREPARE-INTENT result={} source={}:{}:{} intent={} policy={}/{} "
      "lifecycle={} execution={} recipeVideoRequest={} presentation=HELD_FOR_CORRELATION "
      "ptaActive={} ptaPreparing={} ptaSurface={} ptaDrawable={} intentTarget={}/{}",
      published ? "PUBLISHED" : "RETRY_PENDING", request->sourceIdentity.epoch,
      request->sourceIdentity.sequence, request->sourceIdentity.timelineGeneration,
      request->intentGeneration, policy.snapshot.authorityIdentity, policy.snapshot.generation,
      request->rendererLifecycleGeneration, request->rendererExecutionGeneration,
      m_runtimeRecipe.videoRequest.has_value(),
      presentation.active ? presentation.active->generation.value : 0,
      presentation.preparing->generation.value, presentation.preparing->identity.surface.generation,
      presentation.preparing->identity.drawable.value, intent.presentationTargetGeneration.value,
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
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::REJECT,
        PreparationPredicateCode(stage, reason),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::PREPARATION_VALIDATION),
        {KODI::UTILS::NextFlightDiagnosticIdentity(), intent.intentGeneration,
         intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
         intent.sourceIdentity.timelineGeneration, runtime.OwnerInstanceIdentity().value,
         runtime.Generation(), intent.presentationTargetGeneration.value,
         intent.presentationTargetIdentity.drawable.value,
         (static_cast<uint64_t>(PreparationStageCode(stage)) << 32U) |
             PreparationPredicateCode(stage, reason),
         description.preparedResourceGeneration,
         static_cast<uint64_t>(description.state)});
  }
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
  // Preparation-only route selection: the immutable, owner-thread Gamescope
  // signal certificate distinguishes WSI HDR10 from Kodi's image description.
  // Neither branch grants physical presentation or swapchain activation.
  const auto& gamescopeSignal = runtime.PreparedGamescopePqVideoSignal();
  const auto domain = ExpectedVideoGuiDomainContract(intent.desiredEncoding, intent.desiredMode,
                                                      gamescopeSignal.has_value());
  const auto& pq = runtime.PqOutputContract();
  const auto& descriptionOwner = runtime.CandidateImageDescription();
  const auto* composition = runtime.CompositionGraph();
  const auto compositionPreparation = composition ? composition->ObserveTargetPreparation()
                                                  : std::nullopt;
  const auto& environment = runtime.OutputEnvironment();
  const auto policy = runtime.OutputPolicy();
  const auto description = descriptionOwner ? descriptionOwner->GetSnapshot()
                                           : WaylandCandidateImageDescriptionSnapshot{};

  if (KODI::UTILS::FlightRecorderIsEnabled() && intent.IsValid())
  {
    static KODI::UTILS::FlightRecorderTransitionDeduplicator deduplicator;
    KODI::UTILS::FlightRecorderTransitionDeduplicator::Key key{};
    key[0] = runtime.OwnerInstanceIdentity().value;
    key[1] = runtime.Generation();
    key[2] = intent.intentGeneration;
    key[3] = intent.sourceIdentity.epoch;
    key[4] = intent.sourceIdentity.sequence;
    key[5] = intent.sourceIdentity.timelineGeneration;
    key[6] = intent.presentationTargetGeneration.value;
    key[7] = intent.outputPolicyAuthorityIdentity;
    key[8] = intent.outputPolicyGeneration;
    key[9] = intent.rendererLifecycleGeneration;
    key[10] = intent.rendererExecutionGeneration;
    key[11] = intent.rendererPolicyGeneration;
    key[12] = intent.displayPolicyGeneration;
    key[13] = intent.settingsPolicyGeneration;
    key[14] = description.preparedResourceGeneration;
    key[15] = static_cast<uint64_t>(description.state);
    if (deduplicator.ShouldRecord(0, key))
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::ADMIT, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::PREPARATION_INTENT),
          {KODI::UTILS::NextFlightDiagnosticIdentity(), intent.intentGeneration,
           intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
           intent.sourceIdentity.timelineGeneration, runtime.OwnerInstanceIdentity().value,
           runtime.Generation(), intent.presentationTargetGeneration.value,
           intent.presentationTargetIdentity.drawable.value,
           intent.outputPolicyAuthorityIdentity, intent.outputPolicyGeneration,
           description.preparedResourceGeneration});
  }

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
  if (!domain)
    return reject("INTENT", "UNSUPPORTED_VIDEO_GUI_DOMAIN");
  if (!wayland)
    return reject("CANDIDATE", "WAYLAND_TARGET_ABSENT");
  if (domain->surfaceEncoding == OutputSurfaceEncoding::PQ && !pq)
    return reject("CANDIDATE", "PQ_CONTRACT_ABSENT");
  if (domain->surfaceEncoding == OutputSurfaceEncoding::PQ && !pq->IsValid())
    return reject("CANDIDATE", "PQ_CONTRACT_INVALID");
  if (domain->imageDescriptionResourceRequired && !descriptionOwner)
    return reject("CANDIDATE", "IMAGE_DESCRIPTION_OWNER_ABSENT");
  if (gamescopeSignal && descriptionOwner)
    return reject("CANDIDATE", "MIXED_GAMESCOPE_AND_KODI_METADATA_OWNER");
  if (domain->metadataKind == OutputMetadataPreparationKind::NATIVE_SDR &&
      (pq || descriptionOwner))
    return reject("CANDIDATE", "NATIVE_SDR_HAS_IMAGE_DESCRIPTION_RESOURCE");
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
  if (domain->surfaceEncoding == OutputSurfaceEncoding::PQ &&
      !wayland->PreparedPqPresentationRepresentation())
    return reject("REALIZATION", "PREPARED_PQ_REPRESENTATION_ABSENT");
  if (gamescopeSignal)
  {
    const auto& authority = gamescopeSignal->authority;
    const auto& target = authority.target;
    const auto& preparedMetadata = runtime.PreparedGamescopePqStaticMetadata();
    if (!wayland->PreparedGamescopePqAuthority() ||
        *wayland->PreparedGamescopePqAuthority() != authority ||
        CheckGamescopePqVideoSignalPreparation(
            authority, wayland->SurfaceFacts(), target,
            wayland->PreparedPqPresentationRepresentation()) !=
            VulkanGamescopePqVideoSignalCheck::READY ||
        gamescopeSignal->surface.generation != wayland->SurfaceFacts().generation)
      return reject("GAMESCOPE", "PQ_WSI_PREPARATION_AUTHORITY_NOT_CURRENT");
    if (target.runtimeCandidate != runtime.OwnerInstanceIdentity().value ||
        target.runtimeGeneration != runtime.Generation() ||
        target.surfaceIdentity != intent.presentationTargetIdentity.surface.generation ||
        target.drawableGeneration != intent.presentationTargetIdentity.drawable.value ||
        target.executionContext != compositionPreparation->executionContext)
      return reject("GAMESCOPE", "PQ_WSI_PREPARATION_TARGET_NOT_CURRENT");
    if (!preparedMetadata || !intent.outputImageDescription)
      return reject("GAMESCOPE", "PQ_WSI_PREPARATION_METADATA_SNAPSHOT_ABSENT");
    if (!HasSameStaticHdrMetadata(*preparedMetadata,
                                  intent.outputImageDescription->staticMetadata) ||
        !HasSameStaticHdrMetadata(intent.desiredOutputState.outputSignal.staticMetadata,
                                  intent.outputImageDescription->staticMetadata))
      return reject("GAMESCOPE", "PQ_WSI_PREPARATION_METADATA_MISMATCH");

    // Capability to carry HDR metadata is not evidence of source metadata.
    // OMIT is an explicit signal-policy decision; no synthetic mastering data
    // or VkHdrMetadataEXT is generated at the semantic preparation stage.
    const auto& signal = intent.desiredOutputState.outputSignal;
    if (signal.decision == OutputStaticMetadataDecision::OMIT)
    {
      if (signal.equivalence != OutputMetadataEquivalence::NOT_PROVEN ||
          preparedMetadata->masteringDisplay || preparedMetadata->contentLight)
        return reject("GAMESCOPE", "PQ_WSI_PREPARATION_METADATA_UNEXPECTED_FOR_OMIT");
    }
    else if (signal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE)
    {
      if (signal.equivalence == OutputMetadataEquivalence::NOT_PROVEN ||
          !ConvertGamescopePqOutputMetadata(*preparedMetadata))
        return reject("GAMESCOPE", "PQ_WSI_PREPARATION_METADATA_INVALID");
    }
    else
      return reject("GAMESCOPE", "PQ_WSI_PREPARATION_METADATA_POLICY_UNSUPPORTED");
  }
  if (wayland->Realization().surfaceEncoding != domain->surfaceEncoding)
    return reject("REALIZATION", "SURFACE_ENCODING_MISMATCH");
  if (wayland->Realization().primaries != domain->primaries)
    return reject("REALIZATION", "PRIMARIES_MISMATCH");
  if (wayland->Realization().transfer != domain->transfer)
    return reject("REALIZATION", "TRANSFER_MISMATCH");
  if (wayland->Realization().range != *environment->range)
    return reject("REALIZATION", "OUTPUT_RANGE_MISMATCH");
  if (wayland->Realization().channelDepth != domain->surfaceChannelDepth)
    return reject("REALIZATION", "CHANNEL_DEPTH_MISMATCH");
  const auto expectedCompositionMode =
      domain->surfaceEncoding == OutputSurfaceEncoding::PQ
          ? KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
          : KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  if (compositionPreparation->mode != expectedCompositionMode)
    return reject("COMPOSITION", "PREPARATION_MODE_MISMATCH");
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

  if (domain->imageDescriptionResourceRequired)
  {
    // PQ S/I/G publication waits for the exact candidate-owned image description to become
    // READY. Native SDR carries a semantic NATIVE_SDR contract and must not fabricate this
    // resource or wait for its asynchronous creation.
    if (description.state != WaylandCandidateImageDescriptionState::READY)
    {
      ReportCandidateImageDescriptionPreparationState(
          runtime, intent, description, "RESOURCE",
          description.state == WaylandCandidateImageDescriptionState::PENDING ? "RESOURCE_PENDING"
                                                                              : "RESOURCE_NOT_READY");
      return false;
    }
    if (description.preparedResourceGeneration == 0 || !description.parameters ||
        description.identity.runtimeCandidate != runtime.OwnerInstanceIdentity() ||
        description.identity.runtimeGeneration != runtime.Generation() ||
        description.identity.outputPolicy !=
            OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} ||
        description.identity.surface != intent.presentationTargetIdentity.surface ||
        description.identity.drawable != intent.presentationTargetIdentity.drawable ||
        !intent.outputImageDescription ||
        !HasSameOutputImageDescriptionContract(*description.parameters,
                                               *intent.outputImageDescription))
      return reject("RESOURCE", "PQ_DESCRIPTION_IDENTITY_OR_CONTRACT_MISMATCH");
  }
  if (!compositionPreparation->poolGeneration ||
      composition->WorkingDomain().mode != expectedCompositionMode ||
      composition->WorkingDomain().policy !=
          OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} ||
      composition->ExecutionContext() != compositionPreparation->executionContext)
  {
    ReportCandidateImageDescriptionPreparationState(
        runtime, intent, description, "COMPOSITION", "WORKING_DOMAIN_OR_EXECUTION_CONTEXT_MISMATCH");
    return false;
  }

  VideoOutputPreparationCandidateScope scope{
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
      domain->imageDescriptionResourceRequired ? description.preparedResourceGeneration : 0,
      intent.desiredOutputState,
      std::nullopt};
  if (gamescopeSignal)
  {
    const auto& target = gamescopeSignal->authority.target;
    scope.gamescopeWsiHdr10 = VideoOutputPreparationCandidateScope::GamescopeWsiHdr10Witness{
        target.connectionGeneration, target.outputGeneration,
        gamescopeSignal->authority.control.bindingGeneration,
        gamescopeSignal->authority.control.displayInfoGeneration,
        gamescopeSignal->authority.transport.surfaceGeneration,
        target.surfaceIdentity, target.drawableGeneration,
        runtime.OwnerInstanceIdentity(), runtime.Generation(),
        target.executionContext.contextGeneration, scope.outputPolicy,
        scope.outputEnvironment};
  }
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

  const OutputSurfacePreparationPublication surface{
      1, OutputPreparationAvailability::AVAILABLE, wayland->Realization().surfaceEncoding,
      wayland->Realization().channelDepth, wayland->Realization().range,
      OutputPreparationSupport::UNSUPPORTED};
  const auto metadata = intent.outputImageDescription;
  if (!metadata)
    return reject("DESCRIPTION", "SEMANTIC_OUTPUT_DESCRIPTION_ABSENT");
  // WSI HDR10 metadata support describes the exact native transport capability,
  // not whether this source supplies mastering or content-light data.
  const OutputPreparationSupport staticMetadata =
      domain->metadataKind == OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10 ||
              metadata->staticMetadata.masteringDisplay || metadata->staticMetadata.contentLight
          ? OutputPreparationSupport::SUPPORTED
          : OutputPreparationSupport::UNSUPPORTED;
  const OutputImageDescriptionPreparationPublication imageDescription{
      1, OutputPreparationAvailability::AVAILABLE, metadata->encoding, metadata->primaries,
      metadata->transfer, metadata->range, staticMetadata, OutputPreparationSupport::UNSUPPORTED,
      domain->imageDescriptionResourceRequired ? description.preparedResourceGeneration : 0,
      domain->metadataKind};
  const GuiCompositePreparationPublication gui{
      1, OutputPreparationAvailability::AVAILABLE, domain->guiEncoding,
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
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::COMPLETE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::PREPARATION_VALIDATION),
          {KODI::UTILS::NextFlightDiagnosticIdentity(), intent.intentGeneration,
           intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
           intent.sourceIdentity.timelineGeneration, runtime.OwnerInstanceIdentity().value,
           runtime.Generation(), intent.presentationTargetGeneration.value,
           intent.presentationTargetIdentity.drawable.value,
           (static_cast<uint64_t>(12) << 32U), description.preparedResourceGeneration,
           candidateMask ? static_cast<uint64_t>(*candidateMask) : 0});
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
                "metadataKind={} publicationStatus={}/{}/{} candidateComponentMask={} qualification={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
                intent.sourceIdentity.timelineGeneration, intent.intentGeneration,
                intent.presentationTargetGeneration.value,
                description.preparedResourceGeneration, static_cast<int>(domain->metadataKind),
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
    // Live Gamescope association was established by the predecessor's exact
    // PRESENTED surface; the candidate still requires its *own* runtime, Vulkan
    // surface, output policy and presentation target identity. The handoff is
    // preparation-only: downstream Stage 2D-B refuses ordinary commit.
    const auto gamescopeDecision = ProbeLiveGamescopePqAuthority(runtime);
    if (gamescopeDecision.Qualified())
    {
      // Video PQ must carry the exact already-qualified source decision.
      // Source-less GUI PQ is permitted only by its explicit current GUI_ONLY HDR request.
      if (!preparationIntent &&
          (!runtimeOutputRequest || !runtimeOutputRequest->IsValid() ||
           runtimeOutputRequest->domain != RuntimeOutputDomain::HDR ||
           runtimeOutputRequest->participants != RuntimeOutputParticipants::GUI_ONLY ||
           runtime.VideoGraph()))
        return fail("gamescope_pq_output_signal_policy_absent");
      const KODI::VIDEO::VideoOutputSignalMetadata signal =
          preparationIntent ? preparationIntent->desiredOutputState.outputSignal
                            : KODI::VIDEO::VideoOutputSignalMetadata{};
      const VulkanGamescopePqSignalCertificate certificate{
          *gamescopeDecision.candidate, outputPolicy->authorityIdentity, outputPolicy->generation,
          signal};
      if (!certificate.IsValid() ||
          !KODI::VIDEO::HasSameStaticHdrMetadata(signal.staticMetadata,
                                                 requestedDescription->staticMetadata))
        return fail("gamescope_pq_output_signal_policy_mismatch");
      output.gamescopePqAuthority = *gamescopeDecision.candidate;
      output.gamescopePqStaticMetadata = requestedDescription->staticMetadata;
      output.gamescopePqSignalCertificate = certificate;
      CLog::Log(LOGINFO,
                "GAMESCOPE-PQ-HANDOFF phase=PREPARE_ONLY owner={} runtimeGeneration={} "
                "targetGeneration={} surface={} drawable={} output={} report={}",
                runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                output.presentationGeneration, snapshot.surfaceIdentity.generation,
                drawableGeneration, gamescopeDecision.candidate->target.outputGeneration,
                gamescopeDecision.candidate->control.displayInfoGeneration);
    }
    else if (drawableGeneration != 0)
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

  // Native SDR VIDEO_GUI is a video candidate, but its output transform is a candidate-owned
  // fact. The legacy collector below belongs to the currently active video runtime; during
  // HDR->SDR that is the PQ predecessor and it correctly has no SDR surface preparation. Keep
  // the active collector route for ordinary same-domain SDR, and resolve only this exact
  // pre-nominated SDR candidate from its sealed preparation intent and candidate-local facts.
  if (runtimeOutputRequest &&
      runtimeOutputRequest->participants == RuntimeOutputParticipants::VIDEO_GUI &&
      runtimeOutputRequest->domain == RuntimeOutputDomain::SDR && preparationIntent)
  {
    using namespace KODI::VIDEO;
    const auto& environment = runtime.OutputEnvironment();
    const auto* const surfaceOwner = runtime.WaylandTarget()
                                         ? runtime.WaylandTarget()->SurfaceOwner()
                                         : nullptr;
    const auto& intent = *preparationIntent;
    const auto& target = presentation.preparing;
    const OutputPolicyGenerationIdentity candidatePolicy{outputPolicy->authorityIdentity,
                                                          outputPolicy->generation};
    // Keep the original exact-candidate predicate order and requirements, but name its first
    // failing operand. This is only reached while resolving a staged candidate; it does not
    // relax admission or change which candidate facts are accepted.
    if (!intent.IsValid())
      return fail("native_sdr_video_candidate_intent_invalid");
    if (intent.desiredEncoding != OutputEncoding::SDR_BT709)
      return fail("native_sdr_video_candidate_encoding_mismatch");
    if (intent.desiredMode != VideoOutputMode::SDR)
      return fail("native_sdr_video_candidate_mode_mismatch");
    if (intent.outputProcessingIntent)
      return fail("native_sdr_video_candidate_processing_intent_present");
    if (intent.outputPolicyAuthorityIdentity != outputPolicy->authorityIdentity)
      return fail("native_sdr_video_candidate_policy_authority_mismatch");
    if (intent.outputPolicyGeneration != outputPolicy->generation)
      return fail("native_sdr_video_candidate_policy_generation_mismatch");
    if (!intent.presentationTargetGeneration.IsValid())
      return fail("native_sdr_video_candidate_intent_target_generation_invalid");
    if (!target)
      return fail("native_sdr_video_candidate_preparing_target_absent");
    if (!target->generation.IsValid())
      return fail("native_sdr_video_candidate_preparing_generation_invalid");
    if (!target->identity.IsValid())
      return fail("native_sdr_video_candidate_preparing_identity_invalid");
    if (intent.presentationTargetGeneration != target->generation)
      return fail("native_sdr_video_candidate_target_generation_mismatch");
    if (intent.presentationTargetIdentity != target->identity)
      return fail("native_sdr_video_candidate_target_identity_mismatch");
    if (target->identity.surface != snapshot.surfaceIdentity)
      return fail("native_sdr_video_candidate_surface_mismatch");
    if (target->identity.drawable.value != drawableGeneration)
      return fail("native_sdr_video_candidate_drawable_mismatch");
    if (target->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR)
      return fail("native_sdr_video_candidate_surface_encoding_mismatch");
    if (target->identity.output.primaries != OutputColorPrimaries::BT709)
      return fail("native_sdr_video_candidate_primaries_mismatch");
    if (target->identity.output.transfer != OutputColorTransfer::SDR)
      return fail("native_sdr_video_candidate_transfer_mismatch");
    if (target->identity.output.targetEncoding != OutputEncoding::SDR_BT709)
      return fail("native_sdr_video_candidate_target_encoding_mismatch");
    if (outputPolicy->encoding != OutputSurfaceEncoding::SDR)
      return fail("native_sdr_video_candidate_output_policy_encoding_mismatch");
    if (outputPolicy->outputPrimaries != OutputColorPrimaries::BT709)
      return fail("native_sdr_video_candidate_output_policy_primaries_mismatch");
    if (!environment)
      return fail("native_sdr_video_candidate_environment_absent");
    if (!environment->HasAuthoritativeGuiFacts())
      return fail("native_sdr_video_candidate_environment_gui_facts_unqualified");
    if (!environment->range)
      return fail("native_sdr_video_candidate_environment_range_absent");
    if (!environment->guiReferenceWhiteNits)
      return fail("native_sdr_video_candidate_environment_reference_white_absent");
    if (environment->displayGeneration != intent.displayPolicyGeneration)
      return fail("native_sdr_video_candidate_display_generation_mismatch");
    if (environment->settingsGeneration != intent.settingsPolicyGeneration)
      return fail("native_sdr_video_candidate_settings_generation_mismatch");
    if (!surfaceOwner)
      return fail("native_sdr_video_candidate_surface_owner_absent");
    if (surfaceOwner->SurfaceIdentity() != snapshot.surfaceIdentity)
      return fail("native_sdr_video_candidate_surface_owner_mismatch");
    if (!runtime.VideoGraph())
      return fail("native_sdr_video_candidate_video_graph_absent");

    const auto domainContract =
        ExpectedVideoGuiDomainContract(intent.desiredEncoding, intent.desiredMode);
    if (!domainContract || domainContract->imageDescriptionResourceRequired ||
        !intent.outputImageDescription ||
        intent.outputImageDescription->encoding != OutputSurfaceEncoding::SDR ||
        intent.outputImageDescription->primaries != OutputColorPrimaries::BT709 ||
        intent.outputImageDescription->transfer != OutputColorTransfer::SDR ||
        intent.outputImageDescription->range != *environment->range ||
        intent.outputImageDescription->staticMetadata.masteringDisplay ||
        intent.outputImageDescription->staticMetadata.contentLight)
      return fail("native_sdr_video_preparation_contract_invalid");

    const auto candidateIntent =
        outputPolicy->MakeRealizationIntent(*environment->guiReferenceWhiteNits);
    const VulkanOutputTransformInput transformInput{
        preparation->target, preparation->executionContext, preparation->extent,
        preparation->format, preparation->producedLayout, preparation->mode, true, true};
    if (!candidateIntent)
      return fail("native_sdr_video_candidate_intent_invalid");
    const VulkanNativeSdrVideoPreparationIdentity sourcePreparation{
        intent.sourceIdentity, intent.intentGeneration, candidatePolicy,
        intent.presentationTargetGeneration, intent.presentationTargetIdentity};
    const auto transform = ResolveVulkanNativeSdrVideoOutputTransformContract(
        transformInput, *candidateIntent, *environment->range, *environment,
        *runtimeOutputRequest, sourcePreparation);
    if (!transform.IsValid())
      return fail("native_sdr_video_candidate_transform_invalid",
                  static_cast<int>(transform.status));

    output.intent = *candidateIntent;
    output.contract = *transform.contract;
    output.runtimeOutputRequest = *runtimeOutputRequest;
    output.presentationGeneration = target->generation.value;
    output.presentationTargetIdentity = target->identity;
    output.outputPipelineApi = m_runtimeRecipe.outputPipelineApi;
    output.outputImageApi = m_runtimeRecipe.outputImageApi;
    output.outputOffscreenApi = m_runtimeRecipe.outputOffscreenApi;
    CLog::Log(LOGDEBUG,
              "VULKAN_OUTPUT_RESOLVE stage=NATIVE_SDR_VIDEO_CANDIDATE status=SUCCESS "
              "requestGeneration={} intent={} source={}:{}:{} runtimeGeneration={} "
              "presentationGeneration={} surfaceGeneration={}",
              runtimeOutputRequest->generation, intent.intentGeneration,
              intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
              intent.sourceIdentity.timelineGeneration, runtime.Generation(),
              output.presentationGeneration, surfaceOwner->SurfaceGeneration());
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
  m_pqRpuFeedbackJoin.Reset();
  {
    std::lock_guard evidenceLock(m_pqRpuObservationMutex);
    m_lastPresentedPqRpuEvidence.reset();
  }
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
    m_runtimeController->RequestShutdown();
  // Kodi destroys the renderer before the Wayland window. Keep the quiesced runtime owner
  // attached until the following window-preparation boundary has revoked ColorManager GUI
  // admission and progressed its exact RETIRING resource. Tearing it down here loses that owner.
  return true;
}

bool CWinSystemWaylandVulkan::PrepareWindowSystemDestruction()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  if (m_finalWindowDestructionPrepared)
    return true;

  m_finalShutdownRequested = true;
  // This boundary first closes ColorManager admission and then calls our exact GUI retirement
  // hook while the Vulkan runtime is still attached. Only after that external obligation drains
  // may the runtime/device be detached and final teardown authority consumed.
  if (!PrepareWaylandWindowDestruction())
    return false;

  if (m_runtimeController)
  {
    m_runtimeController->RequestShutdown();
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

  m_finalWindowDestructionPrepared = true;
  return true;
}

bool CWinSystemWaylandVulkan::RetireGuiCompositeResourcesForWindowDestruction()
{
  if (!CheckRuntimeOwnerThread())
    return false;
  if (!m_runtimeController)
    return true;

  m_runtimeController->RequestShutdown();

  // Window destruction has closed external GUI admission. Unlike physical output replacement,
  // final shutdown has no successor to move the *current* output owner into RETIRING. Retire
  // the exact PTA-current runtime's coordinator record now; the existing per-kind completion
  // checks still control when surface, metadata and output resources become terminal.
  auto& transitions = GetVideoOutputTransitionService();
  if (transitions.Observer().Coordinator().GetActive())
  {
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    const auto* physical = presentation.active
                               ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                     presentation.active->generation,
                                     presentation.active->identity)
                               : nullptr;
    if (!physical)
    {
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN exact physical output owner unavailable for retirement");
      return false;
    }
    const auto begun = transitions.BeginFinalShutdownRetirement(physical->OwnerInstanceIdentity());
    if (begun.code != KODI::VIDEO::OutputCoordinatorResultCode::RETIREMENT_UPDATED)
    {
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN-SHUTDOWN failed exact active output retirement owner={} "
                "coordinatorResult={}",
                physical->OwnerInstanceIdentity().value, static_cast<int>(begun.code));
      return false;
    }
  }

  const auto result = m_runtimeController->ProgressFinalShutdown();
  m_lastRuntimeShutdownProgress = result;
  if (result != VulkanRuntimeGenerationProgress::SHUTDOWN)
  {
    CLog::Log(LOGERROR,
              "WAYLAND-VULKAN-SHUTDOWN GUI retirement progression incomplete progress={}",
              static_cast<int>(result));
    return false;
  }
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
  const uint64_t buildIdentity = KODI::UTILS::FlightRecorderIsEnabled()
                                     ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
  const auto recordBuild = [&](const VulkanNativeRuntimeBuilderResult& result) noexcept
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        result.Succeeded() ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(result.status),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::CANDIDATE_BUILD),
        {buildIdentity, recipe.runtimeOutputRequest ? recipe.runtimeOutputRequest->generation : 0,
         snapshot.drawableGeneration.value,
         recipe.outputEnvironment.Identity().displayGeneration,
         recipe.outputEnvironment.Identity().settingsGeneration,
         recipe.outputPolicy.authorityIdentity, recipe.outputPolicy.generation,
         predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
         predecessor ? predecessor->Generation() : 0,
         result.bundle ? result.bundle->OwnerInstanceIdentity().value : 0,
         result.bundle ? result.bundle->Generation() : 0,
         result.bundle ? result.bundle->OutputPresentationTargetGeneration() : 0});
  };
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
    recordBuild(result);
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
    recordBuild(result);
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

  // Publish the exact candidate's domain-qualified S/I/G through the same owner path used
  // after asynchronous preparation changes. Native SDR records semantic NATIVE_SDR facts with
  // resource generation zero; PQ continues to require its exact READY image-description owner.
  if (result.Succeeded() && result.bundle && recipe.videoOutputPreparationIntent)
    static_cast<void>(PublishVideoCandidatePreparationFacts(
        *result.bundle, *recipe.videoOutputPreparationIntent));
  recordBuild(result);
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
  std::optional<PendingOutputRecord> coordinatorPending;
  std::optional<OutputTransitionCorrelation> coordinatorPendingCorrelation;
  bool coordinatorHasPreparedActivation{false};
  {
    const auto& transitionService = GetVideoOutputTransitionService();
    std::scoped_lock serviceLock(transitionService.Mutex());
    const auto& coordinator = transitionService.Observer().Coordinator();
    coordinatorPending = coordinator.GetPending();
    if (coordinatorPending)
      coordinatorPendingCorrelation =
          coordinator.Correlate(coordinatorPending->transitionGeneration);
    coordinatorHasPreparedActivation = coordinator.HasPreparedActivation();
  }
  const bool outputTransitionPending =
      coordinatorPending.has_value() || coordinatorHasPreparedActivation;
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
    key.push_back(coordinatorPendingCorrelation
                      ? coordinatorPendingCorrelation->coordinatorLifetimeIdentity.value
                      : 0);
    key.push_back(coordinatorPendingCorrelation
                      ? coordinatorPendingCorrelation->transitionGeneration
                      : 0);
    key.push_back(coordinatorPending
                      ? static_cast<uint64_t>(coordinatorPending->state) + 1
                      : 0);
    key.push_back(coordinatorPending && coordinatorPending->destructiveActivation.has_value());
    key.push_back(coordinatorHasPreparedActivation);
    key.push_back(coordinatorPending
                      ? coordinatorPending->authorization.identity.epoch
                      : 0);
    key.push_back(coordinatorPending
                      ? coordinatorPending->authorization.identity.sequence
                      : 0);
    key.push_back(coordinatorPending
                      ? coordinatorPending->authorization.identity.timelineGeneration
                      : 0);
    key.push_back(coordinatorPending
                      ? coordinatorPending->authorization.targetUse.has_value()
                      : 0);
    if (coordinatorPending && coordinatorPending->authorization.targetUse)
    {
      key.push_back(coordinatorPending->authorization.targetUse->targetGeneration.value);
      key.push_back(coordinatorPending->authorization.targetUse->targetIdentity.surface.generation);
      key.push_back(coordinatorPending->authorization.targetUse->targetIdentity.drawable.value);
    }
    if (coordinatorPending)
    {
      const auto& contracts = coordinatorPending->contracts;
      key.push_back(static_cast<uint64_t>(coordinatorPending->authorization.owner));
      key.push_back(static_cast<uint64_t>(contracts.participants));
      key.push_back(contracts.videoRenderTargetRequired);
      key.push_back(static_cast<uint64_t>(contracts.surface.encoding));
      key.push_back(contracts.surface.channelDepth);
      key.push_back(static_cast<uint64_t>(contracts.surface.range));
      key.push_back(static_cast<uint64_t>(contracts.metadata.primaries));
      key.push_back(static_cast<uint64_t>(contracts.metadata.transfer));
      key.push_back(static_cast<uint64_t>(contracts.metadata.range));
      key.push_back(static_cast<uint64_t>(contracts.gui.encoding));
      key.push_back(static_cast<uint64_t>(contracts.target.encoding));
      key.push_back(contracts.target.executionContextGeneration);
      key.push_back(contracts.outputWidth);
      key.push_back(contracts.outputHeight);
    }
    key.push_back(active.OwnerInstanceIdentity().value);
    key.push_back(active.Generation());
    key.push_back(active.OutputPresentationTargetGeneration());
    key.push_back(active.OutputPresentationTargetIdentity().surface.generation);
    key.push_back(active.OutputPresentationTargetIdentity().drawable.value);
    key.push_back(active.IsActive());
    key.push_back(active.CanAcceptNewWork());
    // Coalesce on the blocked transition, not on each incoming frame recipe. The diagnostic
    // payload still records the first observed desired source and intent; changes in those
    // frame-local identities do not create a warning/log event storm while the same coordinator
    // correlation remains blocked for the same reason. Coordinator state, exact pending output
    // contract, physical targets, result and blocker remain part of the key, so real owner
    // progression emits a new state and the eventual ALLOWED result emits the resolution.
    static_cast<void>(routesEvaluated);
    static_cast<void>(routePqTransition);
    static_cast<void>(routePqPreparation);
    static_cast<void>(routePqParticipant);
    static_cast<void>(routeSdrEnvironment);
    static_cast<void>(routeNonVideo);
    for (const char* cursor = result; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
    for (const char* cursor = reason; *cursor != '\0'; ++cursor)
      key.push_back(static_cast<uint64_t>(*cursor));
    if (key == m_lastSuccessorGateDiagnostic)
      return;
    m_lastSuccessorGateDiagnostic = std::move(key);

    const auto activeGeneration =
        presentation.active ? presentation.active->generation.value : uint64_t{0};
    const auto pendingTargetGeneration =
        coordinatorPending && coordinatorPending->authorization.targetUse
            ? coordinatorPending->authorization.targetUse->targetGeneration.value
            : uint64_t{0};
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-SUCCESSOR-GATE result={} reason={} owner={} runtime={} activeTarget={} "
        "pending={}:{}:{} pendingOwner={} pendingSource={}:{}:{} pendingTarget={} "
        "pendingContract={}/{}/{}/{}/{} pendingExtent={}/{} pendingVideoTarget={} "
        "desiredCorrelation={}:{} desiredSource={}:{}:{} intent={} rendererGen={}/{}/{} "
        "displayGen={} settingsGen={} target={}/{}:{} desiredPolicy={}/{} activation={}/{}",
        result, reason, active.OwnerInstanceIdentity().value, active.Generation(), activeGeneration,
        coordinatorPendingCorrelation
            ? coordinatorPendingCorrelation->coordinatorLifetimeIdentity.value
            : 0,
        coordinatorPendingCorrelation ? coordinatorPendingCorrelation->transitionGeneration : 0,
        coordinatorPending ? static_cast<int>(coordinatorPending->state) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->authorization.owner) : -1,
        coordinatorPending ? coordinatorPending->authorization.identity.epoch : 0,
        coordinatorPending ? coordinatorPending->authorization.identity.sequence : 0,
        coordinatorPending ? coordinatorPending->authorization.identity.timelineGeneration : 0,
        pendingTargetGeneration,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.participants) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.surface.encoding) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.metadata.transfer) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.gui.encoding) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.encoding) : -1,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.width) : 0,
        coordinatorPending ? static_cast<int>(coordinatorPending->contracts.target.height) : 0,
        coordinatorPending && coordinatorPending->contracts.videoRenderTargetRequired,
        desired.outputTransitionCorrelation
            ? desired.outputTransitionCorrelation->coordinatorLifetimeIdentity.value
            : 0,
        desired.outputTransitionCorrelation
            ? desired.outputTransitionCorrelation->transitionGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->sourceIdentity.epoch
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->sourceIdentity.sequence
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->sourceIdentity.timelineGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->intentGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->rendererLifecycleGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->rendererExecutionGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->rendererPolicyGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->displayPolicyGeneration
            : 0,
        desired.videoOutputPreparationIntent
            ? desired.videoOutputPreparationIntent->settingsPolicyGeneration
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
        static_cast<int>(desired.outputPolicy.encoding), desired.outputPolicy.generation,
        coordinatorPending && coordinatorPending->destructiveActivation.has_value(),
        coordinatorHasPreparedActivation);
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
  const auto applicationPolicy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  const auto currentApplicationRequest =
      applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;

  // Bundle provenance is immutable history: a promoted runtime keeps the correlation that
  // qualified its physical resources for its entire lifetime. Only the output coordinator can
  // say whether that transition is still live. Do not infer an unfinished transition from the
  // runtime's historical token.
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
    const auto preparationDomain = ExpectedVideoGuiDomainContract(
        preparationIntent->desiredEncoding, preparationIntent->desiredMode);
    if (preparationDomain && !preparationIntent->outputProcessingIntent &&
        desired.runtimeOutputRequest)
      request.applicationOutputRequest = desired.runtimeOutputRequest;
    request.outputImageDescription = preparationIntent->outputImageDescription;
    request.outputProcessingIntent = preparationIntent->outputProcessingIntent;
    const bool processingIntentCurrent =
        !preparationIntent->outputProcessingIntent ||
        (currentApplicationRequest &&
         preparationIntent->outputProcessingIntent->applicationRequest ==
             *currentApplicationRequest &&
         m_renderManager->IsRuntimeContentRequirementPublicationCurrent(
             preparationIntent->outputProcessingIntent->sourceRequirement));
    // The successor gate qualifies the stream-scoped S/I/G preparation. Per-picture admission
    // is the candidate T publication's job; requiring the exact latest picture here can never
    // converge while this gate itself parks the controller's intent refresh.
    preparationRequestCurrent = processingIntentCurrent &&
                                m_renderManager->IsVideoOutputPreparationIntentCurrent(request);
  }

  // A correlated video successor may stage beside its own pending transition only while that
  // exact presentation authorization is still REQUESTED/READY and no activation reservation or
  // destructive surface attempt has started. This single predicate is shared with the runtime
  // controller in effect: canStage() accepts this gate result; every rejection is parked behind
  // the coordinator's exact progress identity by the controller.
  // A presented picture can open the GUI_ONLY -> VIDEO_GUI transition before the candidate of
  // the current preparation intent exists: the active runtime executes the stream's first
  // picture while the candidate build is still waiting. No recipe can then carry that
  // correlation: SetRecipe() admits a preparation intent only without one, and only the
  // candidate-arm path binds the two, which needs the candidate. Let that candidate stage beside
  // the pending transition it will own. Ownership before arming is proven by the intent's own
  // stream, the presentation-owned authorization and the intent's exact PREPARING target; the
  // arm path still requires the exact correlation of the candidate's own request, and any
  // activation reservation still blocks staging. Returns the failed fact, or nullptr.
  const auto pendingTransitionAwaitsIntentCandidate = [&]() -> const char* {
    if (!coordinatorPending || !coordinatorPendingCorrelation)
      return "OUTPUT_TRANSITION_PENDING_CORRELATION_MISSING";
    if (desired.outputTransitionCorrelation)
      return "OUTPUT_TRANSITION_PENDING_FOREIGN_CORRELATION";
    if (coordinatorPending->state != PendingOutputState::REQUESTED &&
        coordinatorPending->state != PendingOutputState::READY)
      return "OUTPUT_TRANSITION_PENDING_STATE_NOT_STAGEABLE";
    if (coordinatorPending->destructiveActivation || coordinatorHasPreparedActivation)
      return "OUTPUT_TRANSITION_PENDING_ACTIVATION_RESERVED";
    if (coordinatorPending->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
        !coordinatorPending->authorization.IsValid())
      return "OUTPUT_TRANSITION_PENDING_PRESENTATION_AUTHORITY_MISMATCH";
    if (!preparationIntent || !preparationIntent->IsValid() || !desired.videoRequest)
      return "OUTPUT_TRANSITION_PENDING_PREPARATION_INTENT_INVALID";
    if (!preparationRequestCurrent)
      return "OUTPUT_TRANSITION_PENDING_SOURCE_EXECUTION_NOT_CURRENT";
    const auto& source = coordinatorPending->authorization.identity;
    if (source.epoch != preparationIntent->sourceIdentity.epoch ||
        source.timelineGeneration != preparationIntent->sourceIdentity.timelineGeneration)
      return "OUTPUT_TRANSITION_PENDING_FOREIGN_STREAM";
    if (coordinatorPending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
        !coordinatorPending->contracts.videoRenderTargetRequired)
      return "OUTPUT_TRANSITION_PENDING_NOT_VIDEO_GUI";
    if (!presentation.preparing ||
        presentation.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
        presentation.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
        preparationIntent->presentationTargetGeneration != presentation.preparing->generation ||
        preparationIntent->presentationTargetIdentity != presentation.preparing->identity)
      return "OUTPUT_TRANSITION_PENDING_TARGET_NOT_PREPARING";
    return nullptr;
  };
  const char* const intentCandidateRejection = pendingTransitionAwaitsIntentCandidate();
  const bool pendingTransitionAwaitsCandidate = intentCandidateRejection == nullptr;

  const char* pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_NO_EXACT_OWNER";
  if (!coordinatorPending)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_RECORD_MISSING";
  else if (!coordinatorPendingCorrelation)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_CORRELATION_MISSING";
  else if (!desired.outputTransitionCorrelation)
    pendingTransitionBlockReason = intentCandidateRejection
                                       ? intentCandidateRejection
                                       : "OUTPUT_TRANSITION_PENDING_CORRELATION_MISSING";
  else if (*desired.outputTransitionCorrelation != *coordinatorPendingCorrelation)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_FOREIGN_CORRELATION";
  else if (coordinatorPending->state != PendingOutputState::REQUESTED &&
           coordinatorPending->state != PendingOutputState::READY)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_STATE_NOT_STAGEABLE";
  else if (coordinatorPending->destructiveActivation || coordinatorHasPreparedActivation)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_ACTIVATION_RESERVED";
  else if (coordinatorPending->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
           !coordinatorPending->authorization.IsValid())
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_PRESENTATION_AUTHORITY_MISMATCH";
  else if (!preparationIntent || !preparationIntent->IsValid())
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_PREPARATION_INTENT_INVALID";
  else if (!preparationRequestCurrent)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_SOURCE_EXECUTION_NOT_CURRENT";
  else if (!presentation.preparing ||
           presentation.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
           presentation.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED)
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_TARGET_NOT_PREPARING";
  else
    pendingTransitionBlockReason = "OUTPUT_TRANSITION_PENDING_EXACT_CONTRACT_MISMATCH";

  bool ownsPendingVideoTransition{false};
  if (coordinatorPending && coordinatorPendingCorrelation &&
      desired.outputTransitionCorrelation &&
      *desired.outputTransitionCorrelation == *coordinatorPendingCorrelation &&
      (coordinatorPending->state == PendingOutputState::REQUESTED ||
       coordinatorPending->state == PendingOutputState::READY) &&
      !coordinatorPending->destructiveActivation && !coordinatorHasPreparedActivation &&
      coordinatorPending->authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
      coordinatorPending->authorization.IsValid() && preparationIntent &&
      preparationIntent->IsValid() && preparationRequestCurrent && desired.videoRequest &&
      desired.runtimeOutputRequest && desired.runtimeOutputRequest->IsValid() &&
      currentApplicationRequest == desired.runtimeOutputRequest &&
      desired.runtimeOutputRequest->participants == RuntimeOutputParticipants::VIDEO_GUI &&
      desired.videoOutputPreparationIntent && presentation.preparing &&
      presentation.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
      presentation.preparing->useAdmission == PresentationTargetUseAdmission::CLOSED)
  {
    const auto& intent = *preparationIntent;
    const auto& authorization = coordinatorPending->authorization;
    const PresentationTargetUseCorrelation expectedTarget{
        intent.presentationTargetGeneration, intent.presentationTargetIdentity};
    const auto& contracts = coordinatorPending->contracts;
    const auto& requestedTarget = intent.desiredOutputState.renderTarget;
    const auto& preparing = *presentation.preparing;
    const auto expectedGuiEncoding = [&]() -> std::optional<GuiCompositeEncoding> {
      switch (preparing.identity.output.transfer)
      {
        case OutputColorTransfer::SDR:
          return GuiCompositeEncoding::SDR_DIRECT;
        case OutputColorTransfer::PQ:
          return GuiCompositeEncoding::SDR_IN_PQ;
        case OutputColorTransfer::HLG:
          return GuiCompositeEncoding::SDR_IN_HLG;
      }
      return std::nullopt;
    }();
    ownsPendingVideoTransition =
        authorization.identity == intent.sourceIdentity &&
        authorization.rendererGeneration == intent.rendererPolicyGeneration &&
        authorization.displayGeneration == intent.displayPolicyGeneration &&
        authorization.settingsGeneration == intent.settingsPolicyGeneration &&
        authorization.targetUse == expectedTarget &&
        expectedTarget.targetGeneration == preparing.generation &&
        expectedTarget.targetIdentity == preparing.identity &&
        expectedTarget.targetIdentity.surface == snapshot.surfaceIdentity &&
        snapshot.geometry.drawableGeneration &&
        expectedTarget.targetIdentity.drawable == *snapshot.geometry.drawableGeneration &&
        desired.outputPolicy.IsValid() &&
        intent.outputPolicyAuthorityIdentity == desired.outputPolicy.authorityIdentity &&
        intent.outputPolicyGeneration == desired.outputPolicy.generation &&
        desired.outputPolicy.encoding == preparing.identity.output.surfaceEncoding &&
        desired.outputPolicy.outputPrimaries == preparing.identity.output.primaries &&
        contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
        contracts.videoRenderTargetRequired &&
        contracts.surface.encoding == preparing.identity.output.surfaceEncoding &&
        contracts.surface.range == preparing.identity.output.range &&
        HasSameOutputImageDescriptionContract(contracts.metadata,
                                              *intent.outputImageDescription) &&
        contracts.target.encoding == intent.desiredEncoding &&
        contracts.target.primaries == preparing.identity.output.primaries &&
        contracts.target.transfer == preparing.identity.output.transfer &&
        contracts.target.range == preparing.identity.output.range &&
        contracts.target.minimumLuminanceNits == requestedTarget.minimumLuminanceNits &&
        contracts.target.peakLuminanceNits == requestedTarget.peakLuminanceNits &&
        contracts.target.luminanceSource == requestedTarget.luminanceSource &&
        contracts.target.width != 0 && contracts.target.height != 0 &&
        contracts.target.executionContextGeneration == contracts.executionContextGeneration &&
        expectedGuiEncoding && contracts.gui.encoding == *expectedGuiEncoding &&
        contracts.gui.range == contracts.surface.range &&
        contracts.outputWidth == contracts.target.width &&
        contracts.outputHeight == contracts.target.height &&
        contracts.executionContextGeneration != 0 &&
        contracts.outputWidth == snapshot.guiExtent.width &&
        contracts.outputHeight == snapshot.guiExtent.height;
  }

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
                                (!outputTransitionPending || ownsPendingVideoTransition);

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
      !outputTransitionPending;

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

  // Native SDR VIDEO_GUI preparation is a domain-changing candidate beside an ACTIVE PQ
  // predecessor. It is admitted only for the exact current SDR application request, fresh SDR
  // PREPARING target, current RenderManager intent, and compatible exact runtime owner. This
  // publishes no coordinator transition and grants no frame execution or presentation authority;
  // exact T and later output correlation remain separate admissions.
  const auto candidateDomain = preparationIntent
                                   ? ExpectedVideoGuiDomainContract(
                                         preparationIntent->desiredEncoding,
                                         preparationIntent->desiredMode)
                                   : std::nullopt;
  const bool nativeSdrVideoParticipantSuccessor =
      candidateDomain && !candidateDomain->imageDescriptionResourceRequired &&
      desired.runtimeOutputRequest && desired.runtimeOutputRequest->IsValid() &&
      currentApplicationRequest == desired.runtimeOutputRequest &&
      desired.runtimeOutputRequest->domain == RuntimeOutputDomain::SDR &&
      desired.runtimeOutputRequest->participants == RuntimeOutputParticipants::VIDEO_GUI &&
      preparationIntent && preparationIntent->IsValid() && preparationRequestCurrent &&
      !desired.outputTransitionCorrelation && !outputTransitionPending && desired.videoRequest &&
      activePolicy && activePolicy->encoding == OutputSurfaceEncoding::PQ &&
      activePolicy->outputPrimaries == OutputColorPrimaries::BT2020 &&
      desired.outputPolicy.IsValid() &&
      desired.outputPolicy.encoding == candidateDomain->surfaceEncoding &&
      desired.outputPolicy.outputPrimaries == candidateDomain->primaries &&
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
      presentation.preparing->identity.output.surfaceEncoding == candidateDomain->surfaceEncoding &&
      presentation.preparing->identity.output.primaries == candidateDomain->primaries &&
      presentation.preparing->identity.output.transfer == candidateDomain->transfer &&
      presentation.preparing->identity.output.targetEncoding == candidateDomain->targetEncoding &&
      active.OwnerInstanceIdentity().IsValid() && active.Generation() != 0 && m_runtimeController &&
      m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          presentation.active->generation, presentation.active->identity) == &active;
  const bool videoGuiParticipantSuccessor =
      pqVideoParticipantSuccessor || nativeSdrVideoParticipantSuccessor;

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

  // The SDR counterpart of ownsPendingVideoTransition. An SDR video picture executed on the
  // active SDR runtime commits the GUI_ONLY -> VIDEO_GUI contract change, and that exact
  // correlation is carried by the desired recipe of the SDR environment successor it requires.
  // SDR has no S/I/G preparation intent, so ownership is proven by the exact pending correlation,
  // the presentation-owned authorization and an SDR VIDEO_GUI contract in the same SDR domain as
  // the active output. Any activation reservation or destructive attempt still blocks staging.
  const bool ownsPendingSdrVideoTransition = [&]() {
    if (!sdrEnvironmentVideoSuccessor || !coordinatorPending || !coordinatorPendingCorrelation ||
        !desired.outputTransitionCorrelation ||
        *desired.outputTransitionCorrelation != *coordinatorPendingCorrelation ||
        (coordinatorPending->state != PendingOutputState::REQUESTED &&
         coordinatorPending->state != PendingOutputState::READY) ||
        coordinatorPending->destructiveActivation || coordinatorHasPreparedActivation ||
        coordinatorPending->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
        !coordinatorPending->authorization.IsValid() || desired.videoOutputPreparationIntent)
      return false;
    const auto& contracts = coordinatorPending->contracts;
    return contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
           contracts.videoRenderTargetRequired &&
           contracts.surface.encoding == OutputSurfaceEncoding::SDR &&
           contracts.metadata.encoding == OutputSurfaceEncoding::SDR &&
           contracts.metadata.transfer == OutputColorTransfer::SDR &&
           contracts.target.encoding == OutputEncoding::SDR_BT709 &&
           contracts.target.primaries == OutputColorPrimaries::BT709 &&
           contracts.target.transfer == OutputColorTransfer::SDR &&
           contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
           contracts.surface.range == activeEnvironment->range;
  }();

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
               pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (desired.foundation.display != snapshot.display || desired.surface != snapshot.surface ||
      desired.surfaceIdentity != snapshot.surfaceIdentity)
  {
    reportGate("BLOCKED", "DESIRED_SURFACE_MISMATCH", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (outputTransitionPending && !guiOnlyRuntimeOutputSuccessor &&
      !videoGuiParticipantSuccessor && !ownsPendingVideoTransition &&
      !ownsPendingSdrVideoTransition && !pendingTransitionAwaitsCandidate)
  {
    reportGate("BLOCKED", ownsPendingVideoTransition ? "OUTPUT_TRANSITION_PENDING" :
                                                         pendingTransitionBlockReason,
               true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }
  if (!pqVideoSuccessor && !pqVideoPreparationSuccessor && !videoGuiParticipantSuccessor &&
      !sdrEnvironmentVideoSuccessor && !existingNonVideoSuccessor &&
      !ownsPendingVideoTransition)
  {
    reportGate("BLOCKED", "NO_QUALIFIED_SUCCESSOR_ROUTE", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
               sdrEnvironmentVideoSuccessor,
               existingNonVideoSuccessor);
    return false;
  }

  if (sdrEnvironmentVideoSuccessor)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-RUNTIME-STAGING route=SDR_ENVIRONMENT_SUCCESSOR "
        "activeGeneration={} policy={}/{} environmentChanged=true ownsPendingTransition={}",
        active.Generation(), static_cast<int>(activePolicy->encoding),
        static_cast<int>(activePolicy->outputPrimaries), ownsPendingSdrVideoTransition);
  }

  const auto physicalDevice = active.Foundation()->Device().ExecutionContext().physicalDevice;
  if (!physicalDevice.IsValid() ||
      (desired.foundation.expectedIdentity &&
       *desired.foundation.expectedIdentity != physicalDevice) ||
      (snapshot.physicalDeviceIdentity && *snapshot.physicalDeviceIdentity != physicalDevice))
  {
    reportGate("BLOCKED", "PHYSICAL_DEVICE_IDENTITY_MISMATCH", true, pqVideoSuccessor,
               pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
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
             pqVideoPreparationSuccessor, videoGuiParticipantSuccessor,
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

  // A video-equipped SDR environment successor cannot be realized through
  // the GUI_ONLY output resolver. The native builder attaches its video graph
  // before output resolution, while GUI_ONLY explicitly prohibits video graphs.
  // Preserve the active runtime until the VIDEO_GUI request is published.
  if (sdrEnvironmentVideoSuccessor && desired.runtimeOutputRequest &&
      desired.runtimeOutputRequest->participants ==
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY)
  {
    return CandidateBuildReadiness::WAITING;
  }

  if (!sdrEnvironmentVideoSuccessor)
    return CandidateBuildReadiness::READY;

  // The collector's persistent facts qualify only the uncorrelated environment successor. A
  // preparation intent is its candidate's own preparation authority: the candidate realizes the
  // intent's exact PREPARING target and is armed only by the correlation of its own request.
  // Waiting for collector facts there waits on pictures the active runtime stops accepting once
  // the stream has changed under it, so a file switch never builds the candidate. For native SDR,
  // first require that the source retry still names a live PREPARING target. An environment
  // refresh can retire the old target while the retained picture's earlier preparation request is
  // consumed; do not build from that stale recipe and latch a permanent output-resolution failure.
  // The normal retained-picture retry publishes the next exact target.
  if (desired.videoOutputPreparationIntent && desired.videoOutputPreparationIntent->IsValid())
  {
    const auto& intent = *desired.videoOutputPreparationIntent;
    const auto intentDomain =
        ExpectedVideoGuiDomainContract(intent.desiredEncoding, intent.desiredMode);
    if (intentDomain && !intentDomain->imageDescriptionResourceRequired &&
        intent.desiredEncoding == OutputEncoding::SDR_BT709 &&
        intent.desiredMode == VideoOutputMode::SDR)
    {
      const auto presentation = GetPresentationTargetAuthority().Snapshot();
      const auto& target = presentation.preparing;
      const bool exactPreparingTarget =
          target && target->lifecycle == PresentationTargetLifecycle::PREPARING &&
          target->useAdmission == PresentationTargetUseAdmission::CLOSED &&
          target->generation == intent.presentationTargetGeneration &&
          target->identity == intent.presentationTargetIdentity &&
          snapshot.geometry.drawableGeneration &&
          target->identity.surface == snapshot.surfaceIdentity &&
          target->identity.drawable == *snapshot.geometry.drawableGeneration &&
          target->identity.output.surfaceEncoding == intentDomain->surfaceEncoding &&
          target->identity.output.primaries == intentDomain->primaries &&
          target->identity.output.transfer == intentDomain->transfer &&
          target->identity.output.targetEncoding == intentDomain->targetEncoding &&
          desired.outputPolicy.IsValid() &&
          intent.outputPolicyAuthorityIdentity == desired.outputPolicy.authorityIdentity &&
          intent.outputPolicyGeneration == desired.outputPolicy.generation &&
          desired.runtimeOutputRequest && desired.runtimeOutputRequest->IsValid() &&
          desired.runtimeOutputRequest->domain == RuntimeOutputDomain::SDR &&
          desired.runtimeOutputRequest->participants == RuntimeOutputParticipants::VIDEO_GUI &&
          desired.outputEnvironment.Identity().IsValid() &&
          desired.outputEnvironment.HasAuthoritativeGuiFacts() &&
          desired.outputEnvironment.displayGeneration == intent.displayPolicyGeneration &&
          desired.outputEnvironment.settingsGeneration == intent.settingsPolicyGeneration;
      if (!exactPreparingTarget)
        return CandidateBuildReadiness::WAITING;
    }
    return CandidateBuildReadiness::READY;
  }

  const auto& authority = GetVideoOutputPreparationAuthority();
  const auto componentMask =
      static_cast<uint8_t>(authority.StoredComponentMask());

  constexpr uint8_t requiredPersistentMask =
      static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE) |
      static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
      static_cast<uint8_t>(OutputPreparationComponentMask::GUI);

  if ((componentMask & requiredPersistentMask) != requiredPersistentMask)
  {
    // The caller records the exact readiness transition through its keyed stage-gate
    // diagnostic. Do not emit the unchanged collector mask again on every owner opportunity.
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

bool CWinSystemWaylandVulkan::CancelFailedVideoOutputPreparation(
    const VulkanVideoOutputPreparationIntent& intent) noexcept
{
  if (!intent.IsValid() || !CheckRuntimeOwnerThread())
    return false;

  const AbandonedVideoPreparationTarget exactTarget{intent.presentationTargetGeneration,
                                                     intent.presentationTargetIdentity};
  if (m_abandonedVideoPreparationTarget &&
      (m_abandonedVideoPreparationTarget->generation != exactTarget.generation ||
       m_abandonedVideoPreparationTarget->identity != exactTarget.identity))
    return false;
  m_abandonedVideoPreparationTarget = exactTarget;
  if (!CompleteAbandonedVideoPreparationCancellation())
    return false;

  const auto& request = m_currentNativeSdrVideoPreparationRequest;
  const auto snapshot = GetNativeSurfaceSnapshotForRuntime();
  const bool exactNativeSdrFailure =
      request && snapshot && snapshot->geometry.drawableGeneration &&
      request->desiredEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      request->desiredMode == KODI::VIDEO::VideoOutputMode::SDR &&
      request->sourceIdentity == intent.sourceIdentity &&
      request->intentGeneration == intent.intentGeneration &&
      request->rendererLifecycleGeneration == intent.rendererLifecycleGeneration &&
      request->rendererExecutionGeneration == intent.rendererExecutionGeneration &&
      request->rendererPolicyGeneration == intent.rendererPolicyGeneration &&
      request->displayPolicyGeneration == intent.displayPolicyGeneration &&
      request->settingsPolicyGeneration == intent.settingsPolicyGeneration &&
      request->desiredEncoding == intent.desiredEncoding &&
      request->desiredMode == intent.desiredMode &&
      request->desiredOutputState.encoding == intent.desiredOutputState.encoding &&
      request->desiredOutputState.mode == intent.desiredOutputState.mode &&
      request->outputImageDescription.has_value() == intent.outputImageDescription.has_value() &&
      (!request->outputImageDescription || KODI::VIDEO::HasSameOutputImageDescriptionContract(
                                               *request->outputImageDescription,
                                               *intent.outputImageDescription)) &&
      request->outputProcessingIntent == intent.outputProcessingIntent &&
      snapshot->surfaceIdentity == intent.presentationTargetIdentity.surface &&
      *snapshot->geometry.drawableGeneration == intent.presentationTargetIdentity.drawable;
  if (exactNativeSdrFailure)
  {
    m_parkedNativeSdrVideoPreparation = ParkedNativeSdrVideoPreparation{
        *request, snapshot->surfaceIdentity, *snapshot->geometry.drawableGeneration};
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-CANDIDATE-PREPARATION result=PARKED reason=REALIZATION_FAILURE "
        "intent={} source={}:{}:{} surface={} drawable={}",
        intent.intentGeneration, intent.sourceIdentity.epoch, intent.sourceIdentity.sequence,
        intent.sourceIdentity.timelineGeneration, snapshot->surfaceIdentity.generation,
        snapshot->geometry.drawableGeneration->value);
  }
  return true;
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
  const auto& ownerRequest = runtime.RuntimeOutputRequestProvenance();
  const auto& transform = runtime.OutputTransform();
  const bool collectorSdrVideoContract =
      !transform.nativeSdrVideoPreparation && !transform.runtimeOutputRequest && ownerRequest &&
      ownerRequest->IsValid() &&
      ownerRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      ownerRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
      transform.HasValidVideoProvenance();
  const bool nativeSdrVideoContract =
      transform.nativeSdrVideoPreparation && transform.runtimeOutputRequest && ownerRequest &&
      *transform.runtimeOutputRequest == *ownerRequest && ownerRequest->IsValid() &&
      ownerRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      ownerRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
  const char* const preparationPath = collectorSdrVideoContract ? "COLLECTOR_SDR_VIDEO"
                                        : nativeSdrVideoContract ? "NATIVE_SDR_VIDEO"
                                                                 : "OTHER";

  const auto emitDiagnostic = [&](CandidatePublicationReadiness readiness, int bindingStatus,
                                  int failureReason, const char* reason)
  {
    const std::array<uint64_t, 8> key{
        correlation->coordinatorLifetimeIdentity.value,
        correlation->transitionGeneration,
        runtime.OwnerInstanceIdentity().value,
        runtime.Generation(),
        runtime.OutputPresentationTargetGeneration(),
        static_cast<uint64_t>(readiness), static_cast<uint64_t>(failureReason),
        static_cast<uint64_t>(collectorSdrVideoContract)};
    if (m_lastCandidatePublicationDiagnosticKeyValid &&
        key == m_lastCandidatePublicationDiagnosticKey)
      return;
    m_lastCandidatePublicationDiagnosticKey = key;
    m_lastCandidatePublicationDiagnosticKeyValid = true;

    const std::string_view sdrBlocker = collectorSdrVideoContract
                                            ? runtime.PrePresentationSdrVideoOutputBlocker()
                                            : std::string_view{};
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::RUNTIME, LOGINFO,
        "VULKAN-CANDIDATE-PUBLICATION state={} reason={} path={} bindingStatus={} "
        "correlation={}:{} owner={} runtime={} targetGeneration={} surfaceGeneration={} "
        "drawableGeneration={} requestGeneration={} domain={} participants={} "
        "collectorSdrContract={} prePresentationSdrBlocker={}",
        readiness == CandidatePublicationReadiness::READY ? "READY"
        : readiness == CandidatePublicationReadiness::WAITING ? "WAITING"
                                                              : "FAILED",
        reason, preparationPath, bindingStatus,
        correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration,
        runtime.OwnerInstanceIdentity().value, runtime.Generation(),
        runtime.OutputPresentationTargetGeneration(),
        runtime.OutputPresentationTargetIdentity().surface.generation,
        runtime.OutputPresentationTargetIdentity().drawable.value,
        ownerRequest ? ownerRequest->generation : 0,
        ownerRequest ? static_cast<int>(ownerRequest->domain) : -1,
        ownerRequest ? static_cast<int>(ownerRequest->participants) : -1,
        collectorSdrVideoContract, sdrBlocker);
  };

  const auto failure = [&]() noexcept -> const char*
  {
    if (!CheckRuntimeOwnerThread()) return "OWNER_THREAD_MISMATCH";
    if (!runtime.IsPreparedForActivation()) return "RUNTIME_NOT_PREPARED";
    if (!targets) return "OUTPUT_TARGET_POOL_ABSENT";
    if (!wayland) return "WAYLAND_TARGET_ABSENT";
    if (!targets->IsValid()) return "OUTPUT_TARGET_POOL_INVALID";
    if (targets->TargetCount() == 0) return "OUTPUT_TARGET_POOL_EMPTY";
    if (!wayland->IsCoreReady()) return "WAYLAND_CORE_NOT_READY";
    if (!wayland->SurfaceFacts().IsValid()) return "SURFACE_FACTS_INVALID";
    return nullptr;
  }();
  if (failure)
  {
    emitDiagnostic(CandidatePublicationReadiness::FAILED, -1, 1, failure);
    return CandidatePublicationReadiness::FAILED;
  }

  const auto status = GetVideoOutputTransitionService().RegisterRuntimeOutputOwnersCandidate(
      *correlation, runtime.OwnerInstanceIdentity());
  if (status == KODI::VIDEO::OutputOwnerBindingStatus::BOUND ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::DUPLICATE ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::NOT_REQUIRED)
  {
    emitDiagnostic(CandidatePublicationReadiness::READY, static_cast<int>(status), 0,
                   "OWNER_BINDINGS_READY");
    return CandidatePublicationReadiness::READY;
  }

  if (status == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
      status == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
  {
    emitDiagnostic(CandidatePublicationReadiness::WAITING, static_cast<int>(status), 2,
                   status == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET
                       ? "WAITING_FOR_RENDER_TARGET"
                       : "WAITING_FOR_OTHER_RESOURCE");
    return CandidatePublicationReadiness::WAITING;
  }

  emitDiagnostic(CandidatePublicationReadiness::FAILED, static_cast<int>(status), 3,
                 "OWNER_BINDING_REGISTRATION_REJECTED");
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
  // Diagnostic only: m_lastOutputActivationDiagnostic was recorded but never emitted, so a FAILED
  // preparation was indistinguishable in the log. Behaviour is unchanged.
  const auto result =
      PrepareOutputActivationUnreported(candidate, predecessor, preparation, reservation);
  if (result == OutputActivationPreparation::FAILED)
  {
    const auto& d = m_lastOutputActivationDiagnostic;
    const auto& correlation = candidate.OutputTransitionProvenance();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "R1-OUTPUT-ACT-PREPARATION result=FAILED stage={} reason={} coordinatorResult={} "
        "ownerBindingStatus={} ownerBindingFailure={} ownerBindingKind={} ownerBindingMatches={} "
        "reservationValid={} reservationCorrelation={} reservationPlan={} planGeneration={} "
        "surfaceToken={} attempt={} candidateOwner={} candidateRuntime={} correlation={}:{} "
        "ticketCorrelation={}:{} deferralBegun={} predecessor={}",
        static_cast<int>(d.stage), d.failureReason ? d.failureReason : "UNRECORDED",
        d.coordinatorResult, d.ownerBindingStatus, d.ownerBindingFailure,
        d.ownerBindingResourceKind, d.ownerBindingMatchCount, d.reservationValid,
        d.reservationCorrelationMatches, d.reservationPhysicalPlanMatches,
        d.coordinatorPhysicalActivationPlanGeneration, d.candidateSurfaceTokenGeneration,
        d.activationAttemptGeneration, candidate.OwnerInstanceIdentity().value,
        candidate.Generation(),
        correlation ? correlation->coordinatorLifetimeIdentity.value : 0,
        correlation ? correlation->transitionGeneration : 0,
        preparation.correlation.coordinatorLifetimeIdentity.value,
        preparation.correlation.transitionGeneration, preparation.deferralBegun,
        predecessor ? predecessor->OwnerInstanceIdentity().value : 0);
  }
  return result;
}

VulkanRuntimeGenerationHost::OutputActivationPreparation
CWinSystemWaylandVulkan::PrepareOutputActivationUnreported(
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

  // Seal the VIDEO_GUI S/I/T/G qualification witness before irreversible surface work. It proves
  // this candidate output contract; a later first-present permit independently selects its exact
  // frame/output. PRESENTED must not discover a newer collector candidate or mutable publication.
  const auto candidatePolicy = candidate.OutputPolicy();
  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& pending = observer.Coordinator().GetPending();
  if (candidatePolicy && pending &&
      pending->contracts.participants == OutputParticipantComposition::VIDEO_GUI)
  {
    const auto frameAuthorization =
        GetVideoOutputPreparationAuthority().PreparedCandidateFrameAuthorization();
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    // The Gamescope WSI HDR10 route carries native metadata authority, not a
    // Wayland image-description resource. Resolve the prepared scope's exact
    // domain once and retain its metadata ownership requirements.
    const auto domain = scope ? ExpectedVideoGuiDomainContract(
                                    scope->desiredOutputState.encoding,
                                    scope->desiredOutputState.mode,
                                    scope->gamescopeWsiHdr10.has_value())
                              : std::nullopt;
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
             !domain ||
             (domain->imageDescriptionResourceRequired
                  ? scope->imageDescriptionResourceGeneration == 0
                  : scope->imageDescriptionResourceGeneration != 0))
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
    const auto* const completedSdrOutput =
        candidate.OutputGraph() && candidate.OutputGraph()->Publication().Current()
            ? &*candidate.OutputGraph()->Publication().Current()
            : nullptr;
    const auto imageDescription = candidate.CandidateImageDescription();
    if (domain && domain->surfaceEncoding == OutputSurfaceEncoding::PQ &&
        completedPqOutput &&
        completedPqOutput->IsValid() && !completedPqOutput->videoSourceIdentity)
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
    // PQ output selection is independent of the metadata transport: Gamescope
    // WSI HDR10 uses the PQ output graph without a Wayland image description.
    const bool pqDomain = domain && domain->surfaceEncoding == OutputSurfaceEncoding::PQ;
    const bool imageDescriptionRequired = domain && domain->imageDescriptionResourceRequired;
    const auto outputSource = pqDomain
                                  ? (completedPqOutput
                                         ? completedPqOutput->videoSourceIdentity
                                         : std::nullopt)
                                  : (completedSdrOutput ? completedSdrOutput->videoSourceIdentity
                                                        : std::nullopt);
    if (!domain || !outputSource)
    {
      if (!m_lastOutputActivationDiagnostic.failureReason)
        m_lastOutputActivationDiagnostic.failureReason = "VIDEO_OUTPUT_SOURCE_IDENTITY_MISSING";
      return OutputActivationPreparation::FAILED;
    }
    VulkanVideoOutputCandidatePreparation exactPreparation{
        *scope, *command->preparation, *presentationCorrelation, *frameAuthorization, *outputSource};
    const bool completedOutput =
        pqDomain ? candidate.HasCompletedVideoPqOutputForPresentation()
                 : candidate.HasCompletedVideoSdrOutputForPresentation();
    const bool exactOutputIdentity =
        pqDomain
            ? completedPqOutput && completedPqOutput->IsValid() &&
                  completedPqOutput->candidate == candidate.OwnerInstanceIdentity() &&
                  completedPqOutput->runtimeGeneration == candidate.Generation() &&
                  completedPqOutput->executionContext == videoGraph->ExecutionContext() &&
                  completedPqOutput->outputTransformGeneration ==
                      candidate.OutputTransformGeneration()
            : completedSdrOutput && completedSdrOutput->IsValid() &&
                  completedSdrOutput->executionContext == videoGraph->ExecutionContext() &&
                  completedSdrOutput->realizationGeneration ==
                      candidate.OutputRealizationGenerationForExecution() &&
                  completedSdrOutput->outputTransformGeneration ==
                      candidate.OutputTransformGeneration();
    if (!exactPreparation.IsValid() ||
        (imageDescriptionRequired &&
         (!imageDescription ||
          imageDescription->GetSnapshot().preparedResourceGeneration !=
              scope->imageDescriptionResourceGeneration)) ||
        (!imageDescriptionRequired && imageDescription) ||
        (!imageDescriptionRequired && scope->imageDescriptionResourceGeneration != 0) ||
        !completedOutput || !exactOutputIdentity ||
        (preparation.videoOutputPreparation &&
         *preparation.videoOutputPreparation != exactPreparation))
    {
      m_lastOutputActivationDiagnostic.failureReason =
          !exactPreparation.IsValid() ? "SEALED_TUPLE_INVALID"
          : imageDescriptionRequired && !imageDescription ? "IMAGE_DESCRIPTION_MISSING"
          : imageDescriptionRequired && imageDescription->GetSnapshot().preparedResourceGeneration !=
                                            scope->imageDescriptionResourceGeneration
              ? "IMAGE_DESCRIPTION_GENERATION_MISMATCH"
          : !imageDescriptionRequired && imageDescription ? "UNEXPECTED_NATIVE_IMAGE_DESCRIPTION"
          : !completedOutput ? "VIDEO_OUTPUT_INCOMPLETE"
          : !exactOutputIdentity ? "VIDEO_OUTPUT_RUNTIME_OR_CONTEXT_MISMATCH"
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
          outputSource->epoch, outputSource->sequence, frameAuthorization->IsValid(),
          exactPreparation.IsValid(), static_cast<bool>(imageDescription),
          imageDescription &&
              imageDescription->GetSnapshot().preparedResourceGeneration ==
                  scope->imageDescriptionResourceGeneration,
          completedOutput, exactOutputIdentity, pqDomain,
          pqDomain && completedPqOutput &&
              completedPqOutput->candidate == candidate.OwnerInstanceIdentity(),
          pqDomain && completedPqOutput &&
              completedPqOutput->runtimeGeneration == candidate.Generation(),
          pqDomain ? static_cast<bool>(completedPqOutput &&
                                      completedPqOutput->executionContext == videoGraph->ExecutionContext())
                   : static_cast<bool>(completedSdrOutput &&
                                       completedSdrOutput->executionContext == videoGraph->ExecutionContext()),
          pqDomain ? static_cast<bool>(completedPqOutput && completedPqOutput->outputTransformGeneration == candidate.OutputTransformGeneration())
                   : static_cast<bool>(completedSdrOutput && completedSdrOutput->outputTransformGeneration == candidate.OutputTransformGeneration()),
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
  std::optional<uint64_t> successorSurfaceResourceGeneration;
  if (!preparation.physicalActivationPlan.destructiveActivationRequired)
  {
    const auto* const predecessorWayland = predecessor ? predecessor->WaylandTarget() : nullptr;
    const auto* const candidateWayland = candidate.WaylandTarget();
    const auto predecessorDomain =
        predecessorWayland ? predecessorWayland->SurfaceDomain() : nullptr;
    const auto candidateDomain = candidateWayland ? candidateWayland->SurfaceDomain() : nullptr;
    const auto* const predecessorTarget =
        predecessorWayland && predecessorWayland->Target().IsReady()
            ? &predecessorWayland->Target().Identity()
            : nullptr;
    if (!predecessorTarget || !predecessorDomain || !candidateDomain ||
        !preparation.physicalActivationPlan.candidateTargetUse ||
        predecessorDomain != candidateDomain ||
        predecessorDomain->SurfaceIdentity() !=
            preparation.physicalActivationPlan.candidateTargetUse->targetIdentity.surface ||
        predecessorTarget->surface != predecessorDomain->SurfaceIdentity() ||
        predecessorTarget->swapchainGeneration == std::numeric_limits<uint64_t>::max())
    {
      m_lastOutputActivationDiagnostic.failureReason =
          "PRESERVED_SURFACE_SUCCESSOR_SWAPCHAIN_LINEAGE_UNAVAILABLE";
      return OutputActivationPreparation::FAILED;
    }
    // VulkanRuntimeBundle::RealizeOutput creates a new swapchain on the same shared surface
    // domain at exactly predecessor.swapchainGeneration + 1. The candidate target is not ready
    // until after this reservation, so seal that source-defined successor generation here.
    successorSurfaceResourceGeneration = predecessorTarget->swapchainGeneration + 1;
  }
  const auto status = GetVideoOutputTransitionService().PrepareOutputActivation(
      preparation.physicalActivationPlan, preparation.candidateSurfaceToken,
      preparation.activationAttemptGeneration, reservation, &reservationDiagnostics,
      successorSurfaceResourceGeneration);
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

bool CWinSystemWaylandVulkan::IsSealedCandidateVideoOutputOvertaken(
    const VulkanRuntimeBundle& candidate,
    KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
{
  using namespace KODI::VIDEO;
  // Read-only, owner-thread proof. Do not infer supersession from elapsed time,
  // merely a newer decoded picture, or a mismatch across independent lifetimes.
  if (!CheckRuntimeOwnerThread() || !correlation.IsValid() ||
      candidate.State() != VulkanRuntimeState::PREPARING ||
      candidate.PresentationCommitEntered() ||
      candidate.OutputTransitionProvenance() != correlation)
    return false;

  const auto& authority = GetVideoOutputPreparationAuthority();
  const auto scope = authority.CandidateScope();
  const auto sealed = authority.PreparedCandidateFrameAuthorization();
  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& pending = observer.Coordinator().GetPending();
  const auto* graph = candidate.VideoGraph();
  const auto policy = candidate.OutputPolicy();
  const auto environment = candidate.OutputEnvironment();
  if (!scope || !scope->IsValid() || !sealed || !sealed->IsValid() || !pending ||
      !graph || !policy || !environment ||
      pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      scope->runtimeCandidateOwner != candidate.OwnerInstanceIdentity() ||
      scope->runtimeGeneration != candidate.Generation() ||
      scope->presentationGeneration.value != candidate.OutputPresentationTargetGeneration() ||
      scope->presentationIdentity != candidate.OutputPresentationTargetIdentity() ||
      scope->outputPolicy != OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                               policy->generation} ||
      scope->outputEnvironment != environment->Identity() ||
      scope->executionContextGeneration != graph->ExecutionContext().contextGeneration ||
      observer.Coordinator().Correlate(pending->transitionGeneration) != correlation ||
      authority.CandidateCorrelation(*scope) != correlation ||
      !HasSameCandidateOutputEnvironment(sealed->candidateScope, *scope))
    return false;

  const auto domain = ExpectedVideoGuiDomainContract(
      scope->desiredOutputState.encoding, scope->desiredOutputState.mode,
      scope->gamescopeWsiHdr10.has_value());
  if (!domain)
    return false;

  const bool pq = domain->surfaceEncoding == OutputSurfaceEncoding::PQ;
  const auto* pqPresentation = candidate.PqPresentationGraph();
  const auto* pqOutput = pqPresentation ? pqPresentation->ReadyOutput() : nullptr;
  const auto* sdrOutput =
      candidate.OutputGraph() && candidate.OutputGraph()->Publication().Current()
          ? &*candidate.OutputGraph()->Publication().Current()
          : nullptr;
  const auto source = pq ? (pqOutput ? pqOutput->videoSourceIdentity : std::nullopt)
                         : (sdrOutput ? sdrOutput->videoSourceIdentity : std::nullopt);
  const bool currentOutputExact =
      pq ? pqOutput && pqOutput->IsValid() &&
               pqOutput->candidate == candidate.OwnerInstanceIdentity() &&
               pqOutput->runtimeGeneration == candidate.Generation() &&
               pqOutput->executionContext == graph->ExecutionContext() &&
               pqOutput->outputTransformGeneration == candidate.OutputTransformGeneration() &&
               candidate.HasCompletedVideoPqOutputForPresentation()
         : sdrOutput && sdrOutput->IsValid() &&
               sdrOutput->executionContext == graph->ExecutionContext() &&
               sdrOutput->realizationGeneration ==
                   candidate.OutputRealizationGenerationForExecution() &&
               sdrOutput->outputTransformGeneration == candidate.OutputTransformGeneration() &&
               candidate.HasCompletedVideoSdrOutputForPresentation();
  if (!currentOutputExact || !source ||
      !IsSealedCandidateVideoFrameOvertaken(sealed->frameIdentity, *source))
    return false;

  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGINFO,
      "R1-CANDIDATE-T-SUPERSESSION result=EXACT_COMPLETED_OUTPUT_OVERTAKEN "
      "owner={} runtime={} target={} correlation={}:{} sealed={}:{}:{} completed={}:{}:{} "
      "predecessorRetained=true",
      candidate.OwnerInstanceIdentity().value, candidate.Generation(),
      scope->presentationGeneration.value, correlation.coordinatorLifetimeIdentity.value,
      correlation.transitionGeneration, sealed->frameIdentity.epoch,
      sealed->frameIdentity.sequence, sealed->frameIdentity.timelineGeneration,
      source->epoch, source->sequence, source->timelineGeneration);
  return true;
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

  // A coordinator physical plan only proves that the requested transition can replace the
  // predecessor. It does NOT prove that the candidate's VIDEO_GUI S/I/T/G output witness
  // is complete. In particular, a new decoded picture can advance CandidateScope while
  // RenderManager/VideoOutputShadow still publish the preceding picture's exact target.
  // Quiescing the predecessor during that interval leaves no active execution route if
  // PrepareOutputActivation subsequently discovers missing candidate preparation facts.
  // Recheck the SAME facts required at activation, without inventing or retargeting T.
  const auto& observer = GetVideoOutputTransitionService().Observer();
  const auto& preflightPending = observer.Coordinator().GetPending();
  if (preflightPending && preflightPending->contracts.participants == OutputParticipantComposition::VIDEO_GUI)
  {
    const auto& authority = GetVideoOutputPreparationAuthority();
    const auto scope = authority.CandidateScope();
    const auto frame = authority.PreparedCandidateFrameAuthorization();
    const auto& command = observer.CurrentCommand();
    const auto policy = candidate.OutputPolicy();
    const auto environment = candidate.OutputEnvironment();
    const auto* videoGraph = candidate.VideoGraph();
    const auto exactCorrelation = observer.Coordinator().Correlate(preflightPending->transitionGeneration);
    const bool factsPresent = scope && frame && frame->IsValid() && command &&
                              command->candidatePreparationScope && command->preparation &&
                              policy && environment && videoGraph && exactCorrelation;
    // R1/C4-R3: the presence/ownership checks above do not prove that S/I/T/G
    // describes ONE composed picture. The flight at 15:46:36.740 had scope
    // 12:6:17, authorized frame 12:5:17, and composed output 12:7:17; all
    // independent witnesses were present, so the predecessor was quiesced,
    // but PrepareOutputActivation rejected the combined sealed tuple.
    // Use the SAME tuple validator as the activation path BEFORE quiescence.
    const auto domain = scope ? ExpectedVideoGuiDomainContract(
                                    scope->desiredOutputState.encoding,
                                    scope->desiredOutputState.mode,
                                    scope->gamescopeWsiHdr10.has_value())
                              : std::nullopt;
    const bool pqDomain = domain && domain->surfaceEncoding == OutputSurfaceEncoding::PQ;
    const auto* const pqPresentation = candidate.PqPresentationGraph();
    const auto* const pqOutput = pqPresentation ? pqPresentation->ReadyOutput() : nullptr;
    const auto* const sdrOutput =
        candidate.OutputGraph() && candidate.OutputGraph()->Publication().Current()
            ? &*candidate.OutputGraph()->Publication().Current()
            : nullptr;
    const auto outputSource =
        pqDomain ? (pqOutput ? pqOutput->videoSourceIdentity : std::nullopt)
                 : (sdrOutput ? sdrOutput->videoSourceIdentity : std::nullopt);
    const bool sealedTupleValid =
        factsPresent && domain && outputSource &&
        VulkanVideoOutputCandidatePreparation{*scope, *command->preparation, *exactCorrelation,
                                              *frame, *outputSource}.IsValid();
    const bool outputComplete =
        pqDomain ? candidate.HasCompletedVideoPqOutputForPresentation()
                 : candidate.HasCompletedVideoSdrOutputForPresentation();
    const bool outputIdentityExact =
        factsPresent &&
        (pqDomain
             ? pqOutput && pqOutput->IsValid() &&
                   pqOutput->candidate == candidate.OwnerInstanceIdentity() &&
                   pqOutput->runtimeGeneration == candidate.Generation() &&
                   pqOutput->executionContext == videoGraph->ExecutionContext() &&
                   pqOutput->outputTransformGeneration == candidate.OutputTransformGeneration()
             : sdrOutput && sdrOutput->IsValid() &&
                   sdrOutput->executionContext == videoGraph->ExecutionContext() &&
                   sdrOutput->realizationGeneration ==
                       candidate.OutputRealizationGenerationForExecution() &&
                   sdrOutput->outputTransformGeneration == candidate.OutputTransformGeneration());
    const auto imageDescription = candidate.CandidateImageDescription();
    const bool descriptionExact =
        domain && scope &&
        (domain->imageDescriptionResourceRequired
             ? imageDescription &&
                   imageDescription->GetSnapshot().preparedResourceGeneration ==
                       scope->imageDescriptionResourceGeneration
             : !imageDescription && scope->imageDescriptionResourceGeneration == 0);
    const bool completedCandidateTuple = sealedTupleValid && outputComplete &&
                                         outputIdentityExact && descriptionExact &&
                                         (!preparation.videoOutputPreparation ||
                                          *preparation.videoOutputPreparation ==
                                              VulkanVideoOutputCandidatePreparation{
                                                  *scope, *command->preparation, *exactCorrelation,
                                                  *frame, *outputSource});
    const bool exactWitness = completedCandidateTuple && factsPresent &&
                                *exactCorrelation == *correlation &&
        preflightPending->state == PendingOutputState::READY &&
        preflightPending->contracts.videoRenderTargetRequired &&
        preflightPending->authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
        HasSameVideoPictureIdentity(preflightPending->authorization.identity, frame->frameIdentity) &&
        preflightPending->authorization.targetUse &&
        preflightPending->authorization.targetUse->targetGeneration == scope->presentationGeneration &&
        preflightPending->authorization.targetUse->targetIdentity == scope->presentationIdentity &&
        command->candidatePreparationScope == scope &&
        command->authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
        HasSameVideoPictureIdentity(command->authorization.identity, frame->frameIdentity) &&
        command->authorization.targetUse &&
        command->authorization.targetUse->targetGeneration == scope->presentationGeneration &&
        command->authorization.targetUse->targetIdentity == scope->presentationIdentity &&
        scope->runtimeCandidateOwner == candidate.OwnerInstanceIdentity() &&
        scope->runtimeGeneration == candidate.Generation() &&
        scope->presentationGeneration.value == candidate.OutputPresentationTargetGeneration() &&
        scope->presentationIdentity == candidate.OutputPresentationTargetIdentity() &&
        scope->outputPolicy == OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                               policy->generation} &&
        scope->outputEnvironment == environment->Identity() &&
        scope->executionContextGeneration == videoGraph->ExecutionContext().contextGeneration &&
        authority.CandidateCorrelation(*scope) == *correlation;
    if (!exactWitness)
    {
      // This is ordinary in-flight producer/owner progress, not a terminal activation error.
      // The controller remains in ACTIVE and retries on the preparation/coordinator revision.
      static std::string lastWaitingWitness;
      const std::string key = std::to_string(candidate.OwnerInstanceIdentity().value) + ":" +
                              std::to_string(candidate.Generation()) + ":" +
                              std::to_string(authority.QualificationGeneration()) + ":" +
                              std::to_string(scope ? scope->sourceIdentity.sequence : 0) + ":" +
                              std::to_string(frame ? frame->frameIdentity.sequence : 0) + ":" +
                              std::to_string(factsPresent) + ":" +
                              std::to_string(outputSource ? outputSource->sequence : 0) + ":" +
                              std::to_string(sealedTupleValid) + ":" +
                              std::to_string(exactWitness);
      if (key != lastWaitingWitness)
      {
        lastWaitingWitness = key;
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGINFO,
            "R1-ACTIVATION-PREFLIGHT stage=VIDEO_WITNESS result=WAITING factsPresent={} "
            "scopeSource={}:{}:{} frameSource={}:{}:{} commandScope={} commandPreparation={} "
            "composedSource={}:{}:{} sealedTupleValid={} outputComplete={} "
            "outputIdentityExact={} descriptionExact={} "
            "pendingState={} qualification={} predecessorRetained=true",
            factsPresent, scope ? scope->sourceIdentity.epoch : 0,
            scope ? scope->sourceIdentity.sequence : 0,
            scope ? scope->sourceIdentity.timelineGeneration : 0,
            frame ? frame->frameIdentity.epoch : 0,
            frame ? frame->frameIdentity.sequence : 0,
            frame ? frame->frameIdentity.timelineGeneration : 0,
            command && command->candidatePreparationScope.has_value(),
            command && command->preparation.has_value(),
            outputSource ? outputSource->epoch : 0,
            outputSource ? outputSource->sequence : 0,
            outputSource ? outputSource->timelineGeneration : 0,
            sealedTupleValid, outputComplete, outputIdentityExact, descriptionExact,
            static_cast<int>(preflightPending->state), authority.QualificationGeneration());
      }
      return false;
    }
  }

  if (preparation.physicalActivationPlan.IsValid())
  {
    const auto& planCoordinator = GetVideoOutputTransitionService().Observer().Coordinator();
    const bool planCurrent =
        planCoordinator.IsPhysicalActivationPlanCurrent(preparation.physicalActivationPlan);
    if (!planCurrent)
    {
      static std::string lastStaleReason;
      const std::string reason =
          planCoordinator.PhysicalActivationPlanStaleReason(preparation.physicalActivationPlan);
      if (reason != lastStaleReason)
      {
        lastStaleReason = reason;
        KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                  "R1-ACTIVATION-PLAN-STALE-PROBE reason={} candidateOwner={} candidateRuntime={} "
                  "predecessorOwner={} correlation={}:{} planGeneration={} destructive={}",
                  reason, candidate.OwnerInstanceIdentity().value, candidate.Generation(),
                  predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
                  correlation->coordinatorLifetimeIdentity.value,
                  correlation->transitionGeneration,
                  preparation.physicalActivationPlan.generation,
                  preparation.physicalActivationPlan.destructiveActivationRequired);
      }
    }
    return planCurrent;
  }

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
  if (!prepared)
  {
    static std::string lastPrepareRejection;
    const std::string key = std::to_string(static_cast<int>(result.code)) + ":" +
                            std::to_string(static_cast<int>(result.physicalActivationPlanRejection));
    if (key != lastPrepareRejection)
    {
      lastPrepareRejection = key;
      KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                "R1-ACTIVATION-PLAN-PREPARE-PROBE result=REJECTED coordinatorCode={} rejection={} "
                "candidateOwner={} predecessorOwner={} pendingState={} activePresent={} "
                "preparedActivation={} planValid={}",
                static_cast<int>(result.code),
                static_cast<int>(result.physicalActivationPlanRejection),
                candidate.OwnerInstanceIdentity().value,
                predecessor ? predecessor->OwnerInstanceIdentity().value : 0,
                pending ? static_cast<int>(pending->state) : -1,
                coordinator.GetActive().has_value(), coordinator.HasPreparedActivation(),
                preparation.physicalActivationPlan.IsValid());
    }
  }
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
  const auto& prepAuthority = GetVideoOutputPreparationAuthority();
  const auto candidateScope = prepAuthority.CandidateScope();
  const auto candidateFrame = prepAuthority.PreparedCandidateFrameAuthorization();
  const auto candidateQualification = prepAuthority.QualificationGeneration();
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
          activationDeferral ? activationDeferral->transitionGeneration : 0,
          // In-flight VIDEO_GUI facts may advance without a coordinator generation change.
          // This retry key never grants authority; it only wakes a parked reversible preflight.
          candidateQualification,
          candidateScope ? candidateScope->sourceIdentity.sequence : 0,
          candidateFrame ? candidateFrame->frameIdentity.sequence : 0,
          transitionService.Observer().CurrentCommand() &&
                  transitionService.Observer().CurrentCommand()->candidatePreparationScope &&
                  transitionService.Observer().CurrentCommand()->preparation
              ? 1U : 0U};
}

bool CWinSystemWaylandVulkan::HasPendingOutputTransition() const noexcept
{
  const auto& transitionService = GetVideoOutputTransitionService();
  std::scoped_lock serviceLock(transitionService.Mutex());
  const auto& coordinator = transitionService.Observer().Coordinator();
  return coordinator.GetPending().has_value() || coordinator.HasPreparedActivation();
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
  const auto request = candidate.RuntimeOutputRequestProvenance();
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
    const bool requestMatches = request && request->IsValid() && *request == scope.request &&
                                request->participants == RuntimeOutputParticipants::GUI_ONLY;
    candidatePreparationValid = (hdr || sdr) && scope.IsValid() && hostTicket.presentation &&
        requestMatches && policy &&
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
  else if (request && request->IsValid() &&
           request->participants == RuntimeOutputParticipants::VIDEO_GUI)
  {
    // Only an explicitly VIDEO_GUI candidate requires source-bound promotion. Output encoding
    // does not identify its participants; an SDR/PQ GUI_ONLY successor is handled above with
    // its exact RuntimeOutputCandidateScope.
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    const bool gamescopeWsiHdr10 =
        scope && scope->gamescopeWsiHdr10.has_value();
    const auto domain = scope ? ExpectedVideoGuiDomainContract(scope->desiredOutputState.encoding,
                                                               scope->desiredOutputState.mode,
                                                               gamescopeWsiHdr10)
                              : std::nullopt;
    const auto expectedRequestDomain =
        domain && domain->surfaceEncoding != OutputSurfaceEncoding::SDR
            ? RuntimeOutputDomain::HDR
            : RuntimeOutputDomain::SDR;
    candidatePreparationValid = policy && scope && hostTicket.presentation &&
        request->domain == expectedRequestDomain &&
        domain && domain->surfaceEncoding == policy->encoding &&
        domain->primaries == policy->outputPrimaries &&
        reservation.IsValid() &&
        candidate.OutputTransitionProvenance() == reservation.correlation &&
        scope->runtimeCandidateOwner == candidate.OwnerInstanceIdentity() &&
        scope->runtimeGeneration == candidate.Generation() &&
        scope->outputPolicy == OutputPolicyGenerationIdentity{policy->authorityIdentity,
                                                              policy->generation} &&
        (domain->imageDescriptionResourceRequired
             ? scope->imageDescriptionResourceGeneration != 0
             : scope->imageDescriptionResourceGeneration == 0) &&
        (domain->imageDescriptionResourceRequired
             ? candidate.CandidateImageDescription() && candidate.PqOutputContract()
             : !candidate.CandidateImageDescription() &&
                   (static_cast<bool>(candidate.PqOutputContract()) == gamescopeWsiHdr10)) &&
        GetVideoOutputPreparationAuthority().CandidateCorrelation(*scope) ==
            reservation.correlation &&
        scope->presentationGeneration.value == candidate.OutputPresentationTargetGeneration() &&
        scope->presentationIdentity == candidate.OutputPresentationTargetIdentity() &&
        scope->presentationGeneration == hostTicket.presentation->generation &&
        scope->presentationIdentity == hostTicket.presentation->identity;
  }
  else
  {
    // A deferred output publication must be classified by an exact GUI_ONLY candidate scope or
    // immutable VIDEO_GUI request. Do not infer VIDEO_GUI merely from PQ/SDR surface encoding.
    candidatePreparationValid = false;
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
      const auto domain = ExpectedVideoGuiDomainContract(
          videoOutputActivationAuthority->intent.desiredOutputState.encoding,
          videoOutputActivationAuthority->intent.desiredOutputState.mode,
          scope.gamescopeWsiHdr10.has_value());
      const auto expectedApplicationDomain =
          domain && domain->surfaceEncoding == OutputSurfaceEncoding::PQ
              ? RuntimeOutputDomain::HDR
              : RuntimeOutputDomain::SDR;
      if (!domain || processing->applicationRequest.domain != expectedApplicationDomain ||
          processing->applicationRequest.participants != RuntimeOutputParticipants::VIDEO_GUI)
        return reject("VIDEO_APPLICATION_REQUEST_DOMAIN_MISMATCH");
    }
    if (!videoGraph)
      return reject("VIDEO_GRAPH_MISSING");
    // This source is the witness that qualified the candidate output contract. The frame actually
    // issued was independently sealed in RenderManager's exact permit/native-attempt record.
    // Neither that frame nor CURRENT is re-resolved when asynchronous PRESENTED feedback arrives.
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
  const bool hdr = targetIdentity.output.surfaceEncoding == OutputSurfaceEncoding::PQ;
  const bool sdr = targetIdentity.output.surfaceEncoding == OutputSurfaceEncoding::SDR;
  // Only an exact VIDEO_GUI candidate scope can authorize resource-free Gamescope HDR10.
  const bool nativeGamescopeHdr10 =
      videoGuiActivation && videoScope && videoScope->gamescopeWsiHdr10.has_value();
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
      (hdr ? ((nativeGamescopeHdr10 ? !candidate.CandidateImageDescription()
                                     : static_cast<bool>(candidate.CandidateImageDescription())) &&
              candidate.PqOutputContract())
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

  if (hdr && !nativeGamescopeHdr10)
  {
    const auto descriptionOwner = candidate.CandidateImageDescription();
    if (!descriptionOwner)
      return reject("PQ_IMAGE_DESCRIPTION_NOT_EXACT");
    const auto description = descriptionOwner->GetSnapshot();
    if (description.state != WaylandCandidateImageDescriptionState::READY ||
        !description.parameters || description.preparedResourceGeneration == 0 ||
        description.identity.runtimeCandidate != candidate.OwnerInstanceIdentity() ||
        description.identity.runtimeGeneration != candidate.Generation() ||
        description.identity.surface != targetIdentity.surface ||
        description.identity.drawable != targetIdentity.drawable ||
        description.preparedResourceGeneration != imageDescriptionResourceGeneration)
      return reject("PQ_IMAGE_DESCRIPTION_NOT_EXACT");
  }
  else if (hdr && nativeGamescopeHdr10)
  {
    if (candidate.CandidateImageDescription() || imageDescriptionResourceGeneration != 0 ||
        !videoScope->IsValid() || !candidate.PqOutputContract())
      return reject("GAMESCOPE_WSI_HDR10_DESCRIPTION_OR_WITNESS_INVALID");
  }
  else if (imageDescriptionResourceGeneration != 0)
    return reject("SDR_IMAGE_DESCRIPTION_MUST_BE_NOT_REQUIRED");

  if (videoGuiActivation)
  {
    const auto& exactPreparation = videoPreparation->preparation;
    const auto& intent = videoOutputActivationAuthority->intent;
    const auto domain = ExpectedVideoGuiDomainContract(intent.desiredOutputState.encoding,
                                                       intent.desiredOutputState.mode,
                                                       videoScope->gamescopeWsiHdr10.has_value());
    const auto outputEnvironment = candidate.OutputEnvironment();
    const bool semanticMetadataMatches = intent.outputImageDescription &&
        exactPreparation.metadata.encoding == intent.outputImageDescription->encoding &&
        exactPreparation.metadata.primaries == intent.outputImageDescription->primaries &&
        exactPreparation.metadata.transfer == intent.outputImageDescription->transfer &&
        exactPreparation.metadata.range == intent.outputImageDescription->range;
    const bool exactMetadataMatches = nativeGamescopeHdr10
        ? (IsGamescopeWsiHdr10MetadataWithoutDescription(*videoScope, exactPreparation.metadata) &&
           (!intent.outputImageDescription || semanticMetadataMatches))
        : semanticMetadataMatches;
    if (!domain || videoPreparation->correlation != reservation.correlation ||
        !HasSameVideoPictureIdentity(videoPreparation->scope.sourceIdentity,
                                     intent.sourceIdentity) ||
        videoPreparation->scope.intentGeneration != intent.intentGeneration ||
        exactPreparation.metadata.preparedResourceGeneration !=
            imageDescriptionResourceGeneration ||
        !exactMetadataMatches ||
        exactPreparation.gui.encoding != domain->guiEncoding ||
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

bool CWinSystemWaylandVulkan::CommitPresentedGuiOnlySdrReplacement(
    VulkanRuntimeBundle& candidate,
    VulkanRuntimeBundle& predecessor,
    const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket,
    const KODI::VIDEO::PresentationTargetInstance& predecessorTarget,
    const VulkanRuntimeRealizationKey& realization,
    const VulkanWaylandPresentationTargetIdentity& predecessorNative,
    const VulkanWaylandPresentationTargetIdentity& successorNative,
    const VulkanCompositionTargetIdentity& compositionTarget) noexcept
{
  using namespace KODI::VIDEO;
  const auto reject = [](const char* reason) {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "PHYSICAL_PROMOTION phase=GUI_SDR_REPLACEMENT result=REJECTED reason={}", reason);
    return false;
  };
  if (!CheckRuntimeOwnerThread() || !m_runtimeController || !hostTicket.IsValid() ||
      hostTicket.candidate != &candidate || !hostTicket.presentation ||
      !hostTicket.presentation->IsValid() ||
      hostTicket.presentation->reaffirmsActive ||
      hostTicket.presentation->expectedActive != predecessorTarget.generation ||
      !IsPresentationActivationCurrent(*hostTicket.presentation))
    return reject("ACTIVATION_TICKET_STALE");

  const auto targets = GetPresentationTargetAuthority().Snapshot();
  if (!targets.active || targets.active->identity != predecessorTarget.identity ||
      targets.active->generation != predecessorTarget.generation ||
      targets.active->lifecycle != predecessorTarget.lifecycle ||
      targets.active->useAdmission != predecessorTarget.useAdmission ||
      predecessorTarget.lifecycle != PresentationTargetLifecycle::ACTIVE ||
      predecessorTarget.useAdmission != PresentationTargetUseAdmission::CLOSED ||
      !targets.preparing || targets.retiring ||
      targets.preparing->generation != hostTicket.presentation->generation ||
      targets.preparing->identity != hostTicket.presentation->identity ||
      targets.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      targets.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      predecessorTarget.identity.surface != targets.preparing->identity.surface ||
      predecessorTarget.identity.drawable != targets.preparing->identity.drawable ||
      predecessorTarget.generation == targets.preparing->generation)
    return reject("ACTIVE_PREPARING_PTA_ROLES_UNMATCHED");

  const auto* const prior = predecessor.WaylandTarget();
  const auto* const next = candidate.WaylandTarget();
  const auto* const composition = candidate.CompositionGraph();
  const auto preparedComposition = composition ? composition->ObserveTargetPreparation()
                                               : std::nullopt;
  const auto& candidatePolicy = candidate.OutputPolicy();
  const auto& predecessorPolicy = predecessor.OutputPolicy();
  // No video transport or HDR contract can enter this uncorrelated replacement route.
  const auto request = candidate.RuntimeOutputRequestProvenance();
  if (!candidate.IsActive() || m_runtimeController->CurrentExecutionRuntime() != &candidate ||
      m_runtimeController->FindCommittedRuntimeForPresentationTarget(
          predecessorTarget.generation, predecessorTarget.identity) != &predecessor ||
      !request || !request->IsValid() ||
      request->domain != KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      request->participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
      candidate.VideoGraph() || candidate.IsVideoFrameExpected() || candidate.PqOutputContract() ||
      candidate.OutputTransitionProvenance() || !candidatePolicy || !predecessorPolicy ||
      candidatePolicy->encoding != OutputSurfaceEncoding::SDR ||
      predecessorPolicy->encoding != OutputSurfaceEncoding::SDR ||
      targets.preparing->identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      predecessorTarget.identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      targets.preparing->identity.output.targetEncoding != OutputEncoding::SDR_BT709 ||
      predecessorTarget.identity.output.targetEncoding != OutputEncoding::SDR_BT709 ||
      !candidate.RealizationKey() || *candidate.RealizationKey() != realization ||
      candidate.OutputPresentationTargetIdentity() != targets.preparing->identity ||
      candidate.OutputPresentationTargetGeneration() != targets.preparing->generation.value ||
      predecessor.OutputPresentationTargetIdentity() != predecessorTarget.identity ||
      predecessor.OutputPresentationTargetGeneration() != predecessorTarget.generation.value ||
      !prior || !next || !prior->Target().IsReady() || !next->Target().IsReady() ||
      prior->Target().Identity() != predecessorNative ||
      next->Target().Identity() != successorNative ||
      !prior->SurfaceDomain() || prior->SurfaceDomain() != next->SurfaceDomain() ||
      !prior->SurfaceDomain()->IsValid() ||
      prior->SurfaceDomain()->SurfaceIdentity() != predecessorTarget.identity.surface ||
      predecessorNative.surface != successorNative.surface ||
      predecessorNative.drawable != successorNative.drawable ||
      predecessorNative.presentationGeneration != predecessorTarget.generation.value ||
      successorNative.presentationGeneration != targets.preparing->generation.value ||
      predecessorNative.swapchainGeneration == successorNative.swapchainGeneration ||
      !preparedComposition || !preparedComposition->IsValid() ||
      preparedComposition->target != compositionTarget ||
      preparedComposition->executionContext != successorNative.executionContext)
    return reject("EXACT_SDR_RUNTIME_AND_NATIVE_PREDECESSOR_PROOF_MISSING");

  // Only this exact candidate's compositor PRESENTED feedback reaches the callback. Until now
  // the old SDR target has remained physical ACTIVE and its backing runtime is retained.
  if (GetPresentationTargetAuthority().CommitActivation(*hostTicket.presentation) !=
      PresentationTargetCoordinatorResult::ACCEPTED)
    return reject("PTA_PRESENTED_COMMIT_REJECTED");

  const PresentationTargetUseCorrelation predecessorUse{predecessorTarget.generation,
                                                         predecessorTarget.identity};
  const auto facts = PublishActiveOutputPreparationFacts(candidate, &predecessorUse);
  m_claimedFirstPresentationAuthority.reset();
  if (facts != OutputPreparationFactsStatus::READY)
  {
    CLog::Log(LOGFATAL,
              "PHYSICAL_PROMOTION GUI SDR successor PRESENTED but active output facts "
              "were not published status={}; requesting shutdown",
              static_cast<int>(facts));
    m_runtimeController->RequestShutdown();
  }
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "PHYSICAL_PROMOTION phase=GUI_SDR_REPLACEMENT result=COMPLETE "
      "predecessorOwner={} predecessorPta={} candidateOwner={} candidatePta={} "
      "outputFacts={}",
      predecessor.OwnerInstanceIdentity().value, predecessorTarget.generation.value,
      candidate.OwnerInstanceIdentity().value, hostTicket.presentation->generation.value,
      facts == OutputPreparationFactsStatus::READY ? "READY" : "UNAVAILABLE_FAIL_CLOSED");
  if (facts == OutputPreparationFactsStatus::READY)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_OUTPUT_PREPARATION_READY);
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
  if (facts == OutputPreparationFactsStatus::READY)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_OUTPUT_PREPARATION_READY);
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
  // A GUI-only SDR successor has no video-output coordinator reservation. The usual
  // correlated abandonment path cannot consume it, including during Alt+F4 shutdown.
  // Abandon only the exact never-presented PREPARING target after feedback has been
  // cancelled or resolved; the already presented SDR predecessor remains ACTIVE.
  if (CheckRuntimeOwnerThread() && m_runtimeController && !reservation.IsValid() &&
      !runtimeOutputScope && hostTicket.IsValid() && hostTicket.presentation &&
      hostTicket.candidate == &candidate)
  {
    const auto pending = m_runtimeController->PendingFirstPresentationAuthority();
    const auto targets = GetPresentationTargetAuthority().Snapshot();
    if (pending &&
        pending->provenance == VulkanRuntimeGenerationController::FirstPresentationProvenance::
                                   GUI_ONLY_SDR_REPLACEMENT &&
        pending->hostTicket == hostTicket && pending->predecessorTarget &&
        m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*pending) &&
        targets.active && targets.preparing && !targets.retiring &&
        targets.active->generation == pending->predecessorTarget->generation &&
        targets.active->identity == pending->predecessorTarget->identity &&
        targets.preparing->generation == pending->candidateTarget.generation &&
        targets.preparing->identity == pending->candidateTarget.identity &&
        GetPresentationTargetAuthority().AbandonActivation(*hostTicket.presentation) ==
            PresentationTargetCoordinatorResult::ACCEPTED)
    {
      if (m_claimedFirstPresentationAuthority &&
          m_claimedFirstPresentationAuthority->feedbackProvenanceIdentity ==
              pending->feedbackProvenanceIdentity)
      {
        const VulkanFirstCandidateSdrBinding binding{
            pending->hostTicket.value, pending->feedbackProvenanceIdentity,
            pending->candidateRuntime, pending->candidateTarget};
        static_cast<void>(candidate.CancelFirstCandidateGuiOnlySdr(binding));
      }
      m_claimedFirstPresentationAuthority.reset();
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "PHYSICAL_ACTIVATION_ABANDON phase=GUI_SDR_REPLACEMENT result=COMPLETE "
          "predecessorPta={} abandonedPta={} predecessorPreserved=true",
          pending->predecessorTarget->generation.value,
          pending->candidateTarget.generation.value);
      return OutputActivationCommitGateResult::COMMITTED;
    }
    return OutputActivationCommitGateResult::STALE;
  }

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
  {
    if (m_claimedFirstPresentationAuthority &&
        m_claimedFirstPresentationAuthority->candidateRuntime ==
            KODI::VIDEO::PhysicalActivationRuntimeIdentity{
                candidate.OwnerInstanceIdentity(), candidate.Generation()} &&
        m_claimedFirstPresentationAuthority->candidateTarget.generation == ptaTicket.generation &&
        m_claimedFirstPresentationAuthority->candidateTarget.identity == ptaTicket.identity)
    {
      const auto& authority = *m_claimedFirstPresentationAuthority;
      const KODI::RENDERING::VULKAN::VulkanFirstCandidateSdrBinding binding{
          authority.hostTicket.value, authority.feedbackProvenanceIdentity,
          authority.candidateRuntime, authority.candidateTarget};
      static_cast<void>(candidate.CancelFirstCandidateGuiOnlySdr(binding));
    }
    m_claimedFirstPresentationAuthority.reset();
  }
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
  const auto request = candidate.RuntimeOutputRequestProvenance();

  // A GUI_ONLY SDR successor does not have an output-coordinator transition reservation, so
  // it never enters PrepareOutputActivation(), which closes the predecessor's PTA use lane for
  // VIDEO_GUI transitions. The predecessor is still physically ACTIVE after this execution
  // commit; close only its *new-use admission*, with exact current ticket, runtime, SDR output
  // and shared surface-domain proof. Do not CommitActivation here: only exact PRESENTED
  // feedback may promote PREPARING and retire the physically presented predecessor.
  const auto* const predecessorWayland = predecessor ? predecessor->WaylandTarget() : nullptr;
  const auto* const successorWayland = candidate.WaylandTarget();
  const auto predecessorDomain = predecessorWayland ? predecessorWayland->SurfaceDomain() : nullptr;
  const auto successorDomain = successorWayland ? successorWayland->SurfaceDomain() : nullptr;
  const bool exactGuiSdrPredecessorUseClosure =
      ownerThread && predecessor && predecessor != &candidate && predecessor->IsLocallyQuiescent() &&
      m_runtimeController && m_runtimeController->CurrentExecutionRuntime() == &candidate &&
      !reservation.IsValid() && request && request->IsValid() &&
      request->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
      request->participants == KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
      !candidate.OutputTransitionProvenance() && !candidate.VideoGraph() &&
      !candidate.IsVideoFrameExpected() && !candidate.PqOutputContract() &&
      candidate.OutputPolicy() &&
      candidate.OutputPolicy()->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      predecessor->OutputPolicy() &&
      predecessor->OutputPolicy()->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      hostTicket.candidate == &candidate && hostTicket.presentation &&
      GetPresentationTargetAuthority().IsActivationTicketCurrent(*hostTicket.presentation) &&
      !hostTicket.presentation->reaffirmsActive && presentation.active &&
      presentation.preparing && !presentation.retiring &&
      presentation.active->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
      presentation.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
      presentation.preparing->useAdmission == KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
      hostTicket.presentation->expectedActive == presentation.active->generation &&
      hostTicket.presentation->generation == presentation.preparing->generation &&
      hostTicket.presentation->identity == presentation.preparing->identity &&
      candidate.OutputPresentationTargetGeneration() == presentation.preparing->generation.value &&
      candidate.OutputPresentationTargetIdentity() == presentation.preparing->identity &&
      predecessor->OutputPresentationTargetGeneration() == presentation.active->generation.value &&
      predecessor->OutputPresentationTargetIdentity() == presentation.active->identity &&
      presentation.active->identity.output.surfaceEncoding ==
          KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      presentation.preparing->identity.output.surfaceEncoding ==
          KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      presentation.active->identity.output.targetEncoding ==
          KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      presentation.preparing->identity.output.targetEncoding ==
          KODI::VIDEO::OutputEncoding::SDR_BT709 &&
      presentation.active->identity.surface == presentation.preparing->identity.surface &&
      presentation.active->identity.drawable == presentation.preparing->identity.drawable &&
      presentation.active->generation != presentation.preparing->generation &&
      predecessorWayland && successorWayland && predecessorWayland->Target().IsReady() &&
      successorWayland->Target().IsReady() &&
      predecessorWayland->Target().Identity().presentationGeneration ==
          presentation.active->generation.value &&
      predecessorWayland->Target().Identity().surface == presentation.active->identity.surface &&
      predecessorWayland->Target().Identity().drawable == presentation.active->identity.drawable &&
      successorWayland->Target().Identity().presentationGeneration ==
          presentation.preparing->generation.value &&
      successorWayland->Target().Identity().surface == presentation.preparing->identity.surface &&
      successorWayland->Target().Identity().drawable == presentation.preparing->identity.drawable &&
      predecessorDomain && successorDomain &&
      predecessorDomain == successorDomain && predecessorDomain->IsValid() &&
      predecessorDomain->SurfaceIdentity() == presentation.active->identity.surface &&
      predecessorDomain->ExecutionContext() == successorDomain->ExecutionContext();
  if (exactGuiSdrPredecessorUseClosure)
  {
    // The exact successor PTA ticket is still held here. Generic CloseActiveUseAdmission()
    // rejects all outstanding tickets with SLOT_OCCUPIED, so use the ticket-bound SDR-only
    // operation rather than cancelling the ticket or bypassing physical PRESENTED proof.
    const auto result = GetPresentationTargetAuthority().CloseActiveUseAdmissionForGuiSdrSuccessor(
        *hostTicket.presentation, presentation.active->identity);
    KODI_VULKAN_DIAGNOSTIC_LOG(
        result == KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED ? LOGINFO
                                                                             : LOGWARNING,
        "VULKAN-GUI-SDR-REPLACEMENT-PREDECESSOR-USE result={} predecessorOwner={} "
        "predecessorPta={} successorOwner={} successorPta={} physicalPromotion=DEFERRED",
        static_cast<int>(result), predecessor->OwnerInstanceIdentity().value,
        presentation.active->generation.value, candidate.OwnerInstanceIdentity().value,
        presentation.preparing->generation.value);
  }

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
  if (request && request->IsValid() &&
      request->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI)
  {
    const auto scope = GetVideoOutputPreparationAuthority().CandidateScope();
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    const auto domain = scope ? ExpectedVideoGuiDomainContract(scope->desiredOutputState.encoding,
                                                               scope->desiredOutputState.mode)
                              : std::nullopt;
    const auto expectedRequestDomain =
        domain && domain->imageDescriptionResourceRequired
            ? KODI::WINDOWING::RuntimeOutputDomain::HDR
            : KODI::WINDOWING::RuntimeOutputDomain::SDR;
    if (!candidatePolicy || !reservation.IsValid() || !scope || !domain ||
        request->domain != expectedRequestDomain ||
        domain->surfaceEncoding != candidatePolicy->encoding ||
        domain->primaries != candidatePolicy->outputPrimaries ||
        scope->runtimeCandidateOwner != candidate.OwnerInstanceIdentity() ||
        scope->runtimeGeneration != candidate.Generation() ||
        (domain->imageDescriptionResourceRequired
             ? scope->imageDescriptionResourceGeneration == 0
             : scope->imageDescriptionResourceGeneration != 0) ||
        GetVideoOutputPreparationAuthority().CandidateCorrelation(*scope) !=
            reservation.correlation ||
        candidate.OutputTransitionProvenance() != reservation.correlation ||
        !presentation.active || presentation.active->generation != scope->presentationGeneration ||
        presentation.active->identity != scope->presentationIdentity)
    {
      CLog::Log(LOGFATAL,
                "WAYLAND-VULKAN committed VIDEO_GUI target lacks exact candidate S/I/T/G "
                "promotion authority; requesting fail-closed shutdown");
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
                "WAYLAND-VULKAN failed to promote exact VIDEO_GUI candidate preparation after "
                "PTA activation; requesting fail-closed shutdown");
      if (m_runtimeController)
        m_runtimeController->RequestShutdown();
      return;
    }
  }
  else if (request &&
           request->participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY)
  {
    CLog::Log(LOGFATAL,
              "WAYLAND-VULKAN committed output candidate has an unknown participant type; "
              "requesting fail-closed shutdown");
    if (m_runtimeController)
      m_runtimeController->RequestShutdown();
    return;
  }
  else if (!request &&
           (candidate.VideoGraph() || candidate.OutputTransitionProvenance() ||
            reservation.IsValid()))
  {
    // A request-less initial GUI runtime is the only common-path case without participant
    // provenance. A video graph or transition identity makes this a candidate handoff; missing
    // participant identity must not silently downgrade it to GUI_ONLY.
    CLog::Log(LOGFATAL,
              "WAYLAND-VULKAN committed transition candidate lacks participant provenance; "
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
    {
      if (runtime.HasOutputOwnerBindingsPublished())
        return false;
      const KODI::VIDEO::GuiCompositeResourceIdentity guiResource{
          runtime.Generation(), runtime.OwnerInstanceIdentity()};
      const bool guiResourceTerminal = m_guiCompositeResourceTerminalForTesting
                                           ? m_guiCompositeResourceTerminalForTesting(guiResource)
                                           : IsGuiCompositeResourceTerminal(guiResource);
      return guiResourceTerminal;
    }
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
  // A HELD_FOR_CORRELATION successor can register exact owner resources before it is
  // ever armed.  After coordinator invalidation its runtime has neither a transition
  // provenance nor an active-owner identity, but each binding retains its immutable
  // creation correlation.  Only the controller-authorized, quiescent, never-presented
  // candidate may retire through that creation provenance.  Active and transferred
  // owners must continue using their ordinary retirement paths.
  const bool unarmedCreationRetirement =
      !correlation && !runtime.ActiveOutputOwnerIdentity().IsValid() &&
      runtime.UnpresentedCandidateRetirementAuthorized() &&
      !runtime.PresentationCommitEntered() &&
      runtime.State() == VulkanRuntimeState::QUIESCENT &&
      !RuntimeRequiredByPresentationAuthority(runtime);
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
      if (correlation)
        return GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
            *correlation, binding.kind, *binding.requirement.token,
            KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
      // An unarmed candidate has no current owner to complete against. The transition
      // service can terminalize its exact RETIRING binding by creation correlation even
      // after invalidation removed the coordinator's pending record.
      if (unarmedCreationRetirement && !binding.currentOwner.IsValid() &&
          binding.correlation &&
          binding.ownerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
          binding.creationOwnerInstanceIdentity == runtime.OwnerInstanceIdentity())
        return GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
            *binding.correlation, binding.kind, *binding.requirement.token,
            KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
      return GetVideoOutputTransitionService().CompleteOwnerResourceRetirement(
          binding.currentOwner, binding.kind, *binding.requirement.token,
          KODI::VIDEO::OutputResourceCompletion::TERMINAL_SUCCESS);
    };
    const auto ownedByRuntime = [&](const auto& binding)
    {
      if (correlation)
        return binding.correlation == correlation;
      if (binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity())
        return false;
      if (binding.currentOwner.IsValid())
        return true;
      return unarmedCreationRetirement && binding.correlation &&
             binding.creationOwnerInstanceIdentity == runtime.OwnerInstanceIdentity();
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
      if (!runtime.IsLocallyQuiescent() && !runtime.IsFinalShutdownTerminal())
        return Progress::PENDING;

      // VIDEO_ONLY may have no transition-service output bindings, while ColorManager still
      // owns its independently registered GUI participant. Join that exact participant by the
      // runtime-owned resource identity; absence of a transition binding is not evidence that
      // this external obligation is terminal.
      const KODI::VIDEO::GuiCompositeResourceIdentity guiResource{
          runtime.Generation(), runtime.OwnerInstanceIdentity()};
      if (const auto participant = GetGuiCompositeParticipantSnapshot())
      {
        const auto emitGuiProgress = [&](
            const KODI::VIDEO::GuiCompositeRetirementRecord* record, bool graphAvailable,
            bool targetOwnershipOutstanding, bool completionAttempted, uint16_t completionResult,
            KODI::UTILS::FlightGuiRetirementRejectReason rejectReason)
        {
          if (!m_finalShutdownRequested)
            return;
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
              completionAttempted && rejectReason ==
                                         KODI::UTILS::FlightGuiRetirementRejectReason::NONE
                  ? KODI::UTILS::FlightEvent::COMPLETE
                  : KODI::UTILS::FlightEvent::REJECT,
              completionAttempted ? completionResult : 0,
              static_cast<uint16_t>(
                  KODI::UTILS::FlightShutdownOwnerAdmissionReason::GUI_RETIREMENT_PROGRESS),
              {runtime.OwnerInstanceIdentity().value, runtime.Generation(),
               guiResource.generation, guiResource.ownerInstanceIdentity.value,
               guiResource.ownerInstanceIdentity.value,
               record ? static_cast<uint64_t>(KODI::VIDEO::GuiCompositeParticipantState::RETIRING)
                      : static_cast<uint64_t>(participant->state),
               runtime.IsLocallyQuiescent(), graphAvailable, targetOwnershipOutstanding,
               1ULL, (record ? 1ULL : 0ULL) | (completionAttempted ? 2ULL : 0ULL),
               static_cast<uint64_t>(rejectReason)});
        };
        const auto retiring = std::find_if(
            participant->retiring.begin(), participant->retiring.end(),
            [&guiResource](const auto& record)
            { return record.candidate.resource == guiResource; });
        const bool exactActive = participant->active &&
                                 participant->active->resource == guiResource;
        const bool exactReady = participant->ready && participant->ready->resource == guiResource;
        if (participant->consumerUse && participant->consumerUse->resource == guiResource)
        {
          emitGuiProgress(retiring == participant->retiring.end() ? nullptr : &*retiring,
                          false, false, false, 0,
                          KODI::UTILS::FlightGuiRetirementRejectReason::CONSUMER_USE_OUTSTANDING);
          return Progress::PENDING;
        }
        if (retiring != participant->retiring.end())
        {
          const auto* compositionGraph = runtime.CompositionGraph();
          if (!compositionGraph)
          {
            emitGuiProgress(&*retiring, false, false, false, 0,
                            KODI::UTILS::FlightGuiRetirementRejectReason::
                                COMPOSITION_GRAPH_UNAVAILABLE);
            return Progress::PENDING;
          }
          const bool targetOwnershipOutstanding =
              compositionGraph->Targets().HasOutstandingOwnership();
          if (targetOwnershipOutstanding)
          {
            emitGuiProgress(&*retiring, true, true, false, 0,
                            KODI::UTILS::FlightGuiRetirementRejectReason::
                                TARGET_OWNERSHIP_OUTSTANDING);
            return Progress::PENDING;
          }
          const auto completion = CompleteGuiCompositeRetirement(
              guiResource, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE);
          const bool completionAccepted =
              completion == KODI::VIDEO::GuiCompositeParticipantStatus::COMPLETE;
          const bool resourceTerminal =
              completionAccepted && IsGuiCompositeResourceTerminal(guiResource);
          emitGuiProgress(&*retiring, true, false, true, static_cast<uint16_t>(completion),
                          resourceTerminal
                              ? KODI::UTILS::FlightGuiRetirementRejectReason::NONE
                              : completionAccepted
                                    ? KODI::UTILS::FlightGuiRetirementRejectReason::
                                          COMPLETION_ACCEPTED_RESOURCE_NOT_TERMINAL
                                    : KODI::UTILS::FlightGuiRetirementRejectReason::
                                          COMPLETION_STATUS_REJECTED);
          if (!resourceTerminal)
            return completion == KODI::VIDEO::GuiCompositeParticipantStatus::STALE
                       ? Progress::FAILED
                       : Progress::PENDING;
        }
        else if (exactActive || exactReady)
        {
          // Owner admission must first revoke/retire this exact resource. Runtime-local drain
          // cannot terminalize a still-authoritative GUI participant.
          emitGuiProgress(nullptr, false, false, false, 0,
                          KODI::UTILS::FlightGuiRetirementRejectReason::
                              PARTICIPANT_STILL_OWNS_RESOURCE);
          return Progress::PENDING;
        }
      }
      else if (m_finalShutdownRequested)
      {
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
            KODI::UTILS::FlightEvent::REJECT,
            0,
            static_cast<uint16_t>(
                KODI::UTILS::FlightShutdownOwnerAdmissionReason::GUI_RETIREMENT_PROGRESS),
            {runtime.OwnerInstanceIdentity().value, runtime.Generation(), guiResource.generation,
             guiResource.ownerInstanceIdentity.value, guiResource.ownerInstanceIdentity.value,
             static_cast<uint64_t>(KODI::VIDEO::GuiCompositeParticipantState::ABSENT),
             runtime.IsLocallyQuiescent(), runtime.CompositionGraph() != nullptr, 0, 0, 0,
             static_cast<uint64_t>(KODI::UTILS::FlightGuiRetirementRejectReason::
                                      PARTICIPANT_SNAPSHOT_UNAVAILABLE)});
      }
      const bool guiResourceTerminal = m_guiCompositeResourceTerminalForTesting
                                           ? m_guiCompositeResourceTerminalForTesting(guiResource)
                                           : IsGuiCompositeResourceTerminal(guiResource);
      return guiResourceTerminal ? Progress::COMPLETE : Progress::PENDING;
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

    // A staged, never-submitted successor can be superseded while its independently
    // registered GUI_COMPOSITE owner is still PENDING. Cancel only the *exact*
    // candidate-local token after the runtime and composition pool are drained,
    // the GUI participant has released the resource, and no physical presentation
    // authority still references this candidate. This is not a RETIRING completion.
    bool cancelledAbandonedGui = false;
    for (const auto& binding : bindings)
    {
      if (binding.kind != KODI::VIDEO::OutputResourceKind::GUI_COMPOSITE ||
          binding.lifecycle != KODI::VIDEO::OutputOwnerBindingLifecycle::PENDING ||
          !binding.requirement.HasToken())
        continue;
      const auto resource = binding.ownerResourceGeneration && binding.ownerInstanceIdentity
                                ? std::optional{KODI::VIDEO::GuiCompositeResourceIdentity{
                                      *binding.ownerResourceGeneration,
                                      *binding.ownerInstanceIdentity}}
                                : std::nullopt;
      const auto* graph = runtime.CompositionGraph();
      // A never-armed GUI owner can also have a PENDING binding registered under its
      // creation correlation.  Preserve the separate, exact abandoned-GUI cancellation
      // contract rather than pretending that PENDING means RETIRING.
      const auto guiCorrelation = correlation ? correlation
                                             : unarmedCreationRetirement
                                                   ? binding.correlation
                                                   : std::nullopt;
      const bool exactOwner = resource && resource->generation == runtime.Generation() &&
                              resource->ownerInstanceIdentity == runtime.OwnerInstanceIdentity() &&
                              binding.creationOwnerInstanceIdentity ==
                                  runtime.OwnerInstanceIdentity() &&
                              binding.correlation == guiCorrelation;
      const auto participant = GetGuiCompositeParticipantSnapshot();
      const bool participantStillOwns = resource && participant &&
          ((participant->active && participant->active->resource == *resource) ||
           (participant->ready && participant->ready->resource == *resource) ||
           (participant->consumerUse && participant->consumerUse->resource == *resource) ||
           std::any_of(participant->retiring.begin(), participant->retiring.end(),
                       [&resource](const auto& record)
                       { return record.candidate.resource == *resource; }));
      // A separately managed participant may be absent for a native runtime graph.
      // Its absence is not evidence of Vulkan quiescence: that is checked below.
      const bool guiTerminal = exactOwner && !participantStillOwns;
      if (!exactOwner || !guiCorrelation || runtime.State() != VulkanRuntimeState::QUIESCENT ||
          runtime.PresentationCommitEntered() || runtime.HasOutputOwnerBindingsPublished() ||
          RuntimeRequiredByPresentationAuthority(runtime) || !graph ||
          graph->Targets().HasOutstandingOwnership() || !guiTerminal)
        return Progress::PENDING;
      const auto cancelled = GetVideoOutputTransitionService()
                                 .CancelAbandonedGuiCandidateBinding(
                                     *guiCorrelation, runtime.OwnerInstanceIdentity(), *resource,
                                     *binding.requirement.token);
      if (cancelled != KODI::VIDEO::OutputOwnerBindingStatus::BOUND)
        return Progress::PENDING;
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-CANDIDATE-RETIREMENT guiCandidateCancellation=TERMINAL "
          "reason=EXACT_UNPRESENTED_GUI_OWNER_QUIESCENT owner={} runtime={} token={}",
          runtime.OwnerInstanceIdentity().value, runtime.Generation(),
          binding.requirement.token->generation);
      cancelledAbandonedGui = true;
    }
    if (cancelledAbandonedGui)
      bindings = getBindings();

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
          auto retirementRejectReason = KODI::UTILS::FlightGuiRetirementRejectReason::NONE;
          bool compositionGraphAvailable{};
          bool compositionTargetOwnershipOutstanding{};
          bool runtimeLocallyQuiescent{};
          bool exactCompositionOwnerDrained{};
          if (!resource)
            retirementRejectReason =
                KODI::UTILS::FlightGuiRetirementRejectReason::RESOURCE_IDENTITY_UNAVAILABLE;
          else if (binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity())
            retirementRejectReason =
                KODI::UTILS::FlightGuiRetirementRejectReason::OWNER_INSTANCE_MISMATCH;
          else if (binding.creationOwnerInstanceIdentity != runtime.OwnerInstanceIdentity())
            retirementRejectReason =
                KODI::UTILS::FlightGuiRetirementRejectReason::CREATION_OWNER_MISMATCH;
          else if (*binding.ownerResourceGeneration != runtime.Generation())
            retirementRejectReason =
                KODI::UTILS::FlightGuiRetirementRejectReason::RESOURCE_GENERATION_MISMATCH;
          else if (!(runtimeLocallyQuiescent = runtime.IsLocallyQuiescent()))
            retirementRejectReason =
                KODI::UTILS::FlightGuiRetirementRejectReason::RUNTIME_NOT_QUIESCENT;
          else
          {
            const auto* compositionGraph = runtime.CompositionGraph();
            compositionGraphAvailable = compositionGraph != nullptr;
            if (!compositionGraphAvailable)
              retirementRejectReason =
                  KODI::UTILS::FlightGuiRetirementRejectReason::COMPOSITION_GRAPH_UNAVAILABLE;
            else
            {
              compositionTargetOwnershipOutstanding =
                  compositionGraph->Targets().HasOutstandingOwnership();
              if (compositionTargetOwnershipOutstanding)
                retirementRejectReason = KODI::UTILS::FlightGuiRetirementRejectReason::
                    TARGET_OWNERSHIP_OUTSTANDING;
              else
                exactCompositionOwnerDrained = true;
            }
          }
          bool participantSnapshotAvailable{};
          bool exactParticipantRetiring{};
          bool retirementCompletionAttempted{};
          uint16_t retirementCompletionResult = UINT16_MAX;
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
            participantSnapshotAvailable = participant.has_value();
            if (!participant)
              ownerTerminal = true;
            else if (IsGuiCompositeResourceTerminal(*resource))
              ownerTerminal = true;
            else
            {
              exactParticipantRetiring = std::any_of(
                  participant->retiring.begin(), participant->retiring.end(),
                  [&resource](const auto& record)
                  { return resource && record.candidate.resource == *resource; });
              if (exactParticipantRetiring)
              {
                retirementCompletionAttempted = true;
                const auto retired = CompleteGuiCompositeRetirement(
                    *resource, KODI::VIDEO::GuiCompositeRetirementCompletion::COMPLETE);
                retirementCompletionResult = static_cast<uint16_t>(retired);
                const bool completionAccepted =
                    retired == KODI::VIDEO::GuiCompositeParticipantStatus::COMPLETE;
                const bool resourceTerminal =
                    completionAccepted && IsGuiCompositeResourceTerminal(*resource);
                ownerTerminal = resourceTerminal;
                if (!ownerTerminal)
                  retirementRejectReason =
                      completionAccepted
                          ? KODI::UTILS::FlightGuiRetirementRejectReason::
                                COMPLETION_ACCEPTED_RESOURCE_NOT_TERMINAL
                          : KODI::UTILS::FlightGuiRetirementRejectReason::
                                COMPLETION_STATUS_REJECTED;
              }
              else
              {
                const bool exactParticipantStillOwnsResource =
                    (participant->active && participant->active->resource == *resource) ||
                    (participant->ready && participant->ready->resource == *resource);
                if (!exactParticipantStillOwnsResource)
                  ownerTerminal = true;
                else
                  retirementRejectReason = KODI::UTILS::FlightGuiRetirementRejectReason::
                      PARTICIPANT_STILL_OWNS_RESOURCE;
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
          if (m_finalShutdownRequested && (retirementCompletionAttempted ||
                                           retirementRejectReason !=
                                               KODI::UTILS::FlightGuiRetirementRejectReason::NONE))
          {
            KODI::UTILS::RecordFlightEvent(
                KODI::UTILS::FlightComponent::SHUTDOWN_OWNER_ADMISSION,
                retirementCompletionAttempted && ownerTerminal
                    ? KODI::UTILS::FlightEvent::COMPLETE
                    : KODI::UTILS::FlightEvent::REJECT,
                retirementCompletionAttempted ? retirementCompletionResult : 0,
                static_cast<uint16_t>(KODI::UTILS::FlightShutdownOwnerAdmissionReason::
                                          GUI_RETIREMENT_PROGRESS),
                {runtime.OwnerInstanceIdentity().value, runtime.Generation(),
                 resource ? resource->generation : 0,
                 resource ? resource->ownerInstanceIdentity.value : 0,
                 binding.creationOwnerInstanceIdentity
                     ? binding.creationOwnerInstanceIdentity->value
                     : 0,
                 static_cast<uint64_t>(binding.lifecycle),
                 runtimeLocallyQuiescent, compositionGraphAvailable,
                 compositionTargetOwnershipOutstanding, participantSnapshotAvailable,
                 (exactParticipantRetiring ? 1ULL : 0ULL) |
                     (retirementCompletionAttempted ? 2ULL : 0ULL),
                 static_cast<uint64_t>(retirementRejectReason)});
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
  std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
      pendingPresentationIntent;
  const VulkanVideoOutputPreparationIntent* intent{};
  const bool stagedAuthority = staged.has_value() && runtime != nullptr;
  if (staged && runtime)
    intent = &staged->intent;
  else
  {
    // Once output execution is committed, the activation transaction is consumed before the
    // candidate's first matching PRESENTED feedback promotes PTA. During that interval the
    // exact candidate is owned by the controller's pending first-presentation authority, not
    // by the staged-transaction accessors. Resolve only that sealed authority; do not fall back
    // to an arbitrary current runtime.
    const auto firstPresentation = m_runtimeController->PendingFirstPresentationAuthority();
    if (!firstPresentation ||
        firstPresentation->provenance !=
            VulkanRuntimeGenerationController::FirstPresentationProvenance::TRANSITION ||
        !firstPresentation->videoOutputActivationAuthority ||
        firstPresentation->videoOutputActivationAuthority->candidatePreparation.scope != scope ||
        !m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstPresentation))
      return false;

    runtime = m_runtimeController->CurrentExecutionRuntime();
    if (!runtime || runtime->OwnerInstanceIdentity() != firstPresentation->candidateRuntime.owner ||
        runtime->Generation() != firstPresentation->candidateRuntime.runtimeGeneration ||
        firstPresentation->candidateTarget.generation != scope.presentationGeneration ||
        firstPresentation->candidateTarget.identity != scope.presentationIdentity)
      return false;
    // The authority snapshot is block-local. Copy only its immutable preparation intent so the
    // common predicate below does not retain a pointer into that expired snapshot.
    pendingPresentationIntent = firstPresentation->videoOutputActivationAuthority->intent;
    intent = &*pendingPresentationIntent;
  }
  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (!runtime || !intent || !intent->IsValid() ||
      (stagedAuthority &&
       (!m_runtimeRecipe.videoOutputPreparationIntent ||
        *m_runtimeRecipe.videoOutputPreparationIntent != *intent)) ||
      m_runtimeRecipe.outputEnvironment.Identity() != scope.outputEnvironment ||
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

  // Native SDR VIDEO_GUI candidate: the same exact facts as the PQ branch below, compared against
  // the SDR domain contract. An SDR candidate has no PQ output contract, no prepared PQ
  // presentation representation and no candidate image-description resource.
  const auto domain = ExpectedVideoGuiDomainContract(intent->desiredEncoding, intent->desiredMode);
  if (domain && !domain->imageDescriptionResourceRequired)
  {
    const bool sdrCurrent =
        policy && policy->authorityIdentity == scope.outputPolicy.authorityIdentity &&
        policy->generation == scope.outputPolicy.generation &&
        policy->encoding == domain->surfaceEncoding &&
        policy->outputPrimaries == domain->primaries && environment &&
        environment->Identity() == scope.outputEnvironment &&
        environment->IsValidForDisplay(scope.displayGeneration) && wayland &&
        wayland->Realization().surfaceEncoding == domain->surfaceEncoding &&
        wayland->Realization().primaries == domain->primaries &&
        wayland->Realization().transfer == domain->transfer &&
        wayland->Realization().range == scope.presentationIdentity.output.range &&
        wayland->Realization().channelDepth == domain->surfaceChannelDepth && composition &&
        compositionPreparation && compositionPreparation->IsValid() &&
        compositionPreparation->mode ==
            KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
        compositionPreparation->executionContext.contextGeneration ==
            scope.executionContextGeneration &&
        composition->ExecutionContext() == compositionPreparation->executionContext &&
        composition->WorkingDomain().policy == scope.outputPolicy &&
        scope.imageDescriptionResourceGeneration == 0;
    if (!sdrCurrent)
    {
      const std::string key =
          std::to_string(scope.runtimeCandidateOwner.value) + ":" +
          std::to_string(scope.presentationGeneration.value) + ":" +
          std::to_string(policy ? static_cast<int>(policy->encoding) : -1) + ":" +
          std::to_string(wayland ? static_cast<int>(wayland->Realization().surfaceEncoding) : -1) +
          ":" + std::to_string(wayland ? wayland->Realization().channelDepth : 0) + ":" +
          std::to_string(compositionPreparation
                             ? static_cast<int>(compositionPreparation->mode) : -1);
      static std::string lastKey;
      if (key != lastKey)
      {
        lastKey = key;
        CLog::Log(LOGWARNING,
                  "VULKAN-SDR-CANDIDATE-CURRENT result=REJECTED owner={} target={} "
                  "policyEncoding={} policyMatches={} environmentMatches={} realization={}/{}/{} "
                  "depth={} expectedDepth={} compositionMode={} compositionValid={} "
                  "descriptionResource={}",
                  scope.runtimeCandidateOwner.value, scope.presentationGeneration.value,
                  policy ? static_cast<int>(policy->encoding) : -1,
                  policy && policy->authorityIdentity == scope.outputPolicy.authorityIdentity &&
                      policy->generation == scope.outputPolicy.generation,
                  environment && environment->Identity() == scope.outputEnvironment,
                  wayland ? static_cast<int>(wayland->Realization().surfaceEncoding) : -1,
                  wayland ? static_cast<int>(wayland->Realization().primaries) : -1,
                  wayland ? static_cast<int>(wayland->Realization().transfer) : -1,
                  wayland ? wayland->Realization().channelDepth : 0, domain->surfaceChannelDepth,
                  compositionPreparation ? static_cast<int>(compositionPreparation->mode) : -1,
                  compositionPreparation && compositionPreparation->IsValid(),
                  scope.imageDescriptionResourceGeneration);
      }
    }
    return sdrCurrent;
  }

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
      !wayland->PreparedPqPresentationRepresentation() || !composition ||
      !compositionPreparation || !compositionPreparation->IsValid() ||
      compositionPreparation->mode !=
          KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      compositionPreparation->executionContext.contextGeneration !=
          scope.executionContextGeneration ||
      composition->ExecutionContext() != compositionPreparation->executionContext ||
      composition->WorkingDomain().policy != scope.outputPolicy)
    return false;

  // Gamescope owns the HDR10 WSI colour transport. Its exact candidate S/I/G facts
  // intentionally have no Kodi Wayland image-description owner or resource generation.
  // Never ask that WSI route to satisfy the KWin image-description predicate.
  // The sealed certificate and exact native witness remain required here; physical
  // commitment independently refreshes Gamescope control/output authority.
  if (scope.gamescopeWsiHdr10)
  {
    const auto& gamescopeAuthority = wayland->PreparedGamescopePqAuthority();
    const auto& certificate = runtime->PreparedGamescopePqSignalCertificate();
    if (!gamescopeAuthority || !certificate || descriptionOwner ||
        scope.imageDescriptionResourceGeneration != 0 || !intent->outputImageDescription ||
        !certificate->Matches(*gamescopeAuthority, scope.outputPolicy.authorityIdentity,
                              scope.outputPolicy.generation) ||
        !HasSameStaticHdrMetadata(certificate->signal.staticMetadata,
                                  intent->outputImageDescription->staticMetadata) ||
        !HasSameStaticHdrMetadata(certificate->signal.staticMetadata,
                                  intent->desiredOutputState.outputSignal.staticMetadata) ||
        CheckGamescopePqVideoSignalPreparation(
            *gamescopeAuthority, wayland->SurfaceFacts(), gamescopeAuthority->target,
            wayland->PreparedPqPresentationRepresentation()) !=
            VulkanGamescopePqVideoSignalCheck::READY)
      return false;

    const auto& target = gamescopeAuthority->target;
    const auto& witness = *scope.gamescopeWsiHdr10;
    const VideoOutputPreparationCandidateScope::GamescopeWsiHdr10Witness currentWitness{
        target.connectionGeneration, target.outputGeneration,
        gamescopeAuthority->control.bindingGeneration,
        gamescopeAuthority->control.displayInfoGeneration,
        gamescopeAuthority->transport.surfaceGeneration, target.surfaceIdentity,
        target.drawableGeneration, runtime->OwnerInstanceIdentity(), runtime->Generation(),
        target.executionContext.contextGeneration, scope.outputPolicy, scope.outputEnvironment};
    return witness == currentWitness;
  }

  // Preserve the existing Kodi-owned/KWin PQ image-description qualification.
  if (!descriptionOwner)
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
  std::optional<KODI::RENDERING::VULKAN::VulkanVideoOutputPreparationIntent>
      pendingPresentationIntent;
  const VulkanVideoOutputPreparationIntent* intent{};
  if (staged)
    intent = &staged->intent;
  else
  {
    const auto firstPresentation = m_runtimeController->PendingFirstPresentationAuthority();
    if (!firstPresentation ||
        firstPresentation->provenance !=
            VulkanRuntimeGenerationController::FirstPresentationProvenance::TRANSITION ||
        !firstPresentation->videoOutputActivationAuthority ||
        firstPresentation->videoOutputActivationAuthority->candidatePreparation.scope !=
            *currentScope ||
        !m_runtimeController->IsPendingFirstPresentationAuthorityCurrent(*firstPresentation))
      return false;
    // Keep the intent alive after the pending-authority snapshot's block ends.
    pendingPresentationIntent = firstPresentation->videoOutputActivationAuthority->intent;
    intent = &*pendingPresentationIntent;
  }
  return intent && intent->sourceIdentity.epoch == authorization.frameIdentity.epoch &&
         intent->sourceIdentity.timelineGeneration ==
             authorization.frameIdentity.timelineGeneration &&
         intent->intentGeneration >= authorization.candidateScope.intentGeneration &&
         intent->rendererLifecycleGeneration == authorization.rendererLifecycleGeneration &&
         intent->rendererExecutionGeneration ==
             authorization.rendererExecutionGeneration &&
         intent->outputProcessingIntent.has_value() ==
             authorization.processingIntent.has_value() &&
         (!authorization.processingIntent ||
          (intent->outputProcessingIntent->applicationRequest ==
               authorization.processingIntent->applicationRequest &&
           intent->outputProcessingIntent->outputEnvironment ==
               authorization.processingIntent->outputEnvironment &&
           intent->outputProcessingIntent->outputRange ==
               authorization.processingIntent->outputRange &&
           intent->outputProcessingIntent->guiReferenceWhiteNits ==
               authorization.processingIntent->guiReferenceWhiteNits &&
           intent->outputProcessingIntent->guiReferenceWhiteProvenance ==
               authorization.processingIntent->guiReferenceWhiteProvenance));
}

// Composition admission is the first owner-owned proof that the candidate can actually
// produce the video source for which RenderManager is about to seal immutable T. A rendered
// frame alone does not establish this: the first candidate composition can lag by multiple
// pictures while GUI/PQ materialization is progressing. Do not use Publication().Current()
// as this handshake; that mailbox is already downstream and independently advancing.
bool CWinSystemWaylandVulkan::IsOutputPreparationCandidateFrameCompositionAdmitted(
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const
{
  using namespace KODI::RENDERING::VULKAN;
  if (!IsOutputPreparationCandidateFrameCurrent(authorization) ||
      !m_runtimeController)
    return false;

  auto* candidate = m_runtimeController->StagedExecutionRuntime();
  const auto* coordinator = candidate ? candidate->FrameCoordinator() : nullptr;
  return candidate && candidate->State() == VulkanRuntimeState::PREPARING &&
         candidate->OwnerInstanceIdentity() == authorization.executionBinding.owner &&
         candidate->Generation() == authorization.executionBinding.runtimeGeneration &&
         coordinator && coordinator->HasAcceptedVideoCompositionSource(authorization.frameIdentity);
}

CWinSystemWaylandVulkan::OutputPreparationFactsStatus
CWinSystemWaylandVulkan::PublishActiveOutputPreparationFacts(
    const VulkanRuntimeBundle& runtime,
    const KODI::VIDEO::PresentationTargetUseCorrelation* presentedGuiSdrPredecessor) noexcept
{
  using namespace KODI::VIDEO;

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  ++m_outputPreparationFactsDiagnostic.calls;
  m_outputPreparationFactsDiagnostic.runtimeOwner = runtime.OwnerInstanceIdentity().value;
  m_outputPreparationFactsDiagnostic.runtimeGeneration = runtime.Generation();
  m_outputPreparationFactsDiagnostic.activeTargetGeneration =
      presentation.active ? presentation.active->generation.value : 0;
  m_outputPreparationFactsDiagnostic.preparingTargetGeneration =
      presentation.preparing ? presentation.preparing->generation.value : 0;
  m_outputPreparationFactsDiagnostic.status = -1;
  m_outputPreparationFactsDiagnostic.transitionStatus = -1;
  m_outputPreparationFactsDiagnostic.reason = "IN_PROGRESS";
  const auto finish = [&](OutputPreparationFactsStatus status, const char* reason,
                          int transitionStatus = -1)
  {
    m_outputPreparationFactsDiagnostic.status = static_cast<int>(status);
    m_outputPreparationFactsDiagnostic.transitionStatus = transitionStatus;
    m_outputPreparationFactsDiagnostic.reason = reason;
    return status;
  };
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
    return finish(OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME,
                  "ACTIVE_PRESENTATION_RUNTIME_NOT_AVAILABLE");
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
    return finish(OutputPreparationFactsStatus::REJECTED, "ACTIVE_PRESENTATION_RUNTIME_INCOMPLETE");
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
    return finish(OutputPreparationFactsStatus::WAITING_FOR_ACTIVE_PRESENTATION_RUNTIME,
                  "ACTIVE_PRESENTATION_IDENTITY_UNMATCHED");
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
  // The ACTIVE physical predecessor can use either Kodi's Wayland image description
  // or Gamescope's native HDR10 WSI transport. These are independent PQ authorities.
  // In particular, Gamescope must never inherit an image-description requirement.
  const bool pqCommon =
      realization.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      realization.primaries == OutputColorPrimaries::BT2020 &&
      realization.transfer == OutputColorTransfer::PQ && policy &&
      policy->encoding == OutputSurfaceEncoding::PQ && baselineRuntime->PqOutputContract() &&
      baselineRuntime->PqOutputContract()->IsValid() && compositionPreparation &&
      compositionPreparation->IsValid() &&
      compositionPreparation->mode ==
          KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      baselineRuntime->PqOutputContract()->intent.outputPrimaries == realization.primaries &&
      baselineRuntime->PqOutputContract()->intent.transfer == realization.transfer &&
      baselineRuntime->PqOutputContract()->range == realization.range &&
      baselineRuntime->PqOutputContract()->channelDepth == realization.channelDepth;
  const auto& gamescopeAuthority = wayland->PreparedGamescopePqAuthority();
  const auto& gamescopeCertificate = baselineRuntime->PreparedGamescopePqSignalCertificate();
  const auto& gamescopeMetadata = baselineRuntime->PreparedGamescopePqStaticMetadata();
  const bool gamescopeRouteSelected = gamescopeAuthority.has_value() ||
                                      gamescopeCertificate.has_value() ||
                                      gamescopeMetadata.has_value();
  const bool imageDescriptionPqRoute =
      pqCommon && !gamescopeRouteSelected && description &&
      description->state == WaylandCandidateImageDescriptionState::READY &&
      description->preparedResourceGeneration != 0 &&
      description->identity.runtimeCandidate == baselineRuntime->OwnerInstanceIdentity() &&
      description->identity.runtimeGeneration == baselineRuntime->Generation() &&
      description->identity.outputPolicy ==
          OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation} &&
      description->identity.surface == identity.surface &&
      description->identity.drawable == identity.drawable && description->parameters &&
      description->parameters->encoding == realization.surfaceEncoding &&
      description->parameters->primaries == realization.primaries &&
      description->parameters->transfer == realization.transfer &&
      description->parameters->range == realization.range;

  // Revalidate the exact PRESENTED surface and freshly selected Gamescope output.
  // A cached preparation certificate alone is NOT physical baseline authority.
  bool gamescopePqRoute{false};
  if (pqCommon && gamescopeRouteSelected && !description && gamescopeAuthority &&
      gamescopeCertificate && gamescopeMetadata &&
      GamescopePresentedSurfaceOwner() == baselineRuntime &&
      gamescopeCertificate->Matches(*gamescopeAuthority, policy->authorityIdentity,
                                    policy->generation) &&
      HasSameStaticHdrMetadata(gamescopeCertificate->signal.staticMetadata,
                               *gamescopeMetadata) &&
      CheckGamescopePqVideoSignalPreparation(
          *gamescopeAuthority, wayland->SurfaceFacts(), gamescopeAuthority->target,
          wayland->PreparedPqPresentationRepresentation()) ==
          VulkanGamescopePqVideoSignalCheck::READY)
  {
    const auto live = ProbeLiveGamescopePqAuthority(*baselineRuntime);
    gamescopePqRoute = live.Qualified() && live.candidate &&
                       *live.candidate == *gamescopeAuthority &&
                       gamescopeAuthority->target.runtimeCandidate ==
                           baselineRuntime->OwnerInstanceIdentity().value &&
                       gamescopeAuthority->target.runtimeGeneration == baselineRuntime->Generation() &&
                       gamescopeAuthority->target.surfaceIdentity == identity.surface.generation &&
                       gamescopeAuthority->target.drawableGeneration == identity.drawable.value &&
                       gamescopeAuthority->target.executionContext == identity.executionContext;
  }
  const bool pqRoute = imageDescriptionPqRoute || gamescopePqRoute;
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
    return finish(OutputPreparationFactsStatus::REJECTED, "ACTIVE_PRESENTATION_REALIZATION_INVALID");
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
      return finish(OutputPreparationFactsStatus::REJECTED,
                    "OUTPUT_PREPARATION_LIFETIME_BEGIN_FAILED");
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
    return finish(OutputPreparationFactsStatus::REJECTED,
                  "OUTPUT_PREPARATION_FACT_PUBLICATION_FAILED");
  }

  m_outputPreparationRuntimeOwner = baselineRuntime->OwnerInstanceIdentity();
  m_outputPreparationSwapchainGeneration = physicalGeneration;

  const auto surfaceSnapshot =
      m_outputPreparationSurfaceOwner.GetSnapshot();
  const auto guiSnapshot =
      m_outputPreparationGuiOwner.GetSnapshot();

  bool baselineAvailable{false};
  int baselineTransitionStatus{-1};
  if (supportedRoute && identity.IsValid())
  {
    const auto geometry = target.Geometry().drawableExtent;
    if (geometry.Width() <= 0 || geometry.Height() <= 0 ||
        !guiSnapshot.facts.IsValid() ||
        guiSnapshot.facts.availability != OutputPreparationAvailability::AVAILABLE ||
        guiSnapshot.facts.encoding != activeGuiEncoding ||
        !guiSnapshot.facts.range)
      return finish(OutputPreparationFactsStatus::REJECTED,
                    "GUI_PREPARATION_FACTS_UNAVAILABLE");

    VideoOutputContracts contracts;
    contracts.surface = {realization.surfaceEncoding, realization.channelDepth,
                         realization.range};
    // Gamescope supplies the semantic HDR metadata from its sealed signal
    // certificate; it never owns a Wayland image-description resource.
    contracts.metadata = imageDescriptionPqRoute
                             ? *description->parameters
                             : OutputImageDescriptionContract{
                                   realization.surfaceEncoding, realization.primaries,
                                   realization.transfer, realization.range,
                                   gamescopePqRoute ? gamescopeCertificate->signal.staticMetadata
                                                    : VideoStaticHdrMetadata{}};
    contracts.gui = {activeGuiEncoding,
                     guiSnapshot.facts.sdrReferenceWhiteNits, *guiSnapshot.facts.range};
    const auto& activeCoordinator =
        GetVideoOutputTransitionService().Observer().Coordinator().GetActive();
    const auto exactPhysicalTarget = PresentationTargetUseCorrelation{
        presentation.active->generation, presentation.active->identity};
    const bool exactActiveVideoGuiCoordinator =
        activeCoordinator && activeCoordinator->targetUse &&
        activeCoordinator->targetUse == exactPhysicalTarget &&
        activeCoordinator->contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
        activeCoordinator->contracts.videoRenderTargetRequired;
    const auto& terminalHandoff = m_terminalVideoProducerBaselineHandoff;
    const bool terminalProducerBaseline =
        terminalHandoff && terminalHandoff->IsValid() && !m_renderManager &&
        terminalHandoff->target == exactPhysicalTarget &&
        terminalHandoff->runtimeOwner == baselineRuntime->OwnerInstanceIdentity() &&
        terminalHandoff->runtimeGeneration == baselineRuntime->Generation() &&
        (!baselineRuntime->VideoGraph() ||
         (!baselineRuntime->VideoGraph()->IsAcceptingNewWork() &&
          !baselineRuntime->VideoGraph()->HasPendingSubmission() &&
          !baselineRuntime->VideoGraph()->ProducerTransactionMayBeActive() &&
          !baselineRuntime->IsVideoFrameExpected() &&
          !baselineRuntime->PresentedVideoSourceIdentity()));
    if (baselineRuntime->VideoGraph())
    {
      if (exactActiveVideoGuiCoordinator)
      {
        // A still-active VIDEO_GUI record is requalified only against its exact committed
        // coordinator contract and T identity.
        contracts.target = activeCoordinator->contracts.target;
        const auto& targetContract = contracts.target;
        if (targetContract.encoding != presentation.active->identity.output.targetEncoding ||
            targetContract.primaries != realization.primaries ||
            targetContract.transfer != realization.transfer ||
            targetContract.range != realization.range || targetContract.width == 0 ||
            targetContract.height == 0 ||
            targetContract.executionContextGeneration !=
                identity.executionContext.contextGeneration)
          return finish(OutputPreparationFactsStatus::REJECTED,
                        "ACTIVE_VIDEO_TARGET_CONTRACT_MISMATCH");
        contracts.participants = OutputParticipantComposition::VIDEO_GUI;
        contracts.videoRenderTargetRequired = true;
        contracts.outputWidth = targetContract.width;
        contracts.outputHeight = targetContract.height;
      }
      else if (terminalProducerBaseline)
      {
        // The exact RenderManager terminal handoff proves video submission authority was
        // revoked and drained. A structurally retained graph may still own an asynchronous read;
        // its runtime remains alive and the reader continues to block destruction/retirement.
        // Adopt only the already-ACTIVE physical output as GUI_ONLY; do not recreate VIDEO_GUI
        // coordinator authority from the graph pointer.
        contracts.participants = OutputParticipantComposition::GUI_ONLY;
        contracts.videoRenderTargetRequired = false;
        contracts.outputWidth = static_cast<uint32_t>(geometry.Width());
        contracts.outputHeight = static_cast<uint32_t>(geometry.Height());
      }
      else
      {
        return finish(OutputPreparationFactsStatus::REJECTED,
                      "ACTIVE_VIDEO_GUI_COORDINATOR_MISMATCH");
      }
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
               guiSnapshot.IsValid(),
               gamescopePqRoute ? "EXACT_ACTIVE_GAMESCOPE_WSI_PQ"
                                : imageDescriptionPqRoute ? "EXACT_ACTIVE_PQ_DESCRIPTION"
                                                          : "NATIVE_SDR");
    OutputCoordinatorResult adopted;
    if (presentedGuiSdrPredecessor)
    {
      // Only the exact successor-PRESENTED callback supplies this predecessor.
      // The old physical target must now be PTA RETIRING and still backed by its
      // original committed runtime/native swapchain for normal later retirement.
      const auto* oldRuntime = presentation.retiring && m_runtimeController &&
                                      presentation.retiring->generation ==
                                          presentedGuiSdrPredecessor->targetGeneration &&
                                      presentation.retiring->identity ==
                                          presentedGuiSdrPredecessor->targetIdentity
                                  ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                                        presentation.retiring->generation,
                                        presentation.retiring->identity)
                                  : nullptr;
      const auto* oldWayland = oldRuntime ? oldRuntime->WaylandTarget() : nullptr;
      const auto* oldNative = oldWayland && oldWayland->Target().IsReady()
                                  ? &oldWayland->Target().Identity()
                                  : nullptr;
      if (!sdrRoute || !oldNative ||
          oldNative->presentationGeneration != presentedGuiSdrPredecessor->targetGeneration.value ||
          oldNative->surface != identity.surface ||
          oldNative->drawable != identity.drawable ||
          oldNative->swapchainGeneration == identity.swapchainGeneration ||
          !oldRuntime->OutputPolicy() ||
          oldRuntime->OutputPolicy()->encoding != OutputSurfaceEncoding::SDR)
      {
        return finish(OutputPreparationFactsStatus::REJECTED,
                      "GUI_SDR_PRESENTED_PREDECESSOR_INVALID");
      }
      const OutputPresentedGuiSdrPredecessor predecessorFacts{
          *presentedGuiSdrPredecessor, oldRuntime->OwnerInstanceIdentity(),
          oldRuntime->Generation(), oldNative->swapchainGeneration};
      adopted = GetVideoOutputTransitionService().AdoptPresentedGuiSdrReplacement(
          predecessorFacts, baselineFacts, contracts);
    }
    else
    {
      adopted = GetVideoOutputTransitionService().AdoptExistingPhysicalBaseline(
          baselineFacts, contracts);
    }
    baselineTransitionStatus = static_cast<int>(adopted.code);
    baselineAvailable = adopted.code == OutputCoordinatorResultCode::ADOPTED_BASELINE ||
                        adopted.code == OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT;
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
  return baselineAvailable ? finish(OutputPreparationFactsStatus::READY, "BASELINE_ADOPTED")
                           : finish(OutputPreparationFactsStatus::REJECTED,
                                    "TRANSITION_SERVICE_REJECTED", baselineTransitionStatus);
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

  // Record the exact realized output contract once at runtime activation. The WSI submission
  // stream already joins each source to surface/swapchain/image generations; these two bounded
  // activation facts let an offline reader join that stream to the selected display authority,
  // the runtime's captured capability snapshot, and the actual VkSwapchainCreateInfo values.
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::VIDEO_QUALIFICATION) ||
      KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::AV_STARTUP_QUALIFICATION))
  {
    auto* const wayland = runtime.WaylandTarget();
    auto* const target = wayland ? &wayland->Target() : nullptr;
    auto* const swapchain = target && target->IsReady() ? target->Swapchain() : nullptr;
    const auto& outputPolicy = runtime.OutputPolicy();
    const auto& outputEnvironment = runtime.OutputEnvironment();
    if (target && target->IsReady() && swapchain && swapchain->IsValid())
    {
      const auto& identity = target->Identity();
      const auto& displayOutput = GetDisplayOutputSnapshot();
      const uint32_t outputGlobal = GetSelectedSurfaceOutputGlobalName();
      uint64_t backendIdHash{};
      if (displayOutput && displayOutput->identity.backendId &&
          !displayOutput->identity.backendId->empty())
      {
        // Stable FNV-1a over the backend connector identifier. The Wayland global name is also
        // stored so the event remains useful when a backend identifier is unavailable.
        backendIdHash = 14695981039346656037ULL;
        for (const unsigned char byte : *displayOutput->identity.backendId)
        {
          backendIdHash ^= byte;
          backendIdHash *= 1099511628211ULL;
        }
      }

      const auto publishedPolicy = GetVideoColorPolicyAuthority().GetPublished();
      const bool policySnapshotMatchesRuntime =
          outputEnvironment && publishedPolicy && publishedPolicy->hasOutputEnvironment &&
          publishedPolicy->outputEnvironment.Identity() == outputEnvironment->Identity();
      const auto query = outputEnvironment
                             ? outputEnvironment->displayQuery
                             : DisplayCapabilityQuery{};
      const uint64_t capabilityFlags =
          static_cast<uint64_t>(query.status) |
          (static_cast<uint64_t>(query.capabilities.SupportsHDR10()) << 8) |
          (static_cast<uint64_t>(query.capabilities.SupportsHLG()) << 9) |
          (static_cast<uint64_t>(policySnapshotMatchesRuntime &&
                                 publishedPolicy->display.hdrEnabled)
           << 10) |
          (static_cast<uint64_t>(policySnapshotMatchesRuntime) << 11) |
          (static_cast<uint64_t>(policySnapshotMatchesRuntime
                                     ? publishedPolicy->settings.hdrOutputPreference
                                     : KODI::VIDEO::HdrOutputPreference::AUTO)
           << 16);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightWaylandOutputDiagnosticReason::OUTPUT_SELECTION),
          {runtime.OwnerInstanceIdentity().value, runtime.Generation(),
           identity.surface.generation, identity.swapchainGeneration, outputGlobal,
           backendIdHash, displayOutput && displayOutput->generation
                              ? displayOutput->generation->value
                              : 0,
           outputEnvironment ? outputEnvironment->displayGeneration : 0,
           outputEnvironment ? outputEnvironment->settingsGeneration : 0,
           capabilityFlags, outputPolicy ? outputPolicy->authorityIdentity : 0,
           outputPolicy ? outputPolicy->generation : 0});

      const auto& realized = wayland->Realization();
      const auto& formatContract = swapchain->PresentationContract();
      const uint64_t contractFlags =
          static_cast<uint64_t>(realized.channelDepth) |
          (static_cast<uint64_t>(realized.semanticAuthority) << 8) |
          (static_cast<uint64_t>(realized.wsiColorAuthority) << 16) |
          (static_cast<uint64_t>(outputPolicy ? outputPolicy->encoding
                                              : KODI::VIDEO::OutputSurfaceEncoding::SDR)
           << 24) |
          (static_cast<uint64_t>(outputPolicy ? outputPolicy->outputPrimaries
                                              : KODI::VIDEO::OutputColorPrimaries::BT709)
           << 32) |
          (static_cast<uint64_t>(realized.explicitTransfer) << 40) |
          (static_cast<uint64_t>(realized.explicitRange) << 41) |
          (static_cast<uint64_t>(realized.opaqueAlpha) << 42);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightWaylandOutputDiagnosticReason::REALIZED_CONTRACT),
          {runtime.OwnerInstanceIdentity().value, runtime.Generation(),
           identity.surface.generation, identity.swapchainGeneration,
           static_cast<uint64_t>(static_cast<uint32_t>(swapchain->Format())),
           static_cast<uint64_t>(static_cast<uint32_t>(swapchain->ColorSpace())),
           static_cast<uint64_t>(formatContract.signal),
           static_cast<uint64_t>(realized.surfaceEncoding),
           static_cast<uint64_t>(realized.primaries),
           static_cast<uint64_t>(realized.transfer), static_cast<uint64_t>(realized.range),
           contractFlags});
    }
  }

  static_cast<void>(PublishActiveOutputPreparationFacts(runtime));
  return true;
}

void CWinSystemWaylandVulkan::RuntimePublished(VulkanRuntimeBundle& runtime) noexcept
{
  // The controller calls this only after its exact activation transaction has
  // published the runtime as execution-current. Candidate preparation and host
  // activation alone never reach this publication point.
  if (!m_runtimeController || m_runtimeController->CurrentExecutionRuntime() != &runtime ||
      !runtime.IsActive() || !runtime.Foundation())
  {
    return;
  }

  const auto& context = runtime.Foundation()->Device().ExecutionContext();
  static_cast<void>(KODI::UTILS::GpuTelemetryStore::GetInstance().PublishDeviceAuthority(
      context, runtime.OwnerInstanceIdentity().value, runtime.Generation()));
}

void CWinSystemWaylandVulkan::RuntimeExecutionWithdrawn(
    const VulkanRuntimeExecutionAuthority::RecordHandle& record) noexcept
{
  if (!record)
    return;

  // Withdrawal is exact to the owner record that the execution authority just
  // removed. A late predecessor teardown cannot withdraw a newer runtime.
  static_cast<void>(KODI::UTILS::GpuTelemetryStore::GetInstance().WithdrawDeviceAuthority(
      record->ExecutionContext(), record->OwnerIdentity().value,
      record->RuntimeGeneration()));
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
    const auto* const executionRuntime = m_runtimeController
                                            ? m_runtimeController->CurrentExecutionRuntime()
                                            : nullptr;
    const auto runtimeTargetIdentity = executionRuntime
        ? executionRuntime->OutputPresentationTargetIdentity()
        : KODI::VIDEO::PresentationTargetIdentity{};
    const auto* const executionWayland = executionRuntime ? executionRuntime->WaylandTarget() : nullptr;
    const bool executionWaylandReady = executionWayland && executionWayland->Target().IsReady();
    const auto* const realizedTarget = executionWaylandReady
                                           ? &executionWayland->Target().Identity()
                                           : nullptr;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 reason=NO_EXACT_ACTIVE_OWNER "
              "activePresent={} activeGeneration={} activeSurface={} activeDrawable={} "
              "activeLifecycle={} activeUseAdmission={} preparingPresent={} preparingGeneration={} "
              "preparingSurface={} preparingDrawable={} retiringPresent={} retiringGeneration={} "
              "controllerPresent={} controllerState={} controllerGeneration={} "
              "executionOwner={} executionRuntimeGeneration={} executionRuntimeState={} "
              "executionTargetGeneration={} executionTargetSurface={} executionTargetDrawable={} "
              "executionWaylandReady={} realizedPresentationGeneration={} "
              "realizedSwapchainGeneration={} realizedSurface={} realizedDrawable={} "
              "stagedRuntimePresent={}",
              presentation.active.has_value(),
              presentation.active ? presentation.active->generation.value : 0,
              presentation.active ? presentation.active->identity.surface.generation : 0,
              presentation.active ? presentation.active->identity.drawable.value : 0,
              presentation.active ? static_cast<int>(presentation.active->lifecycle) : -1,
              presentation.active ? static_cast<int>(presentation.active->useAdmission) : -1,
              presentation.preparing.has_value(),
              presentation.preparing ? presentation.preparing->generation.value : 0,
              presentation.preparing ? presentation.preparing->identity.surface.generation : 0,
              presentation.preparing ? presentation.preparing->identity.drawable.value : 0,
              presentation.retiring.has_value(),
              presentation.retiring ? presentation.retiring->generation.value : 0,
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
              executionRuntime ? executionRuntime->OwnerInstanceIdentity().value : 0,
              executionRuntime ? executionRuntime->Generation() : 0,
              executionRuntime ? static_cast<int>(executionRuntime->State()) : -1,
              executionRuntime ? executionRuntime->OutputPresentationTargetGeneration() : 0,
              executionRuntime ? runtimeTargetIdentity.surface.generation : 0,
              executionRuntime ? runtimeTargetIdentity.drawable.value : 0,
              executionWaylandReady,
              realizedTarget ? realizedTarget->presentationGeneration : 0,
              realizedTarget ? realizedTarget->swapchainGeneration : 0,
              realizedTarget ? realizedTarget->surface.generation : 0,
              realizedTarget ? realizedTarget->drawable.value : 0,
              m_runtimeController && m_runtimeController->StagedExecutionRuntime() != nullptr);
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

CWinSystemBase::InitialVideoPlaybackReadiness
CWinSystemWaylandVulkan::GetInitialVideoPlaybackReadiness() const
{
  if (!m_runtimeController)
    return InitialVideoPlaybackReadiness::UNAVAILABLE;

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  if (presentation.active)
  {
    if (presentation.active->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
        presentation.active->useAdmission !=
            KODI::VIDEO::PresentationTargetUseAdmission::OPEN)
      return InitialVideoPlaybackReadiness::UNAVAILABLE;

    auto* const runtime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        presentation.active->generation, presentation.active->identity);
    if (!runtime || !runtime->IsActive() || !runtime->CanAcceptNewWork() ||
        runtime->OutputPresentationTargetGeneration() != presentation.active->generation.value ||
        runtime->OutputPresentationTargetIdentity() != presentation.active->identity ||
        !runtime->WaylandTarget() || !runtime->WaylandTarget()->Target().IsReady())
      return InitialVideoPlaybackReadiness::UNAVAILABLE;
    return InitialVideoPlaybackReadiness::READY;
  }

  if (presentation.preparing &&
      presentation.preparing->lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
      presentation.preparing->useAdmission ==
          KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
      m_runtimeController->CurrentState() != VulkanRuntimeGenerationState::State::UNAVAILABLE)
    return InitialVideoPlaybackReadiness::WAITING_FOR_PHYSICAL_PRESENTATION;

  return InitialVideoPlaybackReadiness::UNAVAILABLE;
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
  m_terminalVideoProducerBaselineHandoff.reset();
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

  // RenderManager's shutdown invalidation has already revoked the old logical output
  // transaction, but PTA can still name the exact physically ACTIVE predecessor. Preserve that
  // tuple in its shadow observer before the canonical idle-SDR command is drained. This is only
  // a requalification seed: the exact target/surface generations are rechecked by RenderManager
  // and it grants no presentation authority by itself.
  const auto physical = GetPresentationTargetAuthority().Snapshot();
  if (physical.active && m_runtimeController)
  {
    auto* const owner = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        physical.active->generation, physical.active->identity);
    const auto* const wayland = owner ? owner->WaylandTarget() : nullptr;
    if (owner && wayland && wayland->Target().IsReady() &&
        wayland->Target().Identity().presentationGeneration == physical.active->generation.value &&
        wayland->Target().Identity().surface == physical.active->identity.surface &&
        wayland->Target().Identity().drawable == physical.active->identity.drawable)
    {
      const auto& realization = wayland->Realization();
      const KODI::VIDEO::OutputSurfacePreparationProducerFacts surfaceFacts{
          KODI::VIDEO::OutputPreparationAvailability::AVAILABLE,
          realization.surfaceEncoding, realization.channelDepth, realization.range,
          KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED};
      static_cast<void>(renderManager.StageVulkanExistingOutputBaseline(
          owner->OwnerInstanceIdentity(), owner->Generation(),
          wayland->Target().Identity().surface, wayland->Target().Identity().drawable,
          wayland->Target().Identity().presentationGeneration,
          wayland->Target().Identity().swapchainGeneration,
          wayland->Target().Identity().executionContext.contextGeneration, surfaceFacts));
    }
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

  // Transfer exact terminal producer evidence to the surviving platform owner. The RenderManager
  // query succeeds only after renderer destruction, physical slot reconciliation, mailbox drain,
  // and removal of its current output authorization. The physical/runtime identities keep this
  // evidence scoped to the exact still-active output; it grants no video or presentation authority.
  const auto terminalQualification =
      renderManager.TerminalVideoProducerHandoffQualification();
  const auto terminalPresentation = GetPresentationTargetAuthority().Snapshot();
  if (terminalQualification && terminalPresentation.active &&
      terminalPresentation.active->AdmitsNewUse() && m_runtimeController)
  {
    auto* const terminalRuntime = m_runtimeController->FindCommittedRuntimeForPresentationTarget(
        terminalPresentation.active->generation, terminalPresentation.active->identity);
    const auto* const terminalVideo = terminalRuntime ? terminalRuntime->VideoGraph() : nullptr;
    const bool producerClosed =
        terminalRuntime && !terminalRuntime->IsVideoFrameExpected() &&
        !terminalRuntime->PresentedVideoSourceIdentity() &&
        (!terminalVideo ||
         (!terminalVideo->IsAcceptingNewWork() && !terminalVideo->HasPendingSubmission() &&
          !terminalVideo->ProducerTransactionMayBeActive()));
    if (producerClosed)
    {
      m_terminalVideoProducerBaselineHandoff = TerminalVideoProducerBaselineHandoff{
          {terminalPresentation.active->generation, terminalPresentation.active->identity},
          terminalRuntime->OwnerInstanceIdentity(), terminalRuntime->Generation(),
          *terminalQualification};
      CLog::Log(LOGINFO,
                "VIDEO-PRODUCER-PHYSICAL-BASELINE state=OBLIGATION_RETAINED "
                "targetGeneration={} surfaceGeneration={} drawable={} runtimeOwner={} "
                "runtimeGeneration={} qualification={} graphPresent={} graphOutstanding={} "
                "videoExpected=0 currentSource=NONE",
                terminalPresentation.active->generation.value,
                terminalPresentation.active->identity.surface.generation,
                terminalPresentation.active->identity.drawable.value,
                terminalRuntime->OwnerInstanceIdentity().value, terminalRuntime->Generation(),
                *terminalQualification, terminalVideo != nullptr,
                terminalVideo && terminalVideo->HasOutstandingOwnership());
    }
  }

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

  // VideoPlayer::PreInit is an owner-thread entry point, and may run after the Wayland
  // presentation callback has queued exact first-present evidence but before the next ordinary
  // BeginRender consumes it. Reconcile only that existing feedback inbox before resolving PTA's
  // physical ACTIVE owner. This does not promote from execution-current state or synthesize
  // evidence; CommitPresentedInitialOutputActivation still requires the matching PRESENTED
  // transaction. If feedback is absent, discarded, stale, or mismatched, the exact lookup below
  // remains fail-closed.
  ConsumeNativePresentationFeedback();
  if (m_runtimeController && m_runtimeController->PendingFirstPresentationOutcome())
  {
    // Consuming the inbox records the authenticated result; the controller's ordinary Progress
    // edge performs the sealed physical commit. Run that edge once only when the exact feedback
    // outcome is pending, rather than asking the resolver to accept PREPARING execution state.
    static_cast<void>(m_runtimeController->Progress());
  }

  const auto presentation = GetPresentationTargetAuthority().Snapshot();
  auto* runtime = m_runtimeController && presentation.active
                      ? m_runtimeController->FindCommittedRuntimeForPresentationTarget(
                            presentation.active->generation, presentation.active->identity)
                      : nullptr;
  if (!runtime)
  {
    const auto* const executionRuntime = m_runtimeController
                                            ? m_runtimeController->CurrentExecutionRuntime()
                                            : nullptr;
    const auto runtimeTargetIdentity = executionRuntime
        ? executionRuntime->OutputPresentationTargetIdentity()
        : KODI::VIDEO::PresentationTargetIdentity{};
    const auto* const executionWayland = executionRuntime ? executionRuntime->WaylandTarget() : nullptr;
    const bool executionWaylandReady = executionWayland && executionWayland->Target().IsReady();
    const auto* const realizedTarget = executionWaylandReady
                                           ? &executionWayland->Target().Identity()
                                           : nullptr;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=RUNTIME_LOOKUP present=0 reason=NO_EXACT_ACTIVE_OWNER "
              "activePresent={} activeGeneration={} activeSurface={} activeDrawable={} "
              "activeLifecycle={} activeUseAdmission={} preparingPresent={} preparingGeneration={} "
              "preparingSurface={} preparingDrawable={} retiringPresent={} retiringGeneration={} "
              "controllerPresent={} controllerState={} controllerGeneration={} "
              "executionOwner={} executionRuntimeGeneration={} executionRuntimeState={} "
              "executionTargetGeneration={} executionTargetSurface={} executionTargetDrawable={} "
              "executionWaylandReady={} realizedPresentationGeneration={} "
              "realizedSwapchainGeneration={} realizedSurface={} realizedDrawable={} "
              "stagedRuntimePresent={}",
              presentation.active.has_value(),
              presentation.active ? presentation.active->generation.value : 0,
              presentation.active ? presentation.active->identity.surface.generation : 0,
              presentation.active ? presentation.active->identity.drawable.value : 0,
              presentation.active ? static_cast<int>(presentation.active->lifecycle) : -1,
              presentation.active ? static_cast<int>(presentation.active->useAdmission) : -1,
              presentation.preparing.has_value(),
              presentation.preparing ? presentation.preparing->generation.value : 0,
              presentation.preparing ? presentation.preparing->identity.surface.generation : 0,
              presentation.preparing ? presentation.preparing->identity.drawable.value : 0,
              presentation.retiring.has_value(),
              presentation.retiring ? presentation.retiring->generation.value : 0,
              m_runtimeController != nullptr,
              m_runtimeController ? RuntimeControllerStateName(m_runtimeController->CurrentState())
                                  : "NO_CONTROLLER",
              m_runtimeController ? m_runtimeController->RuntimeInstanceGeneration() : 0,
              executionRuntime ? executionRuntime->OwnerInstanceIdentity().value : 0,
              executionRuntime ? executionRuntime->Generation() : 0,
              executionRuntime ? static_cast<int>(executionRuntime->State()) : -1,
              executionRuntime ? executionRuntime->OutputPresentationTargetGeneration() : 0,
              executionRuntime ? runtimeTargetIdentity.surface.generation : 0,
              executionRuntime ? runtimeTargetIdentity.drawable.value : 0,
              executionWaylandReady,
              realizedTarget ? realizedTarget->presentationGeneration : 0,
              realizedTarget ? realizedTarget->swapchainGeneration : 0,
              realizedTarget ? realizedTarget->surface.generation : 0,
              realizedTarget ? realizedTarget->drawable.value : 0,
              m_runtimeController && m_runtimeController->StagedExecutionRuntime() != nullptr);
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

  const bool admitted = AdmitNativeVideo(
      m_videoProducerRequestForTesting.value_or(VulkanLibplaceboProducerBundleRequest{}),
      renderManager);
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
      const auto domain = KODI::VIDEO::ExpectedVideoGuiDomainContract(
          staged->intent.desiredEncoding, staged->intent.desiredMode);
      const bool outputMatchesIntent =
          domain && desiredOutput && KODI::VIDEO::IsVideoColorOutputStateValid(*desiredOutput) &&
          desiredOutput->encoding == domain->targetEncoding &&
          desiredOutput->mode == domain->outputMode &&
          m_runtimeRecipe.outputPolicy.authorityIdentity ==
              staged->intent.outputPolicyAuthorityIdentity &&
          m_runtimeRecipe.outputPolicy.generation == staged->intent.outputPolicyGeneration &&
          m_runtimeRecipe.outputPolicy.encoding == domain->surfaceEncoding;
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
        const auto expectedCompositionMode =
            domain && domain->imageDescriptionResourceRequired
                ? KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                : KODI::RENDERING::VULKAN::VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
        // SDR_DIRECT has no separately prepared GUI composite participant:
        // BuildGuiCompositePreparationRequest() deliberately returns none for it, and the GUI
        // layer is composed directly by the candidate's own SDR composition graph. Its readiness
        // is that graph's exact target preparation, not a participant request.
        if (domain && domain->guiEncoding == KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT &&
            !guiRequest)
        {
          candidateGuiReady = guiTarget && guiTarget->IsValid() &&
                              guiTarget->mode == expectedCompositionMode &&
                              guiTarget->poolGeneration != 0;
          CLog::Log(candidateGuiReady ? LOGINFO : LOGWARNING,
                    "VULKAN-VIDEO-PREPARE-INTENT stage=SDR_DIRECT_GUI ready={} targetValid={} "
                    "mode={} pool={}",
                    candidateGuiReady, guiTarget && guiTarget->IsValid(),
                    guiTarget ? static_cast<int>(guiTarget->mode) : -1,
                    guiTarget ? guiTarget->poolGeneration : 0);
        }
        else if (domain && guiTarget && guiTarget->IsValid() &&
            guiTarget->mode == expectedCompositionMode &&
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

      const bool armRequested = outputMatchesIntent && candidateGuiReady;
      KODI::VIDEO::OutputOwnerBindingStatus ownerBinding{
          KODI::VIDEO::OutputOwnerBindingStatus::INVALID};
      if (armRequested)
      {
        // The SDR_DIRECT candidate graph's GUI owner is reported by RenderManager while it
        // drains the exact candidate command (DrainOutputShadowMailbox). At this callback the
        // shadow's current command is not yet that candidate command, so validating a direct GUI
        // owner here is refused and would block arming. Register runtime output owners only.
        const std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> directGuiOwner;
        // A prepared video candidate's adapter command can open the exact coordinator
        // transition without going through CommitRuntimeOutputCandidate(). Publish the
        // candidate's already-realized runtime output and direct GUI owners after exact
        // correlation has been bound and before RenderManager reports metadata readiness. These
        // resource facts do not publish physical authority or settle the SDR surface reservation.
        ownerBinding = renderManager.RegisterVulkanRuntimeOutputOwnersCandidate(
            correlation, staged->candidateOwner, directGuiOwner);
      }
      const bool ownerBindingAccepted =
          ownerBinding == KODI::VIDEO::OutputOwnerBindingStatus::BOUND ||
          ownerBinding == KODI::VIDEO::OutputOwnerBindingStatus::DUPLICATE ||
          ownerBinding == KODI::VIDEO::OutputOwnerBindingStatus::NOT_REQUIRED ||
          ownerBinding == KODI::VIDEO::OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
      const bool armAccepted = armRequested && ownerBindingAccepted &&
          m_runtimeController->ArmStagedCandidateForPresentation(binding);
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
            armAccepted ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
            armAccepted ? 1 : !outputMatchesIntent ? 2 : !candidateGuiReady ? 3 : 4,
            static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputReason::CANDIDATE_ARM),
            {KODI::UTILS::NextFlightDiagnosticIdentity(), staged->intent.intentGeneration,
             staged->candidateOwner.value, staged->candidateRuntimeGeneration,
             binding.intent.presentationTargetGeneration.value,
             binding.intent.presentationTargetIdentity.drawable.value,
             correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
             authorization.identity.epoch, authorization.identity.sequence,
             authorization.identity.timelineGeneration,
             static_cast<uint64_t>(outputMatchesIntent) |
                 (static_cast<uint64_t>(candidateGuiReady) << 1U) |
                 (static_cast<uint64_t>(armRequested) << 2U)});
      if (armAccepted)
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
          "correlation={}:{} outputMatchesIntent={} domain={} ownerBindingStatus={}",
          staged->candidateOwner.value, staged->candidateRuntimeGeneration,
          correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
          outputMatchesIntent, domain ? static_cast<int>(domain->surfaceEncoding) : -1,
          static_cast<int>(ownerBinding));
      return;
    }
  }

  // A coordinator re-delivery of the correlation the staged candidate is already armed with
  // (a later frame presented while that exact transition is pending) is not a new transition.
  // Re-deriving the recipe from that frame would treat the armed preparation intent as stale,
  // clear it and revoke the candidate that owns the transition.
  if (m_runtimeController)
  {
    const auto armed = m_runtimeController->StagedPreparationObservation();
    const auto* const armedRuntime = m_runtimeController->StagedExecutionRuntime();
    if (armed && armed->armState == VulkanRuntimePresentationArmState::ARMED && armedRuntime &&
        armedRuntime->OutputTransitionProvenance() == correlation &&
        m_runtimeRecipe.outputTransitionCorrelation == correlation)
      return;
  }

  if (!UpdateRuntimeRecipeForVideoOutputTransition(correlation, desiredOutput,
                                                   authorization.identity))
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "WAYLAND-VULKAN output transition recipe remains pending coordinator_lifetime={} "
        "transition={}",
        correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration);
}
} // namespace KODI::WINDOWING::WAYLAND
