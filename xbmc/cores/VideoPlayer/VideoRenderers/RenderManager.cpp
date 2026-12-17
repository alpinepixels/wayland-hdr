/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderManager.h"
#include "utils/FlightOwnerCausality.h"
#include "utils/RenderEligibilityDiagnostics.h"

#include "RenderFlushTransaction.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboScalerPresets.h"
#include "cores/VideoPlayer/VideoScanPresentationPolicy.h"
#include "cores/VideoPlayer/VideoScanPresentationPolicyAdapter.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"

#include <atomic>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>

/* to use the same as player */
#include "../VideoPlayer/DVDClock.h"
#include "RenderFactory.h"
#include "RenderFlags.h"
#include "PresentationCadenceTrace.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPresentationPolicy.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputWaitPolicy.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/capture/CaptureBlit.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/GraphicsSessionAuthority.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "rendering/RenderSystem.h"
#include "utils/FlightRecorder.h"
#include "windowing/GraphicContext.h"
#include "windowing/GuiSdrPeakLuminance.h"
#include "windowing/WinSystem.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeinfo>

namespace
{
// A predecessor must be older in both ticket and source order, within the same
// execution and output lineage. Callers retain their own live authority, policy,
// permit and retirement checks; this comparison grants no ownership.
bool IsOrderedPresentationWorkLineage(const KODI::VIDEO::VideoPresentationWorkTicket& a,
                                      const KODI::VIDEO::VideoPresentationWorkTicket& b)
{
  return a.identity.value < b.identity.value && a.source.epoch == b.source.epoch &&
         a.source.sequence < b.source.sequence && a.timelineGeneration == b.timelineGeneration &&
         a.rendererLifecycleGeneration == b.rendererLifecycleGeneration &&
         a.rendererExecutionGeneration == b.rendererExecutionGeneration &&
         a.runtimeOwnerIdentity == b.runtimeOwnerIdentity &&
         a.runtimeGeneration == b.runtimeGeneration &&
         a.executionContextGeneration == b.executionContextGeneration &&
         a.presentationTargetGeneration == b.presentationTargetGeneration &&
         a.presentationTargetIdentity == b.presentationTargetIdentity &&
         a.outputPolicyAuthorityIdentity == b.outputPolicyAuthorityIdentity &&
         a.outputPolicyGeneration == b.outputPolicyGeneration;
}

bool HasSamePresentationWorkPolicy(const KODI::VIDEO::VideoPresentationWorkTicket& a,
                                   const KODI::VIDEO::VideoPresentationWorkTicket& b)
{
  return a.rendererPolicyGeneration == b.rendererPolicyGeneration &&
         a.displayPolicyGeneration == b.displayPolicyGeneration &&
         a.settingsPolicyGeneration == b.settingsPolicyGeneration;
}

// Compare the real decoded timing and semantic input, not the source sequence
// alone: QUEUED insertion is ordered by PTS. Both the pre-admission picture
// and the materialized SUBMITTING frame must satisfy this same predicate.
template<typename Head, typename Input>
bool IsRoutineSelectionTailInput(const Head& head,
                                 const Input& input,
                                 const KODI::VIDEO::VideoColorPolicyResult& policy)
{
  using namespace KODI::VIDEO;
  const auto& a = head.sourceDisplayGeometry;
  const auto& b = input.sourceDisplayGeometry;
  const bool sdr = head.sourceColorState.classification == VideoSourceClassification::SDR &&
                   policy.desiredOutput.mode == VideoOutputMode::SDR &&
                   policy.desiredOutput.encoding == OutputEncoding::SDR_BT709;
  const bool hdr10 = head.sourceColorState.classification == VideoSourceClassification::HDR10 &&
                     input.sourceColorState.classification == VideoSourceClassification::HDR10 &&
                     head.colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                     head.colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                     policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                     policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  return input.identity.IsPresentationAdmissible() &&
         input.identity.epoch == head.identity.epoch &&
         input.identity.timelineGeneration == head.identity.timelineGeneration &&
         input.identity.sequence > head.identity.sequence &&
         std::isfinite(input.pts) && input.pts != DVD_NOPTS_VALUE &&
         std::isfinite(head.pts) && head.pts != DVD_NOPTS_VALUE && input.pts > head.pts &&
         (sdr || hdr10) &&
         input.sourceScanState.scan == VideoSourceScanType::PROGRESSIVE &&
         input.executionScanState.scan == VideoSourceScanType::PROGRESSIVE &&
         HasSameSemanticSourceState(head.sourceColorState, input.sourceColorState) &&
         HasSameQualifiedPhysicalOutput(head.colorPolicy.desiredOutput, policy.desiredOutput) &&
         head.colorPolicy.rendererGeneration == policy.rendererGeneration &&
         head.colorPolicy.displayGeneration == policy.displayGeneration &&
         head.colorPolicy.settingsGeneration == policy.settingsGeneration &&
         head.colorPolicy.disposition == policy.disposition &&
         head.colorPolicy.execution == policy.execution &&
         head.colorPolicy.safeFallbackExecution == policy.safeFallbackExecution &&
         head.sourceScanState == input.sourceScanState &&
         head.executionScanState == input.executionScanState &&
         head.sourceTemporalState == input.sourceTemporalState && head.stereoMode == input.stereoMode &&
         a.sampleAspectRatio.numerator == b.sampleAspectRatio.numerator &&
         a.sampleAspectRatio.denominator == b.sampleAspectRatio.denominator &&
         a.sampleAspectRatio.origin == b.sampleAspectRatio.origin &&
         a.streamDisplayAspect == b.streamDisplayAspect &&
         a.streamDisplayAspectOrigin == b.streamDisplayAspectOrigin &&
         a.forcedDisplayAspect == b.forcedDisplayAspect &&
         a.orientationDegrees == b.orientationDegrees && a.orientationOrigin == b.orientationOrigin;
}

// O3B.1 is opt-in, rate-limited diagnostic observation only. It never affects
// output authorization, scheduling, playback, or the current Media Info model.
[[nodiscard]] bool MediaInfoO3B1SampleDue() noexcept
{
  static const bool enabled = [] {
    const char* value = std::getenv("KODI_MEDIAINFO_O3B1");
    return value && value[0] == '1' && value[1] == '\0';
  }();
  if (!enabled)
    return false;
  using Clock = std::chrono::steady_clock;
  static std::atomic<std::int64_t> nextLogNs{0};
  static std::atomic<unsigned> count{0};
  const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                       Clock::now().time_since_epoch()).count();
  auto next = nextLogNs.load(std::memory_order_relaxed);
  if (now < next ||
      !nextLogNs.compare_exchange_strong(next, now + 5000000000LL,
                                         std::memory_order_relaxed))
    return false;
  return count.fetch_add(1, std::memory_order_relaxed) < 24;
}

KODI::VIDEO::DolbyVisionReshapePreference GetP81RouteOverride()
{
  // RenderManager rebuilds policy snapshots per picture. The process environment is immutable
  // during playback, so parse and report this diagnostic override only once.
  static const auto preference = [] {
    const char* const value = std::getenv("KODI_DV81_ROUTE");
    const std::string requested = value ? value : "auto";
    const auto parsed = KODI::VIDEO::ParseP81RouteOverride(requested);
    const char* const route =
        parsed == KODI::VIDEO::DolbyVisionReshapePreference::AUTO
            ? "EXISTING_POLICY"
        : parsed == KODI::VIDEO::DolbyVisionReshapePreference::SKIP
            ? "OPTIONAL_SKIP_DIRECT_PQ"
        : parsed == KODI::VIDEO::DolbyVisionReshapePreference::APPLY
            ? "OPTIONAL_APPLY_COLOR_PROCESSOR_REQUIRED"
            : "REJECT_P81_INVALID_OVERRIDE";
    if (parsed == KODI::VIDEO::DolbyVisionReshapePreference::INVALID)
      CLog::LogF(LOGERROR, "DV81-ROUTE requested={} configuredRoute={}", requested, route);
    else
      CLog::LogF(LOGINFO, "DV81-ROUTE requested={} configuredRoute={}", requested, route);
    return parsed;
  }();
  return preference;
}

const char* Vd5SubmissionResultName(CRenderManager::PictureSubmissionResult result)
{
  using Result = CRenderManager::PictureSubmissionResult;
  switch (result)
  {
    case Result::ACCEPTED: return "ACCEPTED";
    case Result::ALREADY_SATISFIED: return "ALREADY_SATISFIED";
    case Result::ADMISSION_CLOSED: return "ADMISSION_CLOSED";
    case Result::INVALID_IDENTITY: return "INVALID_IDENTITY";
    case Result::INVALID_SOURCE_COLOR_STATE: return "INVALID_SOURCE_COLOR_STATE";
    case Result::STALE_COLOR_POLICY: return "STALE_COLOR_POLICY";
    case Result::COLOR_POLICY_REJECTED: return "COLOR_POLICY_REJECTED";
    case Result::QUALIFIED_EXECUTION_REJECTED: return "QUALIFIED_EXECUTION_REJECTED";
    case Result::FIELD_EXECUTION_UNQUALIFIED: return "FIELD_EXECUTION_UNQUALIFIED";
    case Result::INCONSISTENT_COLOR_POLICY: return "INCONSISTENT_COLOR_POLICY";
    case Result::INVALID_COLOR_RENDER_REQUEST: return "INVALID_COLOR_RENDER_REQUEST";
    case Result::STALE_RESERVATION: return "STALE_RESERVATION";
    case Result::BACKEND_CAPACITY_BLOCKED: return "BACKEND_CAPACITY_BLOCKED";
    case Result::GRAPH_OPERATION_BUSY: return "GRAPH_OPERATION_BUSY";
    case Result::RUNTIME_PREPARATION_PENDING: return "RUNTIME_PREPARATION_PENDING";
    case Result::RUNTIME_TRANSITION_PENDING: return "RUNTIME_TRANSITION_PENDING";
    case Result::BACKEND_REJECTED: return "BACKEND_REJECTED";
    case Result::ONE_SHOT_ORDER_REJECTED: return "ONE_SHOT_ORDER_REJECTED";
    case Result::PRESENTATION_AUTHORIZATION_REVOKED: return "PRESENTATION_AUTHORIZATION_REVOKED";
    case Result::OWNERSHIP_TRANSITION_REJECTED: return "OWNERSHIP_TRANSITION_REJECTED";
  }
  return "UNKNOWN";
}

bool UsesQualifiedPresentationDrawContract(const CBaseRenderer* renderer)
{
  return dynamic_cast<const CRendererLibplacebo*>(renderer) != nullptr;
}

bool IsSameCanonicalIdleSdrIntent(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& existing,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& requested)
{
  using namespace KODI::VIDEO;
  return existing.authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
         requested.authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
         !existing.preparation && !requested.preparation && !existing.guiPreparation &&
         !requested.guiPreparation &&
         HasSameQualifiedPhysicalAuthorization(existing.authorization, requested.authorization) &&
         HasSameQualifiedOutputPolicyContract(existing.policy, requested.policy);
}

bool OutputImageDescriptionPreparationAuthorityAdvanced(
    const std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>& lastPreparation,
    const std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>& stableOutputCommand,
    uint64_t collectorQualificationGeneration)
{
  return !lastPreparation || !stableOutputCommand ||
         lastPreparation->collectorQualificationGeneration != collectorQualificationGeneration;
}

bool IsNotOlderThanNativeSubmissionFrontier(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& frontier)
{
  if (!frontier)
    return true;

  // Ticket values are minted monotonically by RenderManager and are never reset by a timeline
  // change. They provide cross-timeline issue order; source identity orders work only within the
  // same timeline. Equal identity is permitted only for the same exact ticket, which allows an
  // explicitly re-reserved current frame (pause/repaint) after its previous attempt is resolved.
  if (ticket.identity.value < frontier->identity.value)
    return false;
  if (ticket.identity.value == frontier->identity.value)
    return ticket == *frontier;
  if (ticket.timelineGeneration != frontier->timelineGeneration)
    return true;
  if (ticket.source.epoch != frontier->source.epoch)
    return ticket.source.epoch > frontier->source.epoch;
  return ticket.source.sequence >= frontier->source.sequence;
}

KODI::VIDEO::PresentationTargetAuthority& LegacyTestPresentationTargetAuthority()
{
  static thread_local KODI::VIDEO::PresentationTargetAuthority authority;
  return authority;
}

} // unnamed namespace
#include <vector>
#include <cstdlib>

// Output-transition diagnostic probes (added during the Nov 2026 HDR<->SDR live-switch
// investigation, review item 5e). Each logs the first failing predicate on a path that
// otherwise fails silently, so one flight identifies the blocker. Compiled out by default;
// configure with -DKODI_OUTPUT_TRANSITION_DIAGNOSTICS to enable them for a diagnostic flight.
// Probes in this file:
//   OUTPUT-AUTHORITY-OWNER-PROBE      candidate authorization mailbox commit: whether the transition was
//                                  committed/correlated and which metadata/GUI preparation it
//                                  carried (diagnosed owner bindings never reaching mark-ready).
//   OUTPUT-AUTHORITY-OWNER kind=METADATA  status returned by ReportMetadataOwnerReady for a
//                                  candidate (OutputOwnerBindingStatus).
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


using namespace std::chrono_literals;

namespace
{
template<typename Action>
class ScopeExit
{
public:
  explicit ScopeExit(Action action) : m_action(std::move(action)) {}

  ScopeExit(const ScopeExit&) = delete;
  ScopeExit& operator=(const ScopeExit&) = delete;

  ~ScopeExit() noexcept
  {
    if (m_active)
      m_action();
  }

  void Release() noexcept { m_active = false; }

private:
  Action m_action;
  bool m_active{true};
};

constexpr uint8_t OUTPUT_AUTHORITY_QUALIFICATION_EXHAUSTED = 1U << 0;
constexpr uint8_t OUTPUT_AUTHORITY_MAILBOX_EXHAUSTED = 1U << 1;

const char* ToString(RendererExecutionBindStatus status)
{
  switch (status)
  {
    case RendererExecutionBindStatus::ACCEPTED: return "ACCEPTED";
    case RendererExecutionBindStatus::STALE_CONTEXT: return "STALE_CONTEXT";
    case RendererExecutionBindStatus::CONTAINED: return "CONTAINED";
    case RendererExecutionBindStatus::BACKEND_LOST: return "BACKEND_LOST";
  }
  return "UNKNOWN";
}

const char* ToString(KODI::VIDEO::VideoOutputPreparationStatus status)
{
  using KODI::VIDEO::VideoOutputPreparationStatus;
  switch (status)
  {
    case VideoOutputPreparationStatus::VALID: return "VALID";
    case VideoOutputPreparationStatus::INVALID_AUTHORIZATION: return "INVALID_AUTHORIZATION";
    case VideoOutputPreparationStatus::INVALID_OUTPUT_STATE: return "INVALID_OUTPUT_STATE";
    case VideoOutputPreparationStatus::MISSING_SURFACE: return "MISSING_SURFACE";
    case VideoOutputPreparationStatus::MISSING_OUTPUT_METADATA:
      return "MISSING_OUTPUT_METADATA";
    case VideoOutputPreparationStatus::MISSING_RENDER_TARGET: return "MISSING_RENDER_TARGET";
    case VideoOutputPreparationStatus::MISSING_GUI: return "MISSING_GUI";
    case VideoOutputPreparationStatus::INCOMPLETE_SURFACE: return "INCOMPLETE_SURFACE";
    case VideoOutputPreparationStatus::INCOMPLETE_OUTPUT_METADATA:
      return "INCOMPLETE_OUTPUT_METADATA";
    case VideoOutputPreparationStatus::INCOMPLETE_RENDER_TARGET:
      return "INCOMPLETE_RENDER_TARGET";
    case VideoOutputPreparationStatus::INCOMPLETE_GUI: return "INCOMPLETE_GUI";
    case VideoOutputPreparationStatus::UNSUPPORTED_SURFACE: return "UNSUPPORTED_SURFACE";
    case VideoOutputPreparationStatus::UNSUPPORTED_OUTPUT_METADATA:
      return "UNSUPPORTED_OUTPUT_METADATA";
    case VideoOutputPreparationStatus::UNSUPPORTED_RENDER_TARGET:
      return "UNSUPPORTED_RENDER_TARGET";
    case VideoOutputPreparationStatus::UNSUPPORTED_GUI: return "UNSUPPORTED_GUI";
    case VideoOutputPreparationStatus::STALE_RENDER_TARGET: return "STALE_RENDER_TARGET";
    case VideoOutputPreparationStatus::WAITING_CURRENT_RENDER_TARGET:
      return "WAITING_CURRENT_RENDER_TARGET";
    case VideoOutputPreparationStatus::INCOHERENT_FACTS: return "INCOHERENT_FACTS";
    case VideoOutputPreparationStatus::STATIC_METADATA_UNSUPPORTED:
      return "STATIC_METADATA_UNSUPPORTED";
    case VideoOutputPreparationStatus::NATIVE_HLG_UNSUPPORTED:
      return "NATIVE_HLG_UNSUPPORTED";
  }
  return "UNKNOWN";
}

const char* ToString(KODI::VIDEO::OutputPreparationComponentMask components)
{
  switch (static_cast<uint8_t>(components))
  {
    case 0: return "NONE";
    case 1: return "SURFACE";
    case 2: return "OUTPUT_METADATA";
    case 3: return "SURFACE|OUTPUT_METADATA";
    case 4: return "RENDER_TARGET";
    case 5: return "SURFACE|RENDER_TARGET";
    case 6: return "OUTPUT_METADATA|RENDER_TARGET";
    case 7: return "SURFACE|OUTPUT_METADATA|RENDER_TARGET";
    case 8: return "GUI";
    case 9: return "SURFACE|GUI";
    case 10: return "OUTPUT_METADATA|GUI";
    case 11: return "SURFACE|OUTPUT_METADATA|GUI";
    case 12: return "RENDER_TARGET|GUI";
    case 13: return "SURFACE|RENDER_TARGET|GUI";
    case 14: return "OUTPUT_METADATA|RENDER_TARGET|GUI";
    case 15: return "SURFACE|OUTPUT_METADATA|RENDER_TARGET|GUI";
  }
  return "INVALID";
}

bool HasSameOutputAdapterPreparation(
    const KODI::VIDEO::VideoOutputAdapterPreparation& left,
    const KODI::VIDEO::VideoOutputAdapterPreparation& right)
{
  return left.surface.generation == right.surface.generation &&
         left.surface.encoding == right.surface.encoding &&
         left.surface.channelDepth == right.surface.channelDepth &&
         left.surface.range == right.surface.range &&
         left.surface.nativeHlg == right.surface.nativeHlg &&
         left.metadata.generation == right.metadata.generation &&
         left.metadata.encoding == right.metadata.encoding &&
         left.metadata.primaries == right.metadata.primaries &&
         left.metadata.transfer == right.metadata.transfer &&
         left.metadata.range == right.metadata.range &&
         left.metadata.staticMetadata == right.metadata.staticMetadata &&
         left.metadata.nativeHlg == right.metadata.nativeHlg &&
         left.metadata.preparedResourceGeneration ==
             right.metadata.preparedResourceGeneration &&
         left.metadata.kind == right.metadata.kind &&
         left.metadata.retainedRuntimeMetadata == right.metadata.retainedRuntimeMetadata &&
         left.target.generation == right.target.generation &&
         left.target.executionContextGeneration == right.target.executionContextGeneration &&
         left.target.encoding == right.target.encoding && left.target.range == right.target.range &&
         left.target.allocationWidth == right.target.allocationWidth &&
         left.target.allocationHeight == right.target.allocationHeight &&
         left.target.format == right.target.format &&
         left.target.nativeHlg == right.target.nativeHlg &&
         left.gui.generation == right.gui.generation && left.gui.encoding == right.gui.encoding &&
         left.gui.sdrReferenceWhiteNits == right.gui.sdrReferenceWhiteNits &&
         left.gui.range == right.gui.range && left.gui.nativeHlg == right.gui.nativeHlg &&
         left.gui.preparedResourceGeneration == right.gui.preparedResourceGeneration;
}

// GUI resource ownership participates in the immutable active-output tuple,
// but acquiring/replacing that participant is not by itself an adapter/output
// environment replacement. The existing Phase-8 equivalent-successor route
// commits a READY GUI participant against the unchanged surface/image output.
// This predicate deliberately excludes every GUI fact: if any surface,
// metadata or render-target fact differs, the ordinary physical output
// replacement path remains mandatory.
bool HasSameNonGuiOutputAdapterPreparation(
    const KODI::VIDEO::VideoOutputAdapterPreparation& left,
    const KODI::VIDEO::VideoOutputAdapterPreparation& right)
{
  return left.surface.generation == right.surface.generation &&
         left.surface.encoding == right.surface.encoding &&
         left.surface.channelDepth == right.surface.channelDepth &&
         left.surface.range == right.surface.range &&
         left.surface.nativeHlg == right.surface.nativeHlg &&
         left.metadata.generation == right.metadata.generation &&
         left.metadata.encoding == right.metadata.encoding &&
         left.metadata.primaries == right.metadata.primaries &&
         left.metadata.transfer == right.metadata.transfer &&
         left.metadata.range == right.metadata.range &&
         left.metadata.staticMetadata == right.metadata.staticMetadata &&
         left.metadata.nativeHlg == right.metadata.nativeHlg &&
         left.metadata.preparedResourceGeneration ==
             right.metadata.preparedResourceGeneration &&
         left.metadata.kind == right.metadata.kind &&
         left.metadata.retainedRuntimeMetadata == right.metadata.retainedRuntimeMetadata &&
         left.target.executionContextGeneration == right.target.executionContextGeneration &&
         left.target.encoding == right.target.encoding && left.target.range == right.target.range &&
         left.target.allocationWidth == right.target.allocationWidth &&
         left.target.allocationHeight == right.target.allocationHeight &&
         left.target.format == right.target.format &&
         left.target.nativeHlg == right.target.nativeHlg;
}

// Per-frame presentation identity is intentionally absent: this predicate
// answers whether a later frame can continue the already-qualified physical
// output lifetime. A missing predecessor preparation can be enriched once
// producer facts arrive; a prepared predecessor may only change its GUI
// participant without a physical replacement. The target generation remains
// exact in VideoOutputAdapterPreparation and is handed to frame processing,
// but it qualifies one frame-local T publication; it is not a new persistent
// surface/metadata/runtime output lifetime. A different T generation may still
// require a stable-authority update below, without revoking the physical
// coordinator or its active owner.
bool HasSameStableOutputAuthority(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& active,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& candidate)
{
  if (!KODI::VIDEO::HasSameQualifiedOutputPolicyContract(active.policy, candidate.policy))
    return false;
  if (!active.preparation)
    return true;
  if (!candidate.preparation)
  {
    // A newly selected frame may not have produced exact T/adapter facts yet.
    // Absence is not evidence that the persistent output contract changed;
    // policy/environment differences and explicit authority revocations are
    // handled independently. Keep the last qualified physical authority until
    // this frame supplies a comparable preparation or a real invalidation.
    return true;
  }
  return HasSameNonGuiOutputAdapterPreparation(*active.preparation, *candidate.preparation) ||
         KODI::VIDEO::IsCandidateMetadataResourceOnlyFrameAdvance(active, candidate);
}

void RecordRendererComparisonRenderBoundary(
    KODI::UTILS::FlightEvent event,
    uint16_t result,
    const VideoPictureIdentity& source,
    const RenderFrameHandle& handle,
    double pts,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
    uint64_t rendererExecutionGeneration)
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  const bool completed = event == KODI::UTILS::FlightEvent::SPAN_END;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RENDER_MANAGER, event, result,
      static_cast<uint16_t>(completed
                                ? KODI::UTILS::FlightRendererComparisonReason::
                                      RENDER_MANAGER_BACKEND_END
                                : KODI::UTILS::FlightRendererComparisonReason::
                                      RENDER_MANAGER_BACKEND_BEGIN),
      {source.epoch, source.sequence, source.timelineGeneration,
       static_cast<uint64_t>(handle.index), handle.generation, std::bit_cast<uint64_t>(pts),
       ticket ? ticket->identity.authorityGeneration : 0,
       ticket ? ticket->identity.value : 0, rendererExecutionGeneration,
       completed ? static_cast<uint64_t>(result) : 0,
       static_cast<uint64_t>(ticket.has_value()),
       KODI::UTILS::CurrentFlightApplicationIteration()});
}

const char* FirstStableOutputAuthorityDifference(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& active,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& candidate)
{
  using namespace KODI::VIDEO;
  const auto& left = active.policy;
  const auto& right = candidate.policy;
  if (!HasSameQualifiedPhysicalOutput(left.desiredOutput, right.desiredOutput))
    return "POLICY_DESIRED_OUTPUT";
  if (left.rendererGeneration != right.rendererGeneration)
    return "POLICY_RENDERER_GENERATION";
  if (left.displayGeneration != right.displayGeneration)
    return "POLICY_DISPLAY_GENERATION";
  if (left.settingsGeneration != right.settingsGeneration)
    return "POLICY_SETTINGS_GENERATION";
  if (left.execution != right.execution)
    return "POLICY_EXECUTION";
  if (left.safeFallbackExecution != right.safeFallbackExecution)
    return "POLICY_SAFE_FALLBACK";
  if (left.outputEnvironment.has_value() != right.outputEnvironment.has_value())
    return "OUTPUT_ENVIRONMENT_PRESENCE";
  if (left.outputEnvironment && right.outputEnvironment)
  {
    if (!KODI::VIDEO::HasSameOutputEnvironmentDisplayFacts(*left.outputEnvironment,
                                                            *right.outputEnvironment))
      return "OUTPUT_ENVIRONMENT_DISPLAY_FACTS";
    if (!KODI::VIDEO::HasSameOutputEnvironmentPolicyFacts(*left.outputEnvironment,
                                                          *right.outputEnvironment))
      return "OUTPUT_ENVIRONMENT_POLICY_FACTS";
  }
  if (active.preparation.has_value() != candidate.preparation.has_value())
    return "ADAPTER_PREPARATION_PRESENCE";
  if (!active.preparation)
    return "NONE";

  const auto& a = *active.preparation;
  const auto& b = *candidate.preparation;
  if (a.surface.generation != b.surface.generation)
    return "SURFACE_RESOURCE_GENERATION";
  if (a.surface.encoding != b.surface.encoding || a.surface.channelDepth != b.surface.channelDepth ||
      a.surface.range != b.surface.range || a.surface.nativeHlg != b.surface.nativeHlg)
    return "SURFACE_CONTRACT";
  if (a.metadata.generation != b.metadata.generation)
    return "METADATA_SEMANTIC_GENERATION";
  if (a.metadata.preparedResourceGeneration != b.metadata.preparedResourceGeneration)
    return "METADATA_RESOURCE_GENERATION";
  if (a.metadata.encoding != b.metadata.encoding || a.metadata.primaries != b.metadata.primaries ||
      a.metadata.transfer != b.metadata.transfer || a.metadata.range != b.metadata.range ||
      a.metadata.staticMetadata != b.metadata.staticMetadata ||
      a.metadata.nativeHlg != b.metadata.nativeHlg || a.metadata.kind != b.metadata.kind)
    return "METADATA_CONTRACT";
  if (a.target.generation != b.target.generation)
    return "FRAME_LOCAL_TARGET_GENERATION";
  if (a.target.executionContextGeneration != b.target.executionContextGeneration)
    return "TARGET_EXECUTION_CONTEXT";
  if (a.target.encoding != b.target.encoding || a.target.range != b.target.range ||
      a.target.allocationWidth != b.target.allocationWidth ||
      a.target.allocationHeight != b.target.allocationHeight || a.target.format != b.target.format ||
      a.target.nativeHlg != b.target.nativeHlg)
    return "TARGET_ENVIRONMENT";
  return "UNKNOWN_COMPONENT";
}

uint16_t StableOutputDifferenceCode(std::string_view difference)
{
  static constexpr std::array<std::string_view, 21> names{
      "POLICY_DESIRED_OUTPUT", "POLICY_RENDERER_GENERATION", "POLICY_DISPLAY_GENERATION",
      "POLICY_SETTINGS_GENERATION", "POLICY_EXECUTION", "POLICY_SAFE_FALLBACK",
      "OUTPUT_ENVIRONMENT_PRESENCE", "OUTPUT_ENVIRONMENT_DISPLAY_FACTS",
      "OUTPUT_ENVIRONMENT_POLICY_FACTS", "ADAPTER_PREPARATION_PRESENCE",
      "SURFACE_RESOURCE_GENERATION", "SURFACE_CONTRACT", "METADATA_SEMANTIC_GENERATION",
      "METADATA_RESOURCE_GENERATION", "METADATA_CONTRACT", "FRAME_LOCAL_TARGET_GENERATION",
      "TARGET_EXECUTION_CONTEXT", "TARGET_ENVIRONMENT", "NONE", "UNKNOWN_COMPONENT",
      "UNKNOWN"};
  for (std::size_t i = 0; i < names.size(); ++i)
    if (names[i] == difference)
      return static_cast<uint16_t>(i + 1);
  return 0;
}

bool RequiresStableOutputAuthorityUpdate(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& active,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& candidate)
{
  // The exact candidate metadata resource remains bound to the pending output.
  // Do not publish an "equivalent" command that silently swaps its owner to the
  // newer frame's unrelated resource generation.
  if (KODI::VIDEO::IsCandidateMetadataResourceOnlyFrameAdvance(active, candidate))
    return false;
  if (active.preparation.has_value() != candidate.preparation.has_value())
    return candidate.preparation.has_value();
  if (!active.preparation)
    return false;
  return !HasSameOutputAdapterEnvironment(*active.preparation, *candidate.preparation);
}

std::optional<KODI::VIDEO::OutputImageDescriptionPreparationQualificationMode>
GetOutputImageDescriptionPreparationQualification(
    const KODI::VIDEO::VideoColorPolicyResult& policy)
{
  using KODI::VIDEO::ColorExecutionDisposition;
  using KODI::VIDEO::OutputEncoding;
  using KODI::VIDEO::OutputImageDescriptionPreparationQualificationMode;
  using KODI::VIDEO::SafeFallbackExecution;

  const bool hdrSignal = policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 ||
                         policy.desiredOutput.encoding == OutputEncoding::HLG_BT2020;
  switch (policy.execution)
  {
    case ColorExecutionDisposition::DIRECT:
      if (hdrSignal)
        return OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL;
      return std::nullopt;
    case ColorExecutionDisposition::SAFE_FALLBACK:
      if (policy.safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION)
      {
        if (hdrSignal)
          return OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL;
        return std::nullopt;
      }
      if (policy.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING)
        return OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET;
      return std::nullopt;
    case ColorExecutionDisposition::QUALIFIED:
      return OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET;
    case ColorExecutionDisposition::REJECT:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<KODI::VIDEO::OutputImageDescriptionPreparationQualificationMode>
GetOutputImageDescriptionPreparationQualification(
    const KODI::VIDEO::VideoOutputPolicyContract& policy)
{
  KODI::VIDEO::VideoColorPolicyResult qualified;
  qualified.execution = policy.execution;
  qualified.safeFallbackExecution = policy.safeFallbackExecution;
  qualified.desiredOutput = policy.desiredOutput;
  return GetOutputImageDescriptionPreparationQualification(qualified);
}

struct LivePresentationPlatformObservation
{
  std::optional<KODI::WINDOWING::PresentationSurfaceIdentity> surface;
  std::optional<KODI::WINDOWING::PresentationGeometry> geometry;
  bool coherent{false};
};

LivePresentationPlatformObservation ObserveLivePresentationPlatform()
{
  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return {};

  // The platform publishes surface and geometry through separate neutral
  // getters. Double-copy and compare their generation-qualified values so a
  // publication crossing the observation cannot form a candidate.
  const auto firstSurface = winSystem->GetPresentationSurfaceIdentity();
  const auto firstGeometry = winSystem->GetPresentationGeometry();
  const auto secondSurface = winSystem->GetPresentationSurfaceIdentity();
  const auto secondGeometry = winSystem->GetPresentationGeometry();
  if (firstSurface != secondSurface || firstGeometry != secondGeometry)
    return {std::nullopt, std::nullopt, false};

  if (!firstSurface || !firstSurface->IsValid() || !firstGeometry ||
      !firstGeometry->IsValid() || !firstGeometry->drawableGeneration ||
      !firstGeometry->drawableGeneration->IsValid())
    return {.surface = firstSurface, .geometry = firstGeometry, .coherent = true};

  return {.surface = firstSurface, .geometry = firstGeometry, .coherent = true};
}

struct LivePresentationOutputObservation
{
  std::optional<KODI::VIDEO::VideoOutputContractBuildResult> build;
  bool correlated{false};
  KODI::VIDEO::PresentationTargetReadiness readiness{
      KODI::VIDEO::PresentationTargetReadiness::UNKNOWN};
  uint64_t mailboxGeneration{0};
  uint64_t qualificationGeneration{0};

  // G6 R2 runtime diagnostics only. These facts are observations of the
  // existing output authority coordinator and must never participate in authorization,
  // lifecycle, retry, generation or ownership decisions.
  bool authorityPending{false};
  int authorityPendingState{-1};
  bool authorityPendingContractsMatch{false};
  bool authorityActive{false};
  bool authorityActiveDrawable{false};
  bool authorityActiveContractsMatch{false};
};

LivePresentationOutputObservation ObserveLivePresentationOutput(
    std::mutex& authorityMutex,
    KODI::VIDEO::CurrentOutputAuthorizationMailbox& mailbox,
    KODI::VIDEO::VideoOutputAuthority& authority)
{
  LivePresentationOutputObservation result;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> command;
  {
    std::unique_lock lock(authorityMutex);
    command = mailbox.LatestCommand();
    if (!command)
      command = authority.CurrentCommand();
    if (!command || !command->preparation || !command->IsTransportValid())
      return result;

    result.mailboxGeneration = command->mailboxGeneration;
    result.qualificationGeneration = command->qualificationGeneration;
    result.build =
        KODI::VIDEO::BuildVideoOutputContracts(command->policy, *command->preparation);
    if (!result.build->IsValid())
      return result;

    const auto& coordinator = authority.Coordinator();
    const auto& pending = coordinator.GetPending();
    const auto& active = coordinator.GetActive();

    result.authorityPending = pending.has_value();
    result.authorityPendingState = pending ? static_cast<int>(pending->state) : -1;
    result.authorityPendingContractsMatch =
        pending && HasSameVideoOutputContracts(pending->contracts, result.build->contracts);
    result.authorityActive = active.has_value();
    result.authorityActiveDrawable = active && active->IsDrawable();
    result.authorityActiveContractsMatch =
        active && HasSameVideoOutputContracts(active->contracts, result.build->contracts);

    result.correlated = result.authorityPendingContractsMatch ||
                        (result.authorityActiveContractsMatch && result.authorityActiveDrawable);
  }

  if (!result.correlated)
    return result;

  if (const auto* winSystem = CServiceBroker::GetWinSystem())
  {
    switch (winSystem->ObserveQualifiedOutputPresentationReadiness(*command))
    {
      case KODI::VIDEO::QualifiedOutputPresentationReadiness::READY:
        result.readiness = KODI::VIDEO::PresentationTargetReadiness::READY;
        break;
      case KODI::VIDEO::QualifiedOutputPresentationReadiness::NOT_READY:
        result.readiness = KODI::VIDEO::PresentationTargetReadiness::NOT_READY;
        break;
      case KODI::VIDEO::QualifiedOutputPresentationReadiness::UNKNOWN:
        result.readiness = KODI::VIDEO::PresentationTargetReadiness::UNKNOWN;
        break;
    }
  }
  return result;
}

} // namespace

void CRenderManager::CClockSync::Reset()
{
  m_phaseErrors.Reset();
  m_syncOffset = 0;
  m_enabled = false;
  m_cadenceHoldEligible = false;
  m_cadenceSide = 0;
  m_policyDisplayPeriod = 0.0;
}

unsigned int CRenderManager::m_nextCaptureId = 0;

std::string CRenderManager::PresentationFrame::ToString() const
{
  const std::string boundedStereoMode = stereoMode.substr(0, 32);
  const auto details = [this, &boundedStereoMode](std::string prefix)
  {
    return StringUtils::Format(
        "{} sourceScan={}/{} executionScan={} temporal={}/{}:{} repeat={} aspect={}/{} "
        "orientation={} stereo={}",
        prefix, static_cast<int>(sourceScanState.scan),
        static_cast<int>(sourceScanState.fieldOrder), static_cast<int>(executionScanState.scan),
        static_cast<int>(sourceTemporalState.mode), sourceTemporalState.nominalRate.rate,
        sourceTemporalState.nominalRate.scale, sourceTemporalState.frameRepeatPict,
        sourceDisplayGeometry.sampleAspectRatio.numerator,
        sourceDisplayGeometry.sampleAspectRatio.denominator,
        sourceDisplayGeometry.orientationDegrees, boundedStereoMode);
  };

  if (!identity.IsValid())
  {
    return details(StringUtils::Format("invalid frame timeline={} -> {}",
                                       identity.timelineGeneration, handle.ToString()));
  }

  return details(StringUtils::Format("frame {}:{} packet={} timeline={} -> {}", identity.epoch,
                                     identity.sequence, sourcePacketSequence,
                                     identity.timelineGeneration, handle.ToString()));
}

CRenderManager::CRenderManager(CDVDClock& clock, IRenderMsg* player)
  : m_dvdClock(clock),
    m_playerPort(player),
    m_presentationTargetAuthority(LegacyTestPresentationTargetAuthority()),
    m_ownedColorPolicySnapshotOwner(
        std::make_unique<KODI::VIDEO::VideoColorPolicyAuthority>()),
    m_colorPolicySnapshotOwner(*m_ownedColorPolicySnapshotOwner),
    m_ownedOutputPreparationAuthority(
        std::make_unique<KODI::VIDEO::VideoOutputPreparationAuthority>()),
    m_outputPreparationAuthority(*m_ownedOutputPreparationAuthority),
    m_ownedOutputTransitionService(
        std::make_unique<KODI::VIDEO::VideoOutputTransitionService>()),
    m_outputTransitionService(*m_ownedOutputTransitionService),
    m_outputAuthorizationMailbox(m_outputTransitionService.Mailbox()),
    m_outputAuthority(m_outputTransitionService.Authority()),
    m_outputAuthorityMutex(m_outputTransitionService.Mutex()),
    m_runtimeQualificationSessionId([] {
      static std::atomic<uint64_t> nextSession{0};
      uint64_t session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      if (session == 0)
        session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      return session;
    }())
{
  m_ownerRetirementHandles.reserve(static_cast<size_t>(m_QueueSize));
}

CRenderManager::CRenderManager(
    CDVDClock& clock,
    IRenderMsg* player,
    KODI::VIDEO::PresentationTargetAuthority& presentationTargetAuthority,
    KODI::VIDEO::VideoColorPolicyAuthority& colorPolicyAuthority,
    KODI::VIDEO::VideoOutputPreparationAuthority& outputPreparationAuthority)
  : m_dvdClock(clock),
    m_playerPort(player),
    m_presentationTargetAuthority(presentationTargetAuthority),
    m_ownedColorPolicySnapshotOwner(nullptr),
    m_colorPolicySnapshotOwner(colorPolicyAuthority),
    m_ownedOutputPreparationAuthority(nullptr),
    m_outputPreparationAuthority(outputPreparationAuthority),
    m_ownedOutputTransitionService(
        std::make_unique<KODI::VIDEO::VideoOutputTransitionService>()),
    m_outputTransitionService(*m_ownedOutputTransitionService),
    m_outputAuthorizationMailbox(m_outputTransitionService.Mailbox()),
    m_outputAuthority(m_outputTransitionService.Authority()),
    m_outputAuthorityMutex(m_outputTransitionService.Mutex()),
    m_runtimeQualificationSessionId([] {
      // Diagnostic sequencing only. Never use for ownership, authorization,
      // generation qualification, retry policy or renderer policy.
      static std::atomic<uint64_t> nextSession{0};
      uint64_t session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      if (session == 0)
        session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      return session;
    }())
{
  m_ownerRetirementHandles.reserve(static_cast<size_t>(m_QueueSize));
}

CRenderManager::CRenderManager(
    CDVDClock& clock,
    IRenderMsg* player,
    KODI::VIDEO::PresentationTargetAuthority& presentationTargetAuthority,
    KODI::VIDEO::VideoColorPolicyAuthority& colorPolicyAuthority,
    KODI::VIDEO::VideoOutputPreparationAuthority& outputPreparationAuthority,
    KODI::VIDEO::VideoOutputTransitionService& outputTransitionService)
  : m_dvdClock(clock),
    m_playerPort(player),
    m_presentationTargetAuthority(presentationTargetAuthority),
    m_ownedColorPolicySnapshotOwner(nullptr),
    m_colorPolicySnapshotOwner(colorPolicyAuthority),
    m_ownedOutputPreparationAuthority(nullptr),
    m_outputPreparationAuthority(outputPreparationAuthority),
    m_ownedOutputTransitionService(nullptr),
    m_outputTransitionService(outputTransitionService),
    m_outputAuthorizationMailbox(m_outputTransitionService.Mailbox()),
    m_outputAuthority(m_outputTransitionService.Authority()),
    m_outputAuthorityMutex(m_outputTransitionService.Mutex()),
    m_runtimeQualificationSessionId([] {
      static std::atomic<uint64_t> nextSession{0};
      uint64_t session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      if (session == 0)
        session = nextSession.fetch_add(1, std::memory_order_relaxed) + 1;
      return session;
    }())
{
  m_ownerRetirementHandles.reserve(static_cast<size_t>(m_QueueSize));
}

bool CRenderManager::RendererLifecycleMutationAllowed(bool isProcessThread)
{
  return isProcessThread;
}

bool CRenderManager::ValidateRendererLifecycleThread() const
{
  return RendererLifecycleMutationAllowed(
      CServiceBroker::GetAppMessenger()->IsProcessThread());
}

void CRenderManager::ObserveSemanticGeometryFacts(
    const std::optional<KODI::VIDEO::VideoSemanticGeometryFacts>& facts) noexcept
{
  std::lock_guard lock(m_semanticGeometryMutex);
  static_cast<void>(m_semanticGeometryAuthority.Observe(facts));
}

std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot>
CRenderManager::GetAuthoritativeSemanticGeometry() const noexcept
{
  std::lock_guard lock(m_semanticGeometryMutex);
  return m_semanticGeometryAuthority.Current();
}

bool CRenderManager::SetRendererForLifecycleTest(CBaseRenderer* renderer, bool isProcessThread)
{
  if (!RendererLifecycleMutationAllowed(isProcessThread))
    return false;

  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  std::unique_lock lock(m_statelock);
  if (renderer)
  {
    if (!PublishRendererExecutionLifetimeLocked(*renderer).IsAccepted())
      return false;
  }
  m_pRenderer = renderer;
  m_publishedRendererCapabilities.reset();
  return true;
}

RendererExecutionBindResult CRenderManager::PublishRendererExecutionLifetimeLocked(
    CBaseRenderer& renderer)
{
  if (m_rendererExecutionGeneration == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("renderer execution generation exhausted");

  const uint64_t generation = ++m_rendererExecutionGeneration;
  return renderer.BindRendererExecutionGeneration(generation);
}

bool CRenderManager::IsConfigurationStillCurrentLocked() const
{
  return m_renderState == STATE_CONFIGURING && !m_terminalShutdownPending &&
         m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RECONFIGURING &&
         m_acceptingPresentations && m_pRenderer == nullptr;
}

CRenderManager::~CRenderManager()
{
  RendererPhysicalOwnershipCensus rendererCensus;
  if (m_pRenderer)
  {
    std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
    rendererCensus = m_pRenderer->GetPhysicalOwnershipCensus();
  }

  PhysicalOwnershipCensus census;
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    std::unique_lock dataLock(m_datalock);
    census = BuildPhysicalOwnershipCensusLocked(rendererCensus);
  }

  const TerminalOwnershipDisposition terminalDisposition =
      ClassifyTerminalOwnership(m_pRenderer != nullptr, census);

  if (census.managerUnresolved || census.rendererUnresolved)
    LogPhysicalOwnershipCensus("destructor-unresolved-ownership", census);

  if (RequiresTerminalOwnershipTransfer(terminalDisposition))
  {
    // P1.1B3: dependency retention must be acknowledged while the renderer is
    // still alive and only from the renderer lifecycle owner thread.
    if (!m_pRenderer || !ValidateRendererLifecycleThread())
      std::abort();

    const auto transferStatus = m_pRenderer->TransferTerminalPhysicalOwnership();
    if (!IsTerminalOwnershipTransferAcknowledged(transferStatus))
    {
      CLog::Log(LOGFATAL,
                "CRenderManager contained terminal ownership transfer rejected "
                "status={}",
                static_cast<int>(transferStatus));
      EnforceTerminalDestructorPolicy(terminalDisposition);
    }
  }
  else
  {
    // QUIESCENT remains non-fatal; PROCESS_FATAL remains fatal and is never
    // allowed to use terminal transfer as an escape hatch.
    EnforceTerminalDestructorPolicy(terminalDisposition);
  }

  // Preserve the final renderer-destruction lifecycle-thread check for every
  // renderer deletion path, including acknowledged contained transfer.
  if (m_pRenderer && !ValidateRendererLifecycleThread())
    std::abort();

  if (m_pRenderer)
    m_pRenderer->SetSemanticGeometryChangedCallback({});
  delete m_pRenderer;
}

CRenderManager::TerminalOwnershipDisposition CRenderManager::ClassifyTerminalOwnership(
    bool hasRenderer, const PhysicalOwnershipCensus& census)
{
  if (!hasRenderer)
    return TerminalOwnershipDisposition::QUIESCENT;

  // A renderer-only unresolved resource is never implicitly safe. Conversely,
  // legacy renderers that do not publish a census remain compatible when
  // RenderManager itself is fully quiescent.
  if (!census.managerUnresolved)
  {
    if (census.renderer.supported && census.renderer.available &&
        census.renderer.HasUnresolved())
    {
      return TerminalOwnershipDisposition::PROCESS_FATAL;
    }
    return TerminalOwnershipDisposition::QUIESCENT;
  }

  // Containment requires authoritative renderer-side evidence. Unsupported or
  // unavailable census data cannot downgrade an unresolved manager lifetime.
  if (!census.renderer.supported || !census.renderer.available ||
      !census.renderer.HasUnresolved() || census.managerSlots.empty())
  {
    return TerminalOwnershipDisposition::PROCESS_FATAL;
  }

  // P1.1A only recognizes explicit completion containment. Pending work is
  // still unresolved, but without an explicit CONTAINED record its safe
  // dependency-retention semantics are not proven.
  if (!census.renderer.completion.present ||
      census.renderer.completion.contained < census.managerSlots.size())
  {
    return TerminalOwnershipDisposition::PROCESS_FATAL;
  }

  if (census.renderer.slots.size() != census.managerSlots.size())
    return TerminalOwnershipDisposition::PROCESS_FATAL;

  for (const auto& managerSlot : census.managerSlots)
  {
    if (!managerSlot.insideConfiguredQueue ||
        managerSlot.state != RenderSlotState::RETIRING ||
        !managerSlot.presentation.has_value() ||
        !managerSlot.backendMatchesPresentation ||
        managerSlot.queuedMember || managerSlot.currentMember ||
        managerSlot.pastMember)
    {
      return TerminalOwnershipDisposition::PROCESS_FATAL;
    }

    const PresentationFrame& presentation = *managerSlot.presentation;
    if (presentation.submissionDisposition !=
            RendererSubmissionDisposition::BACKEND_RETAINED ||
        managerSlot.backendHandle != presentation.handle ||
        managerSlot.physicallyCompletedGeneration == presentation.handle.generation)
    {
      return TerminalOwnershipDisposition::PROCESS_FATAL;
    }

    const RendererPhysicalSlotDiagnostic* rendererMatch{nullptr};
    for (const auto& rendererSlot : census.renderer.slots)
    {
      if (rendererSlot.slotIndex ==
              static_cast<size_t>(presentation.handle.index) &&
          rendererSlot.slotGeneration == presentation.handle.generation)
      {
        if (rendererMatch != nullptr)
          return TerminalOwnershipDisposition::PROCESS_FATAL;
        rendererMatch = &rendererSlot;
      }
    }

    if (rendererMatch == nullptr ||
        rendererMatch->primaryHandle != presentation.handle ||
        rendererMatch->presentationIdentity.epoch != presentation.identity.epoch ||
        rendererMatch->presentationIdentity.sequence != presentation.identity.sequence ||
        rendererMatch->presentationIdentity.timelineGeneration !=
            presentation.identity.timelineGeneration)
    {
      return TerminalOwnershipDisposition::PROCESS_FATAL;
    }
  }

  return TerminalOwnershipDisposition::CONTAINED_UNRESOLVED;
}

void CRenderManager::EnforceTerminalDestructorPolicy(
    TerminalOwnershipDisposition disposition)
{
  if (!RequiresTerminalDestructorFailure(disposition))
    return;

  if (disposition == TerminalOwnershipDisposition::CONTAINED_UNRESOLVED)
  {
    CLog::Log(LOGFATAL,
              "CRenderManager destroyed with explicitly contained unresolved "
              "physical ownership; dependency retention is not yet proven, "
              "terminating before renderer dependencies can be destroyed");
  }
  else
  {
    CLog::Log(LOGFATAL,
              "CRenderManager destroyed with process-fatal physical ownership "
              "state; terminating before renderer dependencies can be destroyed");
  }

  std::terminate();
}

bool CRenderManager::RequiresTerminalDestructorFailure(
    TerminalOwnershipDisposition disposition)
{
  // P1.1A deliberately does not relax terminal destruction. A later slice may
  // permit CONTAINED_UNRESOLVED only after the renderer plus external context
  // dependency owner is itself proven to be retained.
  return disposition != TerminalOwnershipDisposition::QUIESCENT;
}

bool CRenderManager::RequiresTerminalOwnershipTransfer(
    TerminalOwnershipDisposition disposition)
{
  return disposition == TerminalOwnershipDisposition::CONTAINED_UNRESOLVED;
}

bool CRenderManager::IsTerminalOwnershipTransferAcknowledged(
    RendererTerminalPhysicalOwnershipTransferStatus status)
{
  return status == RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED ||
         status == RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED;
}

void CRenderManager::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->GetVideoRect(source, dest, view);
}

float CRenderManager::GetAspectRatio() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetAspectRatio();
  else
    return 1.0f;
}

unsigned int CRenderManager::GetOrientation() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetOrientation();
  else
    return 0;
}

KODI::VIDEO::VideoSettingsPlaybackState
CRenderManager::GetVideoSettingsPlaybackState() const
{
  using namespace KODI::VIDEO;

  std::unique_lock lock(m_presentlock);

  VideoSettingsPlaybackState state;

  const PresentationFrame current = GetCurrentPresentation();

  if (!current.handle.HasGeneration() ||
      !current.sourceColorState.IsStructurallyValid())
  {
    return state;
  }

  state.valid = true;

  const auto& source = current.sourceColorState;

  // Dolby Vision is projected from the exact source facts carried by
  // PRESENT_CURRENT, before looking at compatible HDR10/HLG base layers.
  if (source.dolbyVision)
  {
    const int profile = source.dolbyVision->profile;
    state.dolbyVisionProfile = profile;

    switch (profile)
    {
      case 5:
        state.source = VideoSettingsSourceKind::DOLBY_VISION_P5;
        break;

      case 7:
        state.source =
            source.dolbyVision->residualRequirement ==
                    DolbyVisionResidualRequirement::REQUIRED
                ? VideoSettingsSourceKind::DOLBY_VISION_P7_FEL
                : VideoSettingsSourceKind::DOLBY_VISION_P7;
        break;

      case 8:
        if (source.dolbyVision->baseLayerCompatibility ==
            DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE)
        {
          state.source = VideoSettingsSourceKind::DOLBY_VISION_P8_4;
        }
        else if (source.dolbyVision->baseLayerCompatibility ==
                 DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE)
        {
          state.source = VideoSettingsSourceKind::DOLBY_VISION_P8_1;
        }
        else
        {
          state.source = VideoSettingsSourceKind::DOLBY_VISION_OTHER;
        }
        break;

      default:
        state.source = VideoSettingsSourceKind::DOLBY_VISION_OTHER;
        break;
    }
  }
  else
  {
    switch (source.classification)
    {
      case VideoSourceClassification::SDR:
        state.source = VideoSettingsSourceKind::SDR;
        break;

      case VideoSourceClassification::HDR10:
        state.source = VideoSettingsSourceKind::HDR10;
        break;

      case VideoSourceClassification::HDR10_PLUS:
        state.source = VideoSettingsSourceKind::HDR10_PLUS;
        break;

      case VideoSourceClassification::HLG:
        state.source = VideoSettingsSourceKind::HLG;
        break;

      default:
        state.source = VideoSettingsSourceKind::UNKNOWN;
        break;
    }
  }

  if (current.colorPolicy.settingsGeneration != 0)
  {
    state.peakDetectionKnown = true;
    state.peakDetection =
        current.colorPolicy.processing.colorMap.peakDetection ==
                VideoPeakDetectionMode::ENABLED
            ? VideoSettingsPeakDetectionEffective::ENABLED
            : VideoSettingsPeakDetectionEffective::DISABLED;
  }

  state.presentationSettingsGeneration =
      current.colorPolicy.settingsGeneration;

  const auto published = m_colorPolicySnapshotOwner.GetPublished();

  if (published &&
      current.colorPolicy.rendererGeneration != 0 &&
      current.colorPolicy.displayGeneration != 0 &&
      current.colorPolicy.settingsGeneration != 0)
  {
    state.policyComparisonAvailable = true;
    state.publishedSettingsGeneration =
        published->settings.generation;

    state.policyCurrent =
        current.colorPolicy.rendererGeneration ==
            published->renderer.generation &&
        current.colorPolicy.displayGeneration ==
            published->display.generation &&
        current.colorPolicy.settingsGeneration ==
            published->settings.generation;
  }

  return state;
}

CRenderManager::CurrentPresentationTransport CRenderManager::ObserveCurrentPresentationTransport() const
{
  std::unique_lock lock(m_presentlock);
  const auto* frame = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
  if (!frame || !frame->identity.IsPresentationAdmissible() || !frame->handle.HasGeneration())
    return {};

  // Copy only transport facts while the slot is protected. Never retain a
  // borrowed slot or infer that its ticket or permit remains valid after unlock.
  return {true, frame->identity, frame->handle, frame->workTicket, frame->fieldRequirement,
          frame->selectedFieldSample, frame->presentationPermit};
}

std::optional<CRenderManager::UnissuedVideoTimingObservation>
CRenderManager::ObserveUnissuedVideoTiming(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket, int64_t refreshNs)
{
  using namespace KODI::VIDEO;
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  if (refreshNs <= 0 || !m_pRenderer || m_renderState != STATE_CONFIGURED ||
      !m_acceptingPresentations || m_ownershipInvariantFailed ||
      m_admissionClosurePendingRevocation || m_forceNext || !m_showVideo ||
      m_bTriggerUpdateResolution || m_processingReexecutionRequested.load() ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_clockSync.m_policyDisplayPeriod != static_cast<double>(refreshNs) / 1000.0)
    return std::nullopt;
  const auto* frame = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
  if (!IsOrdinaryHdr10CadenceFrame(frame) || !frame->workTicket || *frame->workTicket != ticket ||
      frame->candidateFrameExecutionAuthorization || frame->successorWorkTicket ||
      !IsExactUnpresentedOutputPredecessorLocked(*frame, RenderSlotState::PRESENT_CURRENT) ||
      frame->presentationPermit || !std::isfinite(frame->pts) || frame->pts == DVD_NOPTS_VALUE ||
      !m_videoNativeSubmissionFrontier ||
      m_videoNativeSubmissionFrontier->source.epoch != ticket.source.epoch ||
      m_videoNativeSubmissionFrontier->source.timelineGeneration != ticket.source.timelineGeneration ||
      m_videoNativeSubmissionFrontier->source.sequence >= ticket.source.sequence ||
      m_videoNativeSubmissionFrontier->identity.value >= ticket.identity.value)
    return std::nullopt;
  for (const auto& entry : m_videoPresentationPermits)
  {
    if (entry.second.permit.workTicket == ticket)
      return std::nullopt;
  }
  const auto clock = m_dvdClock.GetTimingSnapshot();
  if (clock.timelineGeneration != ticket.timelineGeneration || clock.paused ||
      clock.playbackSpeed != 1.0 ||
      GetPlaybackModeLocked(clock) != PresentationPlaybackMode::NORMAL_FORWARD)
    return std::nullopt;
  // The refresh-anchored selection equation cancels display latency. Retiming
  // is stricter than the normal midpoint/near-due policy: the picture must
  // already be due at the earlier refresh START (with an extra clock guard).
  // Never credit the extra half-period allowed by exact clock sync. If its
  // correction delays media eligibility, preserve that stricter bound too.
  const double syncDelayUs = m_clockSync.m_enabled ? std::max(0.0, m_clockSync.m_syncOffset) : 0.0;
  const double dueUs = frame->pts - clock.mediaTime -
      DVD_MSEC_TO_TIME(m_latencyTweak - static_cast<double>(m_videoDelay.load())) + syncDelayUs;
  if (!std::isfinite(dueUs))
    return std::nullopt;
  return UnissuedVideoTimingObservation{clock.playbackStateGeneration, dueUs, m_clockSync.m_enabled};
}

KODI::VIDEO::VideoPresentationInfo CRenderManager::GetVideoPresentationInfo() const
{
  using namespace KODI::VIDEO;

  // Copy renderer-owned geometry while state lock protects the published
  // pointer, then acquire presentation lock second. This method performs no
  // backend capability query and no renderer Snapshot() call.
  std::optional<VideoPresentationGeometry> geometry;
  std::optional<VideoSemanticGeometrySnapshot> semanticGeometry;
  std::optional<RendererPresentationCapabilities> rendererCapabilities;
  std::optional<KODI::VIDEO::VideoRealizedOutputObservation> realizedOutput;
  std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot> guiComposite;
  uint64_t observedRendererExecutionGeneration{0};
  float configuredFps{0.0f};
  VideoSourceLifetimeIdentity configuredCadenceSourceLifetime;
  PresentationFrame current;
  std::optional<VideoColorPolicySnapshots> publishedColor;
  std::optional<std::chrono::steady_clock::time_point> compatibilitySelectionDeadline;

  {
    std::unique_lock stateLock(m_statelock);
    if (m_pRenderer && m_renderState == STATE_CONFIGURED)
    {
      semanticGeometry = GetAuthoritativeSemanticGeometry();
      if (semanticGeometry)
      {
        VideoPresentationGeometry observedGeometry;
        observedGeometry.source = {static_cast<float>(semanticGeometry->source.x1),
                                   static_cast<float>(semanticGeometry->source.y1),
                                   static_cast<float>(semanticGeometry->source.x2),
                                   static_cast<float>(semanticGeometry->source.y2)};
        observedGeometry.destination = {static_cast<float>(semanticGeometry->destination.x1),
                                        static_cast<float>(semanticGeometry->destination.y1),
                                        static_cast<float>(semanticGeometry->destination.x2),
                                        static_cast<float>(semanticGeometry->destination.y2)};
        observedGeometry.view = {static_cast<float>(semanticGeometry->view.x1),
                                 static_cast<float>(semanticGeometry->view.y1),
                                 static_cast<float>(semanticGeometry->view.x2),
                                 static_cast<float>(semanticGeometry->view.y2)};
        switch (semanticGeometry->rotation)
        {
          case VideoQuarterTurn::DEG_0:
            observedGeometry.orientation = 0;
            break;
          case VideoQuarterTurn::DEG_90:
            observedGeometry.orientation = 90;
            break;
          case VideoQuarterTurn::DEG_180:
            observedGeometry.orientation = 180;
            break;
          case VideoQuarterTurn::DEG_270:
            observedGeometry.orientation = 270;
            break;
        }
        geometry = observedGeometry;
      }
    }

    rendererCapabilities = m_publishedRendererCapabilities;
    observedRendererExecutionGeneration = m_rendererExecutionGeneration;
    if (m_pRenderer && m_renderState == STATE_CONFIGURED)
    {
      configuredFps = m_fps;
      configuredCadenceSourceLifetime = m_configuredCadenceSourceLifetime;
    }

    std::unique_lock presentationLock(m_presentlock);
    if (const auto* frame = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT))
      current = *frame;
    else
      current = PresentationFrame::ReservedPresentation();
    publishedColor = m_colorPolicySnapshotOwner.GetPublished();
    compatibilitySelectionDeadline = ObserveCompatibilitySelectionDeadlineLocked(current);
  }

  VideoPresentationInfo info;
  const bool o3b1Sample = MediaInfoO3B1SampleDue();
  if (!current.identity.IsPresentationAdmissible() || !current.handle.HasGeneration())
  {
    if (o3b1Sample)
      CLog::Log(LOGINFO, "MEDIAINFO-O3B1 join reason=FRAME_UNAVAILABLE admissible={} handle={}",
                current.identity.IsPresentationAdmissible(), current.handle.HasGeneration());
    std::unique_lock lock(m_statelock);
    m_lastDolbyVisionSourceDiagnostic.clear();
    return info;
  }

  info.valid = true;
  info.current = true;
  info.presentationEligibility = current.presentationEligibility;
  info.presentationEligibilityReason = current.presentationEligibilityReason;
  info.identity = current.identity;
  info.handle = current.handle;
  info.compatibilitySelectionDeadline = compatibilitySelectionDeadline;
  info.workTicket = current.workTicket;
  info.fieldRequirement = current.fieldRequirement;
  info.selectedFieldSample = current.selectedFieldSample;
  info.presentationPermit = current.presentationPermit;
  info.candidateFrameExecutionAuthorization = current.candidateFrameExecutionAuthorization;
  info.sourcePacketSequence = current.sourcePacketSequence;
  info.decoderRoute = current.decoderRoute;
  info.source = MakeQualifiedVideoSource(
      current.identity, current.sourceColorState, current.sourceCodedFormat, current.sourceScanState,
      current.sourceTemporalState, current.sourceDisplayGeometry);
  if (semanticGeometry)
  {
    VideoSourceGeometry sourceGeometry{current.identity, info.source.Layout(),
                                       info.source.displayGeometry.sampleAspectRatio,
                                       info.source.displayGeometry.orientationOrigin,
                                       info.source.displayGeometry.orientationDegrees};
    info.geometryPublication =
        MakeVideoPresentationGeometryPublication(sourceGeometry, *semanticGeometry);
  }
  info.executionScanState = current.executionScanState;
  if (configuredCadenceSourceLifetime.IsValid() &&
      configuredCadenceSourceLifetime == VideoSourceLifetimeIdentity::FromPicture(current.identity))
    info.configuredPresentationCadence =
        KODI::WINDOWING::ExactPositiveRationalFromFloat(configuredFps);
  info.stereoMode = current.stereoMode;
  info.colorPolicy = current.colorPolicy;
  info.qualifiedResources = current.qualifiedResources;
  info.importedRepresentation = current.importedRepresentation;
  info.rendererGraphExecution = current.rendererGraphExecution;
  info.rendererExecution = current.rendererExecution;
  info.targetUse = current.targetUse;

  if (const auto winSystem = CServiceBroker::GetWinSystem())
  {
    realizedOutput = winSystem->GetVideoRealizedOutputObservation();
    guiComposite = winSystem->GetGuiCompositeParticipantSnapshot();
  }

  const auto targetRealization = GetPresentationTargetRealizationObservation();
  std::string o3b1Join;
  std::string o3b2Targets;
  bool o3b3ActiveEncodingAccepted{false};
  bool o3b5SdrEncodingAccepted{false};
  bool o3b3Rebound{false};

  {
    std::unique_lock lock(m_presentlock);
    const auto command = GetStableOutputAuthorizationCommandLocked();
    // The earlier snapshot may have been superseded while platform facts were
    // collected. Do not attach stable evidence to a no-longer-current frame.
    const auto* exactCurrent = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
    if (command && exactCurrent && exactCurrent->identity == info.identity &&
        exactCurrent->handle == info.handle && exactCurrent->targetUse == info.targetUse)
    {
      const auto stableTargetSnapshot = m_presentationTargetAuthority.Snapshot();
      info.stablePresentationOutput = ObserveStablePresentationOutput(
          info, observedRendererExecutionGeneration, *command, m_lastQualifiedNativePresentation,
          &stableTargetSnapshot, &targetRealization, &info.stablePresentationOutputRejection);
    }
    const bool currentCommand =
        command && command->IsTransportValid() &&
        command->authorization.identity.epoch == current.identity.epoch &&
        command->authorization.identity.sequence == current.identity.sequence &&
        command->authorization.identity.timelineGeneration ==
            current.identity.timelineGeneration &&
        command->authorization.handle == current.handle &&
        command->authorization.rendererGeneration == current.colorPolicy.rendererGeneration &&
        command->authorization.displayGeneration == current.colorPolicy.displayGeneration &&
        command->authorization.settingsGeneration == current.colorPolicy.settingsGeneration;
    if (currentCommand)
    {
      info.qualifiedOutput = *command;

      // The coordinator snapshot is global state. Expose it as the current
      // target only when the frame already carries the exact target-use
      // correlation owned by the presentation authorization.
      const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
      if (current.targetUse && targetSnapshot.active &&
          targetSnapshot.active->generation == current.targetUse->targetGeneration &&
          targetSnapshot.active->identity == current.targetUse->targetIdentity &&
          targetSnapshot.active->identity.IsValid())
      {
        info.presentationTarget = targetSnapshot;
      }

      if (current.targetUse && IsCurrentTargetRealizationObservation(
                                  targetRealization, *current.targetUse,
                                  observedRendererExecutionGeneration))
      {
        info.targetRealization = targetRealization;
      }

      if (guiComposite && current.targetUse &&
          IsCurrentGuiCompositeObservation(*guiComposite, *current.targetUse))
      {
        info.guiComposite = guiComposite;
      }

      // Native presentation is observational evidence only while it is the
      // exact output command and realization currently being described.  A
      // later frame, command, or renderer execution generation must not make
      // a previous native submit appear current to Player.Process.
      if (m_lastQualifiedNativePresentation && IsCurrentNativePresentation(
                                                   *m_lastQualifiedNativePresentation,
                                                   current.identity, current.handle,
                                                   observedRendererExecutionGeneration, *command))
      {
        info.presentedOutput = m_lastQualifiedNativePresentation;
      }
    }

    if (o3b1Sample)
    {
      const auto* observed = realizedOutput ? &realizedOutput->authorization : nullptr;
      const auto* expected = command ? &command->authorization : nullptr;
      const bool exact = observed && expected &&
                         HasSameQualifiedPhysicalAuthorization(*observed, *expected);
      const bool target = realizedOutput &&
                          realizedOutput->authorization.targetUse == current.targetUse;
      o3b1Join = StringUtils::Format(
          "frame={}:{}:{} command={} transport={} currentCommand={} output={} status={} "
          "encoding={} lifetime={} binding={} imageGen={} "
          "owner={} request={} epoch={} sequence={} timeline={} handle={} "
          "rendererGen={} displayGen={} settingsGen={} targetUse={} exactAuth={} correlated={} "
          "outputAuth={}:{}:{}",
          current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
          command.has_value(), command && command->IsTransportValid(), currentCommand,
          realizedOutput.has_value(),
          realizedOutput ? static_cast<int>(realizedOutput->status) : -1,
          realizedOutput && realizedOutput->encoding
              ? static_cast<int>(*realizedOutput->encoding) : -1,
          realizedOutput ? realizedOutput->outputLifetimeGeneration : 0,
          realizedOutput ? realizedOutput->bindingGeneration : 0,
          realizedOutput ? realizedOutput->imageDescriptionGeneration : 0,
          observed && expected && observed->owner == expected->owner,
          observed && expected && observed->runtimeOutputRequest == expected->runtimeOutputRequest,
          observed && expected && observed->identity.epoch == expected->identity.epoch,
          observed && expected && observed->identity.sequence == expected->identity.sequence,
          observed && expected &&
              observed->identity.timelineGeneration == expected->identity.timelineGeneration,
          observed && expected && observed->handle == expected->handle,
          observed && expected &&
              observed->rendererGeneration == expected->rendererGeneration,
          observed && expected && observed->displayGeneration == expected->displayGeneration,
          observed && expected && observed->settingsGeneration == expected->settingsGeneration,
          target, exact, currentCommand && exact && target,
          observed ? observed->identity.epoch : 0,
          observed ? observed->identity.sequence : 0,
          observed ? observed->identity.timelineGeneration : 0);
    }
    if (o3b1Sample)
    {
      // O3B.2: Compare complete target-use tuples. Physical output resource
      // lifetime and per-frame authorisation remain independent: this log
      // does not reclassify either one as current or modify the existing join.
      const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
      std::optional<PresentationTargetUseCorrelation> activeUse;
      if (targetSnapshot.active)
        activeUse = PresentationTargetUseCorrelation{targetSnapshot.active->generation,
                                                     targetSnapshot.active->identity};

      const auto* frameUse = current.targetUse ? &*current.targetUse : nullptr;
      const auto* commandUse = command && command->authorization.targetUse
                                   ? &*command->authorization.targetUse : nullptr;
      const auto* physicalUse = realizedOutput && realizedOutput->authorization.targetUse
                                    ? &*realizedOutput->authorization.targetUse : nullptr;
      const auto* active = activeUse ? &*activeUse : nullptr;

      const auto describe = [](const PresentationTargetUseCorrelation* use) -> std::string {
        if (!use)
          return "ABSENT";
        const auto& identity = use->targetIdentity;
        return StringUtils::Format(
            "gen={} surface={} drawable={} output={},{},{},{},{} format={},{},{} valid={}",
            use->targetGeneration.value, identity.surface.generation, identity.drawable.value,
            static_cast<int>(identity.output.surfaceEncoding),
            static_cast<int>(identity.output.primaries),
            static_cast<int>(identity.output.transfer),
            static_cast<int>(identity.output.range),
            static_cast<int>(identity.output.targetEncoding),
            static_cast<int>(identity.formatAlpha.componentModel),
            static_cast<int>(identity.formatAlpha.precision),
            static_cast<int>(identity.formatAlpha.alpha), use->IsValid());
      };
      const auto compare = [](const PresentationTargetUseCorrelation* lhs,
                              const PresentationTargetUseCorrelation* rhs) -> std::string {
        if (!lhs || !rhs)
          return "ABSENT";
        return StringUtils::Format(
            "generation={} surface={} drawable={} output={} format={} complete={}",
            lhs->targetGeneration == rhs->targetGeneration,
            lhs->targetIdentity.surface == rhs->targetIdentity.surface,
            lhs->targetIdentity.drawable == rhs->targetIdentity.drawable,
            lhs->targetIdentity.output == rhs->targetIdentity.output,
            lhs->targetIdentity.formatAlpha == rhs->targetIdentity.formatAlpha,
            *lhs == *rhs);
      };
      o3b2Targets = StringUtils::Format(
          "frame=[{}] command=[{}] physical=[{}] ptaActive=[{}] "
          "frameActive=[{}] commandActive=[{}] physicalActive=[{}] "
          "framePhysical=[{}] commandPhysical=[{}] frameCommand=[{}] "
          "resourceLifetime={} binding={} imageDescriptionGen={} activeState={} "
          "commandSource={}:{}:{} commandMatchesCurrentSource={} "
          "commandMatchesCurrentHandle={} commandRendererCurrent={} "
          "commandDisplayCurrent={} commandSettingsCurrent={}",
          describe(frameUse), describe(commandUse), describe(physicalUse), describe(active),
          compare(frameUse, active), compare(commandUse, active), compare(physicalUse, active),
          compare(frameUse, physicalUse), compare(commandUse, physicalUse),
          compare(frameUse, commandUse),
          realizedOutput ? realizedOutput->outputLifetimeGeneration : 0,
          realizedOutput ? realizedOutput->bindingGeneration : 0,
          realizedOutput ? realizedOutput->imageDescriptionGeneration : 0,
          targetSnapshot.active.has_value(),
          command ? command->authorization.identity.epoch : 0,
          command ? command->authorization.identity.sequence : 0,
          command ? command->authorization.identity.timelineGeneration : 0,
          command && command->authorization.identity == current.identity,
          command && command->authorization.handle == current.handle,
          command &&
              command->authorization.rendererGeneration == current.colorPolicy.rendererGeneration,
          command && command->authorization.displayGeneration == current.colorPolicy.displayGeneration,
          command && command->authorization.settingsGeneration == current.colorPolicy.settingsGeneration);
    }
    if (realizedOutput)
    {
      // Physical-output colour is a lifetime observation, not a statement
      // that this specific picture has been presented. The retained command
      // is the original activation authorization; the current frame's
      // per-picture targetUse is NOT synthesized or substituted here.
      const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
      if (command && command->IsTransportValid() && targetSnapshot.active)
      {
        const PresentationTargetUseCorrelation activeTarget{
            targetSnapshot.active->generation, targetSnapshot.active->identity};
        if (realizedOutput->encoding == OutputSurfaceEncoding::SDR)
          o3b5SdrEncodingAccepted = IsActivePhysicalSdrOutputForMediaInfo(
              *realizedOutput, command->authorization, activeTarget, current.identity,
              current.colorPolicy.rendererGeneration, current.colorPolicy.displayGeneration,
              current.colorPolicy.settingsGeneration);
        else
          o3b3ActiveEncodingAccepted = IsActivePhysicalOutputEncodingForMediaInfo(
              *realizedOutput, command->authorization, activeTarget, current.identity,
              current.colorPolicy.rendererGeneration, current.colorPolicy.displayGeneration,
              current.colorPolicy.settingsGeneration);
      }
      // A same-contract REBOUND_ACTIVE advances the active authorization (new epoch or
      // timeline) without a new physical activation. Re-correlate the native PQ/linear
      // lifetime only with the exact coordinator record that owns it. Lock order is
      // m_presentlock -> m_outputAuthorityMutex.
      if (!o3b3ActiveEncodingAccepted && !o3b5SdrEncodingAccepted &&
          realizedOutput->nativePqProof && command && command->IsTransportValid() &&
          targetSnapshot.active)
      {
        const PresentationTargetUseCorrelation activeTarget{
            targetSnapshot.active->generation, targetSnapshot.active->identity};
        std::unique_lock shadowLock(m_outputAuthorityMutex);
        const auto& activeOutput = m_outputAuthority.Coordinator().GetActive();
        if (activeOutput &&
            IsReboundNativePqOutputForMediaInfo(
                *realizedOutput, *activeOutput, command->authorization, activeTarget,
                current.identity, current.colorPolicy.rendererGeneration,
                current.colorPolicy.displayGeneration, current.colorPolicy.settingsGeneration))
        {
          realizedOutput->authorization = activeOutput->authorization;
          realizedOutput->authorization.targetUse = activeOutput->targetUse;
          o3b3ActiveEncodingAccepted = true;
          o3b3Rebound = true;
        }
      }
      if (!o3b3ActiveEncodingAccepted && !o3b5SdrEncodingAccepted)
        realizedOutput->status = VideoRealizedOutputStatus::UNCORRELATED;
      info.realizedOutput = *realizedOutput;
    }
  }
  // Emit after releasing the presentation lock, never inside the authority join.
  if (o3b1Sample)
  {
    CLog::Log(LOGINFO, "MEDIAINFO-O3B1 join {}", o3b1Join);
    CLog::Log(LOGINFO, "MEDIAINFO-O3B2 targets {}", o3b2Targets);
    CLog::Log(LOGINFO, "MEDIAINFO-O3B3 active-output-report={} rebound={} frameTargetUse={} "
                       "physicalEncoding={}",
              o3b3ActiveEncodingAccepted, o3b3Rebound, current.targetUse.has_value(),
              realizedOutput && realizedOutput->encoding
                  ? static_cast<int>(*realizedOutput->encoding) : -1);
    CLog::Log(LOGINFO, "MEDIAINFO-O3B5 sdr-output-report={} proof={} ticket={} "
                       "presented-target={} frame={}:{}:{}",
              o3b5SdrEncodingAccepted,
              realizedOutput && realizedOutput->sdrPhysicalCompletion.has_value(),
              realizedOutput && realizedOutput->sdrPhysicalCompletion
                  ? realizedOutput->sdrPhysicalCompletion->ticketId : 0,
              realizedOutput && realizedOutput->sdrPhysicalCompletion &&
                  realizedOutput->sdrPhysicalCompletion->presentedTarget.has_value(),
              current.identity.epoch, current.identity.sequence,
              current.identity.timelineGeneration);
  }
  info.geometry = geometry;
  if (info.geometry)
  {
    info.scale = ResolveVideoScaleRelationship(info.geometry->source,
                                               info.geometry->destination,
                                               info.geometry->orientation);
  }

  if (rendererCapabilities &&
      rendererCapabilities->rendererExecutionGeneration != 0 &&
      rendererCapabilities->rendererExecutionGeneration == observedRendererExecutionGeneration)
  {
    info.rendererCapabilities = *rendererCapabilities;
  }


  // O2-D1: read-only, sampled Media Info identity diagnostic.
  // No authorization, renderer, scheduler or output state is mutated.
  if (o3b1Sample)
  {
    const auto generation = info.rendererCapabilities.rendererExecutionGeneration;
    const auto& selectedId = info.rendererCapabilities.selectedRendererId;

    const bool ticketExact =
        info.workTicket && info.workTicket->source == info.identity &&
        info.workTicket->handle == info.handle;
    const bool ticketGenerationMatch =
        info.workTicket && info.workTicket->rendererExecutionGeneration == generation;

    const bool resultExact =
        info.rendererExecution && info.rendererExecution->identity == info.identity &&
        info.rendererExecution->handle == info.handle;
    const bool resultGenerationMatch =
        resultExact &&
        info.rendererExecution->rendererExecutionGeneration == generation;

    const bool graphResultExact =
        info.rendererGraphExecution &&
        info.rendererGraphExecution->Matches(info.identity, info.handle, generation) &&
        selectedId && *selectedId == "vulkan-native";

    const bool knownFactory =
        selectedId && (*selectedId == "vulkan-native" ||
                       *selectedId == "standalone-libplacebo");

    const bool rendererAuthority =
        generation != 0 && selectedId.has_value() &&
        (graphResultExact ||
         (resultGenerationMatch && info.rendererExecution->HasImportedRepresentation()));

    CLog::Log(
        LOGINFO,
        "MEDIAINFO-O2D1 frame={}:{}:{} decoderRoute={} published={} "
        "publishedGen={} liveGen={} joinedGen={} selectedId='{}' "
        "knownFactory={} ticket={} ticketGen={} ticketExact={} "
        "ticketGenMatch={} result={} resultGen={} resultExact={} "
        "resultGenMatch={} graphResult={} graphResultExact={} graphRuntime={} "
        "graphContext={} graphDevice={} rendererAuthority={}",
        info.identity.epoch, info.identity.sequence,
        info.identity.timelineGeneration,
        static_cast<int>(info.decoderRoute),
        rendererCapabilities.has_value(),
        rendererCapabilities ? rendererCapabilities->rendererExecutionGeneration : 0,
        observedRendererExecutionGeneration,
        generation,
        selectedId.value_or("ABSENT"),
        knownFactory,
        info.workTicket.has_value(),
        info.workTicket ? info.workTicket->rendererExecutionGeneration : 0,
        ticketExact,
        ticketGenerationMatch,
        info.rendererExecution.has_value(),
        info.rendererExecution ? info.rendererExecution->rendererExecutionGeneration : 0,
        resultExact,
        resultGenerationMatch,
        info.rendererGraphExecution.has_value(),
        graphResultExact,
        info.rendererGraphExecution ? info.rendererGraphExecution->runtimeGeneration : 0,
        info.rendererGraphExecution ? info.rendererGraphExecution->executionContextGeneration : 0,
        info.rendererGraphExecution ? info.rendererGraphExecution->deviceIdentity : 0,
        rendererAuthority);
  }

  // Colour authority is a separate semantic domain. Join it only when the
  // exact current frame names the currently published renderer colour
  // generation; execution-lifetime generation is never substituted.
  if (publishedColor && current.colorPolicy.rendererGeneration != 0 &&
      publishedColor->renderer.generation == current.colorPolicy.rendererGeneration)
  {
    info.rendererCapabilities.colorCapabilities = publishedColor->renderer;
  }
  else
  {
    info.rendererCapabilities.colorCapabilities.reset();
  }

  const auto& signal = info.source.color.dolbyVisionSignal;
  if (signal.status != DolbyVisionSignalStatus::ABSENT)
  {
    const auto& identity = info.identity;
    const auto profile = info.source.color.dolbyVision
                             ? static_cast<int>(info.source.color.dolbyVision->profile)
                             : 0;
    const auto diagnostic = StringUtils::Format(
        "DVSOURCE identity={}:{}:{} handle={} rendererGeneration={} status={} profile={} "
        "level={} rpu={} baseLayer={} enhancementLayer={} blCompatibility={} "
        "dmMetadataId={} sceneRefreshFlag={} signalEotf={} signalEotfParam0={} "
        "signalEotfParam1={} signalEotfParam2={} signalBitDepth={} signalColorSpace={} "
        "signalChromaFormat={} signalFullRangeFlag={} sourceMinPq={} sourceMaxPq={} "
        "sourceDiagonal={} maxPqY={} avgPqY={} blDepth={} elDepth={} vdrDepth={} residualDisabled={} mappingColorSpace={} "
        "mappingChromaFormat={} vuiTransfer={} vuiPrimaries={} vuiMatrix={}",
        identity.epoch, identity.sequence, identity.timelineGeneration, info.handle.ToString(),
        info.rendererCapabilities.rendererExecutionGeneration, static_cast<int>(signal.status),
        profile, info.source.color.dolbyVision ? static_cast<int>(info.source.color.dolbyVision->level) : 0,
        static_cast<int>(info.source.color.dynamicMetadata.dolbyVisionRpu.status),
        info.source.color.dolbyVision ? info.source.color.dolbyVision->baseLayerPresent : false,
        info.source.color.dolbyVision ? info.source.color.dolbyVision->enhancementLayerPresent : false,
        info.source.color.dolbyVision
            ? ToString(info.source.color.dolbyVision->baseLayerCompatibility)
            : "N/A",
        signal.dmMetadataId, signal.sceneRefreshFlag, signal.signalEotf,
        signal.signalEotfParam0, signal.signalEotfParam1, signal.signalEotfParam2,
        signal.signalBitDepth, signal.signalColorSpace, signal.signalChromaFormat,
        signal.signalFullRangeFlag, info.source.color.dolbyVisionLuminance.sourceMinimumPq,
        info.source.color.dolbyVisionLuminance.sourceMaximumPq, signal.sourceDiagonal,
        info.source.color.dolbyVisionLuminance.maximumPqY
            ? StringUtils::Format("{:.6f}", *info.source.color.dolbyVisionLuminance.maximumPqY)
            : "UNKNOWN",
        info.source.color.dolbyVisionLuminance.averagePqY
            ? StringUtils::Format("{:.6f}", *info.source.color.dolbyVisionLuminance.averagePqY)
            : "UNKNOWN",
        info.source.color.dolbyVisionReshape.baseLayerBitDepth,
        info.source.color.dolbyVisionReshape.enhancementLayerBitDepth,
        info.source.color.dolbyVisionReshape.outputBitDepth,
        info.source.color.dolbyVisionReshape.residualDisabled,
        info.source.color.dolbyVisionReshape.mappingColorSpace,
        info.source.color.dolbyVisionReshape.mappingChromaFormat,
        static_cast<int>(info.source.color.encoding.transfer),
        static_cast<int>(info.source.color.encoding.primaries),
        static_cast<int>(info.source.color.encoding.matrix));
    const auto signature = ToString(info.source.color);
    bool changed{false};
    {
      std::unique_lock lock(m_statelock);
      if (signature != m_lastDolbyVisionSourceDiagnostic)
      {
        m_lastDolbyVisionSourceDiagnostic = signature;
        changed = true;
      }
    }
    if (changed)
      CLog::LogF(LOGINFO, "{}", diagnostic);
  }
  else
  {
    std::unique_lock lock(m_statelock);
    if (!m_lastDolbyVisionSourceDiagnostic.empty() &&
        m_lastDolbyVisionSourceDiagnostic != "ABSENT")
    {
      m_lastDolbyVisionSourceDiagnostic = "ABSENT";
      lock.unlock();
      CLog::LogF(LOGINFO, "DVSOURCE status=ABSENT");
    }
  }

  return info;
}

std::optional<KODI::VIDEO::VideoPresentationInfo>
CRenderManager::GetRetainedVideoPresentationInfo() const
{
  using namespace KODI::VIDEO;

  std::unique_lock stateLock(m_statelock);
  if (!m_pRenderer || m_renderState != STATE_CONFIGURED || !m_publishedRendererCapabilities ||
      m_publishedRendererCapabilities->rendererExecutionGeneration == 0)
    return std::nullopt;

  const auto rendererCapabilities = *m_publishedRendererCapabilities;
  std::unique_lock presentationLock(m_presentlock);
  const auto past = GetPastPresentation();
  if (!past.identity.IsPresentationAdmissible() || !past.handle.HasGeneration() ||
      !past.workTicket || !past.workTicket->IsValid() || past.workTicket->source != past.identity ||
      past.workTicket->handle != past.handle || past.workTicketRevoked ||
      past.presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE ||
      !IsSchedulerRetainedPresentationReason(past.presentationEligibilityReason) ||
      past.workTicket->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      past.workTicket->schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      past.workTicket->timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      !IsNotOlderThanNativeSubmissionFrontier(*past.workTicket,
                                               m_videoNativeSubmissionFrontier))
    return std::nullopt;

  const auto& slot = m_slots[past.handle.index];
  if (slot.state != RenderSlotState::PRESENT_PAST || !slot.presentation ||
      slot.presentation->handle != past.handle ||
      slot.presentation->workTicket != past.workTicket ||
      !slot.presentation->semanticGeometry)
    return std::nullopt;

  VideoPresentationInfo info;
  info.valid = true;
  info.current = false;
  info.presentationEligibility = past.presentationEligibility;
  info.presentationEligibilityReason = past.presentationEligibilityReason;
  info.identity = past.identity;
  info.handle = past.handle;
  info.workTicket = past.workTicket;
  info.sourcePacketSequence = past.sourcePacketSequence;
  info.decoderRoute = past.decoderRoute;
  info.source = MakeQualifiedVideoSource(
      past.identity, past.sourceColorState, past.sourceCodedFormat, past.sourceScanState,
      past.sourceTemporalState, past.sourceDisplayGeometry);
  info.executionScanState = past.executionScanState;
  info.stereoMode = past.stereoMode;
  info.colorPolicy = past.colorPolicy;
  info.qualifiedResources = past.qualifiedResources;
  info.importedRepresentation = past.importedRepresentation;
  info.rendererExecution = past.rendererExecution;
  info.targetUse = past.targetUse;
  info.rendererCapabilities = rendererCapabilities;

  const auto& semantic = *slot.presentation->semanticGeometry;
  VideoPresentationGeometry geometry;
  geometry.source = {static_cast<float>(semantic.source.x1),
                     static_cast<float>(semantic.source.y1),
                     static_cast<float>(semantic.source.x2),
                     static_cast<float>(semantic.source.y2)};
  geometry.destination = {static_cast<float>(semantic.destination.x1),
                          static_cast<float>(semantic.destination.y1),
                          static_cast<float>(semantic.destination.x2),
                          static_cast<float>(semantic.destination.y2)};
  geometry.view = {static_cast<float>(semantic.view.x1),
                   static_cast<float>(semantic.view.y1),
                   static_cast<float>(semantic.view.x2),
                   static_cast<float>(semantic.view.y2)};
  switch (semantic.rotation)
  {
    case VideoQuarterTurn::DEG_0:
      geometry.orientation = 0;
      break;
    case VideoQuarterTurn::DEG_90:
      geometry.orientation = 90;
      break;
    case VideoQuarterTurn::DEG_180:
      geometry.orientation = 180;
      break;
    case VideoQuarterTurn::DEG_270:
      geometry.orientation = 270;
      break;
  }
  info.geometry = geometry;
  VideoSourceGeometry sourceGeometry{past.identity, info.source.Layout(),
                                     info.source.displayGeometry.sampleAspectRatio,
                                     info.source.displayGeometry.orientationOrigin,
                                     info.source.displayGeometry.orientationDegrees};
  const auto publication = MakeVideoPresentationGeometryPublication(sourceGeometry, semantic);
  if (!publication)
    return std::nullopt;
  info.geometryPublication = *publication;
  return info;
}

bool CRenderManager::IsVideoPresentationWorkAuthorityCurrentLocked(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const
{
  return ticket.IsValid() &&
         ticket.identity.authorityGeneration == m_videoWorkTicketAuthorityGeneration &&
         ticket.schedulerLifecycleGeneration == m_schedulerLifecycleGeneration &&
         ticket.timelineGeneration == m_dvdClock.GetTimelineGeneration();
}

bool CRenderManager::IsExactUnpresentedOutputPredecessorLocked(
    const PresentationFrame& frame, RenderSlotState expected) const
{
  using namespace KODI::VIDEO;
  if (!frame.handle.QueueIndexValid(m_QueueSize) || !frame.handle.HasGeneration() ||
      !frame.identity.IsPresentationAdmissible() || !frame.workTicket ||
      !IsVideoPresentationWorkAuthorityCurrentLocked(*frame.workTicket) ||
      frame.workTicket->source != frame.identity || frame.workTicket->handle != frame.handle ||
      frame.workTicketRevoked ||
      frame.presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE ||
      frame.workTicket->rendererPolicyGeneration != frame.colorPolicy.rendererGeneration ||
      frame.workTicket->displayPolicyGeneration != frame.colorPolicy.displayGeneration ||
      frame.workTicket->settingsPolicyGeneration != frame.colorPolicy.settingsGeneration ||
      !IsNotOlderThanNativeSubmissionFrontier(*frame.workTicket,
                                               m_videoNativeSubmissionFrontier))
    return false;

  if (expected == RenderSlotState::PRESENT_CURRENT)
  {
    if (frame.presentationEligibilityReason != VideoPresentationEligibilityReason::SCHEDULER_CURRENT)
      return false;
  }
  else if (expected == RenderSlotState::PRESENT_PAST)
  {
    if (!IsSchedulerRetainedPresentationReason(frame.presentationEligibilityReason))
      return false;
  }
  else
    return false;

  const auto& slot = m_slots[frame.handle.index];
  // A candidate-authorized frame owns preparation independently of ordinary
  // presentation eligibility. A retention token alone does not revoke an
  // otherwise eligible predecessor; the handoff boundary protects that token.
  return !frame.candidateFrameExecutionAuthorization && slot.state == expected &&
         slot.presentation &&
         slot.presentation->handle == frame.handle && slot.presentation->identity == frame.identity &&
         slot.presentation->workTicket == frame.workTicket && !slot.presentation->workTicketRevoked &&
         slot.physicallyPresentedTicket != frame.workTicket;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
CRenderManager::ObserveUnsubmittedRetainedVideoPredecessor(const VideoPictureIdentity& source) const
{
  std::unique_lock lock(m_presentlock);
  return ObserveUnsubmittedRetainedVideoPredecessorLocked(source);
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
CRenderManager::ObserveUnsubmittedRetainedVideoPredecessorLocked(
    const VideoPictureIdentity& source) const
{
  using namespace KODI::VIDEO;
  if (!m_acceptingPresentations || m_admissionClosurePendingRevocation ||
      m_ownershipInvariantFailed || m_schedulerLifecycle != PresentationLifecycleState::RUNNING)
    return std::nullopt;
  const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST);
  const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
  if (!past || !current || past->identity != source || !past->workTicket ||
      !current->identity.IsPresentationAdmissible() ||
      current->identity.epoch != source.epoch ||
      current->identity.timelineGeneration != source.timelineGeneration ||
      current->identity.sequence <= source.sequence ||
      !IsExactUnpresentedOutputPredecessorLocked(*past, RenderSlotState::PRESENT_PAST) ||
      m_videoNativeSubmissionFrontier == past->workTicket)
    return std::nullopt;
  return past->workTicket;
}

bool CRenderManager::IsVideoPresentationWorkAuthorityCurrent(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const
{
  std::unique_lock lock(m_presentlock);
  return IsVideoPresentationWorkAuthorityCurrentLocked(ticket);
}

KODI::VIDEO::VideoPresentationWorkTicketState CRenderManager::GetVideoPresentationWorkTicketState(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const
{
  if (!ticket.IsValid())
    return KODI::VIDEO::VideoPresentationWorkTicketState::UNKNOWN;

  std::unique_lock lock(m_presentlock);
  using State = KODI::VIDEO::VideoPresentationWorkTicketState;
  if (!IsVideoPresentationWorkAuthorityCurrentLocked(ticket))
    return State::REVOKED;
  if (ticket.identity.value > m_nextVideoWorkTicketIdentity)
    return State::UNKNOWN;
  if (ticket.handle.index <= 0 || ticket.handle.index >= m_QueueSize)
    return State::TERMINAL;

  const auto& slot = m_slots[ticket.handle.index];
  if (slot.state == RenderSlotState::FREE || slot.state == RenderSlotState::UNAVAILABLE ||
      !slot.presentation)
    return State::TERMINAL;

  const auto& frame = *slot.presentation;
  if (frame.handle != ticket.handle || frame.identity != ticket.source || !frame.workTicket)
    return State::TERMINAL;
  if (frame.successorWorkTicket && *frame.successorWorkTicket == ticket)
  {
    if (frame.workTicketRevoked)
      return State::REVOKED;
    return slot.state == RenderSlotState::PRESENT_CURRENT ? State::ISSUED : State::TERMINAL;
  }
  if (*frame.workTicket != ticket)
    return State::TERMINAL;
  if (frame.workTicketRevoked)
    return State::REVOKED;
  if (slot.state == RenderSlotState::SUBMITTING)
    return State::ISSUED;
  return State::VALID;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
CRenderManager::IssueSuccessorVideoPresentationWorkTicket(
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorPolicyResult* successorColorPolicy)
{
  std::unique_lock lock(m_presentlock);
  if (handle.index <= 0 || handle.index >= m_QueueSize ||
      m_nextVideoWorkTicketIdentity == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  auto& slot = m_slots[handle.index];
  if (slot.state != RenderSlotState::PRESENT_CURRENT || !slot.presentation)
    return std::nullopt;
  auto& frame = *slot.presentation;
  if (frame.handle != handle || !frame.workTicket || frame.workTicketRevoked ||
      frame.successorWorkTicket || !frame.workTicket->IsValid() ||
      frame.workTicket->handle != handle || frame.workTicket->source != frame.identity ||
      frame.workTicket->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      frame.workTicket->schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      frame.workTicket->timelineGeneration != m_dvdClock.GetTimelineGeneration())
    return std::nullopt;

  // Same admission, same generations: only the identity of the execution is new.
  auto successor = *frame.workTicket;
  successor.identity = {m_videoWorkTicketAuthorityGeneration, ++m_nextVideoWorkTicketIdentity};
  if (!successor.IsValid())
    return std::nullopt;
  frame.successorWorkTicket = successor;
  if (successorColorPolicy)
    frame.successorColorPolicy = *successorColorPolicy;
  return successor;
}

bool CRenderManager::PromoteSuccessorVideoPresentationWorkTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& successor)
{
  std::unique_lock lock(m_presentlock);
  if (successor.handle.index <= 0 || successor.handle.index >= m_QueueSize)
    return false;
  auto& slot = m_slots[successor.handle.index];
  if (slot.state != RenderSlotState::PRESENT_CURRENT || !slot.presentation)
    return false;
  auto& frame = *slot.presentation;
  if (frame.handle != successor.handle || frame.workTicketRevoked || !frame.workTicket ||
      !frame.successorWorkTicket || *frame.successorWorkTicket != successor)
    return false;
  // A permit still being issued belongs to the predecessor's output; promote only once that
  // exact issue has resolved so its ticket cannot become TERMINAL underneath it.
  if (frame.presentationPermit)
  {
    const auto permit = m_videoPresentationPermits.find(frame.presentationPermit->identity.value);
    if (permit != m_videoPresentationPermits.end() &&
        (permit->second.state == KODI::VIDEO::VideoPresentationPermitState::RESERVED ||
         permit->second.state == KODI::VIDEO::VideoPresentationPermitState::ISSUING))
      return false;
  }
  frame.workTicket = successor;
  frame.successorWorkTicket.reset();
  if (frame.successorColorPolicy)
    frame.colorPolicy = std::move(*frame.successorColorPolicy);
  frame.successorColorPolicy.reset();
  frame.presentationPermit.reset();
  return true;
}

bool CRenderManager::AbandonSuccessorVideoPresentationWorkTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& successor)
{
  std::unique_lock lock(m_presentlock);
  if (successor.handle.index <= 0 || successor.handle.index >= m_QueueSize)
    return false;
  auto& slot = m_slots[successor.handle.index];
  if (!slot.presentation || !slot.presentation->successorWorkTicket ||
      *slot.presentation->successorWorkTicket != successor)
    return false;
  slot.presentation->successorWorkTicket.reset();
  slot.presentation->successorColorPolicy.reset();
  return true;
}

namespace
{
// A successor re-execution may change only the processing preferences. Every generation and
// every route/output decision must be the one the predecessor ticket was admitted under.
bool IsProcessingPreferenceOnlyChange(const KODI::VIDEO::VideoColorPolicyResult& admitted,
                                      const KODI::VIDEO::VideoColorPolicyResult& resolved)
{
  const auto& a = admitted;
  const auto& r = resolved;
  return a.rendererGeneration == r.rendererGeneration &&
         a.displayGeneration == r.displayGeneration &&
         a.settingsGeneration == r.settingsGeneration && a.disposition == r.disposition &&
         a.execution == r.execution && a.safeFallbackExecution == r.safeFallbackExecution &&
         a.reason == r.reason && a.processing.path == r.processing.path &&
         a.processing.dolbyVisionReshape == r.processing.dolbyVisionReshape &&
         a.processing.toneMap == r.processing.toneMap &&
         a.processing.dynamicMetadata == r.processing.dynamicMetadata &&
         a.processing.colorMap.mode == r.processing.colorMap.mode &&
         a.processing.colorMap.peakDetection == r.processing.colorMap.peakDetection &&
         a.desiredOutput.encoding == r.desiredOutput.encoding &&
         a.desiredOutput.mode == r.desiredOutput.mode &&
         a.pictureAdjustmentEligible == r.pictureAdjustmentEligible &&
         a.outputProcessingIntent.has_value() == r.outputProcessingIntent.has_value();
}

bool HasSameProcessingPreferences(const KODI::VIDEO::VideoProcessingColorState& left,
                                  const KODI::VIDEO::VideoProcessingColorState& right)
{
  return left.reconstruction.scaler == right.reconstruction.scaler &&
         left.reconstruction.deband == right.reconstruction.deband &&
         left.pictureAdjustment == right.pictureAdjustment;
}
} // namespace

void CRenderManager::ProgressProcessingReexecution()
{
  using KODI::VIDEO::PresentationPlaybackMode;
  std::optional<PresentationFrame> current;
  bool paused = false;
  {
    std::unique_lock lock(m_presentlock);
    if (m_current.QueueIndexValid(m_QueueSize))
      current = GetSlotPresentation(m_current, RenderSlotState::PRESENT_CURRENT);
    paused = GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) ==
             PresentationPlaybackMode::PAUSED_HOLD;
  }
  if (!current || !current->workTicket || !m_pRenderer)
  {
    if (m_processingReexecutionRequested.exchange(false))
      CLog::Log(LOGINFO,
                "VIDEO-PROCESSING-REEXECUTION result=SKIPPED reason={} paused={}",
                !current ? "NO_CURRENT_FRAME"
                : !current->workTicket ? "NO_WORK_TICKET"
                                       : "NO_RENDERER",
                paused);
    return;
  }

  // 1. One successor at a time: resolve the outstanding one before considering a newer request.
  if (current->successorWorkTicket)
  {
    const auto successor = *current->successorWorkTicket;
    const auto status = m_pRenderer->ObserveProcessingReexecution(current->handle, successor);
    if (status == RendererProcessingReexecutionStatus::PENDING)
      return;
    if (status == RendererProcessingReexecutionStatus::PUBLISHED &&
        PromoteSuccessorVideoPresentationWorkTicket(successor))
    {
      m_pRenderer->RetireSupersededProcessingOutputs(current->handle, successor);
      CLog::Log(LOGINFO,
                "VIDEO-PROCESSING-REEXECUTION result=PROMOTED source={}:{}:{} ticket={}",
                current->identity.epoch, current->identity.sequence,
                current->identity.timelineGeneration, successor.identity.value);
      current->workTicket = successor;
      if (current->successorColorPolicy)
        current->colorPolicy = *current->successorColorPolicy;
    }
    else if (status != RendererProcessingReexecutionStatus::PUBLISHED)
    {
      static_cast<void>(AbandonSuccessorVideoPresentationWorkTicket(successor));
      CLog::Log(LOGINFO,
                "VIDEO-PROCESSING-REEXECUTION result=ABANDONED source={}:{}:{} ticket={}",
                current->identity.epoch, current->identity.sequence,
                current->identity.timelineGeneration, successor.identity.value);
    }
    else
      return; // Published, but promotion must wait for the predecessor's permit to resolve.
    current->successorWorkTicket.reset();
    current->successorColorPolicy.reset();
  }

  // 2. A pending processing change. Outside a paused hold the next submitted picture already
  // carries it, so the request is simply consumed.
  if (!m_processingReexecutionRequested.exchange(false))
    return;
  const auto skip = [&](const char* reason)
  {
    CLog::Log(LOGINFO,
              "VIDEO-PROCESSING-REEXECUTION result=SKIPPED reason={} source={}:{}:{} "
              "scaler={} adjustmentNeutral={}",
              reason, current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration,
              static_cast<int>(current->colorPolicy.processing.reconstruction.scaler),
              current->colorPolicy.processing.pictureAdjustment.IsNeutral());
  };
  if (!paused)
    return skip("NOT_PAUSED_HOLD");
  if (current->presentMethod == PRESENT_METHOD_BOB)
    return skip("BOB");

  VideoPicture picture;
  picture.identity = current->identity;
  picture.sourceColorState = current->sourceColorState;
  picture.executionScanState = current->executionScanState;
  const auto resolved = ResolveColorPolicy(picture);
  if (!IsProcessingPreferenceOnlyChange(current->colorPolicy, resolved) ||
      resolved.rendererGeneration != current->workTicket->rendererPolicyGeneration ||
      resolved.displayGeneration != current->workTicket->displayPolicyGeneration ||
      resolved.settingsGeneration != current->workTicket->settingsPolicyGeneration)
  {
    // Not a processing-only change: requalification has its own owner.
    CLog::Log(LOGINFO,
              "VIDEO-PROCESSING-REEXECUTION result=DECLINED reason=NOT_PROCESSING_ONLY "
              "source={}:{}:{}",
              current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration);
    return;
  }
  if (HasSameProcessingPreferences(current->colorPolicy.processing, resolved.processing))
  {
    CLog::Log(LOGINFO,
              "VIDEO-PROCESSING-REEXECUTION result=SKIPPED reason=PROCESSING_UNCHANGED "
              "source={}:{}:{} path={} scaler={} resolvedScaler={} adjustmentEligible={}",
              current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration, static_cast<int>(resolved.processing.path),
              static_cast<int>(current->colorPolicy.processing.reconstruction.scaler),
              static_cast<int>(resolved.processing.reconstruction.scaler),
              resolved.pictureAdjustmentEligible);
    return;
  }

  const auto successor = IssueSuccessorVideoPresentationWorkTicket(current->handle, &resolved);
  if (!successor)
    return skip("SUCCESSOR_NOT_ISSUED");
  if (!m_pRenderer->RequestProcessingReexecution(current->handle, *current->workTicket,
                                                 *successor, resolved.processing))
  {
    static_cast<void>(AbandonSuccessorVideoPresentationWorkTicket(*successor));
    CLog::Log(LOGINFO,
              "VIDEO-PROCESSING-REEXECUTION result=DECLINED reason=RENDERER source={}:{}:{}",
              current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration);
    return;
  }
  CLog::Log(LOGINFO,
            "VIDEO-PROCESSING-REEXECUTION result=REQUESTED source={}:{}:{} predecessor={} "
            "successor={}",
            current->identity.epoch, current->identity.sequence,
            current->identity.timelineGeneration, current->workTicket->identity.value,
            successor->identity.value);
}

bool CRenderManager::ValidateVideoPresentationWorkTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const
{
  return GetVideoPresentationWorkTicketState(ticket) ==
         KODI::VIDEO::VideoPresentationWorkTicketState::VALID;
}

std::optional<KODI::VIDEO::VideoPresentationPreparationSnapshot>
CRenderManager::GetVideoPresentationPreparationSnapshot(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket, bool requireQueued) const
{
  return GetVideoPresentationPreparationSnapshotImpl(ticket, requireQueued, false);
}

std::optional<KODI::VIDEO::VideoPresentationPreparationSnapshot>
CRenderManager::GetVideoPresentationPreparationSnapshotImpl(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket, bool requireQueued,
    bool retainedOnly) const
{
  using namespace KODI::VIDEO;
  if (!ticket.IsValid())
    return std::nullopt;

  // Match the selected-source lock order: renderer/semantic authority first,
  // then the scheduler slot. No scheduler state is changed here.
  std::unique_lock stateLock(m_statelock);
  if (!m_pRenderer || m_renderState != STATE_CONFIGURED ||
      m_rendererExecutionGeneration != ticket.rendererExecutionGeneration ||
      !m_publishedRendererCapabilities ||
      m_publishedRendererCapabilities->rendererExecutionGeneration !=
          ticket.rendererExecutionGeneration)
    return std::nullopt;

  const auto semantic = GetAuthoritativeSemanticGeometry();
  if (!semantic || !semantic->IsStructurallyValid())
    return std::nullopt;

  std::unique_lock presentationLock(m_presentlock);
  if (!m_acceptingPresentations ||
      (requireQueued && (m_forceNext || m_ownershipInvariantFailed ||
                         m_admissionClosurePendingRevocation || m_bTriggerUpdateResolution ||
                         m_processingReexecutionRequested.load() ||
                         m_schedulerLifecycle != PresentationLifecycleState::RUNNING)) ||
      ticket.identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      ticket.schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      ticket.timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      ticket.handle.index <= 0 || ticket.handle.index >= m_QueueSize)
    return std::nullopt;

  const auto& slot = m_slots[ticket.handle.index];
  const bool queued = slot.state == RenderSlotState::QUEUED &&
                      std::find(m_queued.begin(), m_queued.end(), ticket.handle) != m_queued.end();
  const bool selectedCurrent = slot.state == RenderSlotState::PRESENT_CURRENT &&
                               m_current == ticket.handle;
  // Retained continuation is deliberately separate from new preparation admission.
  // Reuse the existing unsubmitted-predecessor authority while holding the same
  // scheduler lock as the snapshot reconstruction, including the native frontier.
  const bool retained = retainedOnly && !requireQueued &&
      ObserveUnsubmittedRetainedVideoPredecessorLocked(ticket.source) == std::optional{ticket};
  const bool sourceRoleAllowed = retainedOnly ? retained :
      (queued || (!requireQueued && selectedCurrent));
  if (!sourceRoleAllowed || !slot.presentation ||
      slot.presentation->handle != ticket.handle || slot.presentation->identity != ticket.source ||
      !slot.presentation->workTicket || *slot.presentation->workTicket != ticket ||
      slot.presentation->workTicketRevoked ||
      ((requireQueued || retainedOnly) && slot.presentation->successorWorkTicket) ||
      slot.presentation->colorPolicy.rendererGeneration != ticket.rendererPolicyGeneration ||
      slot.presentation->colorPolicy.displayGeneration != ticket.displayPolicyGeneration ||
      slot.presentation->colorPolicy.settingsGeneration != ticket.settingsPolicyGeneration ||
      (selectedCurrent &&
       slot.presentation->presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE))
    return std::nullopt;

  const auto& frame = *slot.presentation;
  // The retained bridge currently qualifies single-picture progressive work only.
  // Do not extend field-output, forced selection, or non-normal playback authority.
  if (retainedOnly && (m_bTriggerUpdateResolution ||
                       m_processingReexecutionRequested.load() ||
                       GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) !=
                           PresentationPlaybackMode::NORMAL_FORWARD ||
                       frame.presentMethod != PRESENT_METHOD_SINGLE || frame.selectedFieldSample ||
                       frame.selectedFieldOutputOperation ||
                       frame.request != PresentationRequestType::NORMAL ||
                       frame.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB))
    return std::nullopt;
  const auto source = MakeQualifiedVideoSource(
      frame.identity, frame.sourceColorState, frame.sourceCodedFormat, frame.sourceScanState,
      frame.sourceTemporalState, frame.sourceDisplayGeometry);
  VideoSourceGeometry sourceGeometry{frame.identity, source.Layout(),
                                     source.displayGeometry.sampleAspectRatio,
                                     source.displayGeometry.orientationOrigin,
                                     source.displayGeometry.orientationDegrees};
  const auto geometry = MakeVideoPresentationGeometryPublication(sourceGeometry, *semantic);
  if (!geometry)
    return std::nullopt;

  std::optional<VideoFieldOutputOperationIdentity> fieldOutputOperation;
  if (frame.presentMethod == PRESENT_METHOD_BOB)
  {
    fieldOutputOperation = MakeVideoFieldOutputOperationIdentity(
        frame.fieldRequirement, frame.identity, ticket.rendererExecutionGeneration,
        ticket.runtimeGeneration, 0);
    if (!fieldOutputOperation)
      return std::nullopt;
  }

  VideoPresentationPreparationSnapshot snapshot{ticket, *geometry, fieldOutputOperation};
  return snapshot.IsValid() ? std::optional{std::move(snapshot)} : std::nullopt;
}

bool CRenderManager::ValidateVideoPresentationPreparationSnapshot(
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    bool requireQueued) const
{
  return ValidateVideoPresentationPreparationSnapshotImpl(snapshot, requireQueued, false);
}

bool CRenderManager::ValidateRetainedVideoPresentationPreparationSnapshot(
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) const
{
  return ValidateVideoPresentationPreparationSnapshotImpl(snapshot, false, true);
}

bool CRenderManager::ValidateVideoPresentationPreparationSnapshotImpl(
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    bool requireQueued, bool retainedOnly) const
{
  if (!snapshot.IsValid())
    return false;
  const auto current = GetVideoPresentationPreparationSnapshotImpl(
      snapshot.workTicket, requireQueued, retainedOnly);
  // The exact ticket/slot generation makes source facts immutable for this
  // slot lifetime. Semantic identity is separately monotonic and revokes the
  // snapshot whenever the renderer's transform facts change.
  return current && current->workTicket == snapshot.workTicket &&
         current->geometry.frame == snapshot.geometry.frame &&
         current->geometry.semantic == snapshot.geometry.semantic &&
         current->geometry.source.frame == snapshot.geometry.source.frame &&
         current->fieldOutputOperation == snapshot.fieldOutputOperation;
}

KODI::VIDEO::VideoPresentationOutputDisposition
CRenderManager::GetVideoPresentationOutputDisposition(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output) const
{
  std::unique_lock lock(m_presentlock);
  const auto disposition = GetVideoPresentationOutputDispositionLocked(ticket, output);
  if (KODI::UTILS::FlightRecorderIsEnabled() &&
      disposition.state != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE)
  {
    const auto current = GetCurrentPresentation();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(disposition.reason), 287,
        {ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
         ticket.identity.authorityGeneration, ticket.identity.value,
         current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
         current.workTicket ? current.workTicket->identity.authorityGeneration : 0,
         current.workTicket ? current.workTicket->identity.value : 0,
         static_cast<uint64_t>(disposition.state),
         static_cast<uint64_t>(disposition.reason)});
  }
  if (KODI::UTILS::FlightRecorderIsEnabled() &&
      disposition.state != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(disposition.state), 281,
        {ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
         ticket.identity.authorityGeneration, ticket.identity.value,
         output.publicationGeneration, output.poolGeneration, output.slot,
         output.slotGeneration, output.targetGeneration, output.runtimeOwnerIdentity,
         output.runtimeGeneration});
  if (KODI::UTILS::FlightRecorderIsEnabled() &&
      disposition.state != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(disposition.reason), 282,
        {ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
         ticket.identity.authorityGeneration, ticket.identity.value,
         output.publicationGeneration, output.poolGeneration, output.slot,
         output.slotGeneration, output.targetGeneration,
         static_cast<uint64_t>(disposition.state), output.runtimeGeneration});
  return disposition;
}

std::optional<KODI::VIDEO::VideoPresentationOutputRetentionLease>
CRenderManager::RetainVideoPresentationOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease*
        candidateInputRetentionLease)
{
  using namespace KODI::VIDEO;
  std::unique_lock lock(m_presentlock);
  const auto disposition = GetVideoPresentationOutputDispositionLocked(ticket, output);
  bool exactCandidateInputRetention{};
  if (candidateInputRetentionLease && candidateInputRetentionLease->IsValid() &&
      candidateInputRetentionLease->m_token &&
      candidateInputRetentionLease->WorkTicket() &&
      *candidateInputRetentionLease->WorkTicket() == ticket &&
      ticket.handle.index > 0 && ticket.handle.index < m_QueueSize &&
      IsVideoPresentationWorkAuthorityCurrentLocked(ticket))
  {
    const auto& slot = m_slots[ticket.handle.index];
    const auto retained = slot.candidateInputRetentionLease.lock();
    exactCandidateInputRetention = retained == candidateInputRetentionLease->m_token &&
        retained && retained->workTicket == ticket && slot.presentation &&
        slot.presentation->handle == ticket.handle && slot.presentation->identity == ticket.source &&
        slot.presentation->workTicket == std::optional{ticket} &&
        slot.presentation->candidateFrameExecutionAuthorization &&
        slot.presentation->candidateFrameExecutionAuthorization->IsValid() &&
        slot.presentation->candidateFrameExecutionAuthorization->frameIdentity == ticket.source &&
        slot.presentation->candidateFrameExecutionAuthorization->frameHandle == ticket.handle &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.owner.value ==
            ticket.runtimeOwnerIdentity &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.runtimeGeneration ==
            ticket.runtimeGeneration &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.executionContextGeneration ==
            ticket.executionContextGeneration &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.presentationGeneration.value ==
            ticket.presentationTargetGeneration &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.presentationIdentity ==
            ticket.presentationTargetIdentity &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.outputPolicy.authorityIdentity ==
            ticket.outputPolicyAuthorityIdentity &&
        slot.presentation->candidateFrameExecutionAuthorization->executionBinding.outputPolicy.generation ==
            ticket.outputPolicyGeneration &&
        HasCurrentCandidateInputRetentionLeaseLocked(*slot.presentation);
  }
  if (!output.IsValid() || output.directOutput || output.completionTimelineValue == 0 ||
      output.outputTransformGeneration == 0 ||
      (disposition.state != VideoPresentationEligibilityState::ELIGIBLE &&
       !exactCandidateInputRetention) ||
      (candidateInputRetentionLease && !exactCandidateInputRetention) ||
      m_nextVideoPresentationOutputRetentionLeaseIdentity ==
          std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  // A candidate may retry preparation while the same publication remains current. Return its
  // original lease; once a ticket has a sealed output, never substitute a later publication.
  for (auto it = m_videoPresentationOutputRetentionLeases.begin();
       it != m_videoPresentationOutputRetentionLeases.end();)
  {
    auto token = it->second.lock();
    if (!token)
    {
      it = m_videoPresentationOutputRetentionLeases.erase(it);
      continue;
    }
    if (token->workTicket == ticket)
    {
      if (token->output != output ||
          (token->state != VideoPresentationOutputRetentionLeaseState::AVAILABLE &&
           token->state != VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED))
        return std::nullopt;
      return VideoPresentationOutputRetentionLease{std::move(token)};
    }
    ++it;
  }

  auto token = std::make_shared<VideoPresentationOutputRetentionLeaseToken>();
  token->identity = {ticket.identity.authorityGeneration,
                     ++m_nextVideoPresentationOutputRetentionLeaseIdentity};
  token->workTicket = ticket;
  token->output = output;
  m_videoPresentationOutputRetentionLeases.emplace(token->identity.value, token);
  return VideoPresentationOutputRetentionLease{std::move(token)};
}

std::optional<KODI::VIDEO::VideoPresentationCandidateInputRetentionLease>
CRenderManager::RetainCandidateVideoInput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization)
{
  using namespace KODI::VIDEO;
  std::unique_lock lock(m_presentlock);
  if (!ticket.IsValid() || !authorization.IsValid() || !m_acceptingPresentations ||
      m_nextCandidateVideoInputRetentionLeaseIdentity == std::numeric_limits<uint64_t>::max() ||
      ticket.identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      ticket.schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      ticket.timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      ticket.handle.index <= 0 || ticket.handle.index >= m_QueueSize || m_current != ticket.handle)
    return std::nullopt;

  auto& slot = m_slots[ticket.handle.index];
  if (slot.state != RenderSlotState::PRESENT_CURRENT || !slot.presentation ||
      slot.presentation->handle != ticket.handle || slot.presentation->identity != ticket.source ||
      !slot.presentation->workTicket || *slot.presentation->workTicket != ticket ||
      slot.presentation->workTicketRevoked ||
      slot.presentation->presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE ||
      slot.presentation->candidateFrameExecutionAuthorization !=
          std::optional{authorization} ||
      authorization.frameIdentity != ticket.source || authorization.frameHandle != ticket.handle ||
      authorization.rendererLifecycleGeneration != ticket.rendererLifecycleGeneration ||
      authorization.rendererExecutionGeneration != ticket.rendererExecutionGeneration ||
      authorization.executionBinding.owner.value != ticket.runtimeOwnerIdentity ||
      authorization.executionBinding.runtimeGeneration != ticket.runtimeGeneration ||
      authorization.executionBinding.executionContextGeneration !=
          ticket.executionContextGeneration ||
      authorization.executionBinding.presentationGeneration.value !=
          ticket.presentationTargetGeneration ||
      authorization.executionBinding.presentationIdentity != ticket.presentationTargetIdentity ||
      authorization.executionBinding.outputPolicy.authorityIdentity !=
          ticket.outputPolicyAuthorityIdentity ||
      authorization.executionBinding.outputPolicy.generation != ticket.outputPolicyGeneration)
    return std::nullopt;

  if (auto retained = slot.candidateInputRetentionLease.lock())
  {
    if (retained->workTicket != ticket || !retained->identity.IsValid() ||
        retained->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration)
      return std::nullopt;
    return VideoPresentationCandidateInputRetentionLease{std::move(retained)};
  }

  auto token = std::make_shared<VideoPresentationCandidateInputRetentionLeaseToken>();
  token->identity = {m_videoWorkTicketAuthorityGeneration,
                     ++m_nextCandidateVideoInputRetentionLeaseIdentity};
  token->workTicket = ticket;
  slot.candidateInputRetentionLease = token;
  return VideoPresentationCandidateInputRetentionLease{std::move(token)};
}

KODI::VIDEO::VideoPresentationOutputDisposition
CRenderManager::GetVideoPresentationOutputDispositionLocked(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output) const
{
  using namespace KODI::VIDEO;
  VideoPresentationOutputDisposition result;
  result.workTicket = ticket;
  result.output = output;
  const auto reject = [&](VideoPresentationEligibilityReason reason)
  {
    result.state = VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
    result.reason = reason;
    return result;
  };

  if (!ticket.IsValid() || !output.IsValid() || output.workTicketIdentity != ticket.identity ||
      output.source != ticket.source || output.runtimeOwnerIdentity != ticket.runtimeOwnerIdentity ||
      output.runtimeGeneration != ticket.runtimeGeneration ||
      output.executionContextGeneration != ticket.executionContextGeneration ||
      (output.directOutput && output.targetGeneration != ticket.presentationTargetGeneration))
    return reject(VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  if (ticket.identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      ticket.schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      ticket.timelineGeneration != m_dvdClock.GetTimelineGeneration())
    return reject(VideoPresentationEligibilityReason::TIMELINE_INVALIDATED);

  if (!IsNotOlderThanNativeSubmissionFrontier(ticket, m_videoNativeSubmissionFrontier))
    return reject(VideoPresentationEligibilityReason::OUTPUT_FRONTIER_REJECTED);

  if (ticket.handle.index <= 0 || ticket.handle.index >= m_QueueSize)
    return reject(VideoPresentationEligibilityReason::WORK_TERMINAL);
  const auto& slot = m_slots[ticket.handle.index];
  if (!slot.presentation || slot.presentation->handle != ticket.handle ||
      slot.presentation->identity != ticket.source || !slot.presentation->workTicket ||
      *slot.presentation->workTicket != ticket)
    return reject(VideoPresentationEligibilityReason::WORK_TERMINAL);

  const auto& frame = *slot.presentation;
  if (frame.workTicketRevoked)
    return reject(VideoPresentationEligibilityReason::WORK_REVOKED);
  if (frame.colorPolicy.rendererGeneration != ticket.rendererPolicyGeneration ||
      frame.colorPolicy.displayGeneration != ticket.displayPolicyGeneration ||
      frame.colorPolicy.settingsGeneration != ticket.settingsPolicyGeneration)
    return reject(VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  // A direct image is acquired for the current selection only, never retained for a past frame.
  if (output.directOutput && (slot.state == RenderSlotState::PRESENT_PAST ||
                             (slot.state == RenderSlotState::PRESENT_CURRENT &&
                              m_current != ticket.handle)))
    return reject(VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  if (slot.state == RenderSlotState::QUEUED)
  {
    result.state = VideoPresentationEligibilityState::PENDING_SCHEDULER_DECISION;
    result.reason = VideoPresentationEligibilityReason::AWAITING_SELECTION;
    return result;
  }

  if ((slot.state != RenderSlotState::PRESENT_CURRENT &&
       slot.state != RenderSlotState::PRESENT_PAST) ||
      frame.presentationEligibility == VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE)
    return reject(frame.presentationEligibilityReason ==
                          VideoPresentationEligibilityReason::SCHEDULER_DROPPED
                      ? VideoPresentationEligibilityReason::SCHEDULER_DROPPED
                      : VideoPresentationEligibilityReason::WORK_TERMINAL);

  if (frame.presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE)
  {
    result.state = VideoPresentationEligibilityState::PENDING_SCHEDULER_DECISION;
    result.reason = VideoPresentationEligibilityReason::AWAITING_SELECTION;
    return result;
  }

  if (slot.state == RenderSlotState::PRESENT_PAST &&
      !IsSchedulerRetainedPresentationReason(frame.presentationEligibilityReason))
    return reject(VideoPresentationEligibilityReason::WORK_TERMINAL);

  if (frame.presentMethod == PRESENT_METHOD_BOB)
  {
    const auto& selectedOperation = frame.selectedFieldOutputOperation;
    if (!frame.selectedFieldSample || !selectedOperation)
    {
      result.state = VideoPresentationEligibilityState::PENDING_SCHEDULER_DECISION;
      result.reason = VideoPresentationEligibilityReason::AWAITING_SELECTION;
      return result;
    }
    const auto expected = MakeVideoFieldOutputOperationIdentity(
        frame.fieldRequirement, frame.identity, ticket.rendererExecutionGeneration,
        ticket.runtimeGeneration, frame.selectedFieldSample->identity.ordinal);
    if (!expected || expected != selectedOperation || output.fieldOutputOperation != expected)
      return reject(VideoPresentationEligibilityReason::OUTPUT_MISMATCH);
  }
  else if (output.fieldOutputOperation)
    return reject(VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  result.state = VideoPresentationEligibilityState::ELIGIBLE;
  result.reason = slot.state == RenderSlotState::PRESENT_CURRENT
                      ? VideoPresentationEligibilityReason::SCHEDULER_CURRENT
                      : frame.presentationEligibilityReason;
  return result;
}

std::optional<KODI::VIDEO::VideoPresentationPermit> CRenderManager::ReserveVideoPresentationPermit(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    uint64_t feedbackId,
    const KODI::VIDEO::VideoPresentationOutputRetentionLease* retentionLease)
{
  using namespace KODI::VIDEO;
  std::unique_lock lock(m_presentlock);
  const bool tracePermit = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t diagnosticRequest = tracePermit
                                        ? ++m_nextVideoPermitDiagnosticRequest
                                        : 0;
  if (tracePermit)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SELECT,
        0, 249,
        {diagnosticRequest, ticket.identity.value, ticket.source.epoch,
         ticket.source.sequence, ticket.source.timelineGeneration,
         static_cast<uint64_t>(ticket.handle.index), ticket.handle.generation,
         output.publicationGeneration,
         output.slotGeneration, output.targetGeneration, feedbackId,
         static_cast<uint64_t>(m_schedulerLifecycle)});
  // Completed attempts no longer need a live record: the monotonically increasing permit
  // identity makes an absent, previously-issued identity terminal. Prune these tombstones here
  // so repeated frame presentation does not grow the registry for the lifetime of playback.
  std::erase_if(m_videoPresentationPermits, [](const auto& entry)
                {
                  const auto state = entry.second.state;
                  return state == VideoPresentationPermitState::CANCELLED ||
                         state == VideoPresentationPermitState::REVOKED ||
                         state == VideoPresentationPermitState::DEFINITIVELY_NOT_SUBMITTED ||
                         state == VideoPresentationPermitState::DISCARDED ||
                         state == VideoPresentationPermitState::TERMINAL;
                });
  VideoPresentationOutputDisposition disposition;
  std::shared_ptr<VideoPresentationOutputRetentionLeaseToken> retentionToken;
  bool retentionLeaseCurrent{};
  if (retentionLease && retentionLease->IsValid())
  {
    const auto identity = retentionLease->Identity();
    const auto registered = m_videoPresentationOutputRetentionLeases.find(identity.value);
    if (identity.authorityGeneration == ticket.identity.authorityGeneration &&
        identity.authorityGeneration == m_videoWorkTicketAuthorityGeneration &&
        registered != m_videoPresentationOutputRetentionLeases.end())
    {
      retentionToken = registered->second.lock();
      const bool exactToken = retentionToken == retentionLease->m_token && retentionToken &&
                              retentionToken->identity == identity &&
                              retentionToken->workTicket == ticket &&
                              retentionToken->output == output;
      if (exactToken && retentionToken->state ==
                            VideoPresentationOutputRetentionLeaseState::AVAILABLE)
        retentionLeaseCurrent = true;
      else if (exactToken && retentionToken->state ==
                                 VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED)
      {
        const auto reserved = m_videoPresentationPermits.find(
            retentionToken->boundPermit.value);
        retentionLeaseCurrent = reserved != m_videoPresentationPermits.end() &&
            reserved->second.retentionLease == retentionToken &&
            reserved->second.state == VideoPresentationPermitState::RESERVED &&
            reserved->second.permit.workTicket == ticket &&
            reserved->second.permit.output == output &&
            reserved->second.permit.feedbackId == feedbackId &&
            reserved->second.permit.outputRetentionLeaseIdentity ==
                std::optional{identity};
      }
    }
  }
  const bool requestedRetentionLease = retentionLease != nullptr;
  bool duplicateFeedback{};
  using Reject = KODI::UTILS::FlightVideoPermitRejectReason;
  Reject firstFailure = Reject::NONE;
  uint64_t evaluatedGates{};
  uint64_t passedGates{};
#define PERMIT_GATE(bit, condition, reason, expectedValue, observedValue) \
  do { \
    if (firstFailure == Reject::NONE) { \
      const bool gatePassed = (condition); \
      if (tracePermit) { \
        evaluatedGates |= (uint64_t{1} << (bit)); \
        if (gatePassed) passedGates |= (uint64_t{1} << (bit)); \
        KODI::UTILS::RecordFlightEvent( \
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT, \
            gatePassed ? KODI::UTILS::FlightEvent::STATE \
                       : KODI::UTILS::FlightEvent::REJECT, \
            static_cast<uint16_t>(gatePassed), 270, \
            {diagnosticRequest, static_cast<uint64_t>((bit) + 1), \
             static_cast<uint64_t>(gatePassed), static_cast<uint64_t>(expectedValue), \
             static_cast<uint64_t>(observedValue), ticket.source.epoch, \
             ticket.source.sequence, ticket.source.timelineGeneration, \
             ticket.identity.value, ticket.identity.authorityGeneration, \
             output.workTicketIdentity.value, output.targetGeneration}); \
      } \
      if (!gatePassed) firstFailure = Reject::reason; \
    } \
  } while (false)
  PERMIT_GATE(0, ticket.IsValid(), TICKET_INVALID, 1, ticket.IsValid());
  PERMIT_GATE(1, output.IsValid(), OUTPUT_INVALID, 1, output.IsValid());
  PERMIT_GATE(2, feedbackId != 0, FEEDBACK_ID_ZERO, 1, feedbackId != 0);
  PERMIT_GATE(3, m_schedulerLifecycle == PresentationLifecycleState::RUNNING,
              SCHEDULER_NOT_RUNNING, PresentationLifecycleState::RUNNING,
              m_schedulerLifecycle);
  PERMIT_GATE(4, ticket.identity.authorityGeneration == m_videoWorkTicketAuthorityGeneration,
              TICKET_AUTHORITY_GENERATION, m_videoWorkTicketAuthorityGeneration,
              ticket.identity.authorityGeneration);
  PERMIT_GATE(5, ticket.schedulerLifecycleGeneration == m_schedulerLifecycleGeneration,
              SCHEDULER_LIFECYCLE_GENERATION, m_schedulerLifecycleGeneration,
              ticket.schedulerLifecycleGeneration);
  PERMIT_GATE(6, ticket.timelineGeneration == m_dvdClock.GetTimelineGeneration(),
              TIMELINE_GENERATION, m_dvdClock.GetTimelineGeneration(), ticket.timelineGeneration);
  if (firstFailure == Reject::NONE)
    disposition = GetVideoPresentationOutputDispositionLocked(ticket, output);
  const bool retainedOutputMayOutliveSourceSlot =
      retentionLeaseCurrent &&
      disposition.state == VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE &&
      (disposition.reason == VideoPresentationEligibilityReason::WORK_TERMINAL ||
       disposition.reason == VideoPresentationEligibilityReason::WORK_REVOKED);
  PERMIT_GATE(7, disposition.state == VideoPresentationEligibilityState::ELIGIBLE ||
                      retainedOutputMayOutliveSourceSlot,
              OUTPUT_DISPOSITION_NOT_ELIGIBLE, VideoPresentationEligibilityState::ELIGIBLE,
              disposition.state);
  PERMIT_GATE(8, output.runtimeOwnerIdentity == ticket.runtimeOwnerIdentity,
              RUNTIME_OWNER_MISMATCH, ticket.runtimeOwnerIdentity, output.runtimeOwnerIdentity);
  PERMIT_GATE(9, output.runtimeGeneration == ticket.runtimeGeneration,
              RUNTIME_GENERATION_MISMATCH, ticket.runtimeGeneration, output.runtimeGeneration);
  PERMIT_GATE(10, output.executionContextGeneration == ticket.executionContextGeneration,
              EXECUTION_CONTEXT_MISMATCH, ticket.executionContextGeneration,
              output.executionContextGeneration);
  PERMIT_GATE(11, output.workTicketIdentity == ticket.identity, WORK_TICKET_MISMATCH,
              ticket.identity.value, output.workTicketIdentity.value);
  PERMIT_GATE(12, output.source == ticket.source, SOURCE_MISMATCH,
              ticket.source.sequence, output.source.sequence);
  PERMIT_GATE(13, output.targetGeneration != 0, OUTPUT_TARGET_GENERATION_ZERO,
              1, output.targetGeneration != 0);
  PERMIT_GATE(14, ticket.presentationTargetGeneration != 0 &&
                      ticket.presentationTargetIdentity.IsValid(), PRESENTATION_TARGET_INVALID,
              1, ticket.presentationTargetGeneration != 0 &&
                     ticket.presentationTargetIdentity.IsValid());
  if (firstFailure == Reject::NONE)
    duplicateFeedback = std::any_of(
        m_videoPresentationPermits.begin(), m_videoPresentationPermits.end(),
        [feedbackId, &retentionToken](const auto& entry)
        {
          const bool isThisReservedRetentionPermit = retentionToken &&
              retentionToken->state ==
                  KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED &&
              retentionToken->boundPermit.value == entry.first &&
              entry.second.retentionLease == retentionToken &&
              entry.second.state == KODI::VIDEO::VideoPresentationPermitState::RESERVED;
          return !isThisReservedRetentionPermit &&
                 entry.second.permit.feedbackId == feedbackId &&
                 entry.second.state != VideoPresentationPermitState::TERMINAL &&
                 entry.second.state != VideoPresentationPermitState::DISCARDED &&
                 entry.second.state != VideoPresentationPermitState::CANCELLED &&
                 entry.second.state != VideoPresentationPermitState::REVOKED &&
                 entry.second.state != VideoPresentationPermitState::DEFINITIVELY_NOT_SUBMITTED;
        });
  PERMIT_GATE(15, !duplicateFeedback, DUPLICATE_FEEDBACK_ID, 0, duplicateFeedback);
  PERMIT_GATE(16, m_nextVideoPresentationPermitIdentity !=
                      std::numeric_limits<uint64_t>::max(), PERMIT_ID_EXHAUSTED,
              std::numeric_limits<uint64_t>::max(), m_nextVideoPresentationPermitIdentity);
  PERMIT_GATE(17, !requestedRetentionLease || retentionLeaseCurrent,
              OUTPUT_DISPOSITION_NOT_ELIGIBLE, 1, retentionLeaseCurrent);
#undef PERMIT_GATE
  if (tracePermit)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(firstFailure), 250,
        {diagnosticRequest, ticket.identity.value, ticket.source.epoch,
         ticket.source.sequence, ticket.source.timelineGeneration,
         ticket.identity.authorityGeneration, ticket.schedulerLifecycleGeneration,
         ticket.timelineGeneration, output.publicationGeneration, output.slotGeneration,
         output.targetGeneration, feedbackId});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        firstFailure == Reject::NONE ? KODI::UTILS::FlightEvent::ADMIT
                                     : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(firstFailure), 251,
        {diagnosticRequest, ticket.identity.value, ticket.source.epoch,
         ticket.source.sequence, ticket.source.timelineGeneration,
         static_cast<uint64_t>(ticket.handle.index), ticket.handle.generation,
         output.runtimeOwnerIdentity, output.runtimeGeneration,
         output.executionContextGeneration, output.targetGeneration,
         feedbackId});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(firstFailure), 265,
        {diagnosticRequest, evaluatedGates, passedGates,
         static_cast<uint64_t>(firstFailure), static_cast<uint64_t>(disposition.state),
         static_cast<uint64_t>(disposition.reason), ticket.identity.value,
         ticket.identity.authorityGeneration, ticket.schedulerLifecycleGeneration,
         ticket.timelineGeneration, output.targetGeneration, feedbackId});
  }
  if (firstFailure != Reject::NONE)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(VideoPresentationPermitState::UNKNOWN), 1,
        {ticket.identity.value, ticket.source.epoch, ticket.source.sequence,
         ticket.source.timelineGeneration, ticket.handle.generation, output.publicationGeneration,
         output.slotGeneration, output.targetGeneration, feedbackId,
         static_cast<uint64_t>(ticket.handle.index), ticket.handle.generation,
         0});
    return std::nullopt;
  }

  if (retentionToken && retentionToken->state ==
                            VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED)
  {
    const auto reserved = m_videoPresentationPermits.find(retentionToken->boundPermit.value);
    if (reserved != m_videoPresentationPermits.end() &&
        reserved->second.retentionLease == retentionToken &&
        reserved->second.state == VideoPresentationPermitState::RESERVED &&
        reserved->second.permit.workTicket == ticket &&
        reserved->second.permit.output == output &&
        reserved->second.permit.feedbackId == feedbackId)
      return reserved->second.permit;
    return std::nullopt;
  }

  VideoPresentationPermit permit;
  permit.identity = {m_videoPresentationPermitAuthorityGeneration,
                     ++m_nextVideoPresentationPermitIdentity};
  permit.workTicket = ticket;
  permit.workTicketIdentity = ticket.identity;
  permit.source = ticket.source;
  permit.handle = ticket.handle;
  permit.timelineGeneration = ticket.timelineGeneration;
  permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
  permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
  permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
  permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
  permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
  permit.runtimeGeneration = ticket.runtimeGeneration;
  permit.executionContextGeneration = ticket.executionContextGeneration;
  permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
  permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
  permit.output = output;
  if (retentionToken)
    permit.outputRetentionLeaseIdentity = retentionToken->identity;
  permit.feedbackId = feedbackId;
  if (!permit.IsValid())
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(Reject::PERMIT_STRUCTURALLY_INVALID), 251,
          {diagnosticRequest, permit.identity.value, permit.workTicketIdentity.value,
           permit.source.epoch, permit.source.sequence, permit.source.timelineGeneration,
           permit.output.publicationGeneration, permit.output.targetGeneration});
    return std::nullopt;
  }

  if (ticket.handle.index <= 0 || ticket.handle.index >= m_QueueSize)
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(Reject::SLOT_INDEX_INVALID), 251,
          {diagnosticRequest, ticket.identity.value,
           static_cast<uint64_t>(ticket.handle.index),
           ticket.handle.generation, ticket.source.epoch, ticket.source.sequence,
           ticket.source.timelineGeneration});
    return std::nullopt;
  }
  auto& slot = m_slots[ticket.handle.index];
  const bool slotStillOwnsTicket =
      (slot.state == RenderSlotState::PRESENT_CURRENT ||
       slot.state == RenderSlotState::PRESENT_PAST) && slot.presentation &&
      slot.presentation->handle == ticket.handle && slot.presentation->identity == ticket.source &&
      slot.presentation->workTicket == ticket && !slot.presentation->workTicketRevoked;
  if (!retentionToken && (!slotStillOwnsTicket))
  {
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(Reject::SLOT_STATE_OR_BINDING_MISMATCH), 251,
          {diagnosticRequest, ticket.identity.value,
           static_cast<uint64_t>(ticket.handle.index), ticket.handle.generation,
           ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
           static_cast<uint64_t>(slot.state),
           slot.presentation ? slot.presentation->identity.epoch : 0,
           slot.presentation ? slot.presentation->identity.sequence : 0,
           slot.presentation && slot.presentation->workTicketRevoked, 0});
    return std::nullopt;
  }
  if (slotStillOwnsTicket && slot.presentation->presentationPermit)
  {
    const auto existing = m_videoPresentationPermits.find(
        slot.presentation->presentationPermit->identity.value);
    if (existing != m_videoPresentationPermits.end() &&
        existing->second.permit == *slot.presentation->presentationPermit &&
        existing->second.state == VideoPresentationPermitState::RESERVED &&
        existing->second.permit.output == output &&
        existing->second.permit.feedbackId == feedbackId &&
        existing->second.permit.outputRetentionLeaseIdentity ==
            permit.outputRetentionLeaseIdentity)
      return existing->second.permit;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(Reject::EXISTING_PERMIT_NOT_REUSABLE), 251,
          {diagnosticRequest, slot.presentation->presentationPermit->identity.value,
           permit.identity.value, ticket.identity.value, ticket.source.epoch,
           ticket.source.sequence, ticket.source.timelineGeneration,
           static_cast<uint64_t>(existing != m_videoPresentationPermits.end()),
           existing != m_videoPresentationPermits.end()
               ? static_cast<uint64_t>(existing->second.state) : 0});
    return std::nullopt;
  }
  /*
   * A retention lease may outlive its RenderManager slot, but it never binds to a recycled slot.
   * If the exact slot is still live, retain the conventional frame-side permit reference too.
   */
  if (slotStillOwnsTicket)
  {
    auto reservedFrame = *slot.presentation;
    reservedFrame.presentationPermit = permit;
    slot.presentation = std::move(reservedFrame);
  }
  const bool inserted = m_videoPresentationPermits.emplace(
      permit.identity.value,
      VideoPresentationPermitRecord{permit, VideoPresentationPermitState::RESERVED, {},
                                    retentionToken}).second;
  if (!inserted)
    return std::nullopt;
  if (retentionToken)
  {
    retentionToken->state = VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED;
    retentionToken->boundPermit = permit.identity;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::ADMIT,
      static_cast<uint16_t>(VideoPresentationPermitState::RESERVED), 0,
      {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
       permit.source.sequence, permit.source.timelineGeneration, permit.output.publicationGeneration,
       permit.output.poolGeneration, permit.output.slot, permit.output.slotGeneration,
       permit.output.targetGeneration, permit.runtimeOwnerIdentity, permit.feedbackId});
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::ADMIT,
        static_cast<uint16_t>(Reject::NONE), 252,
        {diagnosticRequest, permit.identity.value, permit.workTicketIdentity.value,
         permit.source.epoch, permit.source.sequence, permit.source.timelineGeneration,
         permit.runtimeOwnerIdentity, permit.runtimeGeneration,
         permit.executionContextGeneration, permit.output.publicationGeneration,
         permit.output.targetGeneration, permit.feedbackId});
  return permit;
}

bool CRenderManager::ValidateVideoPresentationPermitForIssue(
    const KODI::VIDEO::VideoPresentationPermit& permit) const
{
  using namespace KODI::VIDEO;
  std::unique_lock lock(m_presentlock);
  if (!permit.IsValid() || permit.identity.authorityGeneration !=
                               m_videoPresentationPermitAuthorityGeneration ||
      permit.identity.value > m_nextVideoPresentationPermitIdentity ||
      permit.handle.index <= 0 || permit.handle.index >= m_QueueSize ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_schedulerLifecycleGeneration != permit.schedulerLifecycleGeneration ||
      m_videoWorkTicketAuthorityGeneration != permit.workTicketAuthorityGeneration ||
      m_dvdClock.GetTimelineGeneration() != permit.timelineGeneration ||
      !IsNotOlderThanNativeSubmissionFrontier(permit.workTicket, m_videoNativeSubmissionFrontier))
    return false;

  const auto record = m_videoPresentationPermits.find(permit.identity.value);
  if (record == m_videoPresentationPermits.end() || record->second.permit != permit ||
      record->second.state != VideoPresentationPermitState::RESERVED)
    return false;

  if (permit.outputRetentionLeaseIdentity)
  {
    const auto& token = record->second.retentionLease;
    const auto registered = m_videoPresentationOutputRetentionLeases.find(
        permit.outputRetentionLeaseIdentity->value);
    if (!token || registered == m_videoPresentationOutputRetentionLeases.end() ||
        registered->second.lock() != token || token->identity != *permit.outputRetentionLeaseIdentity ||
        token->workTicket != permit.workTicket || token->output != permit.output ||
        token->state != VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED ||
        token->boundPermit != permit.identity ||
        token->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration)
      return false;
    const auto disposition = GetVideoPresentationOutputDispositionLocked(permit.workTicket,
                                                                          permit.output);
    return disposition.state == VideoPresentationEligibilityState::ELIGIBLE ||
           (disposition.state == VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE &&
            (disposition.reason == VideoPresentationEligibilityReason::WORK_TERMINAL ||
             disposition.reason == VideoPresentationEligibilityReason::WORK_REVOKED));
  }

  const auto& slot = m_slots[permit.handle.index];
  return (slot.state == RenderSlotState::PRESENT_CURRENT ||
          slot.state == RenderSlotState::PRESENT_PAST) && slot.presentation &&
         slot.presentation->identity == permit.source && slot.presentation->handle == permit.handle &&
         !slot.presentation->workTicketRevoked && slot.presentation->workTicket &&
         *slot.presentation->workTicket == permit.workTicket &&
         slot.presentation->presentationPermit == permit &&
         GetVideoPresentationOutputDispositionLocked(permit.workTicket, permit.output).state ==
             VideoPresentationEligibilityState::ELIGIBLE;
}

bool CRenderManager::BeginVideoPresentationIssue(
    const KODI::VIDEO::VideoPresentationPermit& permit)
{
  using State = KODI::VIDEO::VideoPresentationPermitState;
  std::unique_lock lock(m_presentlock);
  if (!permit.IsValid() || permit.identity.authorityGeneration !=
                               m_videoPresentationPermitAuthorityGeneration ||
      permit.identity.value > m_nextVideoPresentationPermitIdentity ||
      permit.handle.index <= 0 || permit.handle.index >= m_QueueSize)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(State::UNKNOWN), 5,
        {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration, permit.output.publicationGeneration,
         permit.output.slotGeneration, permit.schedulerLifecycleGeneration,
         m_schedulerLifecycleGeneration, permit.timelineGeneration,
         m_dvdClock.GetTimelineGeneration(), permit.feedbackId});
    return false;
  }
  auto permitRecord = m_videoPresentationPermits.find(permit.identity.value);
  if (permitRecord == m_videoPresentationPermits.end() ||
      permitRecord->second.permit != permit || permitRecord->second.state != State::RESERVED)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(permitRecord == m_videoPresentationPermits.end()
                                  ? State::TERMINAL
                                  : permitRecord->second.state),
        6,
        {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration,
         permit.output.publicationGeneration, permit.output.slotGeneration, permit.feedbackId,
         static_cast<uint64_t>(permitRecord != m_videoPresentationPermits.end())});
    return false;
  }
  auto& slot = m_slots[permit.handle.index];
  bool retainedLeaseCurrent{};
  if (permit.outputRetentionLeaseIdentity && permitRecord->second.retentionLease)
  {
    const auto& token = permitRecord->second.retentionLease;
    const auto registered = m_videoPresentationOutputRetentionLeases.find(
        permit.outputRetentionLeaseIdentity->value);
    const auto disposition = GetVideoPresentationOutputDispositionLocked(permit.workTicket,
                                                                          permit.output);
    retainedLeaseCurrent = registered != m_videoPresentationOutputRetentionLeases.end() &&
        registered->second.lock() == token && token->identity == *permit.outputRetentionLeaseIdentity &&
        token->workTicket == permit.workTicket && token->output == permit.output &&
        token->state ==
            KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED &&
        token->boundPermit == permit.identity &&
        token->identity.authorityGeneration == m_videoWorkTicketAuthorityGeneration &&
        (disposition.state == KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE ||
         (disposition.state == KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE &&
          (disposition.reason == KODI::VIDEO::VideoPresentationEligibilityReason::WORK_TERMINAL ||
           disposition.reason == KODI::VIDEO::VideoPresentationEligibilityReason::WORK_REVOKED)));
  }
  const bool ordinarySlotCurrent =
      (slot.state == RenderSlotState::PRESENT_CURRENT ||
       slot.state == RenderSlotState::PRESENT_PAST) && slot.presentation &&
      slot.presentation->identity == permit.source && slot.presentation->handle == permit.handle &&
      !slot.presentation->workTicketRevoked && slot.presentation->workTicket &&
      *slot.presentation->workTicket == permit.workTicket &&
      slot.presentation->presentationPermit == permit &&
      m_videoWorkTicketAuthorityGeneration == permit.workTicketAuthorityGeneration &&
      m_schedulerLifecycleGeneration == permit.schedulerLifecycleGeneration &&
      m_dvdClock.GetTimelineGeneration() == permit.timelineGeneration &&
      GetVideoPresentationOutputDispositionLocked(permit.workTicket, permit.output).state ==
          KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE;
  const bool current = permit.outputRetentionLeaseIdentity ? retainedLeaseCurrent
                                                          : ordinarySlotCurrent;
  if (!current)
  {
    permitRecord->second.state = State::REVOKED;
    if (permitRecord->second.retentionLease)
      permitRecord->second.retentionLease->state =
          KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::CONSUMED;
    if (slot.presentation && slot.presentation->handle == permit.handle &&
        slot.presentation->presentationPermit == permit)
    {
      auto revokedFrame = *slot.presentation;
      revokedFrame.presentationPermit.reset();
      slot.presentation = std::move(revokedFrame);
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REVOKE,
        static_cast<uint16_t>(State::REVOKED), 2,
        {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration, permit.handle.generation,
         permit.output.publicationGeneration, permit.output.slotGeneration,
         permit.schedulerLifecycleGeneration, m_schedulerLifecycleGeneration,
         permit.timelineGeneration, m_dvdClock.GetTimelineGeneration()});
    return false;
  }
  if (!IsNotOlderThanNativeSubmissionFrontier(permit.workTicket,
                                               m_videoNativeSubmissionFrontier))
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(State::RESERVED), 10,
        {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration,
         m_videoNativeSubmissionFrontier ? m_videoNativeSubmissionFrontier->identity.value : 0,
         m_videoNativeSubmissionFrontier ? m_videoNativeSubmissionFrontier->source.epoch : 0,
         m_videoNativeSubmissionFrontier ? m_videoNativeSubmissionFrontier->source.sequence : 0});
    return false;
  }
  const auto issueInProgress = std::find_if(
      m_videoPresentationPermits.begin(), m_videoPresentationPermits.end(),
      [&permit](const auto& entry)
      {
        return entry.first != permit.identity.value &&
               (entry.second.state == State::ISSUING ||
                entry.second.state == State::UNCERTAIN_SUBMISSION);
      });
  if (issueInProgress != m_videoPresentationPermits.end())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(State::RESERVED), 11,
        {permit.identity.value, permit.workTicketIdentity.value,
         issueInProgress->second.permit.identity.value,
         issueInProgress->second.permit.workTicketIdentity.value,
         static_cast<uint64_t>(issueInProgress->second.state), permit.feedbackId,
         issueInProgress->second.permit.feedbackId, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration});
    return false;
  }
  permitRecord->second.state = State::ISSUING;
  if (permitRecord->second.retentionLease)
    permitRecord->second.retentionLease->state =
        KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::ISSUE_IN_PROGRESS;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(State::ISSUING), static_cast<uint16_t>(State::RESERVED),
      {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
       permit.source.sequence, permit.source.timelineGeneration, permit.handle.generation,
       permit.output.publicationGeneration, permit.output.slotGeneration, permit.feedbackId,
       permit.runtimeOwnerIdentity, permit.runtimeGeneration, permit.executionContextGeneration});
  return true;
}

bool CRenderManager::CancelVideoPresentationPermit(
    const KODI::VIDEO::VideoPresentationPermit& permit) noexcept
{
  using State = KODI::VIDEO::VideoPresentationPermitState;
  std::unique_lock lock(m_presentlock);
  if (!permit.IsValid())
    return false;
  const auto record = m_videoPresentationPermits.find(permit.identity.value);
  if (record == m_videoPresentationPermits.end() || record->second.permit != permit ||
      record->second.state != State::RESERVED)
    return false;
  record->second.state = State::CANCELLED;
  if (record->second.retentionLease &&
      record->second.retentionLease->boundPermit == permit.identity &&
      record->second.retentionLease->state ==
          KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED)
  {
    record->second.retentionLease->state =
        KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::AVAILABLE;
    record->second.retentionLease->boundPermit = {};
  }
  if (permit.handle.index > 0 && permit.handle.index < m_QueueSize)
  {
    auto& slot = m_slots[permit.handle.index];
    if (slot.presentation && slot.presentation->handle == permit.handle &&
        slot.presentation->presentationPermit == permit)
    {
      auto cancelledFrame = *slot.presentation;
      cancelledFrame.presentationPermit.reset();
      slot.presentation = std::move(cancelledFrame);
    }
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(State::CANCELLED), 4,
      {permit.identity.value, permit.feedbackId, permit.source.epoch, permit.source.sequence,
       permit.source.timelineGeneration, permit.output.publicationGeneration,
       permit.output.slotGeneration, permit.handle.generation, permit.runtimeOwnerIdentity,
       permit.runtimeGeneration, permit.executionContextGeneration,
       permit.presentationTargetGeneration});
  return true;
}

void CRenderManager::FinishVideoPresentationIssue(
    const KODI::VIDEO::VideoPresentationPermit& permit,
    KODI::VIDEO::VideoPresentationIssueResult result,
    const KODI::VIDEO::VideoPresentationNativeAttemptIdentity& attempt) noexcept
{
  using State = KODI::VIDEO::VideoPresentationPermitState;
  std::unique_lock lock(m_presentlock);
  if (!permit.IsValid())
    return;
  auto record = m_videoPresentationPermits.find(permit.identity.value);
  if (record == m_videoPresentationPermits.end() || record->second.permit != permit ||
      record->second.state != State::ISSUING)
    return;
  const auto& direct = permit.output.directOutput;
  const bool exactDirectAttempt = !direct || (attempt.IsValid() &&
      attempt.executionContextGeneration == permit.executionContextGeneration &&
      attempt.surfaceGeneration == direct->surfaceGeneration &&
      attempt.swapchainGeneration == direct->swapchainGeneration &&
      attempt.imageGeneration == direct->imageGeneration);
  if (direct && !exactDirectAttempt &&
      result != KODI::VIDEO::VideoPresentationIssueResult::DEFINITIVELY_NOT_SUBMITTED)
    result = KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN;
  if (result == KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED &&
      (!attempt.IsValid() ||
       !IsNotOlderThanNativeSubmissionFrontier(permit.workTicket,
                                               m_videoNativeSubmissionFrontier)))
  {
    // The native call has crossed an ambiguous boundary, but its accepted result cannot be
    // published as an ordered submission without exact attempt identity and monotonic lineage.
    // Keep the attempt as an ordering barrier until matching protocol feedback resolves it.
    result = KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN;
  }
  record->second.state =
      result == KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED
          ? State::SUBMITTED
          : result == KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN
                ? State::UNCERTAIN_SUBMISSION
                : State::DEFINITIVELY_NOT_SUBMITTED;
  record->second.nativeAttempt = exactDirectAttempt ? attempt
      : KODI::VIDEO::VideoPresentationNativeAttemptIdentity{};
  if (record->second.retentionLease &&
      record->second.retentionLease->boundPermit == permit.identity)
  {
    record->second.retentionLease->state =
        result == KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED
            ? KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::SUBMITTED
        : result == KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN
            ? KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::UNCERTAIN_SUBMISSION
            : KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::CONSUMED;
  }
  if (record->second.state == State::SUBMITTED)
  {
    m_videoNativeSubmissionFrontier = permit.workTicket;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SUBMIT,
        static_cast<uint16_t>(State::SUBMITTED), 12,
        {permit.identity.value, permit.workTicketIdentity.value, permit.source.epoch,
         permit.source.sequence, permit.source.timelineGeneration, permit.timelineGeneration,
         permit.schedulerLifecycleGeneration, attempt.executionContextGeneration,
         attempt.surfaceGeneration, attempt.swapchainGeneration, attempt.imageGeneration,
         attempt.serial});
  }
  if (record->second.state == State::DEFINITIVELY_NOT_SUBMITTED && permit.handle.index > 0 &&
      permit.handle.index < m_QueueSize)
  {
    auto& slot = m_slots[permit.handle.index];
    if (slot.presentation && slot.presentation->handle == permit.handle &&
        slot.presentation->presentationPermit == permit)
    {
      auto failedFrame = *slot.presentation;
      failedFrame.presentationPermit.reset();
      slot.presentation = std::move(failedFrame);
    }
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
      result == KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED
          ? KODI::UTILS::FlightEvent::SUBMIT
          : result == KODI::VIDEO::VideoPresentationIssueResult::UNCERTAIN
                ? KODI::UTILS::FlightEvent::DEFER
                : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(record->second.state), 3,
      {permit.identity.value, permit.feedbackId, permit.source.epoch, permit.source.sequence,
       permit.source.timelineGeneration, permit.output.publicationGeneration,
       attempt.surfaceGeneration, attempt.swapchainGeneration, attempt.imageGeneration,
       attempt.serial, attempt.executionContextGeneration,
       static_cast<uint64_t>(attempt.IsValid())});
  if (result == KODI::VIDEO::VideoPresentationIssueResult::ACCEPTED)
    RetireStarvedSupersededPastAfterNativeIssueLocked(permit.workTicket);
}

void CRenderManager::RetireStarvedSupersededPastAfterNativeIssueLocked(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket)
{
  using namespace KODI::VIDEO;
  using State = VideoPresentationPermitState;
  // Native issue proves ordering, not physical presentation. Only recover
  // capacity when the scheduler has no other means of admitting another input.
  if (!m_acceptingPresentations || m_ownershipInvariantFailed ||
      m_admissionClosurePendingRevocation || !m_showVideo ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_presentstep != PRESENT_IDLE || !m_queued.empty() ||
      !m_ownerRetirementHandles.empty() || FindFreeSlotIndex() ||
      CountSlots(RenderSlotState::SUBMITTING) != 0 ||
      m_processingReexecutionRequested.load() ||
      GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) !=
          PresentationPlaybackMode::NORMAL_FORWARD ||
      m_videoNativeSubmissionFrontier != std::optional{ticket})
    return;

  const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
  const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST);
  const auto exactSingle = [this](const PresentationFrame* frame)
  {
    return frame && frame->workTicket && !frame->workTicketRevoked &&
           !frame->successorWorkTicket && frame->presentMethod == PRESENT_METHOD_SINGLE &&
           !frame->selectedFieldSample && !frame->selectedFieldOutputOperation &&
           frame->fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::RENDER_BOB &&
           frame->workTicket->handle == frame->handle &&
           frame->workTicket->source == frame->identity &&
           IsVideoPresentationWorkAuthorityCurrentLocked(*frame->workTicket) &&
           frame->workTicket->rendererPolicyGeneration == frame->colorPolicy.rendererGeneration &&
           frame->workTicket->displayPolicyGeneration == frame->colorPolicy.displayGeneration &&
           frame->workTicket->settingsPolicyGeneration == frame->colorPolicy.settingsGeneration;
  };
  if (!exactSingle(current) || !exactSingle(past) || current->workTicket != ticket ||
      current->request != PresentationRequestType::NORMAL ||
      past->request != PresentationRequestType::NORMAL ||
      current->presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE ||
      past->presentationEligibility != VideoPresentationEligibilityState::ELIGIBLE ||
      !IsSchedulerRetainedPresentationReason(past->presentationEligibilityReason) ||
      past->presentationPermit || !current->presentationPermit ||
      !m_slots[past->handle.index].candidateInputRetentionLease.expired())
    return;

  const auto a = *past->workTicket;
  const auto b = *current->workTicket;
  if (IsNotOlderThanNativeSubmissionFrontier(a, m_videoNativeSubmissionFrontier) ||
      !IsOrderedPresentationWorkLineage(a, b) || !HasSamePresentationWorkPolicy(a, b))
    return;

  // The exact accepted CURRENT permit must still exist. Neither an uncertain
  // return nor a previously observed frontier alone grants this early route.
  const auto accepted = m_videoPresentationPermits.find(current->presentationPermit->identity.value);
  if (accepted == m_videoPresentationPermits.end() ||
      accepted->second.permit != *current->presentationPermit ||
      accepted->second.permit.workTicket != b || accepted->second.state != State::SUBMITTED ||
      !accepted->second.nativeAttempt.IsValid() ||
      accepted->second.permit.output.fieldOutputOperation ||
      accepted->second.permit.outputRetentionLeaseIdentity)
    return;

  // Do not retire a predecessor with live or ambiguous issue authority, or a
  // separately retained output. The normal feedback route remains available.
  if (std::any_of(m_videoPresentationPermits.begin(), m_videoPresentationPermits.end(),
                  [&a](const auto& entry)
                  {
                    const auto& record = entry.second;
                    return record.permit.workTicket == a &&
                           (record.state == State::UNISSUED || record.state == State::RESERVED ||
                            record.state == State::ISSUING || record.state == State::SUBMITTED ||
                            record.state == State::UNCERTAIN_SUBMISSION);
                  }) ||
      std::any_of(m_videoPresentationOutputRetentionLeases.begin(),
                  m_videoPresentationOutputRetentionLeases.end(),
                  [&a](const auto& entry)
                  {
                    const auto token = entry.second.lock();
                    return token && token->workTicket == a &&
                           token->state != VideoPresentationOutputRetentionLeaseState::CONSUMED;
                  }))
    return;

  const auto feedbackId = accepted->second.permit.feedbackId;
  const bool previouslyPresented =
      m_slots[past->handle.index].physicallyPresentedTicket == past->workTicket;
  const auto predecessor = *past;
  // The frontier also exhausts an already-presented predecessor's eligibility.
  // Ordinary scheduler progression can retire such a PAST without a successor
  // feedback event. The native image has its own release authority; do not
  // equate input retirement with native image release or successor presentation.
  // All exact issue, lease and backend retirement checks above still apply.
  const bool retired = RetirePresentationFrame(predecessor,
                                                RendererRetirementReason::PRESENTATION_SUPERSEDED);
  if (previouslyPresented)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "G2-SW04 PRESENTED_PAST_NATIVE_RETIRE feedback={} pastTicket={} currentTicket={} retired={}",
        feedbackId, a.identity.value, b.identity.value, retired);
  }
  else
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "G2-SW03 NATIVE_FRONTIER_PAST_RETIRE feedback={} pastTicket={} currentTicket={} retired={}",
        feedbackId, a.identity.value, b.identity.value, retired);
  }
}

bool CRenderManager::ObserveVideoPresentationFeedback(
    uint64_t feedbackId, KODI::VIDEO::VideoPresentationFeedbackOutcome outcome) noexcept
{
  using State = KODI::VIDEO::VideoPresentationPermitState;
  if (feedbackId == 0)
    return false;
  std::unique_lock lock(m_presentlock);
  for (auto record = m_videoPresentationPermits.begin();
       record != m_videoPresentationPermits.end(); ++record)
  {
    if (record->second.permit.feedbackId != feedbackId ||
        (record->second.state != State::SUBMITTED &&
         record->second.state != State::UNCERTAIN_SUBMISSION))
      continue;
    const bool resolvesUncertainIssue =
        record->second.state == State::UNCERTAIN_SUBMISSION;
    if (resolvesUncertainIssue && !record->second.nativeAttempt.IsValid())
    {
      // The feedback object is allocated before WSI issue. Without the exact native attempt
      // identity captured after that call, an event carrying its ID alone cannot prove this
      // transaction crossed the native issue boundary. Retain the uncertain barrier.
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(State::UNCERTAIN_SUBMISSION), 13,
          {feedbackId, record->second.permit.identity.value,
           record->second.permit.workTicketIdentity.value,
           record->second.permit.source.epoch, record->second.permit.source.sequence,
           record->second.permit.source.timelineGeneration,
           static_cast<uint64_t>(record->second.nativeAttempt.IsValid()), 0});
      return false;
    }
    if (resolvesUncertainIssue &&
        IsNotOlderThanNativeSubmissionFrontier(record->second.permit.workTicket,
                                                m_videoNativeSubmissionFrontier))
    {
      // Exact compositor feedback is the resolution event for an uncertain native return. It
      // confirms that this attempt crossed the issue boundary, but never waits on feedback for
      // an already accepted submission and never rewinds a newer frontier.
      m_videoNativeSubmissionFrontier = record->second.permit.workTicket;
    }
    record->second.state = outcome == KODI::VIDEO::VideoPresentationFeedbackOutcome::PRESENTED
                               ? State::TERMINAL
                               : State::DISCARDED;
    if (record->second.retentionLease &&
        record->second.retentionLease->boundPermit == record->second.permit.identity)
      record->second.retentionLease->state =
          KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::CONSUMED;
    const auto permit = record->second.permit;
    if (permit.handle.index > 0 && permit.handle.index < m_QueueSize)
    {
      auto& slot = m_slots[permit.handle.index];
      if (outcome == KODI::VIDEO::VideoPresentationFeedbackOutcome::PRESENTED &&
          record->second.nativeAttempt.IsValid() && !permit.output.fieldOutputOperation &&
          (slot.state == RenderSlotState::PRESENT_CURRENT ||
           slot.state == RenderSlotState::PRESENT_PAST) &&
          slot.presentation && slot.presentation->handle == permit.handle &&
          slot.presentation->identity == permit.source &&
          slot.presentation->workTicket == permit.workTicket &&
          !slot.presentation->workTicketRevoked &&
          slot.presentation->presentMethod != PRESENT_METHOD_BOB)
        slot.physicallyPresentedTicket = permit.workTicket;
      if (slot.presentation && slot.presentation->handle == permit.handle &&
          slot.presentation->presentationPermit == permit)
      {
        auto completedFrame = *slot.presentation;
        completedFrame.presentationPermit.reset();
        slot.presentation = std::move(completedFrame);
      }
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::COMPLETE,
        static_cast<uint16_t>(record->second.state), 8,
        {feedbackId, record->second.permit.identity.value,
         record->second.permit.workTicketIdentity.value, record->second.permit.source.epoch,
         record->second.permit.source.sequence,
         record->second.permit.source.timelineGeneration,
         record->second.permit.output.publicationGeneration,
         record->second.permit.output.slotGeneration,
         record->second.nativeAttempt.executionContextGeneration,
         record->second.nativeAttempt.surfaceGeneration,
         record->second.nativeAttempt.swapchainGeneration,
         record->second.nativeAttempt.serial});
    KODI::VIDEO::FelVideoCapture::GetInstance().ObservePresentationFeedback(
        record->second.permit, record->second.nativeAttempt, outcome);
    m_videoPresentationPermits.erase(record);

    // Accepted CURRENT may have been unable to retire PAST because this
    // exact predecessor still owned a live issue permit. Its terminal
    // feedback removes that barrier; reconsider the same native-frontier
    // qualification without waiting for CURRENT feedback. Keep all existing
    // lineage, lease, playback and slot-pressure checks in the shared helper.
    if (const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST);
        past && past->workTicket == permit.workTicket && m_videoNativeSubmissionFrontier)
    {
      const auto frontier = *m_videoNativeSubmissionFrontier;
      RetireStarvedSupersededPastAfterNativeIssueLocked(frontier);
      if (m_slots[permit.handle.index].state == RenderSlotState::RETIRING)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "G2-SW05 PAST_FEEDBACK_NATIVE_RETIRE feedback={} pastTicket={} currentTicket={}",
            feedbackId, permit.workTicket.identity.value, frontier.identity.value);
      }
    }

    // A two-picture pool can be left with only CURRENT and PAST after the
    // first candidate presentation. No next queued picture can arrive to
    // trigger scheduler retirement. A physically presented CURRENT can also
    // supersede an unpresented PAST once its native issue authority is gone.
    // The existing retirement protocol retains backend release ownership.
    if (m_acceptingPresentations && !m_ownershipInvariantFailed &&
        !m_admissionClosurePendingRevocation && m_showVideo &&
        m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
        m_presentstep == PRESENT_IDLE && m_queued.empty() &&
        m_ownerRetirementHandles.empty() && !FindFreeSlotIndex() &&
        GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) ==
            KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD)
    {
      const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
      const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST);
      const auto exactSingle = [this](const PresentationFrame* frame)
      {
        return frame && frame->workTicket && !frame->workTicketRevoked &&
               frame->presentMethod == PRESENT_METHOD_SINGLE && !frame->selectedFieldSample &&
               !frame->selectedFieldOutputOperation &&
               frame->workTicket->handle == frame->handle &&
               frame->workTicket->source == frame->identity &&
               IsVideoPresentationWorkAuthorityCurrentLocked(*frame->workTicket);
      };
      const auto exactPresented = [this, &exactSingle](const PresentationFrame* frame)
      {
        return exactSingle(frame) &&
               m_slots[frame->handle.index].physicallyPresentedTicket == frame->workTicket;
      };
      // The original recovery intent governs selection, not the lifetime of an
      // exactly presented predecessor after normal playback has resumed.
      // Keep frame-advance and recovery CURRENT outside this retirement route.
      if (exactPresented(current) && exactSingle(past) &&
          current->request == PresentationRequestType::NORMAL &&
          (past->request == PresentationRequestType::NORMAL ||
           past->request == PresentationRequestType::RECOVERY) &&
          m_videoNativeSubmissionFrontier == current->workTicket &&
          (permit.workTicket == *current->workTicket || permit.workTicket == *past->workTicket))
      {
        const auto a = *past->workTicket;
        const auto b = *current->workTicket;
        const bool presentedPair =
            outcome == KODI::VIDEO::VideoPresentationFeedbackOutcome::PRESENTED &&
            exactPresented(past);
        // An older ticket cannot cross the native issue frontier again. Do
        // not infer that it was presented, or cancel a live attempt/lease.
        // A later terminal PAST feedback can reopen this opportunity if the
        // CURRENT feedback arrived first.
        const bool supersededPast =
            !exactPresented(past) && !past->presentationPermit &&
            !IsNotOlderThanNativeSubmissionFrontier(a, m_videoNativeSubmissionFrontier) &&
            ((permit.workTicket == b &&
              outcome == KODI::VIDEO::VideoPresentationFeedbackOutcome::PRESENTED) ||
             permit.workTicket == a) &&
            std::none_of(m_videoPresentationPermits.begin(), m_videoPresentationPermits.end(),
                         [&a](const auto& entry)
                         {
                           const auto& record = entry.second;
                           return record.permit.workTicket == a &&
                                  (record.state == State::UNISSUED ||
                                   record.state == State::RESERVED ||
                                   record.state == State::ISSUING ||
                                   record.state == State::SUBMITTED ||
                                   record.state == State::UNCERTAIN_SUBMISSION);
                         });
        if ((presentedPair || supersededPast) &&
            IsOrderedPresentationWorkLineage(a, b))
        {
          const auto predecessor = *past;
          const bool retired = RetirePresentationFrame(
              predecessor, RendererRetirementReason::PRESENTATION_SUPERSEDED);
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "G2-SW01 PRESENTED_PAST_RETIRE feedback={} pastTicket={} currentTicket={} "
              "retired={} proof={}",
              feedbackId, a.identity.value, b.identity.value, retired,
              presentedPair ? "presented_pair" : "native_frontier_superseded");
        }
      }
    }
    return true;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(State::UNKNOWN), 9, {feedbackId, 0, 0, 0, 0, 0, 0, 0});
  return false;
}

bool CRenderManager::HasPhysicallyPresentedVideoWorkTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const
{
  std::unique_lock lock(m_presentlock);
  if (!IsVideoPresentationWorkAuthorityCurrentLocked(ticket) || ticket.handle.index <= 0 ||
      ticket.handle.index >= m_QueueSize)
    return false;
  const auto& slot = m_slots[ticket.handle.index];
  return (slot.state == RenderSlotState::PRESENT_CURRENT ||
          slot.state == RenderSlotState::PRESENT_PAST) &&
         slot.presentation && slot.presentation->handle == ticket.handle &&
         slot.presentation->identity == ticket.source && slot.presentation->workTicket == ticket &&
         !slot.presentation->workTicketRevoked &&
         slot.presentation->presentMethod != PRESENT_METHOD_BOB &&
         slot.physicallyPresentedTicket == ticket;
}

KODI::VIDEO::VideoPresentationPermitState CRenderManager::GetVideoPresentationPermitState(
    const KODI::VIDEO::VideoPresentationPermit& permit) const
{
  using State = KODI::VIDEO::VideoPresentationPermitState;
  if (!permit.IsValid())
    return State::UNKNOWN;
  std::unique_lock lock(m_presentlock);
  if (permit.identity.authorityGeneration != m_videoPresentationPermitAuthorityGeneration ||
      permit.identity.value > m_nextVideoPresentationPermitIdentity)
    return State::UNKNOWN;
  const auto record = m_videoPresentationPermits.find(permit.identity.value);
  if (record == m_videoPresentationPermits.end() || record->second.permit != permit)
    return State::TERMINAL;
  if (record->second.state == State::RESERVED &&
      (m_schedulerLifecycleGeneration != permit.schedulerLifecycleGeneration ||
       m_dvdClock.GetTimelineGeneration() != permit.timelineGeneration ||
       m_videoWorkTicketAuthorityGeneration != permit.workTicketAuthorityGeneration))
    return State::REVOKED;
  return record->second.state;
}

std::optional<KODI::VIDEO::VideoPresentationNativeAttemptIdentity>
CRenderManager::GetVideoPresentationPermitNativeAttempt(
    const KODI::VIDEO::VideoPresentationPermit& permit) const
{
  std::unique_lock lock(m_presentlock);
  if (!permit.IsValid())
    return std::nullopt;
  const auto record = m_videoPresentationPermits.find(permit.identity.value);
  if (record == m_videoPresentationPermits.end() || record->second.permit != permit ||
      !record->second.nativeAttempt.IsValid())
    return std::nullopt;
  return record->second.nativeAttempt;
}

void CRenderManager::PublishVideoRuntimeQualification(
    const KODI::VIDEO::VideoRuntimeQualificationEvidence& evidence)
{
  auto scopedEvidence = evidence;
  ObserveVideoRuntimeQualification(GetVideoPresentationInfo(), std::move(scopedEvidence));
}

void CRenderManager::ObserveQualifiedNativePresentationSubmission(
    const KODI::VIDEO::QualifiedNativePresentationSubmissionObservation& nativePresentation)
{
  CLog::LogF(
      LOGDEBUG,
      "FS8W edge=SUBMISSION_RECEIVE generation={} identity={}:{}:{} handle={} renderer={}",
      nativePresentation.publicationGeneration, nativePresentation.identity.epoch,
      nativePresentation.identity.sequence, nativePresentation.identity.timelineGeneration,
      nativePresentation.handle.ToString(), nativePresentation.rendererExecutionGeneration);

  const auto reject = [&](const char* reason)
  {
    CLog::LogF(LOGDEBUG, "FS8W edge=SUBMISSION_RECEIVE result=REJECT reason={}", reason);
  };

  if (!nativePresentation.IsValid())
  {
    reject("invalid-native-presentation");
    return;
  }

  // Read the renderer-instance lifetime before taking the presentation lock.
  // RenderManager's lock order is state -> presentation; keeping that order
  // here makes the final generation check part of the same observation that
  // authorizes publication of the bounded value copy.
  uint64_t observedRendererExecutionGeneration{0};
  {
    std::unique_lock stateLock(m_statelock);
    observedRendererExecutionGeneration = m_rendererExecutionGeneration;
  }

  {
    std::unique_lock lock(m_presentlock);

    if (m_current != nativePresentation.handle)
    {
      reject("current-handle-mismatch");
      return;
    }

    const auto current = GetCurrentPresentation();
    if (current.identity.epoch != nativePresentation.identity.epoch ||
        current.identity.sequence != nativePresentation.identity.sequence ||
        current.identity.timelineGeneration != nativePresentation.identity.timelineGeneration)
    {
      reject("current-identity-mismatch");
      return;
    }

    const auto command = GetStableOutputAuthorizationCommandLocked();
    if (!command)
    {
      reject("no-stable-command");
      return;
    }

    if (!KODI::VIDEO::HasSameQualifiedOutputCommand(*command,
                                                     nativePresentation.outputCommand))
    {
      reject("output-command-mismatch");
      return;
    }

    if (!IsCurrentNativePresentation(nativePresentation, current.identity, nativePresentation.handle,
                                     observedRendererExecutionGeneration, *command))
    {
      reject("renderer-generation-mismatch");
      return;
    }

    // Publish only after structural, frame, output-command, and renderer
    // instance-lifetime currentness have all succeeded.
    m_lastQualifiedNativePresentation = nativePresentation;
  }

  const auto presentation = GetVideoPresentationInfo();
  if (!presentation.IsCurrent() || presentation.handle != nativePresentation.handle ||
      presentation.identity.epoch != nativePresentation.identity.epoch ||
      presentation.identity.sequence != nativePresentation.identity.sequence ||
      presentation.identity.timelineGeneration != nativePresentation.identity.timelineGeneration ||
      presentation.rendererCapabilities.rendererExecutionGeneration !=
          nativePresentation.rendererExecutionGeneration)
  {
    reject(!presentation.IsCurrent()
               ? "current-presentation-mismatch"
               : presentation.handle != nativePresentation.handle
                     ? "presentation-handle-mismatch"
                     : "renderer-generation-mismatch");
    return;
  }

  const auto& records = m_runtimeQualificationProbe.Records();
  const auto previous = std::find_if(
      records.crbegin(), records.crend(), [&](const auto& record)
      {
        return record.presentation.IsCurrent() &&
               record.presentation.identity.epoch == nativePresentation.identity.epoch &&
               record.presentation.identity.sequence == nativePresentation.identity.sequence &&
               record.presentation.identity.timelineGeneration ==
                   nativePresentation.identity.timelineGeneration &&
               record.presentation.handle == nativePresentation.handle &&
               record.presentation.rendererCapabilities.rendererExecutionGeneration ==
                   nativePresentation.rendererExecutionGeneration;
      });

  if (previous == records.crend())
  {
    reject("no-prior-fs8-record");
    return;
  }

  auto evidence = previous->evidence;

  // Legacy FS8 serialization compatibility only. The platform-neutral native
  // presentation observation is the authority; these Wayland-labelled fields
  // are diagnostics and are never consulted for currentness or authorization.
  // A6 replaces this backend-labelled compatibility evidence with the common
  // platform-observation schema.
  evidence.event = "wayland-commit";
  evidence.waylandCommitted = "COMMITTED";
  evidence.waylandGeneration =
      std::to_string(nativePresentation.publicationGeneration);
  evidence.waylandAvailability =
      KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;

  ObserveVideoRuntimeQualification(presentation, std::move(evidence));

  CLog::LogF(LOGDEBUG, "FS8W edge=SUBMISSION_ACCEPT generation={}",
             nativePresentation.publicationGeneration);
}

void CRenderManager::ObserveVideoRuntimeQualification(
    const KODI::VIDEO::VideoPresentationInfo& presentation,
    KODI::VIDEO::VideoRuntimeQualificationEvidence evidence,
    const RendererFrameRealizationResult* realization) const
{
  evidence.sessionId = "rm-" + std::to_string(m_runtimeQualificationSessionId);

  const auto processingTargetName = [](KODI::VIDEO::VideoRenderTargetFormat format)
  {
    switch (format)
    {
      case KODI::VIDEO::VideoRenderTargetFormat::RGBA8:
        return "RGBA8";
      case KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT:
        return "RGBA16_FLOAT";
      case KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER:
        return "RGBA16_FLOAT_OR_BETTER";
    }
    return "UNKNOWN";
  };

  if (realization && realization->HasImportedRepresentation() && realization->processingTarget)
  {
    evidence.processingTarget = processingTargetName(*realization->processingTarget);
    evidence.processingTargetAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
  }

  if (realization && realization->dolbyExecution)
  {
    const auto& execution = *realization->dolbyExecution;
    evidence.dolbyDescription = execution.doviDescriptionAttached ? "ATTACHED" : "ABSENT";
    evidence.dolbyDescriptionAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
    evidence.dolbyBaseResource = execution.baseResourceAttached ? "ATTACHED" : "ABSENT";
    evidence.dolbyBaseResourceAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
    evidence.dolbyEnhancementResource =
        execution.enhancementResourceAttached ? "ATTACHED" : "ABSENT";
    evidence.dolbyEnhancementResourceAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
    evidence.dolbyNlq = execution.nlqActive ? "ACTIVE" : "INACTIVE";
    evidence.dolbyNlqAvailability = KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
  }
  if (realization && realization->enhancementImportedRepresentation)
  {
    const auto& contributor = realization->enhancementImportedRepresentation->contributor;
    evidence.dolbyEnhancementContributor = StringUtils::Format(
        "{}:{}", contributor.packetSequence, contributor.timelineGeneration);
    evidence.dolbyEnhancementImported = "IMPORTED";
    evidence.dolbyEnhancementContributorAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
    evidence.dolbyEnhancementImportedAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
  }

  const auto& source = presentation.source.color;
  const auto provenance = StringUtils::Format(
      "identity={}:{}:{} handle={} rendererGeneration={}", presentation.identity.epoch,
      presentation.identity.sequence, presentation.identity.timelineGeneration,
      presentation.handle.ToString(),
      presentation.rendererCapabilities.rendererExecutionGeneration);

  const auto importedSignature = [&]() {
    if (!presentation.importedRepresentation)
      return std::string{"ABSENT"};
    const auto& value = presentation.importedRepresentation->representation;
    auto signature = StringUtils::Format(
        "kind={} layout={} size={}x{} depth={}:{}:{} planes={}",
        static_cast<int>(value.kind), static_cast<int>(value.sourceLayoutKind),
        value.decodedWidth, value.decodedHeight, value.sampleDepth, value.storageDepth,
        value.bitShift, value.planes.size());
    for (const auto& plane : value.planes)
      signature += StringUtils::Format(" p{}={}x{}:{}", plane.planeIndex, plane.width,
                                       plane.height, plane.componentCount);
    return signature;
  }();

  const auto baseSignature = StringUtils::Format(
      "decoded={}x{}:{}:{}:{}:{} imported={}", source.layout.decodedWidth,
      source.layout.decodedHeight, source.layout.sampleDepth, source.layout.storageDepth,
      source.layout.packing.bitShift, source.layout.planeCount, importedSignature);
  bool emitBase{false};
  {
    std::unique_lock lock(m_statelock);
    if (baseSignature != m_lastDolbyVisionBaseDiagnostic)
    {
      m_lastDolbyVisionBaseDiagnostic = baseSignature;
      emitBase = true;
    }
  }
  if (emitBase && source.dolbyVision)
    CLog::LogF(LOGINFO, "DVBL {} decodedLayout={} imported={}", provenance,
               static_cast<int>(source.layout.kind), importedSignature);

  const auto& reshape = source.dolbyVisionReshape;
  const auto reshapeSignature = StringUtils::Format(
      "status={} blDepth={} elDepth={} vdrDepth={} coeffDenom={} residualDisabled={} "
      "mappingColorSpace={} mappingChromaFormat={} partitions={}x{} nlq={} nlqPivots={} "
      "components={}",
      static_cast<int>(reshape.status), reshape.baseLayerBitDepth,
      reshape.enhancementLayerBitDepth, reshape.outputBitDepth,
      reshape.coefficientLog2Denominator, reshape.residualDisabled,
      reshape.mappingColorSpace, reshape.mappingChromaFormat, reshape.horizontalPartitions,
      reshape.verticalPartitions, reshape.hasNlq, reshape.hasNlq ? 2 : 0,
      reshape.components.size());
  bool emitReshape{false};
  {
    std::unique_lock lock(m_statelock);
    const std::string signature = reshape.status == KODI::VIDEO::DolbyVisionReshapeStatus::ABSENT
                                      ? "ABSENT"
                                      : reshapeSignature;
    const bool hadPreviousReshape = !m_lastDolbyVisionReshapeDiagnostic.empty() &&
                                    m_lastDolbyVisionReshapeDiagnostic != "ABSENT";
    if (signature != m_lastDolbyVisionReshapeDiagnostic)
    {
      m_lastDolbyVisionReshapeDiagnostic = signature;
      emitReshape = source.dolbyVision.has_value() ||
                    (signature == "ABSENT" && hadPreviousReshape);
    }
  }
  if (emitReshape)
    CLog::LogF(LOGINFO, "DVRESHAPE {} {}", provenance,
               reshape.status == KODI::VIDEO::DolbyVisionReshapeStatus::ABSENT
                   ? "status=ABSENT"
                   : reshapeSignature);

  if (realization && realization->dolbyExecution)
  {
    const auto& execution = *realization->dolbyExecution;
    const auto executionSignature = StringUtils::Format(
        "doviDescriptionAttached={} blResourceAttached={} elResourceAttached={} nlqActive={} "
        "colorSystem={} renderSubmitted={}",
        execution.doviDescriptionAttached, execution.baseResourceAttached,
        execution.enhancementResourceAttached, execution.nlqActive,
        execution.doviDescriptionAttached ? "DOLBYVISION" : "UNKNOWN",
        execution.renderSubmitted);
    bool emitExecution{false};
    {
      std::unique_lock lock(m_statelock);
      if (executionSignature != m_lastDolbyVisionExecutionDiagnostic)
      {
        m_lastDolbyVisionExecutionDiagnostic = executionSignature;
        emitExecution = true;
      }
    }
    if (emitExecution)
      CLog::LogF(LOGINFO, "DVEXEC {} {}", provenance, executionSignature);
  }

  bool hadEnhancementDiagnostic{false};
  {
    std::unique_lock lock(m_statelock);
    hadEnhancementDiagnostic = !m_lastDolbyVisionEnhancementDiagnostic.empty();
  }
  if (source.dolbyVision || hadEnhancementDiagnostic)
  {
    const bool configEl = source.dolbyVision && source.dolbyVision->enhancementLayerPresent;
    const bool importedEl = realization && realization->enhancementImportedRepresentation.has_value();
    const auto enhancementSignature = StringUtils::Format(
        "configEL={} associatedEL={} decodedEL={} importedEL={} attachedEL={} contributor={}", configEl,
        importedEl, importedEl, importedEl,
        realization && realization->dolbyExecution
            ? realization->dolbyExecution->enhancementResourceAttached
            : false,
        realization && realization->enhancementImportedRepresentation
            ? StringUtils::Format("{}:{}",
                                  realization->enhancementImportedRepresentation->contributor.packetSequence,
                                  realization->enhancementImportedRepresentation->contributor.timelineGeneration)
            : "UNKNOWN");
    bool emitEnhancement{false};
    {
      std::unique_lock lock(m_statelock);
      if (enhancementSignature != m_lastDolbyVisionEnhancementDiagnostic)
      {
        m_lastDolbyVisionEnhancementDiagnostic = enhancementSignature;
        emitEnhancement = true;
      }
    }
    if (emitEnhancement)
    {
      CLog::LogF(LOGINFO, "DVEL {} {}", provenance, enhancementSignature);
      if (importedEl)
      {
        const auto& imported = realization->enhancementImportedRepresentation->representation;
        CLog::LogF(LOGINFO, "DVEL {} importedLayout={} size={}x{} depth={}:{}:{} planes={}",
                   provenance, static_cast<int>(imported.sourceLayoutKind), imported.decodedWidth,
                   imported.decodedHeight, imported.sampleDepth, imported.storageDepth,
                   imported.bitShift, imported.planes.size());
      }
    }
  }

  static_cast<void>(m_runtimeQualificationProbe.Observe(presentation, evidence));
}

void CRenderManager::NotifyOwnerMediaMaintenance()
{
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->UsesNativeOwnerMediaExecution())
    return;
  const auto port = CServiceBroker::GetAppPort();
  if (port)
    port->NotifyWorkAvailable(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE);
}

void CRenderManager::NotifyOwnerRendererRetirement() noexcept
{
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->UsesNativeOwnerMediaExecution())
    return;
  const auto port = CServiceBroker::GetAppPort();
  if (port)
    port->NotifyWorkAvailable(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT);
}

void CRenderManager::SetVideoSettings(const CVideoSettings& settings)
{
  {
    std::unique_lock lock(m_statelock);
    if (m_pRenderer)
    {
      m_pRenderer->SetVideoSettings(settings);
    }
  }
  // The owner thread decides whether this repaints a paused picture. Publish an
  // explicit maintenance wake rather than relying on an unrelated render traversal.
  m_processingReexecutionRequested.store(true, std::memory_order_release);
  NotifyOwnerMediaMaintenance();
}

KODI::VIDEO::OutputPreparationPublicationResult
CRenderManager::PublishOutputSurfacePreparation(
    const KODI::VIDEO::OutputSurfacePreparationPublication& publication,
    uint64_t expectedCollectorQualificationGeneration)
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> preparationCommand;
  KODI::VIDEO::OutputPreparationPublicationResult result;
  {
    std::unique_lock lock(m_presentlock);
    if (const auto rejection =
            ValidateOutputPreparationCollectorPublicationLocked(
                expectedCollectorQualificationGeneration))
    {
      return *rejection;
    }
    result = m_outputPreparationAuthority.PublishSurface(publication);
    if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED ||
        result.status == KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED)
    {
      revocation = TryPromoteOutputAdapterPreparationLocked("SURFACE_PUBLICATION");
      if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED)
        preparationCommand =
            BuildOutputImageDescriptionPreparationCommandLocked("SURFACE_PUBLICATION");
    }
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  if (preparationCommand)
    DispatchOutputImageDescriptionPreparation(*preparationCommand, "SURFACE_PUBLICATION");
  return result;
}

KODI::VIDEO::OutputPreparationPublicationResult
CRenderManager::PublishOutputImageDescriptionPreparation(
    const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication,
    uint64_t expectedCollectorQualificationGeneration)
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  KODI::VIDEO::OutputPreparationPublicationResult result;
  {
    std::unique_lock lock(m_presentlock);
    if (const auto rejection =
            ValidateOutputPreparationCollectorPublicationLocked(
                expectedCollectorQualificationGeneration))
    {
      return *rejection;
    }
    result = m_outputPreparationAuthority.PublishImageDescription(publication);
    if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED ||
        result.status == KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED)
    {
      revocation = TryPromoteOutputAdapterPreparationLocked("IMAGE_DESCRIPTION_PUBLICATION");
    }
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  return result;
}

KODI::VIDEO::OutputPreparationPublicationResult
CRenderManager::PublishVideoRenderTargetPreparation(
    const KODI::VIDEO::VideoRenderTargetPreparationPublication& publication,
    uint64_t expectedCollectorQualificationGeneration)
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> preparationCommand;
  KODI::VIDEO::OutputPreparationPublicationResult result;
  {
    std::unique_lock lock(m_presentlock);
    if (const auto rejection =
            ValidateOutputPreparationCollectorPublicationLocked(
                expectedCollectorQualificationGeneration))
    {
      return *rejection;
    }
    const auto previousOutputAdapterPreparation = m_outputAdapterPreparation;
    result = m_outputPreparationAuthority.PublishRenderTarget(publication);
    if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED ||
        result.status == KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED)
    {
      revocation = TryPromoteOutputAdapterPreparationLocked("RENDER_TARGET_PUBLICATION");
      const bool outputEnvironmentAdvanced =
          m_outputAdapterPreparation &&
          (!previousOutputAdapterPreparation ||
           !KODI::VIDEO::HasSameOutputAdapterEnvironment(*previousOutputAdapterPreparation,
                                                         *m_outputAdapterPreparation));
      const auto stableOutputCommand = GetStableOutputAuthorizationCommandLocked();
      const bool exactPreparationAuthorityAdvanced =
          OutputImageDescriptionPreparationAuthorityAdvanced(
              m_lastOutputImageDescriptionPreparationCommand, stableOutputCommand,
              m_outputPreparationAuthority.QualificationGeneration());
      if (outputEnvironmentAdvanced || exactPreparationAuthorityAdvanced)
        preparationCommand =
            BuildOutputImageDescriptionPreparationCommandLocked("RENDER_TARGET_PUBLICATION");
    }
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  if (preparationCommand)
    DispatchOutputImageDescriptionPreparation(*preparationCommand, "RENDER_TARGET_PUBLICATION");
  return result;
}

KODI::VIDEO::OutputPreparationPublicationResult CRenderManager::PublishGuiCompositePreparation(
    const KODI::VIDEO::GuiCompositePreparationPublication& publication,
    uint64_t expectedCollectorQualificationGeneration)
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> preparationCommand;
  KODI::VIDEO::OutputPreparationPublicationResult result;
  {
    std::unique_lock lock(m_presentlock);
    if (const auto rejection =
            ValidateOutputPreparationCollectorPublicationLocked(
                expectedCollectorQualificationGeneration))
    {
      return *rejection;
    }
    const uint64_t previousGuiPreparedResourceGeneration =
        m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0;
    result = m_outputPreparationAuthority.PublishGui(publication);
    if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED ||
        result.status == KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED)
    {
      revocation = TryPromoteOutputAdapterPreparationLocked("GUI_PUBLICATION");
      // A genuine GUI resource is a Phase-8 participant. It needs the
      // equivalent-successor command to join the active output tuple, but it
      // must not be mistaken for a per-frame render-target change.
      const uint64_t updatedGuiPreparedResourceGeneration =
          m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0;
      if (result.status == KODI::VIDEO::OutputPreparationPublicationStatus::PUBLISHED ||
          updatedGuiPreparedResourceGeneration != previousGuiPreparedResourceGeneration)
        preparationCommand =
            BuildOutputImageDescriptionPreparationCommandLocked("GUI_PUBLICATION");
    }
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  if (preparationCommand)
    DispatchOutputImageDescriptionPreparation(*preparationCommand, "GUI_PUBLICATION");
  return result;
}

KODI::VIDEO::OutputPreparationPublicationResult
CRenderManager::RequalifyPersistentNativeSdrPreparation(
    uint64_t expectedCollectorQualificationGeneration,
    const KODI::VIDEO::OutputEnvironmentSnapshot& currentEnvironment,
    KODI::VIDEO::PresentationTargetGeneration activeTargetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& activeTargetIdentity,
    const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& surface,
    const KODI::VIDEO::GuiCompositePreparationProducerSnapshot& gui)
{
  using namespace KODI::VIDEO;
  const auto reject = [expectedCollectorQualificationGeneration](
                          OutputPreparationPublicationStatus status)
  {
    return OutputPreparationPublicationResult{status, 0,
                                               expectedCollectorQualificationGeneration};
  };

  std::unique_lock lock(m_presentlock);
  if (expectedCollectorQualificationGeneration == 0 ||
      expectedCollectorQualificationGeneration !=
          m_outputPreparationAuthority.QualificationGeneration())
    return reject(OutputPreparationPublicationStatus::STALE);
  if (!m_acceptingPresentations ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING)
    return reject(OutputPreparationPublicationStatus::LIFECYCLE_CLOSED);

  const auto policySnapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (m_colorPolicySnapshotOwner.GetAuthorityState() !=
          VideoColorPolicySnapshotAuthorityState::CURRENT ||
      !policySnapshots || !policySnapshots->HasValidGenerations() ||
      !policySnapshots->hasOutputEnvironment ||
      !currentEnvironment.IsValidForDisplay(policySnapshots->display.generation) ||
      policySnapshots->outputEnvironment.Identity() != currentEnvironment.Identity() ||
      !HasSameOutputEnvironmentSnapshot(policySnapshots->outputEnvironment,
                                        currentEnvironment) ||
      !currentEnvironment.HasAuthoritativeGuiFacts())
    return reject(OutputPreparationPublicationStatus::INVALID);

  const auto presentation = m_presentationTargetAuthority.Snapshot();
  const auto domain = ExpectedVideoGuiDomainContract(OutputEncoding::SDR_BT709,
                                                      VideoOutputMode::SDR);
  if (!domain || !activeTargetGeneration.IsValid() || !activeTargetIdentity.IsValid() ||
      !presentation.active || !presentation.active->AdmitsNewUse() ||
      presentation.active->generation != activeTargetGeneration ||
      presentation.active->identity != activeTargetIdentity ||
      activeTargetIdentity.output.surfaceEncoding != domain->surfaceEncoding ||
      activeTargetIdentity.output.primaries != domain->primaries ||
      activeTargetIdentity.output.transfer != domain->transfer ||
      activeTargetIdentity.output.targetEncoding != domain->targetEncoding)
    return reject(OutputPreparationPublicationStatus::INVALID);

  // Validate all three owner facts before mutating the collector. The metadata record is
  // deliberately the existing native-SDR contract: there is no image-description resource and
  // no HDR metadata is inferred from the display or from a video frame.
  if (!surface.IsValid() ||
      surface.facts.availability != OutputPreparationAvailability::AVAILABLE ||
      surface.facts.encoding != domain->surfaceEncoding ||
      surface.facts.channelDepth != domain->surfaceChannelDepth ||
      !surface.facts.range || *surface.facts.range != activeTargetIdentity.output.range ||
      !gui.IsValid() || gui.facts.availability != OutputPreparationAvailability::AVAILABLE ||
      gui.facts.encoding != domain->guiEncoding || !gui.facts.range ||
      *gui.facts.range != *surface.facts.range ||
      *gui.facts.range != *currentEnvironment.range ||
      gui.facts.sdrReferenceWhiteNits != *currentEnvironment.guiReferenceWhiteNits ||
      gui.facts.preparedResourceGeneration != 0)
    return reject(OutputPreparationPublicationStatus::INVALID);

  if (m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration ==
      std::numeric_limits<uint64_t>::max())
    return reject(OutputPreparationPublicationStatus::GENERATION_EXHAUSTED);

  const uint64_t metadataPublicationGeneration =
      m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration + 1;
  const OutputSurfacePreparationPublication surfacePublication{
      surface.publicationGeneration,
      surface.facts.availability,
      surface.facts.encoding,
      surface.facts.channelDepth,
      surface.facts.range,
      surface.facts.nativeHlg};
  const OutputImageDescriptionPreparationPublication metadataPublication{
      metadataPublicationGeneration,
      OutputPreparationAvailability::AVAILABLE,
      domain->surfaceEncoding,
      domain->primaries,
      domain->transfer,
      surface.facts.range,
      OutputPreparationSupport::UNSUPPORTED,
      OutputPreparationSupport::UNSUPPORTED,
      0,
      OutputMetadataPreparationKind::NATIVE_SDR};
  const GuiCompositePreparationPublication guiPublication{
      gui.publicationGeneration,
      gui.facts.availability,
      gui.facts.encoding,
      gui.facts.sdrReferenceWhiteNits,
      gui.facts.range,
      gui.facts.nativeHlg,
      gui.facts.preparedResourceGeneration};

  const auto accepted = [](const OutputPreparationPublicationResult& result)
  {
    return result.status == OutputPreparationPublicationStatus::PUBLISHED ||
           result.status == OutputPreparationPublicationStatus::UNCHANGED;
  };
  const auto surfaceResult = m_outputPreparationAuthority.PublishSurface(surfacePublication);
  if (accepted(surfaceResult))
    m_outputPreparationSurfaceCollection = {expectedCollectorQualificationGeneration,
                                            surface.publicationGeneration};
  else
    return surfaceResult;

  const auto metadataResult =
      m_outputPreparationAuthority.PublishImageDescription(metadataPublication);
  if (accepted(metadataResult))
  {
    m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration =
        metadataPublicationGeneration;
    m_outputPreparationMetadataCollection = {expectedCollectorQualificationGeneration,
                                             surface.publicationGeneration};
  }
  else
    return metadataResult;

  const auto guiResult = m_outputPreparationAuthority.PublishGui(guiPublication);
  if (accepted(guiResult))
    m_outputPreparationGuiCollection = {expectedCollectorQualificationGeneration,
                                        gui.publicationGeneration};
  else
    return guiResult;

  const bool changed = surfaceResult.status == OutputPreparationPublicationStatus::PUBLISHED ||
                       metadataResult.status == OutputPreparationPublicationStatus::PUBLISHED ||
                       guiResult.status == OutputPreparationPublicationStatus::PUBLISHED;
  return {changed ? OutputPreparationPublicationStatus::PUBLISHED
                  : OutputPreparationPublicationStatus::UNCHANGED,
          guiResult.semanticGeneration, gui.publicationGeneration};
}

bool CRenderManager::PromoteVulkanCandidateOutputPreparation(
    const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope,
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    const KODI::VIDEO::VideoOutputAdapterPreparation& preparation)
{
  using namespace KODI::VIDEO;
  if (!scope.IsValid() || !correlation.IsValid())
    return false;

  std::unique_lock presentationLock(m_presentlock);
  std::unique_lock authorityLock(m_outputAuthorityMutex);
  const auto& current = m_outputAuthority.CurrentCommand();
  const auto* active = m_outputAuthority.Coordinator().GetDrawableActive();
  if (!active || active->transitionProvenance != correlation || !current ||
      !current->candidatePreparationScope ||
      *current->candidatePreparationScope != scope || !current->preparation ||
      !HasSameOutputAdapterPreparation(*current->preparation, preparation) ||
      !current->authorization.targetUse || current->authorization.targetUse != active->targetUse ||
      current->authorization.targetUse->targetGeneration != scope.presentationGeneration ||
      current->authorization.targetUse->targetIdentity != scope.presentationIdentity)
    return false;

  // Retire only an ordinary description request that still names the predecessor lease.
  // A request already qualified for the newly active lease remains owned by that transaction.
  if (m_lastOutputImageDescriptionPreparationCommand &&
      m_lastOutputImageDescriptionPreparationCommand->authorization.targetUse != active->targetUse)
    m_lastOutputImageDescriptionPreparationCommand.reset();
  m_outputAdapterPreparation = preparation;
  return true;
}

KODI::VIDEO::OutputOwnerBindingStatus CRenderManager::RegisterVulkanRuntimeOutputOwnersCandidate(
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity,
    std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> directGuiOwner)
{
  return m_outputTransitionService.RegisterRuntimeOutputOwnersCandidate(correlation,
                                                                         ownerIdentity,
                                                                         std::move(directGuiOwner));
}

bool CRenderManager::StageVulkanExistingOutputBaseline(
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner,
    uint64_t runtimeGeneration,
    KODI::WINDOWING::PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable,
    uint64_t presentationGeneration,
    uint64_t swapchainGeneration,
    uint64_t executionContextGeneration,
    const KODI::VIDEO::OutputSurfacePreparationProducerFacts& surfaceFacts)
{
  const auto presentation = m_presentationTargetAuthority.Snapshot();
  const auto qualification = OutputPreparationCollectorQualificationGeneration();
  std::lock_guard lock(m_outputAuthorityMutex);
  CLog::Log(LOGDEBUG,
            "BASELINE-ADOPT stage=ENTER coordinatorActivePresent={} runtimePresent={} "
            "runtimeOwner={} runtimeGeneration={} presentationActivePresent={} "
            "surfacePresent={} surfaceGeneration={} drawableGeneration={} "
            "presentationGeneration={} runtimeOutputTargetPresent={} guiPresent=unknown "
            "metadataRequirement=NATIVE_SDR qualification={}",
            m_outputAuthority.Coordinator().GetActive().has_value(), runtimeOwner.IsValid(),
            runtimeOwner.value, runtimeGeneration, presentation.active.has_value(),
            surface.IsValid(), swapchainGeneration, drawable.value, presentationGeneration,
            runtimeGeneration != 0 && swapchainGeneration != 0 && executionContextGeneration != 0,
            qualification);

  const char* rejectReason = nullptr;
  if (!runtimeOwner.IsValid())
    rejectReason = "INVALID_RUNTIME_OWNER";
  else if (runtimeGeneration == 0)
    rejectReason = "INVALID_RUNTIME_GENERATION";
  else if (!surface.IsValid())
    rejectReason = "INVALID_SURFACE";
  else if (!drawable.IsValid())
    rejectReason = "INVALID_DRAWABLE";
  else if (presentationGeneration == 0)
    rejectReason = "INVALID_PRESENTATION_GENERATION";
  else if (swapchainGeneration == 0)
    rejectReason = "INVALID_SWAPCHAIN_GENERATION";
  else if (executionContextGeneration == 0)
    rejectReason = "INVALID_EXECUTION_CONTEXT_GENERATION";
  else if (!surfaceFacts.IsValid() ||
           surfaceFacts.availability != KODI::VIDEO::OutputPreparationAvailability::AVAILABLE)
    rejectReason = "SURFACE_PREPARATION_UNAVAILABLE";
  else if (!presentation.active)
    rejectReason = "NO_ACTIVE_PRESENTATION_TARGET";
  else if (!presentation.active->AdmitsNewUse())
    rejectReason = "PRESENTATION_TARGET_NOT_ADMITTING_USE";
  else if (presentation.active->generation.value != presentationGeneration)
    rejectReason = "PRESENTATION_GENERATION_MISMATCH";
  else if (presentation.active->identity.surface != surface)
    rejectReason = "PRESENTATION_SURFACE_MISMATCH";
  else if (presentation.active->identity.drawable != drawable)
    rejectReason = "PRESENTATION_DRAWABLE_MISMATCH";

  if (rejectReason)
  {
    CLog::Log(LOGWARNING, "BASELINE-ADOPT stage=REJECT reason={}", rejectReason);
    return false;
  }

  KODI::VIDEO::OutputExistingPhysicalBaselineFacts facts{
      {presentation.active->generation, presentation.active->identity}, runtimeOwner,
      runtimeGeneration, swapchainGeneration, executionContextGeneration, surfaceFacts};
  const auto& coordinator = m_outputAuthority.Coordinator();
  const auto& active = coordinator.GetActive();
  const auto& pending = coordinator.GetPending();
  if (pending)
  {
    CLog::Log(LOGWARNING, "BASELINE-ADOPT stage=REJECT reason=COORDINATOR_PENDING");
    return false;
  }
  if (active)
  {
    const auto targetUse =
        KODI::VIDEO::PresentationTargetUseCorrelation{presentation.active->generation,
                                                      presentation.active->identity};
    const auto bindings = m_outputAuthority.OwnerBindingsFor(active->ownerIdentity);
    const auto hasExactActiveBinding = [&](KODI::VIDEO::OutputResourceKind kind,
                                           const std::optional<KODI::VIDEO::OutputResourceToken>& token)
    {
      return token && std::count_if(bindings.begin(), bindings.end(),
                                    [&](const auto& binding)
      {
        return binding.kind == kind && binding.lifecycle ==
                   KODI::VIDEO::OutputOwnerBindingLifecycle::ACTIVE &&
               binding.ownerInstanceIdentity == runtimeOwner &&
               binding.requirement.HasToken() && binding.requirement.token == token;
      }) == 1;
    };
    const bool exactActiveBaseline =
        active->targetUse == targetUse && active->resources.surface &&
        active->resources.runtimeOutputTarget &&
        active->resources.runtimeOutputTarget->state ==
            KODI::VIDEO::OutputResourceRequirementState::READY &&
        active->contracts.surface.encoding == surfaceFacts.encoding &&
        active->contracts.surface.channelDepth == surfaceFacts.channelDepth &&
        active->contracts.surface.range == *surfaceFacts.range &&
        hasExactActiveBinding(KODI::VIDEO::OutputResourceKind::SURFACE,
                              active->resources.surface) &&
        hasExactActiveBinding(KODI::VIDEO::OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                              active->resources.runtimeOutputTarget->token);
    if (exactActiveBaseline)
    {
      CLog::Log(LOGINFO,
                "BASELINE-ADOPT stage=ALREADY_ACTIVE activeOwner={} runtimeOwner={} "
                "runtimeGeneration={} swapchainGeneration={}",
                active->ownerIdentity.value, runtimeOwner.value, runtimeGeneration,
                swapchainGeneration);
      return true;
    }
    CLog::Log(LOGWARNING, "BASELINE-ADOPT stage=REJECT reason=ACTIVE_OWNER_MISMATCH");
    return false;
  }
  const bool staged = m_outputAuthority.StageExistingPhysicalBaseline(std::move(facts));
  if (!staged)
    CLog::Log(LOGWARNING,
              "BASELINE-ADOPT stage=REJECT reason=OBSERVER_REJECTED_BASELINE_FACTS");
  else
    CLog::Log(LOGINFO, "BASELINE-ADOPT stage=STAGED runtimeOwner={} runtimeGeneration={}",
              runtimeOwner.value, runtimeGeneration);
  return staged;
}

std::optional<uint64_t> CRenderManager::TerminalVideoProducerHandoffQualification() const
{
  // This is deliberately a proof query, not a way to publish or recreate video authority. It is
  // available only after UnInit has completed renderer destruction, physical ownership
  // reconciliation, mailbox invalidation/drain, and removal of the borrowed renderer publication.
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  if (m_renderState != STATE_UNCONFIGURED || m_terminalShutdownPending || m_pRenderer ||
      m_acceptingPresentations ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::SHUTDOWN ||
      ScanShutdownPhysicalOwnershipLocked().unresolvedCount != 0)
    return std::nullopt;

  std::unique_lock authorityLock(m_outputAuthorityMutex);
  if (!m_outputAuthorizationMailbox.Empty() || m_outputAuthority.CurrentCommand())
    return std::nullopt;

  const uint64_t qualification = m_outputAuthorizationMailbox.QualificationGeneration();
  return qualification != 0 ? std::optional{qualification} : std::nullopt;
}

bool CRenderManager::IsTerminalVideoActivationWithdrawal(
    KODI::VIDEO::OutputTransitionCorrelation correlation) const
{
  if (!correlation.IsValid())
    return false;
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  std::unique_lock authorityLock(m_outputAuthorityMutex);
  return m_terminalShutdownPending && !m_acceptingPresentations &&
         m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::SHUTDOWN &&
         m_outputAuthorizationMailbox.ActivationDeferral() == correlation;
}

KODI::VIDEO::OutputOwnerBindingStatus CRenderManager::CancelVulkanRuntimeOutputOwnersCandidate(
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity)
{
  return m_outputTransitionService.CancelRuntimeOutputOwnersCandidate(correlation,
                                                                       ownerIdentity);
}

unsigned int CRenderManager::RetireRevokedCandidateFrames(
    KODI::VIDEO::OutputOwnerInstanceIdentity owner,
    uint64_t runtimeGeneration,
    uint64_t targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity)
{
  if (!owner.IsValid() || runtimeGeneration == 0 || targetGeneration == 0 ||
      !targetIdentity.IsValid())
    return 0;

  unsigned int retired = 0;
  {
    std::unique_lock lock(m_presentlock);
    const auto previousCurrent = m_current;
    for (int index = 1; index < m_QueueSize; ++index)
    {
      const auto& slot = m_slots[index];
      // A concurrent submission reconciles its own result. Revisit on the next
      // candidate retirement pass if it commits to the queue.
      if ((slot.state != RenderSlotState::QUEUED &&
           slot.state != RenderSlotState::PRESENT_CURRENT &&
           slot.state != RenderSlotState::PRESENT_PAST) || !slot.presentation)
        continue;
      const auto frame = *slot.presentation;
      const auto& ticket = frame.workTicket;
      if (!ticket || !ticket->IsValid() || ticket->handle != frame.handle ||
          ticket->source != frame.identity ||
          ticket->runtimeOwnerIdentity != owner.value ||
          ticket->runtimeGeneration != runtimeGeneration ||
          ticket->presentationTargetGeneration != targetGeneration ||
          ticket->presentationTargetIdentity != targetIdentity)
        continue;

      // This is explicit runtime cancellation, not ordinary frame advancement.
      // In particular it must not preserve a superseded candidate input lease.
      if (RetirePresentationFrame(frame, RendererRetirementReason::PRESENTATION_RESET))
        ++retired;
    }
    if (retired != 0)
    {
      if (m_current != previousCurrent ||
          (m_presentstep == PRESENT_READY && m_queued.empty()))
        m_presentstep = m_queued.empty() ? PRESENT_IDLE : PRESENT_READY;
      m_presentevent.notifyAll();
    }
  }
  if (retired != 0)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-CANDIDATE-RETIREMENT revokedFrames={} owner={} runtime={} target={}",
        retired, owner.value, runtimeGeneration, targetGeneration);
    // Wake ordinary media servicing after releasing presentation synchronization.
    if (const auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::PRESENTATION_CANDIDATE, owner.value);
  }
  return retired;
}

bool CRenderManager::CancelUnsubmittedVideoGuiCandidate(
    const KODI::VIDEO::OutputActivationTransaction& reservation,
    KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity,
    KODI::VIDEO::OutputSurfaceEncoding expectedEncoding) noexcept
{
  using namespace KODI::VIDEO;
  const bool terminalSdr = expectedEncoding == OutputSurfaceEncoding::SDR;
  if (!reservation.IsValid() || !ownerIdentity.IsValid() ||
      (!terminalSdr && expectedEncoding != OutputSurfaceEncoding::PQ) ||
      (terminalSdr && !IsTerminalVideoActivationWithdrawal(reservation.correlation)))
    return false;

  bool endedDeferral{false};
  {
    // Keep the established presentation -> output-authority lock order. The pending command is
    // also the exact source-frame retirement identity: after the coordinator cancellation wins,
    // no new presentation work may be admitted under this candidate scope.
    std::unique_lock presentationLock(m_presentlock);
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    auto& authority = m_outputAuthority;
    auto& coordinator = authority.Coordinator();
    const auto& pending = coordinator.GetPending();
    const auto pendingCorrelation =
        pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
    if (!pending || pendingCorrelation != reservation.correlation ||
        pending->state != (terminalSdr ? PendingOutputState::PREVIOUS_SURFACE_DESTROYED
                                       : PendingOutputState::READY) ||
        pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
        pending->contracts.surface.encoding != expectedEncoding ||
        m_outputAuthorizationMailbox.ActivationDeferral() != reservation.correlation)
      return false;

    const auto& command = authority.CurrentCommand();
    if (!command || !command->IsTransportValid() ||
        !command->candidateFrameAuthorization || !command->candidatePreparationScope ||
        !command->authorization.targetUse)
      return false;

    const auto& frameAuthorization = *command->candidateFrameAuthorization;
    const auto& candidateScope = *command->candidatePreparationScope;
    const auto& authorization = command->authorization;
    if (!frameAuthorization.IsValid() ||
        frameAuthorization.candidateScope.runtimeCandidateOwner != ownerIdentity ||
        frameAuthorization.candidateScope.runtimeGeneration != candidateScope.runtimeGeneration ||
        frameAuthorization.candidateScope.presentationGeneration !=
            candidateScope.presentationGeneration ||
        frameAuthorization.candidateScope.presentationIdentity !=
            candidateScope.presentationIdentity ||
        frameAuthorization.frameIdentity != authorization.identity ||
        frameAuthorization.frameHandle != authorization.handle ||
        authorization.targetUse->targetGeneration != candidateScope.presentationGeneration ||
        authorization.targetUse->targetIdentity != candidateScope.presentationIdentity ||
        !pending->authorization.targetUse ||
        pending->authorization.identity != authorization.identity ||
        pending->authorization.handle != authorization.handle ||
        pending->authorization.targetUse != authorization.targetUse ||
        pending->authorization.targetUse->targetGeneration !=
            candidateScope.presentationGeneration ||
        pending->authorization.targetUse->targetIdentity != candidateScope.presentationIdentity ||
        !authorization.handle.QueueIndexValid(m_QueueSize) ||
        !authorization.handle.HasGeneration())
      return false;

    // A superseded pre-submit candidate cannot keep its RenderManager execution record merely
    // because it is still scheduler-current. Retire only the exact frame that authorized this
    // candidate, after the caller has established that native submission is absent. The normal
    // renderer notification and release lifecycle retains the record until GPU completion.
    auto& slot = m_slots[authorization.handle.index];
    PresentationFrame* candidateFrame{};
    if (slot.presentation && slot.presentation->handle == authorization.handle)
    {
      const auto& frame = *slot.presentation;
      const auto& ticket = frame.workTicket;
      if (frame.identity != frameAuthorization.frameIdentity ||
          frame.candidateFrameExecutionAuthorization != frameAuthorization || !ticket ||
          !ticket->IsValid() || ticket->handle != frameAuthorization.frameHandle ||
          ticket->source != frameAuthorization.frameIdentity ||
          ticket->runtimeOwnerIdentity != ownerIdentity.value ||
          ticket->runtimeGeneration != candidateScope.runtimeGeneration ||
          ticket->presentationTargetGeneration != candidateScope.presentationGeneration.value ||
          ticket->presentationTargetIdentity != candidateScope.presentationIdentity)
        return false;

      if (slot.state == RenderSlotState::SUBMITTING ||
          (slot.state != RenderSlotState::RETIRING &&
           slot.state != RenderSlotState::QUEUED &&
           slot.state != RenderSlotState::PRESENT_CURRENT &&
           slot.state != RenderSlotState::PRESENT_PAST))
        return false;

      const auto transitionReason = [&]()
      {
        switch (slot.state)
        {
          case RenderSlotState::QUEUED:
            return RenderSlotTransitionReason::RETIRE_QUEUED_PRESENTATION;
          case RenderSlotState::PRESENT_CURRENT:
            return RenderSlotTransitionReason::RETIRE_CURRENT_PRESENTATION;
          case RenderSlotState::PRESENT_PAST:
            return RenderSlotTransitionReason::RETIRE_PAST_PRESENTATION;
          default:
            return RenderSlotTransitionReason::SUBMISSION_CANCELLATION;
        }
      }();
      if (slot.state != RenderSlotState::RETIRING &&
          ValidateSlotTransition(frame, slot.state, RenderSlotState::RETIRING,
                                 transitionReason) != RenderSlotTransitionResult::SUCCESS)
        return false;
      candidateFrame = &slot.presentation.value();
    }
    else if (m_backendHandles[authorization.handle.index] == authorization.handle)
      return false;

    const auto status = authority.CancelUnsubmittedVideoGuiCandidate(
        reservation, ownerIdentity, expectedEncoding);
    if (status != OutputOwnerBindingStatus::BOUND)
      return false;

    if (candidateFrame && slot.state != RenderSlotState::RETIRING &&
        !RetirePresentationFrame(*candidateFrame,
                                 RendererRetirementReason::PRESENTATION_SUPERSEDED))
      return false;

    endedDeferral = m_outputAuthorizationMailbox.EndActivationDeferral(reservation.correlation);
    m_outputAuthorizationMailboxActivationDeferred.store(
        !endedDeferral && m_outputAuthorizationMailbox.ActivationDeferral().has_value(),
        std::memory_order_release);
    if (!endedDeferral)
      return false;
    // Cancellation retires the unsuccessful candidate, not the
    // independently committed physical predecessor.
    const auto provenance =
        CurrentOutputInvalidationProvenance::Capture(authority.Coordinator());
    const auto invalidation = m_outputAuthorizationMailbox.Invalidate(
        CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT, provenance);
    if (invalidation != CurrentOutputMailboxResult::INVALIDATED ||
        m_outputAuthorizationMailbox.QualificationGeneration() == 0)
      return false;
  }
  DrainOutputAuthorizationMailbox();
  return true;
}

std::vector<KODI::VIDEO::OutputOwnerResourceBinding> CRenderManager::GetVulkanOutputOwnerBindings(
    KODI::VIDEO::OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_outputAuthorityMutex);
  return m_outputAuthority.OwnerBindingsFor(correlation);
}

std::vector<KODI::VIDEO::OutputOwnerResourceBinding> CRenderManager::GetVulkanOutputOwnerBindings(
    KODI::VIDEO::OutputActiveOwnerIdentity ownerIdentity) const
{
  std::lock_guard lock(m_outputAuthorityMutex);
  return m_outputAuthority.OwnerBindingsFor(ownerIdentity);
}

KODI::VIDEO::OutputOwnerRetirementResult
CRenderManager::CompleteVulkanOutputOwnerResourceRetirement(
    KODI::VIDEO::OutputTransitionCorrelation correlation,
    KODI::VIDEO::OutputResourceKind kind,
    KODI::VIDEO::OutputResourceToken token,
    KODI::VIDEO::OutputResourceCompletion completion)
{
  using namespace KODI::VIDEO;
  if (!correlation.IsValid() || !token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  std::lock_guard lock(m_outputAuthorityMutex);
  const auto bindings = m_outputAuthority.OwnerBindingsFor(correlation);
  const auto exact = std::count_if(bindings.begin(), bindings.end(), [kind, token](const auto& binding)
  {
    return binding.kind == kind && binding.requirement.HasToken() &&
           binding.requirement.token == token;
  });
  if (exact != 1)
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION,
             correlation.transitionGeneration}};
  return m_outputAuthority.CompleteOwnerResourceRetirement(
      correlation.transitionGeneration, kind, token, completion);
}

KODI::VIDEO::OutputOwnerRetirementResult
CRenderManager::CompleteVulkanOutputOwnerResourceRetirement(
    KODI::VIDEO::OutputActiveOwnerIdentity ownerIdentity,
    KODI::VIDEO::OutputResourceKind kind,
    KODI::VIDEO::OutputResourceToken token,
    KODI::VIDEO::OutputResourceCompletion completion)
{
  using namespace KODI::VIDEO;
  if (!ownerIdentity.IsValid() || !token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  std::lock_guard lock(m_outputAuthorityMutex);
  const auto bindings = m_outputAuthority.OwnerBindingsFor(ownerIdentity);
  const auto exact = std::count_if(bindings.begin(), bindings.end(), [kind, token](const auto& binding)
  {
    return binding.kind == kind && binding.requirement.HasToken() &&
           binding.requirement.token == token &&
           binding.lifecycle == OutputOwnerBindingLifecycle::RETIRING;
  });
  if (exact != 1)
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  return m_outputAuthority.CompleteOwnerResourceRetirement(
      ownerIdentity, kind, token, completion);
}

bool CRenderManager::EndVulkanOutputActivationDeferral(
    KODI::VIDEO::OutputTransitionCorrelation correlation)
{
  bool ended{false};
  {
    std::lock_guard lock(m_outputAuthorityMutex);
    ended = m_outputAuthorizationMailbox.EndActivationDeferral(correlation);
    m_outputAuthorizationMailboxActivationDeferred.store(
        !ended && m_outputAuthorizationMailbox.ActivationDeferral().has_value(),
        std::memory_order_release);
  }
  if (ended)
    DrainOutputAuthorizationMailbox();
  return ended;
}

void CRenderManager::RequalifyCurrentOutputTargetAfterVulkanActivation()
{
  PresentationFrame current;
  {
    std::unique_lock lock(m_presentlock);
    current = GetCurrentPresentation();

    if (!current.identity.IsPresentationAdmissible() ||
        !current.handle.QueueIndexValid(m_QueueSize) ||
        !current.handle.HasGeneration() ||
        m_current != current.handle)
    {
      return;
    }
  }

  {
    std::unique_lock lock(m_presentlock);
    CLog::Log(LOGINFO,
              "TRANSITION-BOOTSTRAP-STATE frame={} accepting={} lifecycle={} "
              "rendererPresent={} qualification={}",
              current.handle.ToString(), m_acceptingPresentations,
              static_cast<int>(m_schedulerLifecycle), m_pRenderer != nullptr,
              m_outputPreparationAuthority.QualificationGeneration());
  }

  CLog::Log(LOGINFO, "TRANSITION-ACTIVATION-TARGET-BOOTSTRAP frame={}", current.handle.ToString());

  PrepareQualifiedOutputTargetBeforePresentationAdmission(current);
}

void CRenderManager::CollectOutputPreparationProducerSnapshotsAfterRender(
    const PresentationFrame& renderedFrame)
{
  using namespace KODI::VIDEO;

  // Bind semantic geometry to the exact scheduler slot while this source is
  // the renderer's selected frame. The slot owns the snapshot through the
  // bounded PRESENT_PAST retention interval.
  const auto semantic = GetAuthoritativeSemanticGeometry();
  if (semantic && renderedFrame.handle.QueueIndexValid(m_QueueSize) &&
      renderedFrame.handle.HasGeneration())
  {
    std::unique_lock lock(m_presentlock);
    auto& slot = m_slots[renderedFrame.handle.index];
    if (slot.state == RenderSlotState::PRESENT_CURRENT && slot.presentation &&
        slot.presentation->handle == renderedFrame.handle &&
        slot.presentation->identity == renderedFrame.identity &&
        slot.presentation->workTicket == renderedFrame.workTicket)
      slot.presentation->semanticGeometry = *semantic;
  }

  // Producer states copy under their own mutexes. Do not hold m_presentlock
  // while calling external/windowing/renderer getters.
  auto* winSystem = CServiceBroker::GetWinSystem();
  const OutputSurfacePreparationProducerSnapshot surfaceSnapshot =
      winSystem ? winSystem->GetOutputPreparationSurfaceSnapshot()
                : OutputSurfacePreparationProducerSnapshot{};
  const VideoRenderTargetPreparationProducerSnapshot targetSnapshot =
      m_pRenderer ? m_pRenderer->ObserveOutputPreparationRenderTarget(
                        renderedFrame.workTicket, renderedFrame.selectedFieldOutputOperation)
                  : VideoRenderTargetPreparationProducerSnapshot{};
  const GuiCompositePreparationProducerSnapshot guiSnapshot =
      winSystem ? winSystem->GetOutputPreparationGuiSnapshot()
                : GuiCompositePreparationProducerSnapshot{};

  PublishOutputPreparationProducerSnapshotsAfterRender(
      renderedFrame, surfaceSnapshot, targetSnapshot, guiSnapshot);
}

bool CRenderManager::CollectCompletedCandidateOutputPreparation(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& candidateAuthorization,
    const KODI::VIDEO::VideoPresentationOutputIdentity& completedOutput)
{
  using namespace KODI::VIDEO;
  if (!ticket.IsValid() || !candidateAuthorization.IsValid() || !completedOutput.IsValid() ||
      completedOutput.completionTimelineValue == 0 ||
      completedOutput.workTicketIdentity != ticket.identity ||
      completedOutput.source != ticket.source ||
      completedOutput.runtimeOwnerIdentity != ticket.runtimeOwnerIdentity ||
      completedOutput.runtimeGeneration != ticket.runtimeGeneration ||
      candidateAuthorization.frameIdentity != ticket.source ||
      candidateAuthorization.frameHandle != ticket.handle ||
      candidateAuthorization.executionBinding.owner.value != ticket.runtimeOwnerIdentity ||
      candidateAuthorization.executionBinding.runtimeGeneration != ticket.runtimeGeneration ||
      candidateAuthorization.executionBinding.executionContextGeneration !=
          ticket.executionContextGeneration ||
      candidateAuthorization.executionBinding.presentationGeneration.value !=
          ticket.presentationTargetGeneration ||
      candidateAuthorization.executionBinding.presentationIdentity !=
          ticket.presentationTargetIdentity)
    return false;

  PresentationFrame exactFrame;
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetCurrentPresentation();
    const auto candidateScope = m_outputPreparationAuthority.CandidateScope();
    if (current.handle != ticket.handle || current.identity != ticket.source ||
        current.workTicket != std::optional{ticket} || current.workTicketRevoked ||
        current.candidateFrameExecutionAuthorization !=
            std::optional{candidateAuthorization} ||
        !candidateScope ||
        !HasSameCandidateOutputEnvironment(
            candidateAuthorization.candidateScope, *candidateScope) ||
        candidateAuthorization.candidateScope.sourceIdentity.epoch !=
            candidateScope->sourceIdentity.epoch ||
        candidateAuthorization.candidateScope.sourceIdentity.timelineGeneration !=
            candidateScope->sourceIdentity.timelineGeneration ||
        candidateAuthorization.candidateScope.sourceIdentity.sequence >
            candidateScope->sourceIdentity.sequence ||
        m_outputPreparationAuthority.CandidateCorrelation(candidateAuthorization) ||
        GetVideoPresentationOutputDispositionLocked(ticket, completedOutput).state !=
            VideoPresentationEligibilityState::ELIGIBLE)
      return false;
    exactFrame = current;
  }

  // The graph still owns the completed output's GPU target lease. Reconcile the
  // renderer's exact target preparation facts before collecting them: controller-only
  // candidate progression can complete the output without entering the ordinary
  // render body that normally publishes these facts.
  // This preparation handoff does not consume the completed output.
  PrepareQualifiedOutputTargetBeforePresentationAdmission(exactFrame);

  // The collector can legitimately return without publishing a
  // command. Only a bound exact-frame correlation acknowledges
  // this preparation handoff.
  const auto correlation =
      m_outputPreparationAuthority.CandidateCorrelation(candidateAuthorization);
  return correlation && correlation->IsValid();
}

const CRenderManager::PresentationFrame* CRenderManager::GetRetainedCandidateFrameLocked(
    const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention) const
{
  using namespace KODI::VIDEO;
  const auto* ticket = inputRetention.WorkTicket();
  if (!inputRetention.IsValid() || !ticket || !m_acceptingPresentations ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      !ticket->handle.QueueIndexValid(m_QueueSize) || !ticket->handle.HasGeneration())
    return nullptr;
  const auto& slot = m_slots[ticket->handle.index];
  if (!slot.presentation || slot.candidateInputRetentionLease.lock() != inputRetention.m_token ||
      slot.presentation->workTicket != std::optional{*ticket} ||
      !HasCurrentCandidateInputRetentionLeaseLocked(*slot.presentation))
    return nullptr;
  return &*slot.presentation;
}

bool CRenderManager::CollectRetainedCompletedCandidateOutputPreparation(
    const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention,
    const KODI::VIDEO::VideoPresentationOutputIdentity& completedOutput,
    KODI::VIDEO::VideoRenderTargetPreparationPublication target)
{
  using namespace KODI::VIDEO;
  const auto* ticket = inputRetention.WorkTicket();
  if (!ticket || !inputRetention.IsValid() || !completedOutput.IsValid() ||
      completedOutput.completionTimelineValue == 0 || completedOutput.outputTransformGeneration == 0 ||
      completedOutput.workTicketIdentity != ticket->identity || completedOutput.source != ticket->source ||
      completedOutput.runtimeOwnerIdentity != ticket->runtimeOwnerIdentity ||
      completedOutput.runtimeGeneration != ticket->runtimeGeneration ||
      completedOutput.executionContextGeneration != ticket->executionContextGeneration ||
      target.encoding != OutputEncoding::PQ_BT2020)
    return false;

  return CollectRetainedCandidatePreparation(
      inputRetention, *ticket, completedOutput.fieldOutputOperation, std::move(target));
}

bool CRenderManager::CollectRetainedCandidatePreparation(
    const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention,
    const KODI::VIDEO::VideoPresentationWorkTicket& completedTicket,
    const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& fieldOutputOperation,
    KODI::VIDEO::VideoRenderTargetPreparationPublication target)
{
  using namespace KODI::VIDEO;
  const auto* ticket = inputRetention.WorkTicket();
  if (!ticket || !inputRetention.IsValid() || *ticket != completedTicket)
    return false;
  return CollectCandidateFramePreparation(&inputRetention, completedTicket, fieldOutputOperation,
                                          std::move(target));
}

bool CRenderManager::CollectCandidateFramePreparation(
    const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease* retention,
    const KODI::VIDEO::VideoPresentationWorkTicket& completedTicket,
    const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& fieldOutputOperation,
    KODI::VIDEO::VideoRenderTargetPreparationPublication target)
{
  using namespace KODI::VIDEO;
  const auto* ticket = &completedTicket;
  if (!ticket->IsValid() ||
      target.identity != ticket->source || target.handle != ticket->handle ||
      target.systemNeutral ||
      target.rendererGeneration != ticket->rendererPolicyGeneration ||
      target.executionContextGeneration != ticket->executionContextGeneration ||
      (target.encoding != OutputEncoding::PQ_BT2020 &&
       target.encoding != OutputEncoding::SDR_BT709))
    return false;

  std::optional<VideoOutputPreparationRequest> latestRequest;
  {
    std::lock_guard lifecycleLock(m_rendererLifecycleMutex);
    latestRequest = m_lastVideoOutputPreparationRequest;
  }
  std::optional<CurrentOutputAuthorizationCommand> successor;
  std::optional<CandidateFrameExecutionAuthorization> authorization;
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetCurrentPresentation();
    const auto* frame = retention ? GetRetainedCandidateFrameLocked(*retention) : &current;
    // A retained candidate may outlive ordinary scheduler supersession. Its exact
    // lease lookup above validates the retirement reason and candidate authority;
    // ordinary CURRENT collection must still reject revoked work.
    if (!frame || frame->identity != ticket->source || frame->handle != ticket->handle ||
        frame->workTicket != std::optional{completedTicket} ||
        (!retention && frame->workTicketRevoked) ||
        !IsVideoPresentationWorkAuthorityCurrentLocked(completedTicket))
      return false;
    const auto scope = m_outputPreparationAuthority.CandidateScope();
    auto* winSystem = CServiceBroker::GetWinSystem();
    if (!scope || !winSystem || !frame->candidateFrameExecutionAuthorization ||
        !latestRequest || latestRequest->intentGeneration != scope->intentGeneration ||
        latestRequest->sourceIdentity.epoch != scope->sourceIdentity.epoch ||
        latestRequest->sourceIdentity.timelineGeneration != scope->sourceIdentity.timelineGeneration ||
        ValidateOutputPreparationCollectorPublicationLocked(
            m_outputPreparationAuthority.QualificationGeneration()))
      return false;
    if (frame->colorPolicy.rendererGeneration != ticket->rendererPolicyGeneration ||
        frame->colorPolicy.displayGeneration != ticket->displayPolicyGeneration ||
        frame->colorPolicy.settingsGeneration != ticket->settingsPolicyGeneration)
      return false;
    if (frame->presentMethod == PRESENT_METHOD_BOB)
    {
      if (!frame->selectedFieldSample || !frame->selectedFieldOutputOperation)
        return false;
      const auto expected = MakeVideoFieldOutputOperationIdentity(
          frame->fieldRequirement, frame->identity, ticket->rendererExecutionGeneration,
          ticket->runtimeGeneration, frame->selectedFieldSample->identity.ordinal);
      if (!expected || expected != frame->selectedFieldOutputOperation ||
          fieldOutputOperation != expected)
        return false;
    }
    else if (fieldOutputOperation)
      return false;
    authorization = frame->candidateFrameExecutionAuthorization;
    const auto& binding = authorization->executionBinding;
    if (!authorization->IsValid() || authorization->frameIdentity != ticket->source ||
        authorization->frameHandle != ticket->handle ||
        authorization->rendererLifecycleGeneration != ticket->rendererLifecycleGeneration ||
        authorization->rendererExecutionGeneration != ticket->rendererExecutionGeneration ||
        binding.owner.value != ticket->runtimeOwnerIdentity ||
        binding.runtimeGeneration != ticket->runtimeGeneration ||
        binding.executionContextGeneration != ticket->executionContextGeneration ||
        binding.presentationGeneration.value != ticket->presentationTargetGeneration ||
        binding.presentationIdentity != ticket->presentationTargetIdentity ||
        binding.outputPolicy.authorityIdentity != ticket->outputPolicyAuthorityIdentity ||
        binding.outputPolicy.generation != ticket->outputPolicyGeneration ||
        !HasSameCandidateOutputEnvironment(authorization->candidateScope, *scope) ||
        !winSystem->IsOutputPreparationCandidateFrameCompositionAdmitted(*authorization))
      return false;
    if (m_outputPreparationAuthority.CandidateCorrelation(*scope))
      return m_outputPreparationAuthority.CandidateCorrelation(*authorization).has_value();

    auto command = BuildCurrentOutputAuthorizationCommandLocked(
        *frame, m_dvdClock.GetTimingSnapshot().timelineGeneration, retention);
    const bool exactPqDomain =
        target.encoding == OutputEncoding::PQ_BT2020 &&
        scope->desiredOutputState.encoding == OutputEncoding::PQ_BT2020 &&
        scope->desiredOutputState.mode == VideoOutputMode::HDR_PQ &&
        frame->colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
        frame->colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ;
    const bool exactSdrDomain =
        target.encoding == OutputEncoding::SDR_BT709 &&
        scope->desiredOutputState.encoding == OutputEncoding::SDR_BT709 &&
        scope->desiredOutputState.mode == VideoOutputMode::SDR &&
        frame->colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
        frame->colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
        scope->imageDescriptionResourceGeneration == 0;
    if (!command || !(exactPqDomain || exactSdrDomain) ||
        command->authorization.rendererGeneration != scope->rendererGeneration ||
        command->authorization.displayGeneration != scope->displayGeneration ||
        command->authorization.settingsGeneration != scope->settingsGeneration ||
        !command->policy.outputEnvironment ||
        command->policy.outputEnvironment->Identity() != scope->outputEnvironment ||
        target.range != std::optional{scope->presentationIdentity.output.range} ||
        ClassifyVideoGuiTargetFactsDomain(target.availability, target.encoding,
                                         scope->desiredOutputState.encoding) !=
            VideoGuiTargetFactsDomainResult::MATCH)
      return false;

    // Do not feed a retained candidate's T into the ACTIVE collector. The candidate's S/I/G
    // are already separately owned by the platform's exact preparation scope.
    target.publicationGeneration = 0;
    const auto published = m_outputPreparationAuthority.PublishFrameRenderTarget(
        winSystem->GetPresentationTargetAuthority(), completedTicket, &*authorization, target);
    if (published.status != OutputPreparationPublicationStatus::PUBLISHED &&
        published.status != OutputPreparationPublicationStatus::UNCHANGED)
      return false;
    command->authorization.targetUse = PresentationTargetUseCorrelation{
        scope->presentationGeneration, scope->presentationIdentity};
    const auto prepared = m_outputPreparationAuthority.PrepareCandidate(
        *authorization, command->authorization, scope->desiredOutputState,
        scope->executionContextGeneration, command->policy.outputEnvironment);
    if (!prepared.IsValid())
      return false;
    command->policy.desiredOutput = scope->desiredOutputState;
    command->preparation = prepared.preparation;
    command->candidatePreparationScope = *scope;
    command->candidateFrameAuthorization = *authorization;
    command->guiPreparation = BuildGuiCompositePreparationRequest(
        command->authorization, command->policy, prepared.preparation);
    if (!command->guiPreparation)
      return false;
    successor = PublishOutputAuthorizationCommandAndCopyLocked(*command);
  }
  if (!successor || !successor->IsTransportValid())
    return false;
  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->IsOutputPreparationCandidateFrameCurrent(*authorization))
    return false;
  using Status = CurrentOutputAuthorizationCommandDeliveryStatus;
  const auto status = winSystem->SubmitCurrentOutputAuthorizationCommandWithStatus(*successor);
  if (status != Status::ACCEPTED && status != Status::DUPLICATE && status != Status::PENDING)
    return false;
  DrainOutputAuthorizationMailbox();
  const auto correlation = m_outputPreparationAuthority.CandidateCorrelation(*authorization);
  return correlation && correlation->IsValid();
}

void CRenderManager::PrepareQualifiedOutputTargetBeforePresentationAdmission(
    const PresentationFrame& renderedFrame)
{
  if (!m_pRenderer)
    return;

  // Q2C.6A field-qualified blocked preparation:
  //
  // Output activation may block normal RenderUpdate(), but the queued
  // PresentationFrame already owns the exact Bob field order chosen by
  // RenderManager. Prepare the same first physical field that PresentFields()
  // will later request; this creates no new deinterlace policy authority.
  DWORD preparationFieldFlags = 0;
  if (renderedFrame.presentMethod == PRESENT_METHOD_BOB)
  {
    preparationFieldFlags =
        renderedFrame.presentField == FS_BOT
            ? RENDER_FLAG_BOT | RENDER_FLAG_FIELD0
            : RENDER_FLAG_TOP | RENDER_FLAG_FIELD0;
  }

  m_pRenderer->PrepareQualifiedOutputRenderTarget(
      renderedFrame.handle, preparationFieldFlags);

  CollectOutputPreparationProducerSnapshotsAfterRender(renderedFrame);
}

void CRenderManager::PublishOutputPreparationProducerSnapshotsAfterRender(
    const PresentationFrame& renderedFrame,
    const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& surfaceSnapshot,
    const KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot& targetSnapshot,
    const KODI::VIDEO::GuiCompositePreparationProducerSnapshot& guiSnapshot)
{
  using namespace KODI::VIDEO;

  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<OutputImageDescriptionPreparationCommand> preparationCommand;
  std::optional<OutputSurfacePreparationPublication> acceptedSurface;
  std::optional<CurrentOutputAuthorizationCommand> successor;
  bool outputAdapterTupleAdvanced{false};
  if (renderedFrame.candidateFrameExecutionAuthorization)
  {
    if (renderedFrame.workTicket && targetSnapshot.IsValid())
    {
      const auto& facts = targetSnapshot.facts;
      CollectCandidateFramePreparation(
          nullptr, *renderedFrame.workTicket, renderedFrame.selectedFieldOutputOperation,
          {0, facts.availability, renderedFrame.identity, renderedFrame.handle,
           renderedFrame.colorPolicy.rendererGeneration, facts.executionContextGeneration,
           facts.encoding, facts.range, facts.allocationWidth, facts.allocationHeight,
           facts.format, facts.nativeHlg, false});
    }
    ReconcileLivePresentationTargetAfterRender(renderedFrame);
    return;
  }

  {
    // One lock makes the copied S/T/G batch exact against one current
    // presentation and one collector qualification. A concurrent current-frame
    // or collector-lifetime change cannot interleave individual publications.
    std::unique_lock lock(m_presentlock);

    const auto current = BuildCurrentOutputAuthorizationCommandLocked(
        renderedFrame, m_dvdClock.GetTimingSnapshot().timelineGeneration);
    if (!current)
    {
      CLog::Log(LOGDEBUG,
                "TRANSITION-COLLECT-BLOCK reason=NO_CURRENT frame={} accepting={} lifecycle={}",
                renderedFrame.handle.ToString(), m_acceptingPresentations,
                static_cast<int>(m_schedulerLifecycle));
      return;
    }

    auto* winSystem = CServiceBroker::GetWinSystem();
    if (renderedFrame.workTicket)
    {
      const auto& ticket = *renderedFrame.workTicket;
      const auto selected = GetCurrentPresentation();
      if (!winSystem || !IsVideoPresentationWorkAuthorityCurrentLocked(ticket) ||
          ticket.source != renderedFrame.identity || ticket.handle != renderedFrame.handle ||
          selected.workTicket != renderedFrame.workTicket || selected.workTicketRevoked ||
          selected.selectedFieldOutputOperation != renderedFrame.selectedFieldOutputOperation ||
          selected.candidateFrameExecutionAuthorization)
        return;
      const auto physical = winSystem->GetPresentationTargetAuthority().Snapshot();
      if (!physical.active || physical.active->generation.value != ticket.presentationTargetGeneration ||
          physical.active->identity != ticket.presentationTargetIdentity)
        return;
    }

    const uint64_t collectorQualificationGeneration =
        m_outputPreparationAuthority.QualificationGeneration();

    if (const auto rejection =
            ValidateOutputPreparationCollectorPublicationLocked(
                collectorQualificationGeneration))
    {
      CLog::Log(LOGERROR,
                "TRANSITION-COLLECT-BLOCK reason=VALIDATION status={} frame={} "
                "accepting={} lifecycle={} qualification={}",
                static_cast<int>(rejection->status), renderedFrame.handle.ToString(),
                m_acceptingPresentations, static_cast<int>(m_schedulerLifecycle),
                collectorQualificationGeneration);
      return;
    }

    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "TRANSITION-T-COLLECT frame={} targetValid={} producerGeneration={} "
        "targetExecution={} rendererGeneration={} qualification={}",
        renderedFrame.handle.ToString(), targetSnapshot.IsValid(),
        targetSnapshot.publicationGeneration, targetSnapshot.facts.executionContextGeneration,
        current->authorization.rendererGeneration, collectorQualificationGeneration);

    const auto accepted =
        [](const OutputPreparationPublicationResult& result)
        {
          return result.status == OutputPreparationPublicationStatus::PUBLISHED ||
                 result.status == OutputPreparationPublicationStatus::UNCHANGED;
        };

    bool anyAccepted{false};
    const auto previousOutputAdapterPreparation = m_outputAdapterPreparation;
    const uint64_t previousGuiPreparedResourceGeneration =
        m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0;

    if (surfaceSnapshot.IsValid() &&
        (m_outputPreparationSurfaceCollection.collectorQualificationGeneration !=
             collectorQualificationGeneration ||
         m_outputPreparationSurfaceCollection.producerPublicationGeneration !=
             surfaceSnapshot.publicationGeneration))
    {
      const auto& facts = surfaceSnapshot.facts;
      const OutputSurfacePreparationPublication publication{
          surfaceSnapshot.publicationGeneration,
          facts.availability,
          facts.encoding,
          facts.channelDepth,
          facts.range,
          facts.nativeHlg};
      const auto result = m_outputPreparationAuthority.PublishSurface(publication);
      if (accepted(result))
      {
        m_outputPreparationSurfaceCollection = {
            collectorQualificationGeneration, surfaceSnapshot.publicationGeneration};
        anyAccepted = true;
      }
    }

    if (guiSnapshot.IsValid() &&
        (m_outputPreparationGuiCollection.collectorQualificationGeneration !=
             collectorQualificationGeneration ||
         m_outputPreparationGuiCollection.producerPublicationGeneration !=
             guiSnapshot.publicationGeneration))
    {
      const auto& facts = guiSnapshot.facts;
      const GuiCompositePreparationPublication publication{
          guiSnapshot.publicationGeneration,
          facts.availability,
          facts.encoding,
          facts.sdrReferenceWhiteNits,
          facts.range,
          facts.nativeHlg,
          facts.preparedResourceGeneration};
      const auto result = m_outputPreparationAuthority.PublishGui(publication);
      if (accepted(result))
      {
        m_outputPreparationGuiCollection = {
            collectorQualificationGeneration, guiSnapshot.publicationGeneration};
        anyAccepted = true;
        // A non-zero GUI resource generation proves a genuine backend bundle
        // exists. Its publication must drive the existing equivalent-successor
        // router so it can join the active tuple; it is not an adapter change.
      }
    }

    const auto nativeSdrSurface = m_outputPreparationAuthority.StoredSurfacePreparation();
    const bool nativeSdrOutput =
        current->policy.execution == ColorExecutionDisposition::DIRECT &&
        current->policy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
        current->policy.desiredOutput.mode == VideoOutputMode::SDR;
    if (nativeSdrOutput && nativeSdrSurface &&
        nativeSdrSurface->availability == OutputPreparationAvailability::AVAILABLE &&
        nativeSdrSurface->range && nativeSdrSurface->publicationGeneration != 0 &&
        m_outputPreparationSurfaceCollection.collectorQualificationGeneration ==
            collectorQualificationGeneration &&
        m_outputPreparationSurfaceCollection.producerPublicationGeneration ==
            nativeSdrSurface->publicationGeneration &&
        (m_outputPreparationMetadataCollection.collectorQualificationGeneration !=
             collectorQualificationGeneration ||
         m_outputPreparationMetadataCollection.producerPublicationGeneration !=
             nativeSdrSurface->publicationGeneration))
    {
      if (m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration ==
          std::numeric_limits<uint64_t>::max())
      {
        CLog::LogF(LOGERROR, "OUTPUT-PREPARATION native SDR metadata generation exhausted");
      }
      else
      {
        const auto parameters = BuildOutputImageDescriptionPreparationContract(
            current->policy.desiredOutput, *nativeSdrSurface->range);
        if (parameters && parameters->encoding == nativeSdrSurface->encoding)
        {
          const uint64_t logicalPublicationGeneration =
              m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration + 1;
          const OutputImageDescriptionPreparationPublication publication{
              logicalPublicationGeneration,
              OutputPreparationAvailability::AVAILABLE,
              parameters->encoding,
              parameters->primaries,
              parameters->transfer,
              parameters->range,
              OutputPreparationSupport::UNSUPPORTED,
              OutputPreparationSupport::UNSUPPORTED,
              0,
              OutputMetadataPreparationKind::NATIVE_SDR};
          const auto result = m_outputPreparationAuthority.PublishImageDescription(publication);
          if (accepted(result))
          {
            m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration =
                logicalPublicationGeneration;
            m_outputPreparationMetadataCollection = {
                collectorQualificationGeneration, nativeSdrSurface->publicationGeneration};
            anyAccepted = true;
          }
          else if (result.status == OutputPreparationPublicationStatus::STALE)
          {
            m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration =
                logicalPublicationGeneration;
          }
        }
      }
    }

    if (targetSnapshot.IsValid())
    {
      const uint64_t rendererGeneration = current->authorization.rendererGeneration;
      const bool sameTargetCollection =
          m_outputPreparationTargetCollection.producerPublicationGeneration != 0 &&
          m_outputPreparationTargetCollection.collectorQualificationGeneration ==
              collectorQualificationGeneration &&
          m_outputPreparationTargetCollection.producerPublicationGeneration ==
              targetSnapshot.publicationGeneration &&
          m_outputPreparationTargetCollection.identity.epoch ==
              renderedFrame.identity.epoch &&
          m_outputPreparationTargetCollection.identity.sequence ==
              renderedFrame.identity.sequence &&
          m_outputPreparationTargetCollection.identity.timelineGeneration ==
              renderedFrame.identity.timelineGeneration &&
          m_outputPreparationTargetCollection.handle == renderedFrame.handle &&
          m_outputPreparationTargetCollection.rendererGeneration == rendererGeneration &&
          m_outputPreparationAuthority.HasExactRenderTargetQualification(
              current->authorization,
              targetSnapshot.facts.executionContextGeneration);

      if (!sameTargetCollection)
      {
        const auto& facts = targetSnapshot.facts;

        // Render-target publication ordering is application-lifetime state.
        // Candidate preparation and presentation-qualified collection share
        // this authority, so neither RenderManager nor the producer may
        // independently manufacture the next ordering value.
        //
        // The producer publication generation remains physical-lifetime
        // evidence only. The authority allocates the logical collector
        // publication generation atomically.
        const VideoRenderTargetPreparationPublication publication{
            0,
            facts.availability,
            renderedFrame.identity,
            renderedFrame.handle,
            rendererGeneration,
            facts.executionContextGeneration,
            facts.encoding,
            facts.range,
            facts.allocationWidth,
            facts.allocationHeight,
            facts.format,
            facts.nativeHlg,
            false};

        const auto result =
            renderedFrame.workTicket
                ? m_outputPreparationAuthority.PublishFrameRenderTarget(
                      winSystem->GetPresentationTargetAuthority(), *renderedFrame.workTicket,
                      nullptr, publication)
                : m_outputPreparationAuthority.PublishNextRenderTarget(publication);

        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::RENDER_MANAGER,
            accepted(result) ? KODI::UTILS::FlightEvent::COMPLETE
                             : KODI::UTILS::FlightEvent::REJECT,
            static_cast<uint16_t>(result.status), 1,
            {renderedFrame.identity.epoch, renderedFrame.identity.sequence,
             renderedFrame.identity.timelineGeneration,
             static_cast<uint64_t>(renderedFrame.handle.index),
             renderedFrame.handle.generation, facts.executionContextGeneration,
             result.publicationGeneration, targetSnapshot.publicationGeneration});

        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
            "TRANSITION-T-PUBLISH frame={} status={} assignedGeneration={} "
            "producerGeneration={} systemNeutral=false",
            renderedFrame.handle.ToString(), static_cast<int>(result.status),
            result.publicationGeneration, targetSnapshot.publicationGeneration);

        if (accepted(result))
        {
          // Retain the existing observable state, but it is now a mirror of
          // the application-lifetime authority rather than an allocator.
          m_outputPreparationTargetLogicalPublicationGeneration =
              result.publicationGeneration;

          m_outputPreparationTargetCollection = {
              collectorQualificationGeneration,
              targetSnapshot.publicationGeneration,
              renderedFrame.identity,
              renderedFrame.handle,
              rendererGeneration};

          anyAccepted = true;
        }
        else if (result.status ==
                 OutputPreparationPublicationStatus::GENERATION_EXHAUSTED)
        {
          CLog::LogF(
              LOGERROR,
              "OUTPUT-PREPARATION application-lifetime target publication "
              "generation exhausted identity={}:{}:{} handle={}",
              renderedFrame.identity.epoch,
              renderedFrame.identity.sequence,
              renderedFrame.identity.timelineGeneration,
              renderedFrame.handle.ToString());
        }
      }
    }

    // A seek revokes the collector, not the exact committed PQ description. Seed
    // the new collector only after its independently collected S/T/G can rebuild
    // the same complete output contract. The earlier ticket checks established
    // CURRENT ownership; re-observe the physical target before borrowing I.
    if (renderedFrame.workTicket && winSystem && !m_outputAdapterPreparation &&
        current->policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
        guiSnapshot.IsValid() && guiSnapshot.facts.preparedResourceGeneration ==
                                     renderedFrame.workTicket->runtimeGeneration)
    {
      const auto physical = winSystem->GetPresentationTargetAuthority().Snapshot();
      if (physical.active && physical.active->AdmitsNewUse() && !physical.preparing)
      {
        const PresentationTargetUseCorrelation target{physical.active->generation,
                                                      physical.active->identity};
        std::unique_lock authorityLock(m_outputAuthorityMutex);
        const auto metadata = m_outputAuthority.ObserveRetainedPqTimelineMetadata(
            *current, *renderedFrame.workTicket, target);
        const auto* active = m_outputAuthority.Coordinator().GetDrawableActive();
        if (metadata && active && m_outputPreparationAuthority.PublishRetainedRuntimeMetadata(
                *metadata, current->authorization, current->policy,
                renderedFrame.workTicket->executionContextGeneration, active->contracts))
        {
          // A late ordinary READY callback must not replace the exact retained resource.
          m_lastOutputImageDescriptionPreparationCommand.reset();
          CLog::Log(LOGDEBUG,
                    "OUTPUT-PQ-TIMELINE-METADATA state=RETAINED owner={} token={} source={}:{}:{}",
                    metadata->retainedRuntimeMetadata->owner.value,
                    metadata->retainedRuntimeMetadata->token.generation,
                    renderedFrame.identity.epoch, renderedFrame.identity.sequence,
                    renderedFrame.identity.timelineGeneration);
          anyAccepted = true;
        }
      }
    }

    if (anyAccepted)
      revocation = TryPromoteOutputAdapterPreparationLocked("POST_RENDER_PRODUCER_BATCH");

    const uint64_t updatedGuiPreparedResourceGeneration =
        m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0;
    // The producer batch can materially advance the exact output-adapter
    // tuple after the frame's original authorization command was published.
    // Keep the tuple and the output authorization synchronized before target
    // reconciliation; otherwise the target observes the pre-preparation
    // command for one presentation step and closes admission transiently.
    outputAdapterTupleAdvanced =
        m_outputAdapterPreparation &&
        (!previousOutputAdapterPreparation ||
         !HasSameOutputAdapterEnvironment(*previousOutputAdapterPreparation,
                                          *m_outputAdapterPreparation));
    outputAdapterTupleAdvanced =
        outputAdapterTupleAdvanced ||
        updatedGuiPreparedResourceGeneration != previousGuiPreparedResourceGeneration;
    const auto stableOutputCommand = GetStableOutputAuthorizationCommandLocked();
    const bool exactPreparationAuthorityAdvanced =
        OutputImageDescriptionPreparationAuthorityAdvanced(
            m_lastOutputImageDescriptionPreparationCommand, stableOutputCommand,
            m_outputPreparationAuthority.QualificationGeneration());
    if (outputAdapterTupleAdvanced || exactPreparationAuthorityAdvanced)
      preparationCommand =
          BuildOutputImageDescriptionPreparationCommandLocked("POST_RENDER_PRODUCER_BATCH");

    const auto storedSurface = m_outputPreparationAuthority.StoredSurfacePreparation();
    if (m_outputAdapterPreparation && storedSurface &&
        storedSurface->availability == OutputPreparationAvailability::AVAILABLE &&
        storedSurface->publicationGeneration != 0 &&
        m_outputPreparationSurfaceCollection.collectorQualificationGeneration ==
            collectorQualificationGeneration &&
        m_outputPreparationSurfaceCollection.producerPublicationGeneration ==
            storedSurface->publicationGeneration &&
        storedSurface->range &&
        m_outputAdapterPreparation->surface.generation != 0 &&
        m_outputAdapterPreparation->surface.encoding == storedSurface->encoding &&
        m_outputAdapterPreparation->surface.channelDepth == storedSurface->channelDepth &&
        m_outputAdapterPreparation->surface.range == *storedSurface->range &&
        m_outputAdapterPreparation->surface.nativeHlg == storedSurface->nativeHlg)
    {
      acceptedSurface = *storedSurface;
    }
  }

  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);

  if (outputAdapterTupleAdvanced)
  {
    {
      std::unique_lock lock(m_presentlock);
      const auto currentFrame = GetCurrentPresentation();
      const bool exactCurrentFrame =
          currentFrame.handle == renderedFrame.handle &&
          currentFrame.identity.epoch == renderedFrame.identity.epoch &&
          currentFrame.identity.sequence == renderedFrame.identity.sequence &&
          currentFrame.identity.timelineGeneration == renderedFrame.identity.timelineGeneration;
      if (exactCurrentFrame)
      {
        if (const auto command = BuildCurrentOutputAuthorizationCommandLocked(
                currentFrame, m_dvdClock.GetTimingSnapshot().timelineGeneration))
          successor = PublishOutputAuthorizationCommandAndCopyLocked(*command);
      }
    }
  }

  if (successor)
  {
    using Status = CurrentOutputAuthorizationCommandDeliveryStatus;
    const auto statusName = [](Status status)
    {
      switch (status)
      {
        case Status::ACCEPTED:
          return "ACCEPTED";
        case Status::DUPLICATE:
          return "DUPLICATE";
        case Status::PENDING:
          return "PENDING";
        case Status::STALE:
          return "STALE";
        case Status::REJECTED:
          return "REJECTED";
        case Status::UNAVAILABLE:
          return "UNAVAILABLE";
        case Status::INVALID:
          return "INVALID";
      }
      return "UNKNOWN";
    };

    Status handoffStatus{Status::INVALID};
    if (!successor->IsTransportValid())
    {
      CLog::Log(LOGERROR,
                "OUTPUT-POST-RENDER-SUCCESSOR state=HANDOFF_RESULT status={} "
                "reason=INVALID_COMMAND mailbox={} qualification={}",
                statusName(handoffStatus), successor->mailboxGeneration,
                successor->qualificationGeneration);
    }
    else
    {
      auto* winSystem = CServiceBroker::GetWinSystem();
      handoffStatus = winSystem
                          ? winSystem->SubmitCurrentOutputAuthorizationCommandWithStatus(*successor)
                          : Status::UNAVAILABLE;
      CLog::Log(handoffStatus == Status::ACCEPTED || handoffStatus == Status::DUPLICATE ||
                        handoffStatus == Status::PENDING
                    ? LOGINFO
                    : LOGWARNING,
                "OUTPUT-POST-RENDER-SUCCESSOR state=HANDOFF_RESULT status={} reason={} "
                "mailbox={} qualification={}",
                statusName(handoffStatus), winSystem ? "PLATFORM_RESULT" : "NO_WIN_SYSTEM",
                successor->mailboxGeneration, successor->qualificationGeneration);
    }

    if (handoffStatus == Status::ACCEPTED || handoffStatus == Status::DUPLICATE ||
        handoffStatus == Status::PENDING)
      DrainOutputAuthorizationMailbox();
  }

  if (preparationCommand)
    DispatchOutputImageDescriptionPreparation(*preparationCommand, "POST_RENDER_PRODUCER_BATCH");

  ReconcileLivePresentationTargetAfterRender(renderedFrame);

  const auto presentation = GetVideoPresentationInfo();
  if (!presentation.IsCurrent() || presentation.identity.epoch != renderedFrame.identity.epoch ||
      presentation.identity.sequence != renderedFrame.identity.sequence ||
      presentation.identity.timelineGeneration != renderedFrame.identity.timelineGeneration ||
      presentation.handle != renderedFrame.handle)
  {
    return;
  }

  const auto& records = m_runtimeQualificationProbe.Records();
  const auto previous = std::find_if(
      records.crbegin(), records.crend(), [&](const auto& record)
      {
        return record.presentation.identity.epoch == presentation.identity.epoch &&
               record.presentation.identity.sequence == presentation.identity.sequence &&
               record.presentation.identity.timelineGeneration ==
                   presentation.identity.timelineGeneration &&
               record.presentation.handle == presentation.handle &&
               record.presentation.rendererCapabilities.rendererExecutionGeneration ==
                   presentation.rendererCapabilities.rendererExecutionGeneration;
      });
  if (previous == records.crend())
    return;

  auto evidence = previous->evidence;
  evidence.event = "output-surface";
  if (acceptedSurface)
  {
    evidence.eglChannelDepth = std::to_string(acceptedSurface->channelDepth);
    evidence.eglSurfaceGeneration = std::to_string(acceptedSurface->publicationGeneration);
    evidence.eglAvailability = KODI::VIDEO::VideoRuntimeEvidenceAvailability::AVAILABLE;
  }
  else
  {
    evidence.eglChannelDepth = "UNKNOWN";
    evidence.eglSurfaceGeneration = "UNKNOWN";
    evidence.eglAvailability =
        KODI::VIDEO::VideoRuntimeEvidenceAvailability::AUTHORITY_UNAVAILABLE;
  }
  ObserveVideoRuntimeQualification(presentation, std::move(evidence));
}

void CRenderManager::ReconcileLivePresentationTargetAfterRender(
    const PresentationFrame& renderedFrame)
{
  using namespace KODI::VIDEO;
  static_cast<void>(renderedFrame);

  const auto participant = GetPresentationTargetRealizationObservation();
  if (!participant.IsParticipating())
    return;

  const auto platform = ObserveLivePresentationPlatform();
  const auto output = ObserveLivePresentationOutput(
      m_outputAuthorityMutex, m_outputAuthorizationMailbox, m_outputAuthority);

  PresentationTargetCandidateObservation candidate;
  if (!platform.coherent)
  {
    candidate.availability = PresentationTargetCandidateAvailability::UNKNOWN;
  }
  else if (!platform.surface || !platform.surface->IsValid() || !platform.geometry ||
           !platform.geometry->IsValid() || !platform.geometry->drawableGeneration ||
           !platform.geometry->drawableGeneration->IsValid())
  {
    candidate.availability = PresentationTargetCandidateAvailability::UNAVAILABLE;
  }
  else if (!output.build)
  {
    candidate.availability = PresentationTargetCandidateAvailability::UNKNOWN;
  }
  else if (!output.correlated)
  {
    candidate.availability = PresentationTargetCandidateAvailability::UNKNOWN;
  }
  else
  {
    const auto projection = BuildPresentationTargetOutputProjection(*output.build);
    const auto requirements = projection
                                  ? BuildPresentationTargetFormatAlphaRequirements(*projection)
                                  : std::nullopt;
    if (!projection || !requirements)
    {
      candidate.availability = PresentationTargetCandidateAvailability::UNKNOWN;
    }
    else
    {
      candidate.availability = PresentationTargetCandidateAvailability::AVAILABLE;
      candidate.identity = BuildPresentationTargetIdentity(
          platform.surface, platform.geometry->drawableGeneration, *projection, *requirements);
      if (!candidate.identity)
        candidate.availability = PresentationTargetCandidateAvailability::UNKNOWN;
    }
  }

  std::optional<PresentationTargetInstance> targetToBind;
  std::optional<PresentationTargetGeneration> expectedActive;
  std::optional<PresentationTargetInstance> cancelledPreparing;
  std::optional<PresentationTargetInstance> retiredByReconcile;
  bool stopAfterReconcile{false};
  {
    // Canonical RenderManager lock order: state -> presentation.
    // Keep renderer-generation validation coherent with target reconciliation.
    std::unique_lock stateLock(m_statelock);
    std::unique_lock lock(m_presentlock);

    if (m_rendererExecutionGeneration != participant.rendererExecutionGeneration)
      return;

    const auto before = m_presentationTargetAuthority.Snapshot();
    const auto result = m_presentationTargetAuthority.ReconcileCandidate(candidate);
    const auto after = m_presentationTargetAuthority.Snapshot();

    if (before.preparing && after.terminal &&
        after.terminal->generation == before.preparing->generation &&
        after.terminal->identity == before.preparing->identity)
    {
      cancelledPreparing = before.preparing;
    }
    // ReconcileCandidate owns the common target lifecycle and may move the
    // exact ACTIVE target into RETIRING.  Preserve that role transition here
    // so the external realization owner can be told to retire after releasing
    // m_presentlock.
    if (before.active && after.retiring &&
        after.retiring->generation == before.active->generation &&
        after.retiring->identity == before.active->identity &&
        (!before.retiring ||
         before.retiring->generation != after.retiring->generation ||
         before.retiring->identity != after.retiring->identity))
    {
      retiredByReconcile = before.active;
    }

    stopAfterReconcile =
        result == PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN ||
        result == PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE ||
        result == PresentationTargetCoordinatorResult::INVALID_IDENTITY;

    if (!stopAfterReconcile)
    {
      const auto snapshot = m_presentationTargetAuthority.Snapshot();
      if (candidate.identity && snapshot.preparing &&
          snapshot.preparing->identity == *candidate.identity)
      {
        targetToBind = snapshot.preparing;
        expectedActive =
            snapshot.active ? std::optional{snapshot.active->generation} : std::nullopt;
      }
      else if (candidate.identity && snapshot.active &&
               snapshot.active->identity == *candidate.identity)
      {
        targetToBind = snapshot.active;
      }
    }
  }

  if (cancelledPreparing)
    RequestPresentationTargetRetirement(*cancelledPreparing);

  if (retiredByReconcile)
  {
    CLog::LogF(LOGDEBUG,
               "PT-RETIREMENT-BRIDGE action=REQUEST generation={} reason=RECONCILE",
               retiredByReconcile->generation.value);
    RequestPresentationTargetRetirement(*retiredByReconcile);
  }

  if (stopAfterReconcile)
  {
    ApplyPresentationTargetRetirementProgress();
    return;
  }

  if (!targetToBind || !participant.realizationIdentity)
  {
    ApplyPresentationTargetRetirementProgress();
    return;
  }

  const PresentationTargetRealizationBinding binding{
      targetToBind->generation, targetToBind->identity, *participant.realizationIdentity};
  const bool bindResult = BindPresentationTargetRealization(binding);

  if (!bindResult)
    return;

  const auto realization = GetPresentationTargetRealizationObservation();
  const auto platformAfter = ObserveLivePresentationPlatform();
  const auto outputAfter = ObserveLivePresentationOutput(
      m_outputAuthorityMutex, m_outputAuthorizationMailbox, m_outputAuthority);
  const bool candidateStillCurrent =
      platformAfter.coherent && platformAfter.surface == platform.surface &&
      platformAfter.geometry == platform.geometry;
  const bool outputStillCurrent =
      outputAfter.mailboxGeneration == output.mailboxGeneration &&
      outputAfter.qualificationGeneration == output.qualificationGeneration &&
      outputAfter.build && output.build &&
      HasSameVideoOutputContracts(outputAfter.build->contracts, output.build->contracts);

  const auto realizationQualification =
      realization.realization
          ? QualifyPresentationTargetRealization(targetToBind->generation,
                                                 targetToBind->identity, binding,
                                                 *realization.realization)
          : PresentationTargetRealizationQualification::INVALID;
  const auto realizationReadiness =
      realizationQualification == PresentationTargetRealizationQualification::READY
          ? PresentationTargetReadiness::READY
          : realizationQualification == PresentationTargetRealizationQualification::NOT_READY
              ? PresentationTargetReadiness::NOT_READY
              : PresentationTargetReadiness::UNKNOWN;

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  if (winSystem && winSystem->UsesPlatformPresentationActivation())
  {
    // Vulkan/Wayland role promotion is committed only by the runtime's reserved physical
    // activation transaction. RenderManager contributes realization/use evidence but cannot
    // independently make a target ACTIVE from a post-render observation.
    ApplyPresentationTargetRetirementProgress();
    return;
  }

  std::optional<PresentationTargetInstance> cancelledBinding;
  std::optional<PresentationTargetInstance> retiredPredecessor;
  {
    std::unique_lock lock(m_presentlock);
    const auto snapshot = m_presentationTargetAuthority.Snapshot();
    const auto preparing = snapshot.preparing;
    if (!preparing || preparing->generation != targetToBind->generation ||
        preparing->identity != targetToBind->identity || !candidateStillCurrent ||
        !outputStillCurrent || realization.rendererExecutionGeneration !=
            participant.rendererExecutionGeneration || !realization.current)
    {
      if (preparing && preparing->generation == targetToBind->generation &&
          preparing->identity == targetToBind->identity)
      {
        cancelledBinding = preparing;
        static_cast<void>(m_presentationTargetAuthority.MarkTerminal(preparing->generation));
      }
    }
    else
    {
      const auto beforeActivation = snapshot;
      const PresentationTargetActivationEvidence evidence{
          preparing->generation,
          preparing->identity,
          PresentationTargetReadiness::READY,
          outputAfter.readiness,
          realizationReadiness};
      const auto activationTicket =
          m_presentationTargetAuthority.PrepareActivation(evidence, expectedActive);
      const auto activationResult = activationTicket
                                        ? m_presentationTargetAuthority.CommitActivation(
                                              *activationTicket)
                                        : PresentationTargetCoordinatorResult::ACTIVATION_NOT_READY;
      const auto afterActivation = m_presentationTargetAuthority.Snapshot();

      if (activationResult == PresentationTargetCoordinatorResult::ACCEPTED)
      {
        if (beforeActivation.active && afterActivation.retiring &&
            afterActivation.retiring->generation == beforeActivation.active->generation &&
            afterActivation.retiring->identity == beforeActivation.active->identity)
        {
          retiredPredecessor = beforeActivation.active;
        }
      }
    }
  }

  if (cancelledBinding)
    RequestPresentationTargetRetirement(*cancelledBinding);
  if (retiredPredecessor)
    RequestPresentationTargetRetirement(*retiredPredecessor);
  ApplyPresentationTargetRetirementProgress();
}

void CRenderManager::SetOutputImageDescriptionPreparationPlatform(
    std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform> platform)
{
  {
    std::unique_lock lock(m_outputImageDescriptionPreparationPlatformMutex);
    m_outputImageDescriptionPreparationPlatform = std::move(platform);
  }

  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> command;
  {
    std::unique_lock lock(m_presentlock);
    m_lastOutputImageDescriptionPreparationCommand.reset();
    command = BuildOutputImageDescriptionPreparationCommandLocked("PLATFORM_REGISTRATION");
  }
  if (command)
    DispatchOutputImageDescriptionPreparation(*command, "PLATFORM_REGISTRATION");
}

KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot
CRenderManager::GetOutputImageDescriptionPreparationLivenessSnapshot(
    std::chrono::steady_clock::time_point now,
    const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds& thresholds) const
{
  std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform> platform;
  {
    std::unique_lock lock(m_outputImageDescriptionPreparationPlatformMutex);
    platform = m_outputImageDescriptionPreparationPlatform.lock();
  }
  return platform ? platform->GetLivenessSnapshot(now, thresholds)
                  : KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot{};
}

void CRenderManager::DispatchOutputImageDescriptionPreparation(
    const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
    const char* origin)
{
  std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform> platform;
  {
    std::unique_lock lock(m_outputImageDescriptionPreparationPlatformMutex);
    platform = m_outputImageDescriptionPreparationPlatform.lock();
  }
  if (!platform)
    return;

  const auto status = platform->Submit(command);
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
      "IMAGE-DESCRIPTION-LIFECYCLE phase=SUBMIT origin={} result={} request={} auth={}:{}:{} "
      "handle={} renderer={} display={} settings={} mailbox={} transition={} collector={} "
      "target={}/{}/{}/{} metadata={}/{}/{}/{} resource={} guiResource={}",
      origin ? origin : "UNKNOWN", static_cast<int>(status), command.requestGeneration,
      command.authorization.identity.epoch, command.authorization.identity.sequence,
      command.authorization.identity.timelineGeneration, command.authorization.handle.ToString(),
      command.authorization.rendererGeneration, command.authorization.displayGeneration,
      command.authorization.settingsGeneration, command.outputCommandMailboxGeneration,
      command.transitionGeneration, command.collectorQualificationGeneration,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetGeneration.value
          : 0,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetIdentity.surface.generation
          : 0,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetIdentity.drawable.value
          : 0,
      command.authorization.targetUse
          ? static_cast<int>(command.authorization.targetUse->targetIdentity.output.targetEncoding)
          : -1,
      static_cast<int>(command.parameters.encoding), static_cast<int>(command.parameters.primaries),
      static_cast<int>(command.parameters.transfer), static_cast<int>(command.parameters.range),
      command.requestGeneration, command.guiPreparedResourceGeneration);
  if (status != KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED &&
      status != KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus::DUPLICATE &&
      status != KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER)
  {
    CLog::LogF(LOGWARNING,
               "OUTPUT-IMAGE-DESCRIPTION preparation submission rejected status={} request={} "
               "transition={} collector={}",
               static_cast<int>(status), command.requestGeneration,
               command.transitionGeneration, command.collectorQualificationGeneration);
  }
}

KODI::VIDEO::OutputImageDescriptionPreparationCommitResult
CRenderManager::CommitOutputImageDescriptionPreparation(
    const KODI::VIDEO::OutputImageDescriptionPreparationEvent& event,
    const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication)
{
  using namespace KODI::VIDEO;
  OutputImageDescriptionPreparationCommitResult commit;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
      "IMAGE-DESCRIPTION-LIFECYCLE phase=CALLBACK kind={} request={} auth={}:{}:{} handle={} "
      "renderer={} display={} settings={} mailbox={} transition={} collector={} target={}/{}/{} "
      "preparedResource={} publication={} availability={}",
      static_cast<int>(event.kind), event.command.requestGeneration,
      event.command.authorization.identity.epoch, event.command.authorization.identity.sequence,
      event.command.authorization.identity.timelineGeneration,
      event.command.authorization.handle.ToString(),
      event.command.authorization.rendererGeneration,
      event.command.authorization.displayGeneration,
      event.command.authorization.settingsGeneration,
      event.command.outputCommandMailboxGeneration, event.command.transitionGeneration,
      event.command.collectorQualificationGeneration,
      event.command.authorization.targetUse
          ? event.command.authorization.targetUse->targetGeneration.value
          : 0,
      event.command.authorization.targetUse
          ? event.command.authorization.targetUse->targetIdentity.surface.generation
          : 0,
      event.command.authorization.targetUse
          ? event.command.authorization.targetUse->targetIdentity.drawable.value
          : 0,
      event.preparedResourceGeneration, publication.publicationGeneration,
      static_cast<int>(publication.availability));
  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<CurrentOutputAuthorizationCommand> successor;
  bool outputAdapterTupleAdvanced{false};
  {
    std::unique_lock lock(m_presentlock);
    if (!event.IsValid())
      return commit;
    if (event.command.collectorQualificationGeneration !=
        m_outputPreparationAuthority.QualificationGeneration())
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION;
      return commit;
    }
    if (!m_lastOutputImageDescriptionPreparationCommand ||
        !HasSameOutputImageDescriptionPreparationCommand(
            *m_lastOutputImageDescriptionPreparationCommand, event.command))
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
      return commit;
    }

    const PresentationFrame currentFrame = GetCurrentPresentation();
    const auto current = BuildCurrentOutputAuthorizationCommandLocked(
        currentFrame, m_dvdClock.GetTimingSnapshot().timelineGeneration);
    std::optional<CurrentOutputAuthorizationCommand> exactOutputCommand;
    {
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      exactOutputCommand = m_outputAuthority.CurrentCommand();
      if (const auto pendingCommand = m_outputAuthorizationMailbox.LatestCommand())
        exactOutputCommand = pendingCommand;
    }
    const auto surface = m_outputPreparationAuthority.StoredSurfacePreparation();
    if (!current || !exactOutputCommand || !exactOutputCommand->IsTransportValid() || !surface ||
        surface->availability != OutputPreparationAvailability::AVAILABLE || !surface->range ||
        !HasSameQualifiedOutputPolicyContract(exactOutputCommand->policy, current->policy))
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
      return commit;
    }
    const auto qualification =
        GetOutputImageDescriptionPreparationQualification(exactOutputCommand->policy);
    if (!qualification || event.command.qualificationMode != *qualification)
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
      return commit;
    }
    if (event.command.transitionGeneration != exactOutputCommand->qualificationGeneration)
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::STALE_TRANSITION;
      return commit;
    }
    const auto parameters = BuildOutputImageDescriptionPreparationContract(
        exactOutputCommand->policy.desiredOutput, *surface->range);
    if (!parameters)
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::INVALID;
      return commit;
    }

    {
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      if (m_outputAuthority.HasActiveRuntimeMetadataFor(*exactOutputCommand, *parameters))
      {
        commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
        return commit;
      }
    }

    uint64_t executionContextGeneration{0};
    if (*qualification ==
        OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET)
    {
      const auto executionContext =
          m_outputPreparationAuthority.StoredRenderTargetExecutionContextGeneration();
      if (!executionContext ||
          !m_outputPreparationAuthority.HasExactRenderTargetQualification(current->authorization,
                                                                          *executionContext))
      {
        commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
        return commit;
      }
      executionContextGeneration = *executionContext;
    }

    OutputImageDescriptionPreparationCommand expected{
        exactOutputCommand->authorization,
        exactOutputCommand->policy.desiredOutput,
        *parameters,
        exactOutputCommand->mailboxGeneration,
        exactOutputCommand->qualificationGeneration,
        m_outputPreparationAuthority.QualificationGeneration(),
        *qualification,
        executionContextGeneration,
        event.command.requestGeneration,
        m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0};
    if (!HasSameOutputImageDescriptionPreparationCommand(expected, event.command))
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::REVOKED;
      return commit;
    }

    if ((event.kind == OutputImageDescriptionPreparationEventKind::READY &&
         (publication.availability != OutputPreparationAvailability::AVAILABLE ||
          publication.preparedResourceGeneration != event.preparedResourceGeneration)) ||
        (event.kind == OutputImageDescriptionPreparationEventKind::FAILED &&
         (publication.availability != OutputPreparationAvailability::UNSUPPORTED ||
          publication.preparedResourceGeneration != 0)))
    {
      commit.status = OutputImageDescriptionPreparationCommitStatus::STALE_RESOURCE;
      return commit;
    }

    const auto previousOutputAdapterPreparation = m_outputAdapterPreparation;

    commit.publicationResult = m_outputPreparationAuthority.PublishImageDescription(publication);
    switch (commit.publicationResult.status)
    {
      case OutputPreparationPublicationStatus::PUBLISHED:
        commit.status = OutputImageDescriptionPreparationCommitStatus::PUBLISHED;
        revocation = TryPromoteOutputAdapterPreparationLocked("IMAGE_DESCRIPTION_CALLBACK_PUBLISHED");
        break;
      case OutputPreparationPublicationStatus::UNCHANGED:
        commit.status = OutputImageDescriptionPreparationCommitStatus::UNCHANGED;
        revocation = TryPromoteOutputAdapterPreparationLocked("IMAGE_DESCRIPTION_CALLBACK_UNCHANGED");
        break;
      case OutputPreparationPublicationStatus::GENERATION_EXHAUSTED:
        commit.status = OutputImageDescriptionPreparationCommitStatus::GENERATION_EXHAUSTED;
        break;
      case OutputPreparationPublicationStatus::STALE:
        commit.status = OutputImageDescriptionPreparationCommitStatus::STALE_RESOURCE;
        break;
      case OutputPreparationPublicationStatus::INVALID:
      case OutputPreparationPublicationStatus::LIFECYCLE_CLOSED:
        commit.status = OutputImageDescriptionPreparationCommitStatus::PUBLICATION_REJECTED;
        break;
    }

    // Async image-description completion can be the final fact that makes the
    // exact current output-adapter tuple complete. The original output
    // authorization predates that completion, so remember whether promotion
    // materially advanced the tuple and publish an equivalent-current
    // successor after any required revocation fanout.
    outputAdapterTupleAdvanced =
        m_outputAdapterPreparation &&
        (!previousOutputAdapterPreparation ||
         !HasSameOutputAdapterPreparation(*previousOutputAdapterPreparation,
                                           *m_outputAdapterPreparation));
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
        "IMAGE-DESCRIPTION-LIFECYCLE phase=COMMIT result={} publicationResult={} request={} "
        "origin=RENDER_MANAGER_CALLBACK tupleAdvanced={} revocation={} outputIdentity={}:{}:{} "
        "target={}/{}/{}", static_cast<int>(commit.status),
        static_cast<int>(commit.publicationResult.status), event.command.requestGeneration,
        outputAdapterTupleAdvanced, revocation.has_value(),
        event.command.authorization.identity.epoch, event.command.authorization.identity.sequence,
        event.command.authorization.identity.timelineGeneration,
        event.command.authorization.targetUse
            ? event.command.authorization.targetUse->targetGeneration.value
            : 0,
        event.command.authorization.targetUse
            ? event.command.authorization.targetUse->targetIdentity.surface.generation
            : 0,
        event.command.authorization.targetUse
            ? event.command.authorization.targetUse->targetIdentity.drawable.value
            : 0);
  }

  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);

  if (outputAdapterTupleAdvanced)
  {
    std::unique_lock lock(m_presentlock);
    const PresentationFrame currentFrame = GetCurrentPresentation();

    // The READY callback belongs to one exact presentation authority. Never
    // let a late completion for an older frame refresh a newer current frame.
    const bool exactCurrentFrame =
        currentFrame.handle == event.command.authorization.handle &&
        currentFrame.identity.epoch == event.command.authorization.identity.epoch &&
        currentFrame.identity.sequence == event.command.authorization.identity.sequence &&
        currentFrame.identity.timelineGeneration ==
            event.command.authorization.identity.timelineGeneration &&
        currentFrame.colorPolicy.rendererGeneration ==
            event.command.authorization.rendererGeneration &&
        currentFrame.colorPolicy.displayGeneration ==
            event.command.authorization.displayGeneration &&
        currentFrame.colorPolicy.settingsGeneration ==
            event.command.authorization.settingsGeneration;

    if (exactCurrentFrame)
    {
      if (const auto command = BuildCurrentOutputAuthorizationCommandLocked(
              currentFrame, m_dvdClock.GetTimingSnapshot().timelineGeneration))
        successor = PublishOutputAuthorizationCommandAndCopyLocked(*command);
    }
  }

  if (successor)
  {
    using Status = CurrentOutputAuthorizationCommandDeliveryStatus;

    CLog::Log(LOGINFO,
              "OUTPUT-ASYNC-METADATA-SUCCESSOR state=REISSUED mailbox={} "
              "qualification={} identity={}:{}:{} handle={}",
              successor->mailboxGeneration, successor->qualificationGeneration,
              successor->authorization.identity.epoch,
              successor->authorization.identity.sequence,
              successor->authorization.identity.timelineGeneration,
              successor->authorization.handle.ToString());

    const auto statusName = [](Status status)
    {
      switch (status)
      {
        case Status::ACCEPTED:
          return "ACCEPTED";
        case Status::DUPLICATE:
          return "DUPLICATE";
        case Status::PENDING:
          return "PENDING";
        case Status::STALE:
          return "STALE";
        case Status::REJECTED:
          return "REJECTED";
        case Status::UNAVAILABLE:
          return "UNAVAILABLE";
        case Status::INVALID:
          return "INVALID";
      }
      return "UNKNOWN";
    };

    Status handoffStatus{Status::INVALID};

    if (successor->IsTransportValid())
    {
      auto* winSystem = CServiceBroker::GetWinSystem();
      handoffStatus =
          winSystem ? winSystem->SubmitCurrentOutputAuthorizationCommandWithStatus(*successor)
                    : Status::UNAVAILABLE;
    }

    CLog::Log(handoffStatus == Status::ACCEPTED ||
                      handoffStatus == Status::DUPLICATE ||
                      handoffStatus == Status::PENDING
                  ? LOGINFO
                  : LOGWARNING,
              "OUTPUT-ASYNC-METADATA-SUCCESSOR state=HANDOFF_RESULT status={} "
              "mailbox={} qualification={}",
              statusName(handoffStatus), successor->mailboxGeneration,
              successor->qualificationGeneration);

    // Do not create a authority-only record if the platform rejected the exact
    // successor. Once accepted or pending, consume it immediately so a paused
    // current frame does not require another video frame to become drawable.
    if (handoffStatus == Status::ACCEPTED ||
        handoffStatus == Status::DUPLICATE ||
        handoffStatus == Status::PENDING)
      DrainOutputAuthorizationMailbox();
  }

  return commit;
}

// CORRECTED-PHASE-5-SLICE-5F-CENTRAL-FANOUT
KODI::VIDEO::VideoAuthorityDeferredRegistrationResult
CRenderManager::RegisterDeferredAuthorityTarget(
    KODI::VIDEO::VideoAuthorityRevocationTarget target,
    std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget> owner)
{
  return m_authorityDeferredTargets.Register(
      target, std::move(owner));
}

KODI::VIDEO::VideoAuthorityDeferredUnregistrationResult
CRenderManager::UnregisterDeferredAuthorityTarget(
    const KODI::VIDEO::VideoAuthorityDeferredRegistrationToken&
        registration)
{
  return m_authorityDeferredTargets.Unregister(registration);
}

KODI::VIDEO::VideoAuthorityDeferredBindingSnapshot
CRenderManager::DeferredAuthorityTargetBinding(
    KODI::VIDEO::VideoAuthorityRevocationTarget target) const
{
  return m_authorityDeferredTargets.Snapshot(target);
}

void CRenderManager::NotifyPlatformCapabilityLoss()
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  {
    std::unique_lock lock(m_presentlock);
    revocation = BeginAuthorityRevocationLocked(
        {KODI::VIDEO::VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS,
         KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
             KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION});
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
}

void CRenderManager::NotifyOutputAdapterChange()
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  {
    std::unique_lock lock(m_presentlock);
    revocation = BeginAuthorityRevocationLocked(
        {KODI::VIDEO::VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE,
         KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
             KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION |
             KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_TRANSITION});
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
}

void CRenderManager::NotifySurfaceReplacement(uint64_t invalidationIdentity)
{
  {
    std::unique_lock lock(m_presentlock);
    if (m_idleSdrCommandDispatchInFlight)
    {
      // A reentrant callback records its exact protocol identity. The dispatch owner reconciles
      // it after the external call returns and the queued copy is later acknowledged by identity.
      m_idleSdrSurfaceReplacementObservedDuringDispatch = true;
      if (invalidationIdentity != 0)
        m_idleSdrSurfaceReplacementIdentitiesDuringDispatch.push_back(invalidationIdentity);
      return;
    }
    if (invalidationIdentity != 0 &&
        m_preprocessedSurfaceReplacementIdentities.erase(invalidationIdentity) != 0)
    {
      CLog::Log(LOGDEBUG,
                "OUTPUT-IDLE-SDR-SUCCESSOR state=EXACT_QUEUED_REPLACEMENT_ALREADY_RECONCILED "
                "invalidation={}",
                invalidationIdentity);
      return;
    }
  }
  ProcessSurfaceReplacement();
}

void CRenderManager::ProcessSurfaceReplacement()
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  {
    std::unique_lock lock(m_presentlock);
    revocation = BeginAuthorityRevocationLocked(
        {KODI::VIDEO::VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT,
         KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
             KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION});
  }
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);

  // A platform-surface replacement invalidates the physical preparation
  // collector and the output-authority mailbox, but it does not retire the
  // current presentation.  In particular, the first HDR frame can have
  // published its logical output authorization before EGL recreates the
  // surface that supplies the remaining preparation facts.  Rebuild an exact
  // successor only after the revocation fanout has completed: publishing it
  // earlier would let the invalidation drain erase the successor again.
  //
  // This is not a retry and does not preserve the revoked command.  The new
  // command is rebuilt from the still-current frame under the new output
  // authority/collector qualification lifetime.  Late surface/target producers
  // can then dispatch physical preparation without a seek or another frame
  // transition.  If the frame changed during fanout, exact construction fails
  // closed and the normal current-frame publisher owns the successor.
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> successor;
  std::optional<PresentationFrame> successorFrame;
  if (revocation)
  {
    std::unique_lock lock(m_presentlock);
    const PresentationFrame current = GetCurrentPresentation();
    if (const auto command = BuildCurrentOutputAuthorizationCommandLocked(
            current, m_dvdClock.GetTimingSnapshot().timelineGeneration))
    {
      successor = PublishOutputAuthorizationCommandAndCopyLocked(*command);
      if (successor)
        successorFrame = current;
    }
  }

  if (successor)
  {
    CLog::Log(LOGINFO,
              "OUTPUT-SURFACE-SUCCESSOR state=REISSUED mailbox={} "
              "qualification={} identity={}:{}:{} handle={} renderer={} display={} settings={}",
              successor->mailboxGeneration, successor->qualificationGeneration,
              successor->authorization.identity.epoch, successor->authorization.identity.sequence,
              successor->authorization.identity.timelineGeneration,
              successor->authorization.handle.ToString(), successor->authorization.rendererGeneration,
              successor->authorization.displayGeneration, successor->authorization.settingsGeneration);

    const auto statusName = [](KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus status)
    {
      using Status = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
      switch (status)
      {
        case Status::ACCEPTED:
          return "ACCEPTED";
        case Status::DUPLICATE:
          return "DUPLICATE";
        case Status::PENDING:
          return "PENDING";
        case Status::STALE:
          return "STALE";
        case Status::REJECTED:
          return "REJECTED";
        case Status::UNAVAILABLE:
          return "UNAVAILABLE";
        case Status::INVALID:
          return "INVALID";
      }
      return "UNKNOWN";
    };
    using Status = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
    Status handoffStatus{Status::INVALID};
    if (!successor->IsTransportValid())
    {
      CLog::Log(LOGERROR,
                "OUTPUT-SURFACE-SUCCESSOR state=HANDOFF_RESULT status={} reason=INVALID_COMMAND "
                "mailbox={} qualification={}",
                statusName(handoffStatus), successor->mailboxGeneration,
                successor->qualificationGeneration);
    }
    else
    {
      auto* winSystem = CServiceBroker::GetWinSystem();
      if (winSystem)
        handoffStatus = winSystem->SubmitCurrentOutputAuthorizationCommandWithStatus(*successor);
      else
        handoffStatus = Status::UNAVAILABLE;

      CLog::Log(handoffStatus == Status::ACCEPTED || handoffStatus == Status::DUPLICATE ||
                        handoffStatus == Status::PENDING
                    ? LOGINFO
                    : LOGWARNING,
                "OUTPUT-SURFACE-SUCCESSOR state=HANDOFF_RESULT status={} reason={} mailbox={} "
                "qualification={}",
                statusName(handoffStatus), winSystem ? "PLATFORM_RESULT" : "NO_WIN_SYSTEM",
                successor->mailboxGeneration,
                successor->qualificationGeneration);
    }

    // The invalidation fanout has already drained its own mailbox event.
    // Consume the newly reissued successor now rather than relying on a
    // later FrameMove wakeup, but only after the platform accepted this exact
    // transport command. A rejected or unavailable handoff must not create a
    // authority-only successor. Physical preparation and activation remain
    // gated on the exact successor's subsequently collected facts.
    if (handoffStatus == Status::ACCEPTED || handoffStatus == Status::DUPLICATE ||
        handoffStatus == Status::PENDING)
    {
      DrainOutputAuthorizationMailbox();

      // Surface replacement reset the collector, including its producer
      // publication-generation joins. Re-sample the existing surface, target
      // and GUI producers once for this newly accepted exact successor. This
      // is preparation only: the collector and image-description coordinator
      // still validate current source, output mailbox, qualification and target
      // generations before any physical contract can be promoted. Without this
      // bounded re-collection, recovery depended on a later renderer pass to
      // happen to publish the same producer snapshots again.
      if (successorFrame)
        CollectOutputPreparationProducerSnapshotsAfterRender(*successorFrame);
    }
  }
  else if (revocation)
  {
    // The idle-SDR request is transferred out of the player mailbox, so it is
    // not available from GetCurrentPresentation() after CloseFile(). If that
    // request caused this EGL surface replacement, its original mailbox and
    // qualification cannot adopt the replacement lifetime. Retire that exact
    // transfer and publish a fresh system-neutral successor. The platform
    // still validates the replacement surface and owns physical activation;
    // this only restores the missing successor handoff.
    std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> transferredIdle;
    {
      std::unique_lock lock(m_presentlock);
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      if (m_transferredCanonicalIdleSdrSuccessor &&
          m_transferredCanonicalIdleSdrSuccessor->authorization.owner ==
              KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL)
      {
        transferredIdle = m_transferredCanonicalIdleSdrSuccessor;
        m_transferredCanonicalIdleSdrSuccessor.reset();
      }
    }

    if (transferredIdle)
    {
      if (auto* winSystem = CServiceBroker::GetWinSystem())
      {
        const auto cancelled =
            winSystem->CancelSystemNeutralOutputAuthorizationCommand(*transferredIdle);
        CLog::Log(LOGDEBUG,
                  "OUTPUT-IDLE-SDR-SUCCESSOR state=SUPERSEDED_BY_SURFACE_REPLACEMENT "
                  "mailbox={} qualification={} ledgerResult={}",
                  transferredIdle->mailboxGeneration, transferredIdle->qualificationGeneration,
                  static_cast<int>(cancelled));
      }

      const bool reissued = PublishCanonicalIdleSdrSuccessor(true);
      CLog::Log(reissued ? LOGINFO : LOGDEBUG,
                "OUTPUT-IDLE-SDR-SUCCESSOR state={} reason=SURFACE_REPLACEMENT_SUCCESSOR",
                reissued ? "REQUALIFIED" : "NOT_REISSUED");
    }
  }
}

bool CRenderManager::Configure(const VideoPicture& picture,
                               float fps,
                               unsigned int orientation,
                               int buffers)
{

  bool sameSourceLayout = false;
  bool frameRateChanged = false;
  // Check renderer configuration and presentation admission as one qualified
  // snapshot. The global order for these authorities is m_statelock followed
  // by m_presentlock.
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);

    if (m_terminalShutdownPending ||
        m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::SHUTDOWN)
    {
      return false;
    }

    if (!m_bRenderGUI)
      return true;

    if (m_renderState == STATE_CONFIGURED && m_acceptingPresentations &&
        m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
        m_pRenderer != nullptr && m_picture.HasSameSourceResourceLayout(picture) &&
        m_orientation == orientation && m_NumberBuffers == buffers &&
        !m_pRenderer->ConfigChanged(picture))
    {
      // Storage compatibility permits backend resource reuse, but display geometry and stereo
      // semantics can still change for the same decoded layout. Recompute/publish those facts at
      // the authoritative configuration boundary without rebuilding the renderer resources.
      m_pRenderer->RefreshPresentationGeometry(picture, orientation);
      m_configuredCadenceSourceLifetime =
          VideoSourceLifetimeIdentity::FromPicture(picture.identity);
      sameSourceLayout = true;
      if (m_fps != fps)
      {
        CLog::Log(LOGDEBUG, "CRenderManager::Configure - framerate changed from {:4.2f} to {:4.2f}",
                  m_fps, fps);
        m_fps = fps;
        m_pRenderer->SetFps(fps);
        m_bTriggerUpdateResolution = true;
        // Clear stale vsync/late-frame state from the old framerate; the owner media-maintenance
        // notification recalibrates clock policy.
        m_clockSync.Reset();
        m_dvdClock.SetVsyncAdjust(0);
        m_lateframes = -1;
        frameRateChanged = true;
      }
    }
  }
  if (sameSourceLayout)
  {
    if (frameRateChanged)
      NotifyOwnerMediaMaintenance();
    return true;
  }

  CLog::Log(LOGDEBUG,
            "CRenderManager::Configure - change configuration. {}x{}. display: {}x{}. framerate: "
            "{:4.2f}.",
            picture.iWidth, picture.iHeight, picture.iDisplayWidth, picture.iDisplayHeight, fps);

  // make sure any queued frame was fully presented
  {
    std::unique_lock lock(m_presentlock);
    XbmcThreads::EndTime<> endtime(5000ms);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-STARTUP-CONFIG wait-for-idle primarySequence={} timeline={} presentStep={} "
        "schedulerLifecycle={} acceptingPresentations={}",
        picture.sourceContributorIdentity.packetSequence,
        picture.sourceContributorIdentity.timelineGeneration, static_cast<int>(m_presentstep),
        static_cast<int>(m_schedulerLifecycle), m_acceptingPresentations);
    m_forceNext = true;
    while (m_presentstep != PRESENT_IDLE)
    {
      if (endtime.IsTimePast())
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "PLAYBACK-STARTUP-CONFIG rejected predicate=PRESENT_STEP_NOT_IDLE "
            "primarySequence={} timeline={} presentStep={} schedulerLifecycle={} "
            "acceptingPresentations={} waitMs=5000",
            picture.sourceContributorIdentity.packetSequence,
            picture.sourceContributorIdentity.timelineGeneration, static_cast<int>(m_presentstep),
            static_cast<int>(m_schedulerLifecycle), m_acceptingPresentations);
        CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for state");
        m_forceNext = false;
        return false;
      }
      m_presentevent.wait(lock, endtime.GetTimeLeft());
    }
    m_forceNext = false;
  }

  {
    std::unique_lock lock(m_statelock);
    std::unique_lock lock2(m_presentlock);
    if (m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::SHUTDOWN ||
        !m_acceptingPresentations)
    {
      return false;
    }

    m_picture.SetParams(picture);
    m_fps = fps;
    m_configuredCadenceSourceLifetime = VideoSourceLifetimeIdentity::FromPicture(picture.identity);
    m_orientation = orientation;
    m_NumberBuffers = buffers;
    m_renderState = STATE_CONFIGURING;
    m_stateEvent.Reset();
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_pConfigPicture = std::make_unique<VideoPicture>();
    m_pConfigPicture->CopyRef(picture);

    // The render-thread Configure() path owns the single
    // RENDERER_RECONFIGURE revocation transaction.
    const EPRESENTSTEP presentStepBefore = m_presentstep;
    SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-STARTUP-CONFIG request lifecycleGeneration={} presentStepBefore={} "
        "presentStepAfter={} stateEventReset=true renderThreadWakeRequested=true "
        "primarySequence={} timeline={}",
        m_schedulerLifecycleGeneration, static_cast<int>(presentStepBefore),
        static_cast<int>(m_presentstep), picture.sourceContributorIdentity.packetSequence,
        picture.sourceContributorIdentity.timelineGeneration);
  }

  // Configuration is now published for the owner. Notify outside both scheduler locks.
  if (const auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::VIDEO_ADMISSION,
                              picture.sourceContributorIdentity.packetSequence);

  if (!m_stateEvent.Wait(1000ms))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG rejected predicate=RENDER_THREAD_CONFIGURE_ACK_TIMEOUT "
        "primarySequence={} timeline={} waitMs=1000",
        picture.sourceContributorIdentity.packetSequence,
        picture.sourceContributorIdentity.timelineGeneration);
    CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for configure");
    std::unique_lock lock(m_statelock);
    SetConfigurationResult(false);
    return false;
  }

  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED)
  {
    CLog::Log(LOGWARNING, "CRenderManager::Configure - failed to configure");
    return false;
  }

  return true;
}

bool CRenderManager::Configure()
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  // lock all interfaces
  std::unique_lock lock(m_statelock);
  std::unique_lock lock2(m_presentlock);
  std::unique_lock lock3(m_datalock);

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-STARTUP-CONFIG render-thread-observe lifecycleGeneration={} presentStep={} "
      "renderState={} guiState={} acceptingPresentations={} configPicturePresent={} "
      "terminalShutdown={}",
      m_schedulerLifecycleGeneration, static_cast<int>(m_presentstep),
      static_cast<int>(m_renderState), m_bRenderGUI, m_acceptingPresentations,
      m_pConfigPicture != nullptr, m_terminalShutdownPending);

  if (m_terminalShutdownPending)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=TERMINAL_SHUTDOWN "
        "lifecycleGeneration={} presentStep={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_presentstep));
    SetConfigurationResult(false);
    return false;
  }

  if (m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::SHUTDOWN ||
      !m_acceptingPresentations)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=ADMISSION_OR_LIFECYCLE_CLOSED "
        "lifecycleGeneration={} lifecycle={} presentStep={} acceptingPresentations={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_schedulerLifecycle),
        static_cast<int>(m_presentstep), m_acceptingPresentations);
    SetConfigurationResult(false);
    return false;
  }

  if (m_pRenderer)
  {
    CBaseRenderer* const renderer = m_pRenderer;
    const uint64_t displacedRendererExecutionGeneration = m_rendererExecutionGeneration;
    // The old renderer is entering replacement/retirement. Its published
    // capability snapshot is no longer a usable observation, even though the
    // raw pointer remains retained until physical ownership is reconciled.
    m_publishedRendererCapabilities.reset();
    const RenderFlushRequest request{RenderFlushReason::RECONFIGURE};

    // Revoke presentation authority before crossing the renderer boundary.
    // This establishes the exact RETIRING set while m_presentlock is
    // authoritative.
    const auto revocation = PrepareRendererFlushLocked(request);

    lock3.unlock();
    lock2.unlock();
    lock.unlock();

    // Renderer lifetime remains stable through lifecycleLock. No manager
    // state, presentation, or data lock is held across these backend calls.
    if (revocation)
      ExecuteAuthorityRevocationFanoutUnlocked(*revocation, renderer);

    // Renderer replacement follows the same two-stage retirement contract as
    // normal FrameMove maintenance. Logical retirement must be acknowledged
    // before the backend flush; physical completion remains exact and
    // generation-qualified.
    DrainRendererRetirementNotifications(renderer);

    const RendererFlushResult flushResult =
        renderer->FlushWithDisposition(request);

    // Frame/backend-handle ownership must drain while the old graph remains
    // alive: TryReleaseBuffer() is a graph operation for standalone libplacebo.
    const bool reconciled =
        ReconcileRendererForReplacement(flushResult);

    if (!reconciled)
    {
      lock.lock();
      lock2.lock();
      lock3.lock();
      CLog::Log(LOGERROR,
                "CRenderManager::Configure - renderer replacement deferred: physical release "
                "is incomplete");
      SetConfigurationResult(false);
      return false;
    }

    // The displaced renderer's own B3 binding is the only source of the
    // realization being retired. The common coordinator is only checked for
    // a currently valid active/retiring correlation.
    const auto displacedBindings = renderer->GetPresentationTargetRealizationBindings();
    for (const auto& binding : displacedBindings)
    {
      const auto* displacedBinding = &binding;
      bool bindingCorrelated{false};
      {
        std::unique_lock presentationLock(m_presentlock);
        const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
        const auto matches = [&displacedBinding](const auto& target)
        {
          return target && target->generation == displacedBinding->targetGeneration &&
                 target->identity == displacedBinding->targetIdentity;
        };
        bindingCorrelated = displacedBinding->IsStructurallyValid() &&
                            (matches(targetSnapshot.active) || matches(targetSnapshot.retiring) ||
                             (CServiceBroker::GetWinSystem() &&
                              CServiceBroker::GetWinSystem()->PreservesPresentationTargetOnVideoDetach() &&
                              matches(targetSnapshot.preparing)));
      }
      if (!bindingCorrelated)
      {
        lock.lock();
        lock2.lock();
        lock3.lock();
        CLog::Log(LOGERROR,
                  "CRenderManager::Configure - renderer replacement deferred: displaced "
                  "presentation target binding is not correlated to the common target");
        SetConfigurationResult(false);
        return false;
      }

      const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity provenance{
          displacedBinding->targetGeneration, displacedBinding->targetIdentity,
          displacedRendererExecutionGeneration};
      m_outputTransitionService.RecordPresentationTargetRealization(provenance);

      const auto handoff = renderer->RetirePresentationTargetRealizationForReplacement(
          displacedBinding->targetGeneration, displacedBinding->targetIdentity);
      if (!KODI::VIDEO::QualifyDisplacedPresentationTargetRealizationTerminality(
              handoff, displacedBinding->targetGeneration, displacedBinding->targetIdentity,
              displacedRendererExecutionGeneration))
      {
        lock.lock();
        lock2.lock();
        lock3.lock();
        CLog::Log(LOGERROR,
                  "CRenderManager::Configure - renderer replacement deferred: displaced "
                  "presentation realization is not terminal");
        SetConfigurationResult(false);
        return false;
      }

      m_outputTransitionService.RecordPresentationTargetRealizationTerminality(
          *handoff.terminality);
    }

    lock.lock();
    lock2.lock();
    lock3.lock();

    // Physical ownership is fully reconciled. Detach renderer publication
    // while manager locks are authoritative, but perform backend
    // destruction only after all manager locks have been released.
    CBaseRenderer* rendererToDelete = m_pRenderer;
    m_pRenderer = nullptr;
    m_activeRenderMethod = RENDER_METHOD_AUTO;
    m_publishedRendererCapabilities.reset();

    lock3.unlock();
    lock2.unlock();
    lock.unlock();

    // No renderer is published across this boundary.
    // Revoke copied import capability before backend destruction.
    CRenderInfo detachedRenderInfo{};
    m_playerPort->UpdateRenderInfo(detachedRenderInfo);

    delete rendererToDelete;

    lock.lock();
    lock2.lock();
    lock3.lock();
  }

  // Snapshot every input needed by backend configuration before dropping
  // manager locks. The waiting caller may time out and clear
  // m_pConfigPicture while renderer configuration is in progress.
  if (!m_pConfigPicture)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=CONFIG_PICTURE_MISSING "
        "lifecycleGeneration={} presentStep={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_presentstep));
    SetConfigurationResult(false);
    return false;
  }

  VideoPicture configPicture;
  configPicture.CopyRef(*m_pConfigPicture);
  const float configFps = m_fps;
  const auto configOrientation = m_orientation;
  const int configNumberBuffers = m_NumberBuffers;
  const auto videoSettings = m_playerPort->GetVideoSettings();

  lock3.unlock();
  lock2.unlock();
  lock.unlock();

  // Renderer construction and configuration are backend operations.
  // m_rendererLifecycleMutex remains held, but no RenderManager
  // state/presentation/data lock crosses this boundary.
  std::string configuredRendererId;
  CBaseRenderer* configuredRenderer =
      CreateRenderer(configPicture.videoBuffer, &configuredRendererId);

  bool result{false};
  CRenderInfo info{};
  int queueSize{0};
  bool historySupported{true};
  bool hasVideoPlane{false};

  if (configuredRenderer)
  {
    configuredRenderer->SetRenderMethodChangedCallback(
        [this](int method) { SetActiveRenderMethod(method); });
    configuredRenderer->SetVideoSettings(videoSettings);

    result =
        configuredRenderer->Configure(configPicture, configFps,
                                      configOrientation);

    if (result)
    {
      info = configuredRenderer->GetRenderInfo();


      historySupported = SupportsPresentationHistory(info);

      if (historySupported)
      {
        const int renderbuffers = info.max_buffer_size;
        queueSize = renderbuffers;

        if (configNumberBuffers > 0)
          queueSize = std::min(configNumberBuffers, renderbuffers);

        if (queueSize < 2)
        {
          queueSize = 2;
          CLog::Log(
              LOGWARNING,
              "CRenderManager::Configure - queue size too small ({}, {}, {})",
              queueSize, renderbuffers, configNumberBuffers);
        }

        configuredRenderer->SetBufferSize(queueSize);
        configuredRenderer->Update();
        hasVideoPlane = configuredRenderer->HasVideoPlane();
      }
    }
  }

  lock.lock();
  lock2.lock();
  lock3.lock();

  // Revalidate the configuration transaction before publishing the
  // renderer. A caller timeout, shutdown, or other lifecycle change may
  // have invalidated this request while backend work was in progress.
  if (!IsConfigurationStillCurrentLocked())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=CONFIGURATION_NO_LONGER_CURRENT "
        "lifecycleGeneration={} renderState={} lifecycle={} acceptingPresentations={} "
        "rendererPresent={} terminalShutdown={} presentStep={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_renderState),
        static_cast<int>(m_schedulerLifecycle), m_acceptingPresentations, m_pRenderer != nullptr,
        m_terminalShutdownPending, static_cast<int>(m_presentstep));
    lock3.unlock();
    lock2.unlock();
    lock.unlock();

    delete configuredRenderer;
    return false;
  }

  // m_statelock is the publication authority for m_pRenderer. Bind and
  // acknowledge the manager-owned execution generation before this pointer
  // becomes observable, closing the post-Configure publication window.
  const auto bind = PublishRendererExecutionLifetimeLocked(*configuredRenderer);
  if (!bind.IsAccepted())
  {
    CLog::Log(LOGERROR,
              "CRenderManager::Configure - renderer execution bind rejected generation={} "
              "reason={}",
              bind.generation, ToString(bind.status));
    SetConfigurationResult(false);

    lock3.unlock();
    lock2.unlock();
    lock.unlock();
    delete configuredRenderer;
    m_playerPort->VideoParamsChange();
    return false;
  }
  CLog::Log(LOGDEBUG,
            "CRenderManager::Configure - renderer execution bind accepted generation={}",
            bind.generation);

  // Source-lifetime changes are event-driven, but a newly configured renderer
  // is a new consumer and must inherit the current canonical value even when
  // that value did not change during renderer replacement. The lifecycle
  // mutex keeps this snapshot stable; make the backend call with manager locks
  // released and before publishing configuredRenderer.
  const auto sourceLifetimeAuthority = m_sourceLifetimeAuthority;
  lock3.unlock();
  lock2.unlock();
  lock.unlock();
  configuredRenderer->SetCurrentSourceLifetimeAuthority(sourceLifetimeAuthority);
  lock.lock();
  lock2.lock();
  lock3.lock();

  if (!IsConfigurationStillCurrentLocked())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip "
        "predicate=CONFIGURATION_STALE_AFTER_SOURCE_LIFETIME_PROPAGATION "
        "lifecycleGeneration={} renderState={} lifecycle={} acceptingPresentations={} "
        "rendererPresent={} terminalShutdown={} presentStep={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_renderState),
        static_cast<int>(m_schedulerLifecycle), m_acceptingPresentations, m_pRenderer != nullptr,
        m_terminalShutdownPending, static_cast<int>(m_presentstep));
    lock3.unlock();
    lock2.unlock();
    lock.unlock();
    delete configuredRenderer;
    return false;
  }

  // Capability collection is a lifecycle-owned backend observation. Do not
  // hold any RenderManager lock across these virtual calls; the renderer is
  // unpublished and its lifetime is stable under lifecycleLock.
  std::optional<KODI::VIDEO::RendererPresentationCapabilities> rendererCapabilities;
  if (result)
  {
    using namespace KODI::VIDEO;
    KODI::VIDEO::RendererColorCapabilities colorCapabilities;
    lock3.unlock();
    lock2.unlock();
    lock.unlock();

    colorCapabilities = configuredRenderer->GetColorCapabilities();
    KODI::VIDEO::RendererPresentationCapabilities capabilities;
    capabilities.rendererExecutionGeneration = bind.generation;
    // The factory reports the actual selected ID, including fallback. Publish
    // it only in the successful, history-qualified capability snapshot,
    // after execution lifetime binding.
    if (historySupported && !configuredRendererId.empty())
      capabilities.selectedRendererId = configuredRendererId;
    const int activeRenderMethod = m_activeRenderMethod.load();
    if (activeRenderMethod != RENDER_METHOD_AUTO)
      capabilities.activeRenderMethod = activeRenderMethod;
    capabilities.renderFeatures.emplace();
    for (std::size_t index = 0; index < RENDER_FEATURE_CAPABILITY_COUNT; ++index)
    {
      capabilities.renderFeatures->set(
          index, configuredRenderer->Supports(static_cast<ERENDERFEATURE>(index)));
    }
    capabilities.scalingMethods.emplace();
    for (std::size_t index = 0; index < VS_SCALINGMETHOD_MAX; ++index)
    {
      capabilities.scalingMethods->set(
          index, configuredRenderer->Supports(static_cast<ESCALINGMETHOD>(index)));
    }
    rendererCapabilities = std::move(capabilities);

    // Standalone import capability is execution-lifetime dependent. Preserve
    // the existing Configure() admission query, but perform it in the same
    // unlocked backend-observation window.
    info.sourceImport = colorCapabilities.sourceImport;

    lock.lock();
    lock2.lock();
    lock3.lock();
  }

  // The capability-query window is externally callable and can outlive the
  // original transaction predicates. Revalidate before publishing either the
  // candidate renderer or its lifetime-qualified capability snapshot.
  if (!IsConfigurationStillCurrentLocked())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip "
        "predicate=CONFIGURATION_STALE_AFTER_CAPABILITY_QUERY "
        "lifecycleGeneration={} renderState={} lifecycle={} acceptingPresentations={} "
        "rendererPresent={} terminalShutdown={} presentStep={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_renderState),
        static_cast<int>(m_schedulerLifecycle), m_acceptingPresentations, m_pRenderer != nullptr,
        m_terminalShutdownPending, static_cast<int>(m_presentstep));
    m_publishedRendererCapabilities.reset();
    lock3.unlock();
    lock2.unlock();
    lock.unlock();
    delete configuredRenderer;
    return false;
  }

  if (!result)
    m_publishedRendererCapabilities.reset();

  // Preserve the previous behavior of retaining a renderer object even
  // when its Configure() call reports failure for the current request.
  if (result)
  {
    configuredRenderer->SetSemanticGeometryChangedCallback(
        [this](std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> facts)
        { ObserveSemanticGeometryFacts(facts); });
    ObserveSemanticGeometryFacts(configuredRenderer->GetSemanticGeometryFacts());
  }
  m_pRenderer = configuredRenderer;
  m_publishedRendererCapabilities = std::move(rendererCapabilities);
  configuredRenderer = nullptr;

  if (!m_pRenderer)
  {
    SetConfigurationResult(false);
    return false;
  }

  if (result && !historySupported)
  {
    CLog::LogF(LOGERROR,
               "renderer requires unsupported presentation history "
               "requestedPast={} requestedFuture={} supportedPast={} supportedFuture={}",
               info.max_past_frames, info.max_future_frames, PRESENTATION_PAST_FRAME_CAPACITY,
               PRESENTATION_FUTURE_FRAME_CAPACITY);
    SetConfigurationResult(false);
    return false;
  }

  if (result)
  {
    m_QueueSize = queueSize;
    m_ownerRetirementHandles.reserve(static_cast<size_t>(m_QueueSize));

    m_playerPort->UpdateRenderInfo(info);
    m_playerPort->UpdateGuiRender(true);
    m_playerPort->UpdateVideoRender(hasVideoPlane);

    m_queued.clear();
    InvalidateAllBackendHandles();
    m_current = RenderFrameHandle::ReservedPresentation();
    m_past = {};

    for (auto& slot : m_slots)
      slot = {};

    // Reconciliation above must have terminalized every previous generation before pool reset.
    m_ownerRetirementHandles.clear();
    m_ownerRetirementPending.store(false, std::memory_order_release);

    for (int i = 1; i < m_QueueSize; ++i)
      m_slots[i].state = RenderSlotState::FREE;

    m_bRenderGUI = true;
    m_bTriggerUpdateResolution = true;
    const EPRESENTSTEP presentStepBefore = m_presentstep;
    m_presentstep = PRESENT_IDLE;
    m_presentpts = DVD_NOPTS_VALUE;
    m_lateframes = -1;
    m_presentevent.notifyAll();
    m_renderedDebugOverlay = false;
    m_renderDebug = false;
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_overlays.Reset();
    m_overlays.SetStereoMode(m_picture.stereoMode);

    // Successful reconfiguration is the reconciliation boundary.
    m_ownershipInvariantFailed = false;
    m_admissionClosurePendingRevocation = false;
    SetSchedulerLifecycleLocked(
        KODI::VIDEO::PresentationLifecycleState::RUNNING);

    // The renderer now owns the committed execution slot. Publish any exact
    // backend device observation outside RenderManager state locks; telemetry
    // remains observational and cannot affect configuration admission.
    CBaseRenderer* const publishedRenderer = m_pRenderer;
    lock3.unlock();
    lock2.unlock();
    lock.unlock();
    publishedRenderer->OnRendererExecutionGenerationPublished();
    lock.lock();
    lock2.lock();
    lock3.lock();

    SetConfigurationResult(true);

    // Single event per successful configuration: observable evidence that the
    // selected factory ID was published with this renderer execution lifetime.
    if (m_publishedRendererCapabilities && m_publishedRendererCapabilities->selectedRendererId)
    {
      CLog::Log(LOGINFO, "MEDIAINFO-O1A renderer-id-published id='{}' executionGeneration={}",
                *m_publishedRendererCapabilities->selectedRendererId,
                m_publishedRendererCapabilities->rendererExecutionGeneration);
    }

    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-STARTUP-CONFIG render-thread-ack lifecycleGeneration={} presentStepBefore={} "
        "presentStepAfter={} stateEventSignaled=true rendererConfigured=true",
        m_schedulerLifecycleGeneration, static_cast<int>(presentStepBefore),
        static_cast<int>(m_presentstep));

    CLog::Log(LOGDEBUG, "CRenderManager::Configure - {}", m_QueueSize);
  }
  else
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=BACKEND_CONFIGURE_FAILED "
        "lifecycleGeneration={} presentStep={} rendererPresent={}",
        m_schedulerLifecycleGeneration, static_cast<int>(m_presentstep), m_pRenderer != nullptr);
    SetConfigurationResult(false);
  }

  m_playerPort->VideoParamsChange();
  lock3.unlock();
  lock2.unlock();
  lock.unlock();
  if (result)
  {
    // Renderer reconfiguration revoked the persistent output-preparation qualification. Wake
    // the existing Wayland runtime owner after the new renderer is fully published and the
    // scheduler is RUNNING; recovery must not wait for a later video or GUI redraw.
    if (const auto messenger = CServiceBroker::GetAppMessenger())
      messenger->PostMsg(TMSG_OUTPUT_PREPARATION_READY);
  }
  return result;
}

bool CRenderManager::ProgressOwnerRendererRetirement()
{
  const bool traceRetirement = KODI::UTILS::CAUSAL::Enabled();
  const auto traceStart = traceRetirement ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  if (!m_ownerRetirementPending.load(std::memory_order_acquire))
  {
    if (traceRetirement)
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::RETIREMENT_SERVICE,
          KODI::UTILS::FlightEvent::COMPLETE, 0,
          {KODI::UTILS::CurrentFlightApplicationIteration(), traceStart});
    return false;
  }

  const auto reaperNow = std::chrono::steady_clock::now();
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  const auto traceAcquired = traceRetirement ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  uint64_t traceRetiring = 0;
  uint64_t traceQueued = 0;

  CBaseRenderer* renderer{nullptr};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
  }

  {
    std::unique_lock presentationLock(m_presentlock);
    ++m_retirementReaperHeartbeatSequence;
    m_lastRetirementReaperHeartbeat = reaperNow;
    if (traceRetirement)
    {
      traceRetiring = m_ownerRetirementHandles.size();
      traceQueued = m_queued.size();
    }
  }

  // Acknowledge logical retirement before attempting physical release. Both operations retain
  // the exact slot generation and execute without RenderManager state/presentation locks held.
  DrainRendererRetirementNotifications(renderer);
  PollRetiringRendererResourcesOnce(renderer, "owner-renderer-retirement");

  bool configurationPending = false;
  {
    std::unique_lock stateLock(m_statelock);
    configurationPending = m_renderState == STATE_CONFIGURING;
  }
  const bool retirementDrained =
      !m_ownerRetirementPending.load(std::memory_order_acquire);

  const auto traceEnd = traceRetirement ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  lifecycleLock.unlock();
  if (traceRetirement)
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::RETIREMENT_SERVICE,
        KODI::UTILS::FlightEvent::COMPLETE, retirementDrained ? 2 : 1,
        {KODI::UTILS::CurrentFlightApplicationIteration(), traceStart, traceAcquired,
         traceEnd, traceRetiring, traceQueued, configurationPending});
  if (configurationPending && retirementDrained)
    NotifyOwnerMediaMaintenance();
  return true;
}

void CRenderManager::ProgressOwnerVideoAdmission()
{
  std::unique_lock presentationLock(m_presentlock);
  m_bRenderGUI = true;
}

void CRenderManager::ProgressOwnerVideoConfiguration()
{
  {
    std::unique_lock presentationLock(m_presentlock);
    m_bRenderGUI = true;
  }

  bool configurePending = false;
  {
    std::unique_lock stateLock(m_statelock);
    configurePending = m_renderState == STATE_CONFIGURING;
  }
  if (!configurePending)
    return;

  if (m_ownerConfigurationWaitingForRetirement.load(std::memory_order_acquire))
  {
    if (m_ownerRetirementPending.load(std::memory_order_acquire))
      return;
    m_ownerConfigurationWaitingForRetirement.store(false, std::memory_order_release);
  }

  if (!Configure())
  {
    if (m_ownerRetirementPending.load(std::memory_order_acquire))
      m_ownerConfigurationWaitingForRetirement.store(true, std::memory_order_release);
    return;
  }
  m_ownerConfigurationWaitingForRetirement.store(false, std::memory_order_release);

  UpdateLatencyTweak();
  FrameWait(50ms);
  UpdateResolution();
  {
    std::unique_lock stateLock(m_statelock);
    if (m_renderState == STATE_CONFIGURED)
      CheckEnableClockSync();
  }

  static_cast<void>(PrepareSubtitleContent(true));
  UpdateOwnerGuiRenderState();
}

void CRenderManager::ProgressOwnerMediaMaintenance()
{
  bool configurePending = false;
  {
    std::unique_lock stateLock(m_statelock);
    configurePending = m_renderState == STATE_CONFIGURING;
  }
  if (configurePending)
    ProgressOwnerVideoConfiguration();

  UpdateResolution();
  {
    std::unique_lock stateLock(m_statelock);
    if (m_renderState == STATE_CONFIGURED)
    {
      CheckEnableClockSync();
      ProgressProcessingReexecution();
    }
  }

  // Legacy renderer captures are serviced on their request/release notification. Vulkan video
  // capture is associated with the exact presented frame in ServiceVideoCaptures().
  ManageCaptures();
  if (PrepareSubtitleContent(true))
  {
    std::unique_lock presentationLock(m_presentlock);
    m_bRenderGUI = true;
  }
  UpdateOwnerGuiRenderState();
}

void CRenderManager::ProgressOwnerProcessingReexecution()
{
  std::unique_lock stateLock(m_statelock);
  if (m_renderState == STATE_CONFIGURED)
    ProgressProcessingReexecution();
}

void CRenderManager::PollRetiringRendererResourcesOnce(
    CBaseRenderer* renderer,
    const char* terminalizationSource)
{
  struct RendererReleaseAttempt
  {
    PresentationFrame frame;
    RendererReleaseStatus status{RendererReleaseStatus::BACKEND_ERROR};
  };

  std::vector<PresentationFrame> backendReleaseCandidates;

  {
    std::unique_lock presentationLock(m_presentlock);

    // Snapshot only exact generation-qualified retirement obligations. The owner list is
    // populated at RETIRING transition and pruned at terminal release; no slot-table scan.
    // ReleaseRetiringFrame removes the current handle. Iterate backwards so erasure cannot
    // invalidate the remaining lower-index obligations.
    for (size_t retirementIndex = m_ownerRetirementHandles.size(); retirementIndex > 0;
         --retirementIndex)
    {
      const RenderFrameHandle handle = m_ownerRetirementHandles[retirementIndex - 1];
      if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY invalid owner retirement handle={}",
                   handle.ToString());
        continue;
      }

      RenderSlotRecord& slot = m_slots[handle.index];
      if (slot.state != RenderSlotState::RETIRING || !slot.presentation.has_value())
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY stale owner retirement handle={} state={}",
                   handle.ToString(), static_cast<int>(slot.state));
        continue;
      }

      const PresentationFrame retiringFrame = *slot.presentation;
      if (retiringFrame.handle != handle || m_backendHandles[handle.index] != handle)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR,
            "FRAMEOWNER retirement reaper stale retiring ownership {} "
            "currentGeneration={}",
            retiringFrame.ToString(),
            handle.QueueIndexValid(m_QueueSize) ? m_backendHandles[handle.index].generation : 0);
        continue;
      }

      if (HasCurrentCandidateInputRetentionLeaseLocked(retiringFrame))
        continue;

      if (slot.retirementNotificationPending)
        continue;

      if (retiringFrame.submissionDisposition ==
          RendererSubmissionDisposition::CALLER_RETAINED)
      {
        const bool terminalized =
            ReleaseRetiringFrame(retiringFrame, terminalizationSource);

        KODI_VIDEO_DIAGNOSTIC_LOG(
            terminalized ? LOGDEBUG : LOGERROR,
            "FRAMEOWNER retirement lifecycle operation=terminal-release "
            "handle={} identity={}:{}:{} "
            "backendReleaseResult=NOT_REQUIRED rmTerminalization={}",
            handle.ToString(), retiringFrame.identity.epoch, retiringFrame.identity.sequence,
            retiringFrame.identity.timelineGeneration, terminalized ? "SUCCESS" : "FAILURE");
        continue;
      }

      if (slot.physicallyCompletedGeneration == handle.generation)
        continue;

      backendReleaseCandidates.emplace_back(retiringFrame);
    }
  }

  std::vector<RendererReleaseAttempt> backendReleaseAttempts;
  backendReleaseAttempts.reserve(backendReleaseCandidates.size());

  // External renderer operations run while the caller retains renderer lifecycle authority,
  // without holding RenderManager state/presentation/data locks.
  for (const PresentationFrame& frame : backendReleaseCandidates)
  {
    bool releaseAuthorized{false};

    {
      std::unique_lock presentationLock(m_presentlock);

      const auto current =
          GetSlotPresentation(frame.handle, RenderSlotState::RETIRING);

      if (current.has_value() &&
          current->handle == frame.handle &&
          current->identity.epoch == frame.identity.epoch &&
          current->identity.sequence == frame.identity.sequence &&
          current->identity.timelineGeneration ==
              frame.identity.timelineGeneration &&
          !HasCurrentCandidateInputRetentionLeaseLocked(*current) &&
          !m_slots[frame.handle.index].retirementNotificationPending &&
          m_slots[frame.handle.index].physicallyCompletedGeneration !=
              frame.handle.generation &&
          m_backendHandles[frame.handle.index] == frame.handle)
      {
        releaseAuthorized = true;
      }
    }

    if (!releaseAuthorized)
      continue;

    const bool traceRelease = KODI::UTILS::CAUSAL::Enabled();
    const auto releaseStart = traceRelease ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
    const RendererReleaseStatus status =
        renderer ? renderer->TryReleaseBuffer(frame.handle)
                 : RendererReleaseStatus::BACKEND_ERROR;
    if (traceRelease)
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::RETIREMENT_RELEASE,
          KODI::UTILS::FlightEvent::COMPLETE, static_cast<uint16_t>(status),
          {KODI::UTILS::CurrentFlightApplicationIteration(), frame.identity.epoch,
           frame.identity.sequence, frame.identity.timelineGeneration,
           uint64_t(frame.handle.index), frame.handle.generation, releaseStart,
           KODI::UTILS::FlightRecorderMonotonicNowNs(),
           frame.workTicket ? frame.workTicket->identity.authorityGeneration : 0,
           frame.workTicket ? frame.workTicket->identity.value : 0});

    backendReleaseAttempts.push_back({frame, status});
  }

  if (backendReleaseAttempts.empty())
  {
    std::unique_lock presentationLock(m_presentlock);
    if (m_playerPort)
      m_playerPort->UpdateRenderBuffers(
          m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
          CountSlots(RenderSlotState::FREE));
    return;
  }

  {
    std::unique_lock presentationLock(m_presentlock);

    for (const RendererReleaseAttempt& attempt : backendReleaseAttempts)
    {
      const RenderFrameHandle& handle = attempt.frame.handle;

      const auto current =
          GetSlotPresentation(handle, RenderSlotState::RETIRING);

      if (!current.has_value() ||
          current->handle != handle ||
          current->identity.epoch != attempt.frame.identity.epoch ||
          current->identity.sequence != attempt.frame.identity.sequence ||
          current->identity.timelineGeneration !=
              attempt.frame.identity.timelineGeneration ||
          m_backendHandles[handle.index] != handle)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                                   "FRAMEOWNER retirement ignoring stale backend release result "
                                   "handle={}",
                                   handle.ToString());
        continue;
      }

      RenderSlotRecord& slot = m_slots[handle.index];

      static_cast<void>(RecordRetirementReleasePollLocked(
          *current, attempt.status, std::chrono::steady_clock::now()));

      const auto logRelease = [&](int level, const char* action)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            level,
            "FRAMEOWNER retirement lifecycle operation=terminal-release "
            "handle={} identity={}:{}:{} state={} retirementReason={} "
            "rendererGeneration={} releaseResult={} action={}",
            handle.ToString(), current->identity.epoch, current->identity.sequence,
            current->identity.timelineGeneration, RenderSlotStateName(slot.state),
            RetirementReasonName(slot.retirementReason), current->colorPolicy.rendererGeneration,
            RendererReleaseStatusName(attempt.status), action);
      };

      switch (attempt.status)
      {
        case RendererReleaseStatus::PENDING:
        case RendererReleaseStatus::PENDING_OPERATION:
          if (!slot.retirePendingLogged)
          {
            logRelease(LOGDEBUG, "retain");
            slot.retirePendingLogged = true;
          }
          break;

        case RendererReleaseStatus::RELEASED:
        {
          const RendererRetirementReason retirementReason =
              slot.retirementReason;

          const bool terminalized =
              ReleaseRetiringFrame(*current, terminalizationSource);

          KODI_VIDEO_DIAGNOSTIC_LOG(
              terminalized ? LOGDEBUG : LOGERROR,
              "FRAMEOWNER retirement lifecycle operation=terminal-release "
              "handle={} identity={}:{}:{} state={} retirementReason={} "
              "rendererGeneration={} backendReleaseResult=RELEASED "
              "rmTerminalization={}",
              handle.ToString(), current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration,
              terminalized ? "FREE" : RenderSlotStateName(slot.state),
              RetirementReasonName(retirementReason), current->colorPolicy.rendererGeneration,
              terminalized ? "SUCCESS" : "FAILURE");
          break;
        }

        case RendererReleaseStatus::STALE_HANDLE:
        case RendererReleaseStatus::INVALID_HANDLE:
        case RendererReleaseStatus::SYNC_ERROR:
        case RendererReleaseStatus::BACKEND_ERROR:
          logRelease(LOGERROR, "retain");
          break;
      }
    }

    if (m_playerPort)
      m_playerPort->UpdateRenderBuffers(
          m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
          CountSlots(RenderSlotState::FREE));
  }
}

bool CRenderManager::ReconcileRendererForReplacement(
    const RendererFlushResult& result)
{
  // Configure() retains renderer lifecycle authority while the old renderer
  // remains published. Keep the historical reconciliation API and snapshot
  // that still-live instance internally.
  CBaseRenderer* renderer{nullptr};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
  }

  // Flush results may contain exact generation-qualified completion evidence.
  // Consume that evidence first.
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    std::unique_lock dataLock(m_datalock);

    CompleteRetiringFramesFromFlushResult(result);

    if (!HasUnresolvedPhysicalOwnership())
      return true;
  }

  // A truthful backend may retain unresolved generations across Flush().
  // Drive one exact terminal-release pass while the old renderer lifetime is
  // still protected. Never infer completion from global idle state.
  PollRetiringRendererResourcesOnce(
      renderer, "renderer-replacement-backend-released");

  // Destruction remains forbidden unless both manager and renderer physical
  // ownership are now genuinely quiescent.
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  std::unique_lock dataLock(m_datalock);

  return !HasUnresolvedPhysicalOwnership();
}

void CRenderManager::SetConfigurationResult(bool configured)
{
  m_renderState = configured ? STATE_CONFIGURED : STATE_UNCONFIGURED;
  m_pConfigPicture.reset();
  m_stateEvent.Set();
}

bool CRenderManager::CanWaitForVideoProducer() const
{
  KODI::UTILS::RenderEligibilityProbe probe;
  const bool eligible = [&]()
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);

    return probe.Check(static_cast<bool>(m_renderState == STATE_CONFIGURED), "not-configured") &&
        probe.Check(static_cast<bool>(m_pRenderer), "no-renderer") &&
        probe.Check(static_cast<bool>(!m_bTriggerUpdateResolution), "resolution-pending") &&
        probe.Check(!m_processingReexecutionRequested.load(), "reexecution-pending") &&
        probe.Check(static_cast<bool>(m_acceptingPresentations), "admission-closed") &&
        probe.Check(static_cast<bool>(!m_ownershipInvariantFailed), "ownership-fault") &&
        probe.Check(static_cast<bool>(!m_admissionClosurePendingRevocation), "revocation-pending") &&
        probe.Check(static_cast<bool>(m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING), "scheduler-not-running") &&
        probe.Check(static_cast<bool>(m_presentstep == PRESENT_IDLE), "presentation-not-idle") &&
        probe.Check(static_cast<bool>(!m_forceNext), "forced-next") &&
        probe.Check(static_cast<bool>(m_queued.empty()), "queue-not-empty") &&
        probe.Check(static_cast<bool>(m_current == RenderFrameHandle::ReservedPresentation()), "current-frame-owned") &&
        probe.Check(static_cast<bool>(m_past == RenderFrameHandle{}), "past-frame-owned") &&
        probe.Check(static_cast<bool>(m_QueueSize > 1), "insufficient-capacity") &&
        probe.Check(static_cast<bool>(CountSlots(RenderSlotState::FREE) == m_QueueSize - 1), "slots-not-free");
  }();

  static thread_local KODI::UTILS::RenderEligibilityCounters
      schedulerEligibility{"producer-scheduler"};
  schedulerEligibility.Record(probe.Reason());
  return eligible;
}

std::optional<CRenderManager::EarlyVideoSelectionWindow>
CRenderManager::ConsumeEarlyVideoSelectionWindow(const VideoPictureIdentity& presentedSource)
{
  const auto observed = m_earlyVideoSelection;
  m_ownerVideoSelectionGeneration = 0;
  m_earlyVideoSelection.reset();
  if (!observed || observed->presentedSource != presentedSource ||
      !IsEarlyVideoSelectionWindowCurrent(*observed))
    return std::nullopt;
  return observed;
}

std::optional<CRenderManager::EarlyVideoSelectionWindow>
CRenderManager::ObserveEarlyVideoSelectionWindow(const VideoPictureIdentity& presentedSource) const
{
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  const auto observed = m_earlyVideoSelection;
  const char* blocker = nullptr;
  if (!observed || observed->presentedSource != presentedSource ||
      !IsEarlyVideoSelectionWindowCurrentLocked(*observed, &blocker))
  {
    if (KODI::UTILS::CAUSAL::Enabled())
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
          "VULKAN-FRAME-DISPATCH OWNER_SELECTION_WITNESS_REJECT iteration={} stored={} "
          "sourceMatch={} generationMatch={} cadenceMatch={} currentMatch={} headMatch={} "
          "past={} retiring={} submitting={} step={} clockSync={} blocker={}",
          KODI::UTILS::CurrentFlightApplicationIteration(), observed.has_value(),
          observed && observed->presentedSource == presentedSource,
          observed && observed->observationGeneration == m_earlyVideoSelectionGeneration,
          observed && (!(observed->lateCadenceSide || observed->lateHdr10CadenceSide) ||
                       (m_clockSync.m_cadenceHoldEligible && m_clockSync.m_cadenceSide == -1)),
          observed && observed->current == m_current,
          observed && !m_queued.empty() && observed->next == m_queued.front(),
          m_past.HasGeneration(), m_ownerRetirementHandles.size(),
          CountSlots(RenderSlotState::SUBMITTING), static_cast<int>(m_presentstep),
          m_clockSync.m_enabled, blocker ? blocker : "missing_or_source");
    return std::nullopt;
  }
  if (KODI::UTILS::CAUSAL::Enabled() && CountSlots(RenderSlotState::SUBMITTING) != 0)
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "VULKAN-FRAME-DISPATCH OWNER_SELECTION_RESERVATION_ADMITTED iteration={} current={} head={} observation={}",
        KODI::UTILS::CurrentFlightApplicationIteration(), observed->presentedSource.sequence,
        observed->next.ToString(), observed->observationGeneration);
  return observed;
}

bool CRenderManager::CommitOwnerVideoSelectionWindow(const EarlyVideoSelectionWindow& observed)
{
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  // Compare the actual stored witness, including timing, and commit it under
  // the same locks as its live frontier validation. Observation alone never
  // grants the owner deadline; a changed reservation still fails closed.
  const char* blocker = nullptr;
  if (!m_earlyVideoSelection || *m_earlyVideoSelection != observed)
    blocker = "stored_witness";
  else if (!IsEarlyVideoSelectionWindowCurrentLocked(observed, &blocker) && !blocker)
    blocker = "frontier";
  if (blocker)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "VULKAN-FRAME-DISPATCH OWNER_SELECTION_COMMIT_REJECT iteration={} blocker={} observation={}",
        KODI::UTILS::CurrentFlightApplicationIteration(), blocker, observed.observationGeneration);
    return false;
  }
  m_ownerVideoSelectionGeneration = observed.observationGeneration;
  return true;
}

void CRenderManager::CancelOwnerVideoSelectionWindow(
    const EarlyVideoSelectionWindow& observed) noexcept
{
  if (m_ownerVideoSelectionGeneration == observed.observationGeneration)
    m_ownerVideoSelectionGeneration = 0;
  if (m_earlyVideoSelection &&
      m_earlyVideoSelection->observationGeneration == observed.observationGeneration)
  {
    ++m_earlyVideoSelectionGeneration;
    m_earlyVideoSelection.reset();
  }
}

bool CRenderManager::IsEarlyVideoSelectionWindowCurrent(
    const EarlyVideoSelectionWindow& observed) const
{
  // This is an owner-local witness. Neither reading it nor rejecting it
  // changes the scheduler, the queue or any presentation permission.
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  return IsEarlyVideoSelectionWindowCurrentLocked(observed);
}

std::optional<std::chrono::steady_clock::time_point>
CRenderManager::ObserveCompatibilitySelectionDeadlineLocked(const PresentationFrame& current) const
{
  if (!m_compatibilitySelectionWake || m_renderState != STATE_CONFIGURED || !m_pRenderer ||
      !m_showVideo || !m_acceptingPresentations || m_ownershipInvariantFailed ||
      m_terminalShutdownPending || m_admissionClosurePendingRevocation || m_forceNext ||
      m_clockSync.m_enabled || m_ownerVideoSelectionGeneration != 0 || m_bTriggerUpdateResolution || m_processingReexecutionRequested.load() ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      m_presentstep != PRESENT_READY || m_queued.empty() || !m_ownerRetirementHandles.empty())
    return std::nullopt;

  const auto& wake = *m_compatibilitySelectionWake;
  const auto* head = FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED);
  if (!head || wake.lifecycleGeneration != m_schedulerLifecycleGeneration ||
      wake.displayPeriodUs != m_clockSync.m_policyDisplayPeriod ||
      m_current != wake.current.handle || current.handle != wake.current.handle ||
      current.identity != wake.current.identity || head->handle != wake.next.handle ||
      head->identity != wake.next.identity || head->pts != wake.next.pts ||
      m_backendHandles[current.handle.index] != current.handle ||
      m_backendHandles[head->handle.index] != head->handle ||
      current.presentMethod != PRESENT_METHOD_SINGLE || head->presentMethod != PRESENT_METHOD_SINGLE ||
      current.request != PresentationRequestType::NORMAL || head->request != PresentationRequestType::NORMAL)
    return std::nullopt;

  const auto clock = m_dvdClock.GetTimingSnapshot();
  if (clock.timelineGeneration != wake.current.identity.timelineGeneration ||
      clock.playbackStateGeneration != wake.playbackGeneration || clock.paused ||
      clock.playbackSpeed != 1.0)
    return std::nullopt;
  return wake.deadline;
}

bool CRenderManager::IsOrdinaryHdr10CadenceFrame(const PresentationFrame* frame)
{
  using namespace KODI::VIDEO;
  return frame && frame->sourceColorState.classification == VideoSourceClassification::HDR10 &&
         frame->request == PresentationRequestType::NORMAL &&
         frame->presentMethod == PRESENT_METHOD_SINGLE &&
         frame->fieldRequirement.sourceScan.scan == VideoSourceScanType::PROGRESSIVE &&
         frame->fieldRequirement.executionScan.scan == VideoSourceScanType::PROGRESSIVE &&
         frame->fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::NONE &&
         frame->colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
         frame->colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
}

bool CRenderManager::IsEarlyVideoSelectionWindowCurrentLocked(
    const EarlyVideoSelectionWindow& observed, const char** blocker) const
{
  const auto reject = [blocker](const char* reason) {
    if (blocker)
      *blocker = reason;
    return false;
  };
  if (observed.observationGeneration == 0 ||
      observed.observationGeneration != m_earlyVideoSelectionGeneration ||
      ((observed.lateCadenceSide || observed.lateHdr10CadenceSide) &&
       (!m_clockSync.m_cadenceHoldEligible || m_clockSync.m_cadenceSide != -1)))
    return reject("witness_generation_or_cadence");

  if (m_renderState != STATE_CONFIGURED || !m_pRenderer || !m_showVideo ||
      !m_acceptingPresentations || m_ownershipInvariantFailed ||
      m_admissionClosurePendingRevocation || m_forceNext || m_clockSync.m_enabled ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      m_schedulerLifecycleGeneration != observed.lifecycleGeneration ||
      m_presentstep != PRESENT_READY || m_queued.empty() ||
      m_queued.front() != observed.next || m_current != observed.current ||
      m_past.HasGeneration() || !m_ownerRetirementHandles.empty())
    return reject("scheduler_frontier");
  if (observed.preparedHeadMarginNs > 0 &&
      (m_queued.size() != 1 || !IsOrdinaryHdr10CadenceFrame(
          FindSlotPresentationLocked(observed.next, RenderSlotState::QUEUED))))
    return reject("prepared_timing_frontier");
  if (CountSlots(RenderSlotState::SUBMITTING) != 0 &&
      !HasIndependentSelectionReservationLocked(observed, blocker))
    return false;

  const auto current = GetCurrentPresentation();
  if (current.identity != observed.presentedSource || current.handle != observed.current ||
      current.presentMethod != PRESENT_METHOD_SINGLE)
    return reject("current_frame");

  // Output policy can change without a new logical slot. Revalidate the exact
  // HDR10 certificate at the existing transaction boundary, not in a second observer.
  if (observed.lateHdr10CadenceSide &&
      (!IsOrdinaryHdr10CadenceFrame(
           FindSlotPresentationLocked(observed.current, RenderSlotState::PRESENT_CURRENT)) ||
       !IsOrdinaryHdr10CadenceFrame(
           FindSlotPresentationLocked(observed.next, RenderSlotState::QUEUED))))
    return reject("hdr10_cadence_frontier");

  const auto clock = m_dvdClock.GetTimingSnapshot();
  if (clock.timelineGeneration != observed.timelineGeneration ||
      clock.playbackStateGeneration != observed.playbackGeneration ||
      GetPlaybackModeLocked(clock) != KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD)
    return reject("playback_clock");
  return true;
}

bool CRenderManager::HasIndependentSelectionReservationLocked(
    const EarlyVideoSelectionWindow& observed, const char** blocker) const
{
  const auto reject = [blocker](const char* reason) {
    if (blocker)
      *blocker = reason;
    return false;
  };
  using namespace KODI::VIDEO;
  // One exact, later decoded reservation may coexist with an already accepted
  // CURRENT and queue head. It cannot supply the selection witness itself.
  // The scheduler's existing head check and admission notification remain
  // authoritative if that reservation subsequently changes the queue.
  if (CountSlots(RenderSlotState::SUBMITTING) != 1 || m_queued.size() != 1 ||
      m_processingReexecutionRequested.load())
    return reject("reservation_scope");
  const auto clock = m_dvdClock.GetTimingSnapshot();
  if (clock.paused || clock.playbackSpeed != 1.0)
    return reject("reservation_clock");
  const auto* current = FindSlotPresentationLocked(observed.current, RenderSlotState::PRESENT_CURRENT);
  const auto* head = FindSlotPresentationLocked(observed.next, RenderSlotState::QUEUED);
  if (!current || !head || !current->workTicket || !head->workTicket ||
      current->request != PresentationRequestType::NORMAL ||
      head->request != PresentationRequestType::NORMAL ||
      current->candidateFrameExecutionAuthorization || head->candidateFrameExecutionAuthorization ||
      !IsRoutineSelectionTailInput(*current, *head, head->colorPolicy) ||
      ObserveOwnerSubmittedVideoStepLocked(
          *current->workTicket, head->workTicket,
          current->sourceColorState.classification != VideoSourceClassification::HDR10,
          observed.next, nullptr) !=
          OwnerSubmittedVideoStep::SELECTION_READY)
    return reject("reservation_frontier");
  // The HDR10 exception certifies scheduler timing only. Both exact queued
  // and current tickets remain independently owned, and no backend output or
  // preparation permission is implied by this observation.
  if (current->sourceColorState.classification == VideoSourceClassification::HDR10 &&
      (current->fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::NONE ||
       head->fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::NONE))
    return reject("reservation_hdr10_field_contract");

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const auto& slot = m_slots[index];
    if (slot.state != RenderSlotState::SUBMITTING)
      continue;
    if (!slot.presentation || !slot.selectionReservation)
      return reject("reservation_missing");
    const auto& frame = *slot.presentation;
    const auto& timing = *slot.selectionReservation;
    if (!frame.handle.HasGeneration() || frame.handle.index != index ||
        frame.handle != timing.handle || frame.identity != timing.source ||
        timing.current != *current->workTicket || timing.head != *head->workTicket ||
        timing.source.epoch != head->identity.epoch ||
        timing.source.timelineGeneration != observed.timelineGeneration ||
        timing.source.sequence <= head->identity.sequence ||
        !std::isfinite(timing.pts) || timing.pts <= head->pts ||
        frame.workTicketRevoked || frame.successorWorkTicket || frame.presentationPermit ||
        frame.candidateFrameExecutionAuthorization)
      return reject("reservation_identity");

    // The initial reservation has no materialized frame or backend handle.
    // Only its exact pre-admission timing observation can qualify it. Once
    // materialized, recheck the real frame and any issued work ticket.
    const auto& backend = m_backendHandles[index];
    if (!backend.HasGeneration())
      return (frame.pts == DVD_NOPTS_VALUE && !frame.workTicket) ||
             reject("reservation_unmaterialized");
    if (backend != frame.handle || frame.pts != timing.pts ||
        frame.request != PresentationRequestType::NORMAL ||
        frame.presentMethod != PRESENT_METHOD_SINGLE || frame.selectedFieldSample)
      return reject("reservation_materialized_identity");
    if (frame.fieldRequirement.deinterlace != VideoScanDeinterlaceIntent::NONE)
      return reject("reservation_field_contract");
    if (!IsRoutineSelectionTailInput(*head, frame, frame.colorPolicy))
      return reject("reservation_semantics");
    if (frame.workTicket)
    {
      auto lineage = *frame.workTicket;
      if (!lineage.IsValid() || lineage.source != frame.identity || lineage.handle != frame.handle ||
          lineage.identity.value <= head->workTicket->identity.value ||
          lineage.identity.value > m_nextVideoWorkTicketIdentity)
        return reject("reservation_ticket");
      lineage.identity.value = head->workTicket->identity.value;
      lineage.source = head->identity;
      lineage.handle = head->handle;
      if (lineage != *head->workTicket)
        return reject("reservation_ticket_lineage");
    }
    return true;
  }
  return reject("reservation_slot_missing");
}

std::optional<std::chrono::steady_clock::time_point>
CRenderManager::GetCurrentEarlyVideoSelectionDeadline(
    const KODI::VIDEO::VideoSelectionDeadline& observed)
{
  if (!IsEarlyVideoSelectionWindowCurrent(observed.witness))
  {
    CancelOwnerVideoSelectionWindow(observed.witness);
    return std::nullopt;
  }
  return observed.deadline;
}

bool CRenderManager::HasActionableResolutionUpdate() const
{
  if (!m_bTriggerUpdateResolution)
    return false;

  // UpdateResolution only consumes its request in fullscreen video on a
  // fullscreen root. A deferred display request must not strand media selection.
  auto* const winSystem = CServiceBroker::GetWinSystem();
  return !winSystem || (winSystem->GetGfxContext().IsFullScreenVideo() &&
                        winSystem->GetGfxContext().IsFullScreenRoot());
}

bool CRenderManager::ProgressOwnerVideoSelection(
    const KODI::VIDEO::VideoSelectionDeadline& observed)
{
  return ProgressOwnerVideoSelectionAt(observed, std::chrono::steady_clock::now());
}

bool CRenderManager::ProgressOwnerVideoSelectionAt(
    const KODI::VIDEO::VideoSelectionDeadline& observed,
    std::chrono::steady_clock::time_point now)
{
  if (now < observed.deadline)
    return false;

  const auto* const backend = CServiceBroker::GetWinSystem();
  const auto hold = backend ? backend->GetOwnerVideoSelectionHold(this) : std::nullopt;
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  if (!IsEarlyVideoSelectionWindowCurrentLocked(observed.witness) ||
      HasActionableResolutionUpdate() || !m_playerPort)
  {
    if (m_ownerVideoSelectionGeneration == observed.witness.observationGeneration)
      m_ownerVideoSelectionGeneration = 0;
    if (m_earlyVideoSelection &&
        m_earlyVideoSelection->observationGeneration == observed.witness.observationGeneration)
    {
      ++m_earlyVideoSelectionGeneration;
      m_earlyVideoSelection.reset();
    }
    return false;
  }

  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->IsFrameLatencyAdjustmentRefreshAnchored())
  {
    if (m_ownerVideoSelectionGeneration == observed.witness.observationGeneration)
      m_ownerVideoSelectionGeneration = 0;
    if (m_earlyVideoSelection &&
        m_earlyVideoSelection->observationGeneration == observed.witness.observationGeneration)
    {
      ++m_earlyVideoSelectionGeneration;
      m_earlyVideoSelection.reset();
    }
    return false;
  }

  // Refresh timing policy with the same state-lock scope as FrameMove.
  // Configuration and resolution changes remain ordinary media obligations.
  presentationLock.unlock();
  CheckEnableClockSync();
  presentationLock.lock();
  if (HasActionableResolutionUpdate() ||
      !IsEarlyVideoSelectionWindowCurrentLocked(observed.witness) ||
      ProtectsCurrentPresentationReleaseLocked(hold))
  {
    if (m_ownerVideoSelectionGeneration == observed.witness.observationGeneration)
      m_ownerVideoSelectionGeneration = 0;
    if (m_earlyVideoSelection &&
        m_earlyVideoSelection->observationGeneration == observed.witness.observationGeneration)
    {
      ++m_earlyVideoSelectionGeneration;
      m_earlyVideoSelection.reset();
    }
    return false;
  }

  // Consume the exact observation before re-evaluating. The scheduler samples
  // current media time and applies its existing generation-checked decision.
  // As in FrameMove, keep the presentation lock, not the state lock, across
  // the selection transaction. Flip and all other media duties remain separate.
  ++m_earlyVideoSelectionGeneration;
  m_earlyVideoSelection.reset();
  m_ownerVideoSelectionGeneration = 0;
  stateLock.unlock();
  PrepareNextRender();
  return true;
}

bool CRenderManager::ProgressOwnerReadyVideoSelection(
    const KODI::VIDEO::VideoPresentationWorkTicket* expectedSubmitted,
    std::optional<RenderFrameHandle> expectedHead,
    const EarlyVideoSelectionWindow* expectedTiming,
    bool requireSubmittedSlotPressure)
{
  const auto* const backend = CServiceBroker::GetWinSystem();
  const auto hold = backend ? backend->GetOwnerVideoSelectionHold(this) : std::nullopt;
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  const auto reject = [&](const char* reason) {
    if (requireSubmittedSlotPressure)
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
          "G2-04H SLOT_MANAGER reason={} ticket={} step={} queued={} free={} retiring={} past={} current={} head={}",
          reason, expectedSubmitted ? expectedSubmitted->identity.value : 0,
          static_cast<int>(m_presentstep), m_queued.size(), CountSlots(RenderSlotState::FREE),
          m_ownerRetirementHandles.size(), m_past.ToString(), m_current.ToString(),
          m_queued.empty() ? std::string{"none"} : m_queued.front().ToString());
    return false;
  };
  std::optional<RenderFrameHandle> pressureHead;
  const auto ready = [this, expectedSubmitted, expectedHead, expectedTiming,
                      requireSubmittedSlotPressure, &pressureHead, &hold, &reject] {
    if (expectedTiming &&
        (!m_earlyVideoSelection || *m_earlyVideoSelection != *expectedTiming ||
         !IsEarlyVideoSelectionWindowCurrentLocked(*expectedTiming)))
      return reject("timing_witness");
    if (expectedHead && (!expectedSubmitted || !expectedHead->HasGeneration() ||
                         m_queued.empty() || m_queued.front() != *expectedHead))
      return reject("expected_head");
    if (expectedSubmitted &&
        (!expectedSubmitted->IsValid() ||
         m_videoNativeSubmissionFrontier != std::optional{*expectedSubmitted} ||
         m_current != expectedSubmitted->handle || !m_showVideo || m_forceNext ||
         !m_acceptingPresentations || m_ownershipInvariantFailed ||
         m_admissionClosurePendingRevocation || m_processingReexecutionRequested.load() ||
         m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
         m_schedulerLifecycleGeneration != expectedSubmitted->schedulerLifecycleGeneration ||
         m_videoWorkTicketAuthorityGeneration != expectedSubmitted->identity.authorityGeneration ||
         m_dvdClock.GetTimelineGeneration() != expectedSubmitted->timelineGeneration))
      return reject("submitted_frontier_or_lifecycle");
    if (requireSubmittedSlotPressure)
    {
      // One fresh evaluation after an independently accepted native attempt, only
      // under the measured PAST/CURRENT/QUEUED pressure. Never force selection,
      // retire a slot here, or replace the scheduler's committed deadline.
      if (!expectedSubmitted || m_presentstep != PRESENT_READY)
        return reject("not_submitted_ready");
      if (m_queued.size() != 1)
        return reject("queue_count");
      if (CountSlots(RenderSlotState::FREE) != 0)
        return reject("free_slot");
      if (!m_ownerRetirementHandles.empty())
        return reject("retirement_pending");
      if (!FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST))
        return reject("past_missing");
      if (pressureHead && *pressureHead != m_queued.front())
        return reject("head_changed");
      const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
      const auto* head = FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED);
      const auto progressive = [](const PresentationFrame& frame) {
        using namespace KODI::VIDEO;
        return frame.request == PresentationRequestType::NORMAL &&
               frame.fieldRequirement.sourceScan.scan == VideoSourceScanType::PROGRESSIVE &&
               frame.fieldRequirement.executionScan.scan == VideoSourceScanType::PROGRESSIVE &&
               frame.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::NONE &&
               !frame.candidateFrameExecutionAuthorization && !frame.selectedFieldOutputOperation;
      };
      if (!current || !head)
        return reject("slot_identity_missing");
      if (!head->workTicket)
        return reject("queued_ticket_missing");
      if (!current->presentationPermit)
        return reject("current_permit_missing");
      if (!progressive(*current) || !progressive(*head))
        return reject("progressive_scope");
      if (ObserveOwnerSubmittedVideoStepLocked(*expectedSubmitted, head->workTicket, false,
                                               head->handle, nullptr) !=
              OwnerSubmittedVideoStep::SELECTION_READY)
        return reject("submitted_step_unqualified");
      const auto& permit = *current->presentationPermit;
      const auto record = m_videoPresentationPermits.find(permit.identity.value);
      if (permit.identity.authorityGeneration != m_videoPresentationPermitAuthorityGeneration ||
          permit.workTicket != *expectedSubmitted || record == m_videoPresentationPermits.end() ||
          record->second.permit != permit ||
          record->second.state != KODI::VIDEO::VideoPresentationPermitState::SUBMITTED ||
          !record->second.nativeAttempt.IsValid())
        return reject("permit_not_accepted_exact");
      pressureHead = head->handle;
    }
    if (m_renderState != STATE_CONFIGURED || !m_pRenderer || !m_playerPort ||
        HasActionableResolutionUpdate() || m_presentstep != PRESENT_READY || m_queued.empty())
      return reject("scheduler_not_ready");
    if (ProtectsCurrentPresentationReleaseLocked(hold))
      return reject("protected_release");
    return true;
  };
  if (!ready())
    return false;
  if (m_ownerVideoSelectionGeneration != 0 && m_earlyVideoSelection &&
      m_earlyVideoSelection->observationGeneration == m_ownerVideoSelectionGeneration &&
      IsEarlyVideoSelectionWindowCurrentLocked(*m_earlyVideoSelection))
    return reject("existing_selection_witness");

  // Preserve the legacy clock-policy/selection lock order. A new frontier needs
  // its first scheduler decision even when no absolute deadline exists yet.
  presentationLock.unlock();
  CheckEnableClockSync();
  presentationLock.lock();
  if (!ready())
    return false;
  if (m_ownerVideoSelectionGeneration != 0 && m_earlyVideoSelection &&
      m_earlyVideoSelection->observationGeneration == m_ownerVideoSelectionGeneration &&
      IsEarlyVideoSelectionWindowCurrentLocked(*m_earlyVideoSelection))
    return reject("existing_selection_witness_after_clock_sync");

  ++m_earlyVideoSelectionGeneration;
  m_earlyVideoSelection.reset();
  m_ownerVideoSelectionGeneration = 0;
  m_presentTimer.Set(1000ms);
  stateLock.unlock();
  PrepareNextRender();
  return true;
}

bool CRenderManager::ProgressOwnerPresentationFlip()
{
  std::unique_lock presentationLock(m_presentlock);
  if (m_presentstep != PRESENT_FLIP)
    return false;

  const PresentationFrame flipFrame = GetCurrentPresentation();
  if (!flipFrame.handle.HasGeneration() || m_current != flipFrame.handle)
    return false;

  // Preserve the compatibility service's timer and wake semantics, but consume only the exact
  // flip already committed by owner video selection. No queue selection or FrameMove traversal.
  m_presentTimer.Set(1000ms);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RENDER_MANAGER,
      KODI::UTILS::FlightEvent::SELECT, 1, 0,
      {flipFrame.identity.epoch, flipFrame.identity.sequence,
       flipFrame.identity.timelineGeneration,
       static_cast<uint64_t>(flipFrame.handle.index), flipFrame.handle.generation, 0, 0, 0});
  const int freeSlotCount = CountSlots(RenderSlotState::FREE);
  CLog::LogF(LOGDEBUG,
             "VIDEOPRESENT owner-flip-consumed frame={} past={} queued={} retiring={} free={}",
             flipFrame.ToString(), m_past.ToString(), m_queued.size(),
             m_ownerRetirementHandles.size(), freeSlotCount);
  m_presentstep = PRESENT_FRAME;
  m_bRenderGUI = true;
  if (m_playerPort)
    m_playerPort->UpdateRenderBuffers(
        m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()), freeSlotCount);
  m_presentevent.notifyAll();
  presentationLock.unlock();

  // Subtitle pixels are prepared for the exact newly-current frame, not once per unrelated
  // application wake. The completed GUI publication remains retained until replacement.
  static_cast<void>(PrepareSubtitleContent(true));
  UpdateOwnerGuiRenderState();
  return true;
}

bool CRenderManager::ProgressOwnerSubmittedVideoStep(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    bool* submittedSlotPressureReady)
{
  if (submittedSlotPressureReady)
    *submittedSlotPressureReady = false;
  std::unique_lock lock(m_presentlock);
  const bool alreadyReady = submittedSlotPressureReady && m_presentstep == PRESENT_READY;
  if (!ticket.IsValid() || (m_presentstep != PRESENT_FRAME && !alreadyReady) ||
      m_current != ticket.handle ||
      !m_acceptingPresentations || m_ownershipInvariantFailed || m_admissionClosurePendingRevocation ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      ticket.identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      ticket.identity.value > m_nextVideoWorkTicketIdentity ||
      ticket.schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      ticket.timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      m_videoNativeSubmissionFrontier != std::optional{ticket})
    return false;

  const auto* current = FindSlotPresentationLocked(ticket.handle, RenderSlotState::PRESENT_CURRENT);
  if (!current || current->identity != ticket.source || current->workTicket != ticket ||
      current->workTicketRevoked ||
      current->presentationEligibility != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE ||
      current->presentMethod != PRESENT_METHOD_SINGLE || current->selectedFieldSample ||
      current->fieldRequirement.deinterlace == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB)
    return false;

  // The accepted output owns its own GPU/WSI dependencies. This is logical scheduler
  // progression only: do not manufacture physical feedback or release a renderer slot.
  // Keep any retained predecessor with its existing retirement contract, except
  // the exact native-frontier capacity recovery qualified below.
  if (!alreadyReady)
  {
    m_presentstep = m_queued.empty() ? PRESENT_IDLE : PRESENT_READY;
    m_presentevent.notifyAll();
    RetireStarvedSupersededPastAfterNativeIssueLocked(ticket);
  }
  // Compatibility rendering can have consumed PRESENT_FRAME before native issue.
  // Preserve the return value for all existing callers; an already-ready exact
  // accepted frontier can still need the same bounded slot-pressure evaluation.
  // This is only a cheap pressure hint under the existing presentation lock.
  // The selection owner revalidates the exact permit, head, timing and lifecycle.
  if (submittedSlotPressureReady && m_presentstep == PRESENT_READY &&
      m_queued.size() == 1 && m_ownerRetirementHandles.empty() &&
      CountSlots(RenderSlotState::FREE) == 0 &&
      FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST))
    *submittedSlotPressureReady = true;
  return !alreadyReady;
}

CRenderManager::OwnerSubmittedVideoStep CRenderManager::ObserveOwnerSubmittedVideoStep(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& prepared,
    bool requireProgressiveSdr,
    std::optional<RenderFrameHandle> requiredSelectionHead,
    RenderFrameHandle* qualifiedSelectionHead) const
{
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  return ObserveOwnerSubmittedVideoStepLocked(ticket, prepared, requireProgressiveSdr,
                                               requiredSelectionHead, qualifiedSelectionHead);
}

CRenderManager::OwnerSubmittedVideoStep CRenderManager::ObserveOwnerSubmittedVideoStepLocked(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& prepared,
    bool requireProgressiveSdr,
    std::optional<RenderFrameHandle> requiredSelectionHead,
    RenderFrameHandle* qualifiedSelectionHead) const
{
  using Step = OwnerSubmittedVideoStep;
  if (qualifiedSelectionHead)
    *qualifiedSelectionHead = {};
  const auto progressiveSdr = [](const PresentationFrame& frame) {
    using namespace KODI::VIDEO;
    return frame.sourceColorState.classification == VideoSourceClassification::SDR &&
           frame.fieldRequirement.sourceScan.scan == VideoSourceScanType::PROGRESSIVE &&
           frame.fieldRequirement.executionScan.scan == VideoSourceScanType::PROGRESSIVE &&
           frame.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::NONE &&
           frame.colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
           frame.colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709;
  };
  if (m_renderState != STATE_CONFIGURED || !m_pRenderer || m_bTriggerUpdateResolution ||
      m_processingReexecutionRequested.load() || !ticket.IsValid() || m_forceNext ||
      !m_acceptingPresentations || m_ownershipInvariantFailed || m_admissionClosurePendingRevocation ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      ticket.identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      ticket.schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      ticket.timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      m_current != ticket.handle || m_videoNativeSubmissionFrontier != std::optional{ticket})
    return Step::UNQUALIFIED;

  const auto* current = FindSlotPresentationLocked(ticket.handle, RenderSlotState::PRESENT_CURRENT);
  if (!current || current->identity != ticket.source || current->workTicket != ticket ||
      current->workTicketRevoked || current->successorWorkTicket ||
      current->presentationEligibility != KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE ||
      current->presentMethod != PRESENT_METHOD_SINGLE || current->selectedFieldSample ||
      current->fieldRequirement.deinterlace == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB ||
      (requireProgressiveSdr && !progressiveSdr(*current)))
    return Step::UNQUALIFIED;

  const auto qualifiedQueued = [&](const KODI::VIDEO::VideoPresentationWorkTicket& next)
  {
    // Prove the queued role under the same locks as CURRENT. A graph-local
    // ticket or a ticket for a retired/selected frame cannot qualify a wait.
    if (!next.IsValid() || next.identity.authorityGeneration != ticket.identity.authorityGeneration ||
        next.identity.value > m_nextVideoWorkTicketIdentity ||
        next.schedulerLifecycleGeneration != ticket.schedulerLifecycleGeneration ||
        next.timelineGeneration != ticket.timelineGeneration || next.source.epoch != ticket.source.epoch ||
        next.source == ticket.source || next.rendererLifecycleGeneration != ticket.rendererLifecycleGeneration ||
        next.rendererExecutionGeneration != ticket.rendererExecutionGeneration ||
        next.runtimeOwnerIdentity != ticket.runtimeOwnerIdentity ||
        next.runtimeGeneration != ticket.runtimeGeneration ||
        next.executionContextGeneration != ticket.executionContextGeneration ||
        next.presentationTargetGeneration != ticket.presentationTargetGeneration ||
        next.presentationTargetIdentity != ticket.presentationTargetIdentity ||
        next.outputPolicyAuthorityIdentity != ticket.outputPolicyAuthorityIdentity ||
        next.outputPolicyGeneration != ticket.outputPolicyGeneration ||
        next.rendererPolicyGeneration != ticket.rendererPolicyGeneration ||
        next.displayPolicyGeneration != ticket.displayPolicyGeneration ||
        next.settingsPolicyGeneration != ticket.settingsPolicyGeneration ||
        std::find(m_queued.begin(), m_queued.end(), next.handle) == m_queued.end())
      return false;
    const auto* queued = FindSlotPresentationLocked(next.handle, RenderSlotState::QUEUED);
    if (!queued || queued->identity != next.source || queued->workTicket != next ||
        queued->workTicketRevoked || queued->successorWorkTicket ||
        queued->presentMethod != PRESENT_METHOD_SINGLE || queued->selectedFieldSample ||
        queued->fieldRequirement.deinterlace == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB ||
        (requireProgressiveSdr && !progressiveSdr(*queued)))
      return false;
    return true;
  };
  if (prepared && !qualifiedQueued(*prepared))
    return Step::UNQUALIFIED;
  // An accepted producer may be executing a later queued frame. Prove the
  // actual scheduler head and the producer's ordering under the same locks;
  // neither a future source number nor a graph-local ticket is sufficient.
  if (requiredSelectionHead || qualifiedSelectionHead)
  {
    // The active producer timing certificate remains progressive SDR-only.
    // For a separately qualified completed retained composition, a caller may
    // either name that exact head or request discovery of the actual queue head.
    // Discovery does not promote the retained tail or authorize producer work.
    const bool exactRetainedHead = !requireProgressiveSdr && prepared &&
                                  requiredSelectionHead && !qualifiedSelectionHead &&
                                  prepared->handle == *requiredSelectionHead;
    const bool retainedHeadDiscovery = !requireProgressiveSdr && prepared &&
                                       !requiredSelectionHead && qualifiedSelectionHead;
    if (!prepared || (!requireProgressiveSdr && !exactRetainedHead && !retainedHeadDiscovery) ||
        m_presentstep != PRESENT_READY || m_queued.empty() ||
        (requiredSelectionHead && m_queued.front() != *requiredSelectionHead))
      return Step::UNQUALIFIED;
    const auto actualHead = m_queued.front();
    const auto* head = FindSlotPresentationLocked(actualHead, RenderSlotState::QUEUED);
    if (!head || !head->workTicket || !qualifiedQueued(*head->workTicket) ||
        head->identity.sequence <= current->identity.sequence ||
        (prepared->handle != actualHead && prepared->source.sequence <= head->identity.sequence))
      return Step::UNQUALIFIED;
    if (qualifiedSelectionHead)
      *qualifiedSelectionHead = actualHead;
  }
  if (m_presentstep == PRESENT_IDLE && m_queued.empty() && !prepared)
    return Step::PRODUCER_IDLE;
  if (m_presentstep == PRESENT_READY && !m_queued.empty())
    return Step::SELECTION_READY;
  return Step::UNQUALIFIED;
}

bool CRenderManager::CanDeferQueuedDirectPreparation(
    const KODI::VIDEO::VideoPresentationWorkTicket& current,
    const KODI::VIDEO::VideoPresentationWorkTicket& queued,
    bool currentOutputOwned,
    bool pq) const
{
  using namespace KODI::VIDEO;
  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);
  if (m_renderState != STATE_CONFIGURED || !m_pRenderer || !m_showVideo ||
      m_bTriggerUpdateResolution || m_processingReexecutionRequested.load() ||
      !m_acceptingPresentations || m_ownershipInvariantFailed || m_admissionClosurePendingRevocation ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) != PresentationPlaybackMode::NORMAL_FORWARD ||
      !IsVideoPresentationWorkAuthorityCurrentLocked(current) ||
      !IsVideoPresentationWorkAuthorityCurrentLocked(queued) ||
      queued.identity.value > m_nextVideoWorkTicketIdentity ||
      queued.identity.value <= current.identity.value ||
      queued.source.epoch != current.source.epoch || queued.source.sequence <= current.source.sequence ||
      m_current != current.handle || m_queued.empty() || m_queued.front() != queued.handle ||
      (m_presentstep != PRESENT_FRAME && m_presentstep != PRESENT_READY) ||
      (!currentOutputOwned && m_videoNativeSubmissionFrontier != std::optional{current}))
    return false;

  // Match every execution/policy generation, not merely the source sequence.
  auto lineage = queued;
  lineage.identity.value = current.identity.value;
  lineage.source = current.source;
  lineage.handle = current.handle;
  if (lineage != current)
    return false;
  const auto progressiveOutput = [pq](const PresentationFrame* frame,
                                     const VideoPresentationWorkTicket& ticket) {
    return frame && frame->workTicket == std::optional{ticket} &&
           frame->identity == ticket.source && !frame->workTicketRevoked &&
           !frame->successorWorkTicket && !frame->candidateFrameExecutionAuthorization &&
           frame->request == PresentationRequestType::NORMAL &&
           frame->presentMethod == PRESENT_METHOD_SINGLE && !frame->selectedFieldSample &&
           (pq || frame->sourceColorState.classification == VideoSourceClassification::SDR) &&
           ticket.presentationTargetIdentity.output.surfaceEncoding ==
               (pq ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR) &&
           frame->fieldRequirement.sourceScan.scan == VideoSourceScanType::PROGRESSIVE &&
           frame->fieldRequirement.executionScan.scan == VideoSourceScanType::PROGRESSIVE &&
           frame->fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::NONE &&
           frame->colorPolicy.desiredOutput.mode ==
               (pq ? VideoOutputMode::HDR_PQ : VideoOutputMode::SDR) &&
           frame->colorPolicy.desiredOutput.encoding ==
               (pq ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709);
  };
  const auto* selected = FindSlotPresentationLocked(current.handle, RenderSlotState::PRESENT_CURRENT);
  return progressiveOutput(selected, current) &&
         selected->presentationEligibility == VideoPresentationEligibilityState::ELIGIBLE &&
         progressiveOutput(FindSlotPresentationLocked(queued.handle, RenderSlotState::QUEUED), queued);
}

bool CRenderManager::IsConfigured() const
{
  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_CONFIGURED)
    return true;
  else
    return false;
}

bool CRenderManager::CanShareOwnerVideoAdmissionWait() const
{
  std::unique_lock stateLock(m_statelock);
  return m_renderState == STATE_CONFIGURED && m_pRenderer && !m_terminalShutdownPending &&
         !m_bTriggerUpdateResolution && !m_hasCaptures.load(std::memory_order_acquire) &&
         !m_processingReexecutionRequested.load(std::memory_order_acquire);
}

void CRenderManager::ShowVideo(bool enable)
{
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG, "FRAMEOWNER ShowVideo enable={}", enable);

  m_showVideo = enable;
}

void CRenderManager::FrameWait(std::chrono::milliseconds duration)
{
  XbmcThreads::EndTime<> timeout{duration};
  std::unique_lock lock(m_presentlock);
  while (m_presentstep == PRESENT_IDLE && !timeout.IsTimePast())
    m_presentevent.wait(lock, timeout.GetTimeLeft());
}

bool CRenderManager::IsPresenting()
{
  if (!IsConfigured())
    return false;

  std::unique_lock lock(m_presentlock);
  if (!m_presentTimer.IsTimePast())
    return true;
  else
    return false;
}

bool CRenderManager::ProtectsCurrentPresentationReleaseLocked(
    const std::optional<KODI::VIDEO::VideoPresentationReleaseHold>& hold) const
{
  return hold && !m_forceNext && m_showVideo && m_acceptingPresentations &&
         !m_admissionClosurePendingRevocation && !m_ownershipInvariantFailed &&
         m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
         hold->Protects(GetCurrentPresentation().identity, std::chrono::steady_clock::now());
}

void CRenderManager::ServiceFrameMoveSelectionLocked(
    const std::optional<KODI::VIDEO::VideoPresentationReleaseHold>& hold)
{
  m_compatibilitySelectionWake.reset();
  // An independent selection can leave the last queued frame in PRESENT_FLIP.
  // Do not erase that committed selection before consuming its flip.
  if (m_queued.empty() && m_presentstep != PRESENT_FLIP)
  {
    m_presentstep = PRESENT_IDLE;
  }
  else
  {
    m_presentTimer.Set(1000ms);
  }

  if (m_presentstep == PRESENT_READY && m_ownerVideoSelectionGeneration == 0 &&
      !ProtectsCurrentPresentationReleaseLocked(hold))
    PrepareNextRender();

  if (m_presentstep == PRESENT_FLIP)
  {
    const PresentationFrame flipFrame = GetCurrentPresentation();

    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightEvent::SELECT, 1, 0,
        {flipFrame.identity.epoch, flipFrame.identity.sequence,
         flipFrame.identity.timelineGeneration,
         static_cast<uint64_t>(flipFrame.handle.index),
         flipFrame.handle.generation, 0, 0, 0});

    CLog::LogF(LOGDEBUG,
               "VIDEOPRESENT flip-consumed frame={} past={} queued={} retiring={} free={}",
               flipFrame.ToString(), m_past.ToString(), m_queued.size(),
               m_ownerRetirementHandles.size(), CountSlots(RenderSlotState::FREE));

    m_presentstep = PRESENT_FRAME;
    m_presentevent.notifyAll();
  }
}

void CRenderManager::InvalidateEarlyVideoSelectionForFrameMove()
{
  if (m_ownerVideoSelectionGeneration == 0)
  {
    ++m_earlyVideoSelectionGeneration;
    m_earlyVideoSelection.reset();
    return;
  }

  const auto observed = m_earlyVideoSelection;
  if (!observed || observed->observationGeneration != m_ownerVideoSelectionGeneration ||
      !IsEarlyVideoSelectionWindowCurrent(*observed))
  {
    if (observed)
      CancelOwnerVideoSelectionWindow(*observed);
    else
    {
      m_ownerVideoSelectionGeneration = 0;
      ++m_earlyVideoSelectionGeneration;
    }
  }
}

bool CRenderManager::PrepareSubtitleContent(bool allowIndependentGui)
{
  CBaseRenderer* renderer = nullptr;
  {
    std::unique_lock stateLock(m_statelock);
    if (m_renderState != STATE_CONFIGURED)
      return false;
    renderer = m_pRenderer;
  }
  if (!renderer)
    return false;

  auto* const winSystem = CServiceBroker::GetWinSystem();
  const bool independentGui = allowIndependentGui && winSystem &&
                              winSystem->UsesNativeOwnerMediaExecution() &&
                              renderer->SupportsIndependentPlayerGuiReuse();
  const PresentationSnapshot snapshot = GetPresentationSnapshot();

  CRect src, dst, view;
  if (independentGui)
  {
    renderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
  }

  const int overlayIndex = snapshot.current.handle.QueueIndexValid(m_QueueSize)
                               ? snapshot.current.handle.index
                               : -1;
  if (!m_overlays.PrepareOverlays(overlayIndex))
    return false;

  auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
  // Keep the legacy invalidation for unsupported content, missing pictures, and other rendering
  // paths. Complete native observations have an independent publication obligation, including
  // an empty subtitle image.
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const bool publishIndependently =
      independentGui && renderer->HasVideoPlane() && !renderer->IsGuiLayer() &&
      winSystem->GetGfxContext().IsFullScreenVideo() &&
      winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      CGUIWindowManager::IsRetainedVideoOsdEnabled() && !settings->m_guiSmartRedraw &&
      !settings->m_guiVisualizeDirtyRegions &&
      m_overlays.ObservedGuiContent(overlayIndex, src, dst, view);
  if (publishIndependently)
    windowManager.RequestGuiPublication();
  else
    windowManager.MarkDirty();
  if (KODI::UTILS::CAUSAL::Enabled())
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::SUBTITLE_INVALIDATION,
        KODI::UTILS::FlightEvent::COMPLETE, publishIndependently,
        {KODI::UTILS::CurrentFlightApplicationIteration(), snapshot.current.identity.epoch,
         snapshot.current.identity.sequence, snapshot.current.identity.timelineGeneration,
         uint64_t(snapshot.current.handle.index), snapshot.current.handle.generation});

  return true;
}

void CRenderManager::UpdateOwnerGuiRenderState()
{
  if (!m_playerPort)
    return;

  bool videoBypassesFramebuffer = true;
  {
    std::unique_lock stateLock(m_statelock);
    if (!m_pRenderer || m_renderState != STATE_CONFIGURED)
      return;
    videoBypassesFramebuffer = m_pRenderer->VideoBypassesFramebuffer();
  }

  m_playerPort->UpdateGuiRender(IsGuiLayer() || !videoBypassesFramebuffer);
}

void CRenderManager::FrameMove()
{
  const auto* const winSystem = CServiceBroker::GetWinSystem();
  const bool nativeOwnerExecution = winSystem && winSystem->UsesNativeOwnerMediaExecution();

  const uint64_t frameMoveStartNs = KODI::UTILS::FlightRecorderIsEnabled()
                                        ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                                        : 0;
  const ScopeExit recordFrameMove([this, frameMoveStartNs]() noexcept
  {
    if (frameMoveStartNs == 0 || !KODI::UTILS::FlightRecorderIsEnabled())
      return;
    const uint64_t frameMoveEndNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
    std::unique_lock lock(m_presentlock);
    const PresentationFrame current = GetCurrentPresentation();
    uint64_t queuedEpoch{};
    uint64_t queuedSequence{};
    uint64_t queuedTimeline{};
    uint64_t queuedPtsBits{};
    if (!m_queued.empty())
    {
      const auto queued = GetSlotPresentation(m_queued.front(), RenderSlotState::QUEUED);
      if (queued)
      {
        queuedEpoch = queued->identity.epoch;
        queuedSequence = queued->identity.sequence;
        queuedTimeline = queued->identity.timelineGeneration;
        queuedPtsBits = std::bit_cast<uint64_t>(queued->pts);
      }
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::SPAN_END,
        static_cast<uint16_t>(m_presentstep), 11,
        {m_frameMoveCount, frameMoveEndNs - frameMoveStartNs,
         current.identity.epoch, current.identity.sequence, current.identity.timelineGeneration,
         m_queued.size(), queuedEpoch, queuedSequence, queuedTimeline, queuedPtsBits,
         static_cast<uint64_t>(m_presentstep),
         static_cast<uint64_t>(CountSlots(RenderSlotState::FREE)) |
             (static_cast<uint64_t>(m_ownerRetirementHandles.size()) << 32U)});
  });
  bool firstFrame = false;
  UpdateResolution();

  {
    std::unique_lock lock(m_statelock);

    if (m_renderState == STATE_UNCONFIGURED)
      return;
    else if (m_renderState == STATE_CONFIGURING)
    {
      uint64_t lifecycleGeneration{0};
      EPRESENTSTEP presentStep{PRESENT_IDLE};
      bool acceptingPresentations{false};
      bool configPicturePresent{false};
      {
        std::unique_lock presentationLock(m_presentlock);
        lifecycleGeneration = m_schedulerLifecycleGeneration;
        presentStep = m_presentstep;
        acceptingPresentations = m_acceptingPresentations;
        configPicturePresent = m_pConfigPicture != nullptr;
      }
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "PLAYBACK-STARTUP-CONFIG render-thread-observe lifecycleGeneration={} "
          "presentStep={} renderingVideo={} guiState={} outputReady=not-applicable "
          "acceptingPresentations={} configPicturePresent={} renderState={}",
          lifecycleGeneration, static_cast<int>(presentStep), m_showVideo.load(), m_bRenderGUI,
          acceptingPresentations, configPicturePresent, static_cast<int>(m_renderState));
      lock.unlock();
      if (!Configure())
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "PLAYBACK-STARTUP-CONFIG render-thread-skip predicate=CONFIGURE_RETURNED_FALSE");
        return;
      }
      UpdateLatencyTweak();
      firstFrame = true;
      FrameWait(50ms);
    }

    CheckEnableClockSync();
    // Renderer stays stable under m_statelock; this owner pass nests m_presentlock beneath it,
    // the established order of this function.
    if (m_renderState == STATE_CONFIGURED)
      ProgressProcessingReexecution();
  }
  // Resolution and clock policy can invalidate a committed selection witness.
  // Revalidate after those state changes and before servicing PRESENT_READY.
  InvalidateEarlyVideoSelectionForFrameMove();
  // Observe backend authority before acquiring the presentation lock.
  const auto* const backend = CServiceBroker::GetWinSystem();
  const auto hold = backend ? backend->GetOwnerVideoSelectionHold(this) : std::nullopt;
  {
    const bool traceLock = KODI::UTILS::CAUSAL::Enabled();
    const auto requestNs = traceLock ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
    std::unique_lock lock2(m_presentlock);
    const auto acquiredNs = traceLock ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
    const auto queuedBefore = m_queued.size();
    ++m_frameMoveCount;
    ServiceFrameMoveSelectionLocked(hold);

    if (m_presentstep == PRESENT_IDLE && m_past.index >= 0 &&
        !UsesQualifiedPresentationDrawContract(m_pRenderer))
    {
      RetirePastAfterCompatibilityPassLocked();
    }

    // Keep Player Process Info's buffer counts current on every compatibility/media pass.
    m_playerPort->UpdateRenderBuffers(
        m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
        CountSlots(RenderSlotState::FREE));
    m_bRenderGUI = true;
    if (traceLock)
    {
      const auto queuedAfter = m_queued.size();
      const auto retirementCount = m_ownerRetirementHandles.size();
      const auto move = m_frameMoveCount;
      const auto endNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
      lock2.unlock();
      KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::SELECTION_LOCK,
          KODI::UTILS::FlightEvent::COMPLETE, 0,
          {KODI::UTILS::CurrentFlightApplicationIteration(), move, requestNs, acquiredNs,
           endNs, queuedBefore, queuedAfter, retirementCount});
    }
  }

  // Compatibility renderers retain their historical per-pass retirement service. Native Vulkan
  // progresses the same exact obligations from owner retirement and GPU-completion events.
  if (!nativeOwnerExecution)
  {
    ProgressOwnerRendererRetirement();
    DrainOutputAuthorizationMailbox();
  }

  m_playerPort->UpdateGuiRender(IsGuiLayer() || !m_pRenderer->VideoBypassesFramebuffer() ||
                                firstFrame);

  // Native Vulkan prepares the exact current slot after owner presentation flips or explicit
  // subtitle/configuration changes. Nested/unknown compatibility passes retain the same native
  // geometry observation as before; other backends keep their legacy overlay preparation.
  static_cast<void>(PrepareSubtitleContent(nativeOwnerExecution));

  ManageCaptures();
  ApplyPresentationTargetRetirementProgress();
}

bool CRenderManager::PreInit()
{
  CLog::Log(LOGINFO, "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_ENTER processThread={}",
            CServiceBroker::GetAppMessenger()->IsProcessThread());
  if (!IsPlaybackStartAllowed())
  {
    CLog::Log(LOGERROR, "CRenderManager::PreInit refused while terminal shutdown is incomplete");
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
              "reason=PLAYBACK_START_NOT_ALLOWED prepareEntered=0 createRendererAttempted=0");
    return false;
  }

  {
    std::unique_lock lock(m_statelock);
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_STATE_CHECK point=entry "
              "renderState={} terminalShutdownPending={} rendererPresent={}",
              static_cast<int>(m_renderState), m_terminalShutdownPending,
              m_pRenderer != nullptr);
    if (m_renderState != STATE_UNCONFIGURED)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=SUCCESS "
                "reason=ALREADY_INITIALIZED renderState={} rendererPresent={} "
                "prepareEntered=0 createRendererAttempted=0",
                static_cast<int>(m_renderState), m_pRenderer != nullptr);
      return true;
    }
  }

  const bool isProcessThread = CServiceBroker::GetAppMessenger()->IsProcessThread();
  if (!isProcessThread)
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_PREINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to preinit", __FUNCTION__);
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_OWNER_WAIT result=TIMEOUT "
                "timeoutMs=2000");
    }
  }

  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  {
    std::unique_lock lock(m_statelock);
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_STATE_CHECK point=after_owner_wait "
              "renderState={} terminalShutdownPending={} rendererPresent={}",
              static_cast<int>(m_renderState), m_terminalShutdownPending,
              m_pRenderer != nullptr);
    if (m_terminalShutdownPending)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
                "reason=TERMINAL_SHUTDOWN_PENDING renderState={} prepareEntered=0 "
                "createRendererAttempted=0",
                static_cast<int>(m_renderState));
      return false;
    }
    if (m_renderState != STATE_UNCONFIGURED)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=SUCCESS "
                "reason=ALREADY_INITIALIZED_AFTER_OWNER_WAIT renderState={} rendererPresent={} "
                "prepareEntered=0 createRendererAttempted=0",
                static_cast<int>(m_renderState), m_pRenderer != nullptr);
      return true;
    }
  }

  // Platform-native video admission must happen on the renderer lifecycle
  // owner before CreateRenderer(nullptr), but never while m_statelock is held.
  bool prepareVideoRendererEntered = false;
  bool createRendererAttempted = false;
  if (auto* winSystem = CServiceBroker::GetWinSystem(); winSystem)
  {
    prepareVideoRendererEntered = true;
    CLog::Log(LOGINFO, "VIDEOPLAYER-BOOTSTRAP phase=PREPARE_ENTER processThread={}",
              CServiceBroker::GetAppMessenger()->IsProcessThread());
    const bool prepared = winSystem->PrepareVideoRenderer(*this);
    CLog::Log(LOGINFO, "VIDEOPLAYER-BOOTSTRAP phase=PREPARE_RESULT result={}",
              prepared ? "SUCCESS" : "FAILED");
    if (!prepared)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
                "reason=PREPARE_VIDEO_RENDERER_REJECTED prepareEntered=1 "
                "createRendererAttempted=0");
      return false;
    }
  }
  else
  {
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=PREPARE_RESULT result=NOT_APPLICABLE "
              "reason=NO_WINDOW_SYSTEM");
  }

  std::unique_lock lock(m_statelock);
  if (m_terminalShutdownPending)
  {
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
              "reason=TERMINAL_SHUTDOWN_PENDING_AFTER_PREPARE renderState={} "
              "prepareEntered={} createRendererAttempted=0",
              static_cast<int>(m_renderState), prepareVideoRendererEntered);
    return false;
  }

  if (!m_pRenderer)
  {
    // Renderer construction may enter backend/GL/EGL code. Keep
    // lifecycle authority, but do not hold a manager state lock while
    // constructing the unpublished renderer.
    lock.unlock();

    createRendererAttempted = true;
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=BEFORE_CREATE_RENDERER buffer=null "
              "prepareEntered={}",
              prepareVideoRendererEntered);
    CBaseRenderer* renderer = CreateRenderer(nullptr);
    CLog::Log(LOGINFO,
              "VIDEOPLAYER-BOOTSTRAP phase=AFTER_CREATE_RENDERER candidatePresent={} "
              "candidate={}",
              renderer != nullptr, static_cast<void*>(renderer));

    lock.lock();

    // Revalidate before publishing. A terminal transition that became
    // visible while construction was in progress invalidates this
    // candidate.
    if (m_terminalShutdownPending)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
                "reason=TERMINAL_SHUTDOWN_PENDING_AFTER_RENDERER_CREATE "
                "candidatePresent={} prepareEntered={} createRendererAttempted=1",
                renderer != nullptr, prepareVideoRendererEntered);
      lock.unlock();
      delete renderer;
      return false;
    }

    if (!m_pRenderer && renderer)
    {
      // PreInit publishes a real renderer instance for GUI/direct work before
      // video Configure(). Bind its execution lifetime before the pointer is
      // observable so a later qualified request can never see an unbound
      // backend instance.
      const auto bind = PublishRendererExecutionLifetimeLocked(*renderer);
      if (bind.IsAccepted())
      {
        m_pRenderer = renderer;
        m_publishedRendererCapabilities.reset();
        renderer = nullptr;
      }
      else
      {
        CLog::Log(LOGERROR,
                  "CRenderManager::PreInit - renderer execution bind rejected generation={} "
                  "reason={}",
                  bind.generation, ToString(bind.status));
      }
    }

    if (renderer)
    {
      // Another publication won the revalidation race. Destroy the
      // unpublished candidate outside m_statelock.
      lock.unlock();
      delete renderer;
      lock.lock();
    }

    if (!m_pRenderer)
    {
      CLog::Log(LOGINFO,
                "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=FAILED "
                "reason=NO_PUBLISHED_RENDERER renderState={} candidateOrPublishedRenderer=0 "
                "prepareEntered={} createRendererAttempted=1",
                static_cast<int>(m_renderState), prepareVideoRendererEntered);
      return false;
    }
  }

  // Decoder pixel-format negotiation happens before video Configure(). Publish
  // the pre-init renderer's context-free capabilities now so ProcessInfo can
  // use renderer truth instead of a stale platform format table.
  CBaseRenderer* const preInitRenderer = m_pRenderer;
  lock.unlock();
  CRenderInfo preInitInfo = preInitRenderer->GetRenderInfo();
  m_playerPort->UpdateRenderInfo(preInitInfo);
  lock.lock();

  UpdateLatencyTweak();

  m_QueueSize = 2;
  m_QueueSkip = 0;
  {
    std::unique_lock presentLock(m_presentlock);
    m_presentstep = PRESENT_IDLE;
    m_bRenderGUI = true;
    m_acceptingPresentations = true;
    SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RUNNING);
  }

  m_initEvent.Set();
  CLog::Log(LOGINFO,
            "VIDEOPLAYER-BOOTSTRAP phase=PREINIT_RESULT result=SUCCESS "
            "reason=RENDERER_READY renderState={} rendererPresent=1 prepareEntered={} "
            "createRendererAttempted={}",
            static_cast<int>(m_renderState), prepareVideoRendererEntered,
            createRendererAttempted);
  return true;
}

bool CRenderManager::UnInit(ProducersQuiesced /*prerequisite*/)
{
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_UNINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to uninit", __FUNCTION__);
    }
  }

  // A previous close may have completed physical renderer retirement while the
  // platform still owns an activation deferral. Resume only its terminal output
  // handoff; never repeat renderer teardown or append another invalidation.
  {
    std::unique_lock stateLock(m_statelock);
    if (m_terminalRendererRetired)
    {
      stateLock.unlock();
      return FinishTerminalOutputDetach();
    }
  }

  constexpr size_t MAX_SHUTDOWN_ATTEMPTS = 101;
  constexpr auto SHUTDOWN_RETRY_INTERVAL = 10ms;
  std::vector<KODI::VIDEO::PresentationTargetUseCorrelation> videoTargetsToComplete;

  // CVideoPlayer closes shared output admission and joins producers before
  // calling UnInit(). Keep the RenderManager gate closed as the final edge.
  ClosePresentationAdmission();
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    m_terminalShutdownPending = true;
    m_renderState = STATE_UNCONFIGURED;
    m_bRenderGUI = false;
    m_publishedRendererCapabilities.reset();
  }

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  const bool preserveGuiTarget = winSystem && winSystem->PreservesPresentationTargetOnVideoDetach();
  if (!winSystem || !winSystem->UsesPlatformPresentationActivation())
  {
    // Legacy backends retire the active target on stop. Wayland EGL instead
    // retains the still-current physical GUI drawable, while cancelling a
    // video PREPARING target and draining the exact existing predecessor.
    // Platform-activated backends retain their existing owner path above.
    std::vector<KODI::VIDEO::PresentationTargetInstance> shutdownTargetRetirements;
    {
      std::unique_lock presentationLock(m_presentlock);
      const auto snapshot = m_presentationTargetAuthority.Snapshot();
      if (snapshot.preparing)
      {
        shutdownTargetRetirements.push_back(*snapshot.preparing);
        static_cast<void>(m_presentationTargetAuthority.MarkTerminal(
            snapshot.preparing->generation));
      }
      if (!preserveGuiTarget && snapshot.active &&
          m_presentationTargetAuthority.BeginRetirement(snapshot.active->generation) ==
              KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED)
      {
        shutdownTargetRetirements.push_back(*snapshot.active);
      }
      else if (snapshot.retiring)
      {
        shutdownTargetRetirements.push_back(*snapshot.retiring);
      }
    }
    for (const auto& target : shutdownTargetRetirements)
      RequestPresentationTargetRetirement(target);
  }

  const bool reconciled = ReconcileRendererShutdown(
      MAX_SHUTDOWN_ATTEMPTS,
      [](CBaseRenderer* renderer)
      {
        if (!renderer)
          return RendererFlushResult{};

        return renderer->FlushWithDisposition(
            {RenderFlushReason::SHUTDOWN});
      },
      [this]()
      {
        XbmcThreads::EndTime<> retryWait(SHUTDOWN_RETRY_INTERVAL);
        std::unique_lock lock(m_presentlock);
        m_presentevent.wait(lock, retryWait.GetTimeLeft());
        return true;
      });

  if (!reconciled)
  {
    CLog::LogF(LOGERROR,
               "renderer shutdown timed out with {} retiring generations; "
               "renderer retained for a later shutdown retry",
               CountSlots(RenderSlotState::RETIRING));
    m_initEvent.Set();
    return false;
  }

  // The application-lifetime transition service owns retirement progression. Before the video
  // participant detaches, transfer exact B3 terminality for its bound realization; a later
  // GUI-only successor must not depend on this RenderManager remaining alive.
  if (winSystem && (winSystem->UsesPlatformPresentationActivation() || preserveGuiTarget))
  {
    std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
    CBaseRenderer* renderer{nullptr};
    {
      std::unique_lock stateLock(m_statelock);
      renderer = m_pRenderer;
    }
    if (renderer)
    {
      const auto bindings = renderer->GetPresentationTargetRealizationBindings();
      for (const auto& exactBinding : bindings)
      {
        const auto* binding = &exactBinding;
        if (!binding->IsStructurallyValid())
          continue;
        const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity participant{
            binding->targetGeneration, binding->targetIdentity,
            renderer->GetRendererExecutionGeneration()};
        if (!participant.IsStructurallyValid())
        {
          CLog::Log(LOGERROR,
                    "presentation target video realization retirement has invalid participant "
                    "identity");
          m_initEvent.Set();
          return false;
        }
        m_outputTransitionService.RecordPresentationTargetRealization(participant);
        const auto terminality = renderer->RetirePresentationTargetRealizationForReplacement(
            binding->targetGeneration, binding->targetIdentity);
        if (!KODI::VIDEO::QualifyDisplacedPresentationTargetRealizationTerminality(
                terminality, binding->targetGeneration, binding->targetIdentity,
                participant.rendererExecutionGeneration))
        {
          CLog::Log(LOGERROR,
                    "presentation target video realization retirement is not terminal; "
                    "RenderManager detach deferred result={}",
                    static_cast<int>(terminality.status));
          m_initEvent.Set();
          return false;
        }
        m_outputTransitionService.RecordPresentationTargetRealizationTerminality(
            *terminality.terminality);
      }
    }
  }

  std::unique_lock lock(m_statelock);
  std::unique_lock lock2(m_presentlock);
  std::unique_lock lock3(m_datalock);

  // Exact physical ownership has already been reconciled. Detach
  // renderer publication while manager locks are authoritative, then
  // perform backend/GL teardown outside those locks.
  if (HasUnresolvedPhysicalOwnership())
  {
    m_renderState = STATE_UNCONFIGURED;
    m_bRenderGUI = false;
    m_initEvent.Set();
    return false;
  }

  CBaseRenderer* rendererToDelete = m_pRenderer;
  if (rendererToDelete)
    rendererToDelete->SetSemanticGeometryChangedCallback({});
  m_pRenderer = nullptr;
  m_activeRenderMethod = RENDER_METHOD_AUTO;
  m_publishedRendererCapabilities.reset();

  lock3.unlock();
  lock2.unlock();
  lock.unlock();

  m_overlays.UnInit();
  m_debugRenderer.Dispose();
  // No renderer is published across this boundary.
  // Revoke copied import capability before backend destruction.
  CRenderInfo detachedRenderInfo{};
  m_playerPort->UpdateRenderInfo(detachedRenderInfo);

  m_captureBlit.reset();

  delete rendererToDelete;

  lock.lock();
  lock2.lock();
  lock3.lock();

  // Backend destruction is the terminal ownership boundary. No producer or
  // codec output thread is alive when UnInit is called, so no handle can be
  // admitted after this reset.
  m_queued.clear();
  InvalidateAllBackendHandles();
  m_current = RenderFrameHandle::ReservedPresentation();
  m_past = {};
  for (auto& slot : m_slots)
  {
    if (slot.presentation && slot.presentation->targetUse &&
        slot.presentation->targetUse->IsValid())
    {
      const auto& target = *slot.presentation->targetUse;
      if (std::find(videoTargetsToComplete.begin(), videoTargetsToComplete.end(), target) ==
          videoTargetsToComplete.end())
        videoTargetsToComplete.push_back(target);
    }
    slot = {};
  }
  {
    const auto targets = m_presentationTargetAuthority.Snapshot();
    const auto appendTarget = [&videoTargetsToComplete](const auto& target)
    {
      if (!target)
        return;
      const KODI::VIDEO::PresentationTargetUseCorrelation correlation{
          target->generation, target->identity};
      if (correlation.IsValid() &&
          std::find(videoTargetsToComplete.begin(), videoTargetsToComplete.end(), correlation) ==
              videoTargetsToComplete.end())
        videoTargetsToComplete.push_back(correlation);
    };
    appendTarget(targets.active);
    appendTarget(targets.retiring);
  }
  for (const auto& target : videoTargetsToComplete)
    m_outputTransitionService.RecordPresentationTargetFrameReferencesComplete(
        target.targetGeneration, target.targetIdentity);
  m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();

  m_renderState = STATE_UNCONFIGURED;
  m_terminalRendererRetired = true;
  m_picture.Reset();
  m_bRenderGUI = false;

  lock3.unlock();
  lock2.unlock();
  lock.unlock();
  return FinishTerminalOutputDetach();
}

bool CRenderManager::FinishTerminalOutputDetach()
{
  using namespace KODI::VIDEO;
  auto* const winSystem = CServiceBroker::GetWinSystem();
  // The transition authority now outlives this video participant. Revoke its
  // exact video authorization explicitly before returning instead of relying
  // on CRenderManager destruction to erase the mailbox and authority. A
  // platform-owned drawable remains the canonical active output; legacy
  // backends retain their existing full coordinator-discard behavior.
  const auto invalidationMode =
      winSystem && winSystem->UsesPlatformPresentationActivation()
          ? KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT
          : KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR;
  {
    std::lock_guard authorityLock(m_outputAuthorityMutex);
    if (!m_terminalOutputInvalidationQueued)
    {
      const auto provenance = CurrentOutputInvalidationProvenance::Capture(
          m_outputAuthority.Coordinator());
      const auto result = m_outputAuthorizationMailbox.Invalidate(invalidationMode, provenance);
      if (result != CurrentOutputMailboxResult::INVALIDATED &&
          result != CurrentOutputMailboxResult::DEFERRED)
      {
        CLog::LogF(LOGERROR, "terminal video invalidation not admitted: status={}",
                   static_cast<int>(result));
        m_initEvent.Set();
        return false;
      }
      m_terminalOutputInvalidationQueued = true;
    }
    if (m_outputAuthorizationMailbox.ActivationDeferred())
    {
      m_initEvent.Set();
      return false;
    }
  }
  DrainOutputAuthorizationMailbox();
  // The mailbox deferral can end at logical cancellation, before the exact
  // platform activation ticket is released. Keep this terminal participant
  // attached until that independent retirement obligation completes. Do not
  // call into the platform while holding manager locks or wait inside UnInit.
  if (winSystem && !winSystem->IsTerminalVideoOutputDetachReady(*this))
  {
    m_initEvent.Set();
    return false;
  }
  {
    std::lock_guard authorityLock(m_outputAuthorityMutex);
    if (m_outputAuthorizationMailbox.ActivationDeferred() ||
        !m_outputAuthorizationMailbox.Empty() || m_outputAuthority.CurrentCommand())
    {
      m_initEvent.Set();
      return false;
    }
    m_terminalOutputInvalidationQueued = false;
  }
  {
    std::unique_lock stateLock(m_statelock);
    // The exact handoff proof queried by the platform requires terminal state.
    // No new playback can be admitted on the application owner until detach returns.
    m_terminalShutdownPending = false;
    m_terminalRendererRetired = false;
  }

  // The window system holds a non-owning RenderManager reference published during video
  // renderer admission. Revoke that exact borrow at the manager-owned terminal boundary: all
  // producer and physical ownership is reconciled, renderer video authorization has been
  // invalidated and drained, and this RenderManager is still alive. Platform detach can now
  // stage the still-active physical GUI baseline against the cleared video coordinator; doing
  // this before the invalidation above is rejected because the old video coordinator still owns
  // its active transaction.
  //
  // Do not put this in the renderer destructor: renderer instances can be destroyed/replaced
  // while the same RenderManager remains authoritative.
  if (auto* winSystem = CServiceBroker::GetWinSystem())
    winSystem->DetachVideoRenderManager(*this);

  m_initEvent.Set();
  return true;
}

bool CRenderManager::CanRetryTerminalOutputDetach() const
{
  std::unique_lock stateLock(m_statelock);
  if (!m_terminalShutdownPending || !m_terminalRendererRetired)
    return false;
  std::unique_lock authorityLock(m_outputAuthorityMutex);
  return !m_outputAuthorizationMailbox.ActivationDeferred();
}

CRenderManager::ShutdownPhysicalOwnershipScan
CRenderManager::ScanShutdownPhysicalOwnershipLocked() const
{
  ShutdownPhysicalOwnershipScan scan;

  // Slot zero is permanently reserved. Every other physical storage slot is
  // inspected even when it is outside the currently configured queue.
  for (size_t index = 1; index < m_slots.size(); ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    const RenderFrameHandle backendHandle = m_backendHandles[index];

    const bool slotUnresolved =
        slot.state != RenderSlotState::FREE &&
        slot.state != RenderSlotState::UNAVAILABLE;
    const bool backendUnresolved = backendHandle.HasGeneration();

    if (!slotUnresolved && !backendUnresolved)
      continue;

    ++scan.unresolvedCount;

    // Reconfiguration is required to physically reconcile old lifetimes
    // before publishing a new queue size. Ownership beyond the current pool is
    // therefore corruption/evidence, not presentation or release authority.
    if (index >= static_cast<size_t>(m_QueueSize))
    {
      ++scan.outOfConfiguredPoolCount;
      continue;
    }

    if (slot.state != RenderSlotState::RETIRING ||
        !slot.presentation.has_value())
    {
      if (backendUnresolved)
        ++scan.orphanBackendHandleCount;
      else
        ++scan.invalidRetiringRecordCount;
      continue;
    }

    const PresentationFrame& retiringFrame = *slot.presentation;
    const RenderFrameHandle& handle = retiringFrame.handle;

    if (!handle.QueueIndexValid(m_QueueSize) ||
        !handle.HasGeneration() ||
        handle.index != static_cast<int>(index))
    {
      ++scan.invalidRetiringRecordCount;
      continue;
    }

    // Backend-retained ownership requires exact backend generation agreement.
    // Caller-retained ownership is valid precisely without a backend handle;
    // a backend generation in that state is contradictory ownership evidence.
    if (retiringFrame.submissionDisposition ==
        RendererSubmissionDisposition::BACKEND_RETAINED)
    {
      if (backendHandle != handle)
      {
        ++scan.invalidRetiringRecordCount;
        continue;
      }
    }
    else if (backendUnresolved)
    {
      ++scan.invalidRetiringRecordCount;
      continue;
    }

    if (slot.retirementNotificationPending ||
        slot.physicallyCompletedGeneration == handle.generation ||
        retiringFrame.submissionDisposition !=
            RendererSubmissionDisposition::BACKEND_RETAINED)
    {
      ++scan.deferredCount;
      continue;
    }

    if (HasCurrentCandidateInputRetentionLeaseLocked(retiringFrame))
    {
      ++scan.deferredCount;
      continue;
    }

    ++scan.actionableCount;
    scan.backendReleaseCandidates.emplace_back(retiringFrame);
  }

  return scan;
}

bool CRenderManager::ReconcileRendererShutdown(
    size_t maxAttempts,
    const std::function<RendererFlushResult(CBaseRenderer*)>& flush,
    const std::function<bool()>& waitForRetry)
{
  if (maxAttempts == 0)
    return false;

  // Keep renderer lifetime stable while shutdown retirement is prepared,
  // notified, and physically reconciled.
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  const RenderFlushRequest request{RenderFlushReason::SHUTDOWN};

  CBaseRenderer* renderer{nullptr};
  std::optional<AuthorityRevocationSnapshot> revocation;

  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    std::unique_lock dataLock(m_datalock);

    // Logical shutdown happens once, before the first backend flush/poll.
    // Every affected exact lifetime is removed from presentation authority
    // and remains RETIRING until qualified physical completion arrives.
    revocation = PrepareRendererFlushLocked(request);
    renderer = m_pRenderer;
  }

  // Retirement notification is an external renderer operation and must not
  // run while any manager state/presentation/data lock is held.
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation, renderer);

  // Shutdown can begin after the normal render loop has stopped draining
  // notifications. Deliver any pre-existing RETIRING notifications before
  // the first backend flush so exact physical completion is not left blocked
  // behind an undelivered retirement acknowledgement.
  DrainRendererRetirementNotifications(renderer);

  for (size_t attempt = 0; attempt < maxAttempts; ++attempt)
  {
    // Poll exact backend/completion evidence before attempting physical
    // release. Standalone libplacebo deliberately does not manufacture
    // per-slot RELEASED flush dispositions.
    const RendererFlushResult result = flush(renderer);

    std::vector<PresentationFrame> backendReleaseCandidates;

    {
      std::unique_lock stateLock(m_statelock);
      std::unique_lock presentationLock(m_presentlock);
      std::unique_lock dataLock(m_datalock);

      CompleteRetiringFramesFromFlushResult(result);

      if (!HasUnresolvedPhysicalOwnership())
        return true;

      // FrameMove no longer runs during terminal shutdown. Inspect the same
      // fixed physical domain used by unresolved-ownership detection, while
      // keeping release authority restricted to exact current-pool RETIRING
      // generations. Out-of-pool/orphan records remain unresolved evidence.
      const ShutdownPhysicalOwnershipScan shutdownOwnership =
          ScanShutdownPhysicalOwnershipLocked();
      backendReleaseCandidates = shutdownOwnership.backendReleaseCandidates;

      if (shutdownOwnership.outOfConfiguredPoolCount != 0 ||
          shutdownOwnership.orphanBackendHandleCount != 0 ||
          shutdownOwnership.invalidRetiringRecordCount != 0)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR,
            "FRAMEOWNER shutdown physical-domain classification "
            "unresolved={} actionable={} deferred={} outOfConfiguredPool={} "
            "orphanBackend={} invalidRetiring={}",
            shutdownOwnership.unresolvedCount, shutdownOwnership.actionableCount,
            shutdownOwnership.deferredCount, shutdownOwnership.outOfConfiguredPoolCount,
            shutdownOwnership.orphanBackendHandleCount,
            shutdownOwnership.invalidRetiringRecordCount);
      }
    }

    // Renderer release is an external operation. Keep renderer lifetime
    // stable through lifecycleLock but hold no manager state locks here.
    for (const PresentationFrame& frame : backendReleaseCandidates)
    {
      bool releaseAuthorized{false};

      {
        std::unique_lock presentationLock(m_presentlock);

        const auto current =
          GetSlotPresentation(frame.handle, RenderSlotState::RETIRING);

        if (current.has_value() &&
          current->handle == frame.handle &&
          current->identity.epoch == frame.identity.epoch &&
          current->identity.sequence == frame.identity.sequence &&
          current->identity.timelineGeneration ==
              frame.identity.timelineGeneration &&
          !HasCurrentCandidateInputRetentionLeaseLocked(*current) &&
          !m_slots[frame.handle.index].retirementNotificationPending &&
          m_slots[frame.handle.index].physicallyCompletedGeneration !=
              frame.handle.generation &&
          m_backendHandles[frame.handle.index] == frame.handle)
        {
          releaseAuthorized = true;
        }
      }

      if (!releaseAuthorized)
        continue;

      const RendererReleaseStatus releaseStatus =
        renderer ? renderer->TryReleaseBuffer(frame.handle)
                   : RendererReleaseStatus::BACKEND_ERROR;

      {
        std::unique_lock presentationLock(m_presentlock);

        const auto current =
          GetSlotPresentation(frame.handle, RenderSlotState::RETIRING);

        if (!current.has_value() ||
          current->handle != frame.handle ||
          current->identity.epoch != frame.identity.epoch ||
          current->identity.sequence != frame.identity.sequence ||
          current->identity.timelineGeneration !=
              frame.identity.timelineGeneration ||
          m_backendHandles[frame.handle.index] != frame.handle)
        {
          KODI_VIDEO_DIAGNOSTIC_LOGF(
              LOGDEBUG, "FRAMEOWNER shutdown ignoring stale backend release result handle={}",
              frame.handle.ToString());
          continue;
        }

        RenderSlotRecord& slot = m_slots[frame.handle.index];

        static_cast<void>(RecordRetirementReleasePollLocked(
          *current, releaseStatus, std::chrono::steady_clock::now()));

        const auto logRelease = [&](int level, const char* action)
        {
          KODI_VIDEO_DIAGNOSTIC_LOG(
              level,
              "FRAMEOWNER lifecycle operation=terminal-release handle={} "
              "identity={}:{}:{} state={} retirementReason={} "
              "rendererGeneration={} releaseResult={} action={}",
              frame.handle.ToString(), current->identity.epoch, current->identity.sequence,
              current->identity.timelineGeneration, RenderSlotStateName(slot.state),
              RetirementReasonName(slot.retirementReason), current->colorPolicy.rendererGeneration,
              RendererReleaseStatusName(releaseStatus), action);
        };

        switch (releaseStatus)
        {
          case RendererReleaseStatus::PENDING:
          case RendererReleaseStatus::PENDING_OPERATION:
            if (!slot.retirePendingLogged)
            {
              logRelease(LOGDEBUG, "retain");
              slot.retirePendingLogged = true;
            }
            break;

          case RendererReleaseStatus::RELEASED:
          {
            // FREE clears persistent retirement metadata. Snapshot the exact
            // lifetime reason before terminalization so shutdown evidence keeps
            // the cause that governed this retiring generation.
            const RendererRetirementReason retirementReason = slot.retirementReason;
            const bool terminalized =
                ReleaseRetiringFrame(*current, "shutdown-backend-released");
            KODI_VIDEO_DIAGNOSTIC_LOG(
                terminalized ? LOGDEBUG : LOGERROR,
                "FRAMEOWNER lifecycle operation=terminal-release handle={} "
                "identity={}:{}:{} state={} retirementReason={} "
                "rendererGeneration={} backendReleaseResult=RELEASED "
                "rmTerminalization={}",
                frame.handle.ToString(), current->identity.epoch, current->identity.sequence,
                current->identity.timelineGeneration,
                terminalized ? "FREE" : RenderSlotStateName(slot.state),
                RetirementReasonName(retirementReason), current->colorPolicy.rendererGeneration,
                terminalized ? "SUCCESS" : "FAILURE");
            break;
          }

          case RendererReleaseStatus::STALE_HANDLE:
          case RendererReleaseStatus::INVALID_HANDLE:
          case RendererReleaseStatus::SYNC_ERROR:
          case RendererReleaseStatus::BACKEND_ERROR:
            logRelease(LOGERROR, "retain");
            break;
        }
      }
    }

    {
      std::unique_lock stateLock(m_statelock);
      std::unique_lock presentationLock(m_presentlock);
      std::unique_lock dataLock(m_datalock);

      if (!HasUnresolvedPhysicalOwnership())
        return true;
    }

    if (attempt + 1 == maxAttempts || !waitForRetry())
      break;
  }

  RendererPhysicalOwnershipCensus rendererCensus;
  if (renderer)
    rendererCensus = renderer->GetPhysicalOwnershipCensus();

  PhysicalOwnershipCensus census;
  {
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    std::unique_lock dataLock(m_datalock);
    census = BuildPhysicalOwnershipCensusLocked(rendererCensus);
  }
  LogPhysicalOwnershipCensus("shutdown-reconcile-exhausted", census);

  return false;
}

bool CRenderManager::IsPlaybackStartAllowed() const
{
  std::unique_lock lock(m_statelock);
  return !m_terminalShutdownPending;
}

CRenderManager::PhysicalOwnershipCensus CRenderManager::BuildPhysicalOwnershipCensusLocked(
    const RendererPhysicalOwnershipCensus& rendererCensus) const
{
  PhysicalOwnershipCensus census;
  census.renderer = rendererCensus;
  census.rendererUnresolved = rendererCensus.HasUnresolved();

  for (size_t index = 1; index < m_slots.size(); ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    const RenderFrameHandle backendHandle = m_backendHandles[index];
    const bool slotUnresolved =
        slot.state != RenderSlotState::FREE &&
        slot.state != RenderSlotState::UNAVAILABLE;
    const bool backendUnresolved = backendHandle.HasGeneration();

    if (!slotUnresolved && !backendUnresolved)
      continue;

    RenderManagerPhysicalSlotDiagnostic diagnostic;
    diagnostic.index = index;
    diagnostic.state = slot.state;
    diagnostic.presentation = slot.presentation;
    diagnostic.backendHandle = backendHandle;
    diagnostic.insideConfiguredQueue =
        index < static_cast<size_t>(m_QueueSize);
    diagnostic.backendMatchesPresentation =
        slot.presentation.has_value() &&
        backendHandle == slot.presentation->handle;
    diagnostic.retirementReason = slot.retirementReason;
    diagnostic.retirementNotificationPending =
        slot.retirementNotificationPending;
    diagnostic.physicallyCompletedGeneration =
        slot.physicallyCompletedGeneration;
    diagnostic.lastReleaseStatus = slot.lastReleaseStatus;
    diagnostic.hasReleaseStatus = slot.hasReleaseStatus;

    if (slot.presentation)
    {
      const RenderFrameHandle handle = slot.presentation->handle;
      diagnostic.queuedMember =
          std::find(m_queued.begin(), m_queued.end(), handle) != m_queued.end();
      diagnostic.currentMember = m_current == handle;
      diagnostic.pastMember = m_past == handle;
    }

    census.managerSlots.emplace_back(std::move(diagnostic));
  }

  census.managerUnresolvedCount = census.managerSlots.size();
  census.managerUnresolved = census.managerUnresolvedCount != 0;
  return census;
}

void CRenderManager::LogPhysicalOwnershipCensus(
    const char* reason,
    const PhysicalOwnershipCensus& census) const
{
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGERROR,
      "FRAMEOWNER physical-ownership-census reason={} queueSize={} slotCapacity={} "
      "managerUnresolved={} managerUnresolvedCount={} rendererSupported={} "
      "rendererAvailable={} rendererExecutionGeneration={} rendererUnresolved={} "
      "rendererSlotCount={} targetPresent={} targetLifecycle={} targetBorrows={} "
      "targetOutstandingUses={} targetPendingPresenterUses={} targetRenderUses={} "
      "targetHasCurrentContent={} targetContentLifecycle={} targetContentCompletion={} "
      "completionPresent={} completionCapacity={} completionActive={} "
      "completionAttachedPending={} completionContained={}",
      reason, m_QueueSize, m_slots.size(), census.managerUnresolved, census.managerUnresolvedCount,
      census.renderer.supported, census.renderer.available,
      census.renderer.rendererExecutionGeneration, census.rendererUnresolved,
      census.renderer.slots.size(), census.renderer.target.present,
      census.renderer.target.lifecycle, census.renderer.target.borrowCount,
      census.renderer.target.outstandingUseCount, census.renderer.target.pendingPresenterUseCount,
      census.renderer.target.renderUseRecordCount, census.renderer.target.hasCurrentContent,
      census.renderer.target.currentContentLifecycle,
      census.renderer.target.currentContentPhysicalCompletion, census.renderer.completion.present,
      census.renderer.completion.capacity, census.renderer.completion.activeReservations,
      census.renderer.completion.attachedPending, census.renderer.completion.contained);

  for (const auto& diagnostic : census.managerSlots)
  {
    const RenderFrameHandle presentationHandle =
        diagnostic.presentation ? diagnostic.presentation->handle
                                : RenderFrameHandle{};
    const VideoPictureIdentity identity =
        diagnostic.presentation ? diagnostic.presentation->identity
                                : VideoPictureIdentity{};
    const int submissionDisposition =
        diagnostic.presentation
            ? static_cast<int>(diagnostic.presentation->submissionDisposition)
            : -1;

    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "FRAMEOWNER physical-ownership-census-manager reason={} index={} "
        "insideConfiguredQueue={} state={} presentationPresent={} "
        "presentationHandle={} identity={}:{}:{} submissionDisposition={} "
        "backendHandle={} backendMatchesPresentation={} retirementReason={} "
        "retirementNotificationPending={} physicallyCompletedGeneration={} "
        "hasReleaseStatus={} lastReleaseStatus={} queuedMember={} "
        "currentMember={} pastMember={}",
        reason, diagnostic.index, diagnostic.insideConfiguredQueue,
        RenderSlotStateName(diagnostic.state), diagnostic.presentation.has_value(),
        presentationHandle.ToString(), identity.epoch, identity.sequence,
        identity.timelineGeneration, submissionDisposition, diagnostic.backendHandle.ToString(),
        diagnostic.backendMatchesPresentation, RetirementReasonName(diagnostic.retirementReason),
        diagnostic.retirementNotificationPending, diagnostic.physicallyCompletedGeneration,
        diagnostic.hasReleaseStatus, RendererReleaseStatusName(diagnostic.lastReleaseStatus),
        diagnostic.queuedMember, diagnostic.currentMember, diagnostic.pastMember);
  }

  for (const auto& slot : census.renderer.slots)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "FRAMEOWNER physical-ownership-census-renderer reason={} slot={} generation={} "
        "state={} identity={}:{}:{} primaryHandle={} contextGeneration={} "
        "resourceCount={}",
        reason, slot.slotIndex, slot.slotGeneration, slot.state, slot.presentationIdentity.epoch,
        slot.presentationIdentity.sequence, slot.presentationIdentity.timelineGeneration,
        slot.primaryHandle.ToString(), slot.contextGeneration, slot.resources.size());

    for (const auto& resource : slot.resources)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "FRAMEOWNER physical-ownership-census-renderer-resource reason={} "
          "slot={} generation={} role={} state={} hasPrimaryHandle={} "
          "primaryHandle={} auxiliaryResourceId={} auxiliaryLifetimeGeneration={} "
          "outstandingWork={} renderWork={} importedImages={} hasImporter={} "
          "importerKind={} activeBorrows={} retirementRequested={}",
          reason, slot.slotIndex, slot.slotGeneration, resource.role, resource.state,
          resource.hasPrimaryHandle, resource.primaryHandle.ToString(),
          resource.auxiliaryResourceId, resource.auxiliaryLifetimeGeneration,
          resource.outstandingWorkCount, resource.renderWorkCount, resource.importedImageCount,
          resource.hasImporter, resource.importerKind, resource.activeBorrows,
          resource.retirementRequested);
    }
  }
}

bool CRenderManager::HasUnresolvedPhysicalOwnership() const
{
  for (size_t index = 1; index < m_slots.size(); ++index)
  {
    if (m_slots[index].state != RenderSlotState::FREE &&
        m_slots[index].state != RenderSlotState::UNAVAILABLE)
    {
      return true;
    }

    if (m_backendHandles[index].HasGeneration())
      return true;
  }

  return false;
}

bool CRenderManager::Flush(bool wait, const RenderFlushRequest& request)
{
  if (!m_pRenderer)
  {
    std::optional<AuthorityRevocationSnapshot> revocation;
    {
      std::unique_lock lock(m_presentlock);
      revocation = PrepareRendererFlushLocked(request);
    }
    if (revocation)
      ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
    return true;
  }

  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    CLog::Log(LOGDEBUG, "{} - flushing renderer", __FUNCTION__);

    std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
    CBaseRenderer* renderer{nullptr};
    std::optional<AuthorityRevocationSnapshot> revocation;
    const bool preparedRequest = request.preparedExecution != nullptr;
    uint64_t preparedRendererGeneration{0};

    if (preparedRequest)
    {
      const auto prepared = std::static_pointer_cast<PreparedRendererFlush>(
          request.preparedExecution);
      if (!prepared)
        return false;
      preparedRendererGeneration = prepared->rendererExecutionGeneration;
      {
        std::unique_lock stateLock(m_statelock);
        renderer = m_pRenderer;
        if (!IsPreparedRendererExecutionCurrent(preparedRendererGeneration,
                                                 m_rendererExecutionGeneration))
        {
          return false;
        }
      }
      revocation = prepared->revocation;
    }

    {
#ifndef TARGET_WINDOWS
      // fix deadlock on Windows only when is enabled 'Sync playback to display'
      CSingleExit exitlock(CServiceBroker::GetWinSystem()->GetGfxContext());
#endif

      std::unique_lock stateLock(m_statelock);
      std::unique_lock presentationLock(m_presentlock);
      std::unique_lock dataLock(m_datalock);

      if (!renderer)
        renderer = m_pRenderer;
      if (renderer && !preparedRequest)
      {
        // Revoke presentation authority before any external helper or
        // backend operation. Exact affected lifetimes remain RETIRING
        // until generation-qualified physical completion is observed.
        revocation = PrepareRendererFlushLocked(request);
      }
    }

    if (renderer)
    {
      // Overlay flushing may release GL/GLES-backed cached overlays and
      // acquires the overlay renderer's own lock. Debug subtitle flushing
      // is auxiliary renderer work. Neither belongs under authoritative
      // RenderManager locks.
      m_overlays.Flush();
      NotifyOwnerMediaMaintenance();
      m_debugRenderer.Flush();

      // Renderer lifetime remains stable through lifecycleLock, while
      // no RenderManager state, presentation, or data lock is held.
      if (revocation)
        ExecuteAuthorityRevocationFanoutUnlocked(*revocation, renderer);

      const RendererFlushResult flushResult =
          renderer->FlushWithDisposition(request);

      CLog::LogF(LOGDEBUG,
                 "FLUSHRESULT buffersPreserved={} gpuIdle={} backendError={} slots={}",
                 flushResult.buffersPreserved, flushResult.gpuIdle,
                 flushResult.backendError, flushResult.slots.size());

      for (const auto& slot : flushResult.slots)
      {
        CLog::LogF(
            LOGDEBUG,
            "FLUSHSLOT index={} generation={} buffer={} texture={} mapping={} "
            "releaseStatus={} asyncRetirement={}",
            slot.index, slot.generation, slot.bufferPreserved,
            slot.texturePreserved, slot.mappingPreserved,
            static_cast<int>(slot.releaseStatus),
            slot.asynchronousRetirementAccepted);
      }

      CLog::LogF(LOGDEBUG, "FLUSHREQUEST reason={} reuse={}",
                 static_cast<int>(request.reason),
                 request.AllowsBufferReuse());

      // Commit only exact completion evidence after the renderer
      // operation has returned.
      std::unique_lock stateLock(m_statelock);
      std::unique_lock presentationLock(m_presentlock);
      std::unique_lock dataLock(m_datalock);

      CompleteRetiringFramesFromFlushResult(flushResult);
    }
  }
  else
  {
    uint64_t requestId = m_nextFlushRequestId.fetch_add(1, std::memory_order_relaxed);
    if (requestId == 0)
      requestId = m_nextFlushRequestId.fetch_add(1, std::memory_order_relaxed);

    auto transaction = std::make_shared<RenderFlushTransaction>(requestId, request);

    KODI::MESSAGING::ThreadMessage message{
        TMSG_RENDERER_FLUSH, static_cast<int>(request.reason), -1, nullptr};
    message.sharedPayload = transaction;

    CServiceBroker::GetAppMessenger()->PostMsg(std::move(message));

    if (wait && !transaction->Wait(1000ms))
    {
      CLog::LogF(LOGERROR, "timed out waiting for renderer flush request {} reason={}",
                 transaction->RequestId(), static_cast<int>(request.reason));
      return false;
    }

    if (wait && (!transaction->IsComplete() || !transaction->Succeeded()))
    {
      CLog::LogF(LOGERROR, "renderer flush request {} completed unsuccessfully",
                 transaction->RequestId());
      return false;
    }
  }

  return true;
}

void CRenderManager::PublishSourceLifetimeAuthorityLocked(
    CBaseRenderer* renderer,
    const VideoSourceLifetimeIdentity& lifetime,
    std::string_view event,
    std::string_view reason)
{
  const auto previous = m_sourceLifetimeAuthority;
  if (previous == lifetime)
    return;

  m_sourceLifetimeAuthority = lifetime;
  ++m_sourceLifetimeAuthorityGeneration;
  if (m_sourceLifetimeAuthorityGeneration == 0)
    ++m_sourceLifetimeAuthorityGeneration;

  if (renderer)
    renderer->SetCurrentSourceLifetimeAuthority(lifetime);

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "VIDEO-LIFETIME-AUTHORITY event={} reason={} oldEpoch={} oldTimeline={} "
      "newEpoch={} newTimeline={} generation={} propagated={}",
      event, reason, previous.epoch, previous.timelineGeneration, lifetime.epoch,
      lifetime.timelineGeneration, m_sourceLifetimeAuthorityGeneration, renderer != nullptr);
}

void CRenderManager::UpdateSourceLifetimeTimeline(uint64_t timelineGeneration,
                                                  std::string_view reason)
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  CBaseRenderer* renderer{nullptr};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
  }

  PublishSourceLifetimeAuthorityLocked(
      renderer, {m_sourceLifetimeAuthority.epoch, timelineGeneration}, "INVALIDATE", reason);
}

void CRenderManager::UpdateSourceLifetimeEpoch(uint32_t epoch, std::string_view reason)
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  CBaseRenderer* renderer{nullptr};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
  }

  PublishSourceLifetimeAuthorityLocked(
      renderer, {epoch, m_dvdClock.GetTimelineGeneration()}, "REFRESH", reason);
}

bool CRenderManager::PrepareRendererFlushForAsyncExecution(const RenderFlushRequest& request)
{
  if (request.reason != RenderFlushReason::TIMELINE_INVALIDATION ||
      request.preparedExecution)
    return false;

  auto prepared = std::make_shared<PreparedRendererFlush>();
  prepared->request = request;
  {
    std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
    std::unique_lock stateLock(m_statelock);
    std::unique_lock presentationLock(m_presentlock);
    prepared->rendererExecutionGeneration = m_rendererExecutionGeneration;
    prepared->revocation = PrepareRendererFlushLocked(request);
  }

  RenderFlushRequest queuedRequest = request;
  queuedRequest.preparedExecution = prepared;
  uint64_t requestId = m_nextFlushRequestId.fetch_add(1, std::memory_order_relaxed);
  if (requestId == 0)
    requestId = m_nextFlushRequestId.fetch_add(1, std::memory_order_relaxed);

  auto transaction = std::make_shared<RenderFlushTransaction>(requestId, queuedRequest);
  KODI::MESSAGING::ThreadMessage message{
      TMSG_RENDERER_FLUSH, static_cast<int>(request.reason), -1, nullptr};
  message.sharedPayload = transaction;
  CServiceBroker::GetAppMessenger()->PostMsg(std::move(message));
  return true;
}

CBaseRenderer* CRenderManager::CreateRenderer(CVideoBuffer* buffer,
                                              std::string* rendererIdOut)
{
  if (rendererIdOut)
    rendererIdOut->clear();

  if (!ValidateRendererLifecycleThread())
  {
    CLog::LogF(LOGERROR, "renderer creation rejected from a non-owner thread");
    return nullptr;
  }

  CLog::Log(LOGDEBUG, "VIDEORENDER: CreateRenderer buffer={} type={}", static_cast<void*>(buffer),
            buffer ? typeid(*buffer).name() : "null");

  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const int renderMethod =
      settingsComponent->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
  const auto advancedSettings = settingsComponent->GetAdvancedSettings();
  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(
      renderMethod,
      advancedSettings && advancedSettings->m_videoUseStandaloneLibplaceboRenderer);
  const auto requestedRendererId =
      VIDEOPLAYER::CRendererFactory::RendererId(selection.selection);

  CLog::Log(LOGINFO,
            "VIDEORENDER: deterministic selection renderMethod={} mode={} origin={} requested='{}'",
            renderMethod, VIDEOPLAYER::ToString(selection.selection),
            VIDEOPLAYER::ToString(selection.origin), requestedRendererId);

  std::string selectedRendererId;
  CBaseRenderer* renderer =
      VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, buffer,
                                                     m_rendererCreationContext,
                                                     &selectedRendererId);
  if (renderer)
  {
    if (rendererIdOut && !selectedRendererId.empty())
      *rendererIdOut = selectedRendererId;
    CLog::Log(LOGINFO, "VIDEORENDER: selected renderer '{}' mode={} origin={}", selectedRendererId,
              VIDEOPLAYER::ToString(selection.selection), VIDEOPLAYER::ToString(selection.origin));
  }
  else
    CLog::Log(LOGERROR,
              "VIDEORENDER: renderer selection unavailable mode={} origin={} requested='{}'",
              VIDEOPLAYER::ToString(selection.selection),
              VIDEOPLAYER::ToString(selection.origin), requestedRendererId);

  return renderer;
}

bool CRenderManager::DeleteRenderer()
{
  return DeleteRendererWithLifecycleAuthority(
      CServiceBroker::GetAppMessenger()->IsProcessThread());
}

bool CRenderManager::DeleteRendererWithLifecycleAuthority(bool isProcessThread)
{
  if (!RendererLifecycleMutationAllowed(isProcessThread))
  {
    CLog::LogF(LOGERROR, "renderer deletion rejected from a non-owner thread");
    return false;
  }

  if (HasUnresolvedPhysicalOwnership())
  {
    CLog::LogF(LOGERROR, "renderer deletion refused with {} retiring generations",
               CountSlots(RenderSlotState::RETIRING));
    return false;
  }

  CBaseRenderer* rendererToDelete{nullptr};
  {
    std::unique_lock lock(m_statelock);
    rendererToDelete = m_pRenderer;
    if (rendererToDelete)
      rendererToDelete->SetSemanticGeometryChangedCallback({});
    m_pRenderer = nullptr;
    m_publishedRendererCapabilities.reset();
    m_activeRenderMethod = RENDER_METHOD_AUTO;
  }

  if (rendererToDelete)
  {
    CLog::Log(LOGDEBUG, "{} - deleting renderer", __FUNCTION__);
    delete rendererToDelete;
  }

  return true;
}

unsigned int CRenderManager::AllocRenderCapture()
{
  if (m_pRenderer)
  {
    CRenderCapture* capture = m_pRenderer->GetRenderCapture();
    if (capture)
    {
      std::unique_lock lock(m_captCritSect);
      m_captures[m_nextCaptureId] = capture;
      return m_nextCaptureId++;
    }
  }
  return m_nextCaptureId;
}

void CRenderManager::ReleaseRenderCapture(unsigned int captureId)
{
  bool released{false};
  {
    std::unique_lock lock(m_captCritSect);
    const auto it = m_captures.find(captureId);
    if (it != m_captures.end())
    {
      it->second->SetState(CAPTURESTATE_NEEDSDELETE);
      released = true;
    }
  }
  if (released)
    NotifyOwnerMediaMaintenance();
}

void CRenderManager::StartRenderCapture(unsigned int captureId,
                                        unsigned int width,
                                        unsigned int height,
                                        int flags)
{
  std::unique_lock lock(m_captCritSect);
  const auto it = m_captures.find(captureId);
  if (it == m_captures.end())
  {
    CLog::Log(LOGERROR, "CRenderManager::Capture - unknown capture id: {}", captureId);
    return;
  }

  CRenderCapture* capture = it->second;
  capture->SetState(CAPTURESTATE_NEEDSRENDER);
  capture->SetUserState(CAPTURESTATE_WORKING);
  capture->SetWidth(width);
  capture->SetHeight(height);
  capture->SetFlags(flags);
  capture->GetEvent().Reset();

  if (CServiceBroker::GetAppMessenger()->IsProcessThread() &&
      (flags & CAPTUREFLAG_IMMEDIATELY))
  {
    RenderCapture(capture);
    capture->SetUserState(capture->GetState());
    capture->GetEvent().Set();
  }
  m_hasCaptures.store(!m_captures.empty(), std::memory_order_release);
  lock.unlock();
  NotifyOwnerMediaMaintenance();
}

bool CRenderManager::RenderCaptureGetPixels(unsigned int captureId,
                                            unsigned int millis,
                                            uint8_t* buffer,
                                            unsigned int size)
{
  std::unique_lock lock(m_captCritSect);
  const auto it = m_captures.find(captureId);
  if (it == m_captures.end())
    return false;

  ++m_captureWaitCounter;
  if (!millis)
    millis = 1000;
  {
    CSingleExit exitlock(m_captCritSect);
    if (!it->second->GetEvent().Wait(std::chrono::milliseconds(millis)))
    {
      --m_captureWaitCounter;
      return false;
    }
  }
  --m_captureWaitCounter;
  if (it->second->GetUserState() != CAPTURESTATE_DONE)
    return false;

  const unsigned int sourceSize = it->second->GetWidth() * it->second->GetHeight() * 4;
  memcpy(buffer, it->second->GetPixels(), std::min(sourceSize, size));
  return true;
}

void CRenderManager::ManageCaptures()
{
  if (!m_hasCaptures.load(std::memory_order_acquire))
    return;

  std::unique_lock lock(m_captCritSect);
  if (!m_hasCaptures.load(std::memory_order_acquire))
    return;

  auto it = m_captures.begin();
  while (it != m_captures.end())
  {
    CRenderCapture* capture = it->second;
    if (capture->GetState() == CAPTURESTATE_NEEDSDELETE)
    {
      delete capture;
      it = m_captures.erase(it);
      continue;
    }
    if (capture->GetState() == CAPTURESTATE_NEEDSRENDER)
      RenderCapture(capture);
    else if (capture->GetState() == CAPTURESTATE_NEEDSREADOUT)
      capture->ReadOut();

    if (capture->GetState() == CAPTURESTATE_DONE || capture->GetState() == CAPTURESTATE_FAILED)
    {
      capture->SetUserState(capture->GetState());
      capture->GetEvent().Set();
      if (capture->GetFlags() & CAPTUREFLAG_CONTINUOUS)
      {
        capture->SetState(CAPTURESTATE_NEEDSRENDER);
        if (capture->IsAsync() && !(capture->GetFlags() & CAPTUREFLAG_IMMEDIATELY))
          RenderCapture(capture);
      }
    }
    ++it;
  }
  m_hasCaptures.store(!m_captures.empty(), std::memory_order_release);
}

void CRenderManager::ServiceVideoCaptures(const PresentationFrame& frame)
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::VIDEO);
  if (requests.empty())
    return;

  // the renderer does not draw video into the framebuffer, so the copy-back
  // below would capture the GUI (if any) instead of the video; fail the request
  if (m_pRenderer->VideoBypassesFramebuffer())
  {
    for (const auto& request : requests)
    {
      CaptureResult result;
      if (m_pRenderer->CaptureVideoFrame(request->spec, result))
      {
        result.hasDisplayMetadata = frame.captureSourceMetadata.hasDisplayMetadata;
        result.displayMetadata = frame.captureSourceMetadata.displayMetadata;
        result.hasLightMetadata = frame.captureSourceMetadata.hasLightMetadata;
        result.lightMetadata = frame.captureSourceMetadata.lightMetadata;
        result.content = CaptureContent::VIDEO;
        captureService->Complete(request, std::move(result));
      }
      else
        captureService->Fail(request);
    }
    return;
  }

  CRect src;
  CRect dst;
  CRect view;
  m_pRenderer->GetVideoRect(src, dst, view);

  // zoom modes push destRect past the output; the copy is clamped to the
  // visible region, so native-size targets must be sized from it too
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visible{dst};
  visible.Intersect(
      CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()), static_cast<float>(gfx.GetHeight())));

  if (!m_captureBlit)
    m_captureBlit = std::make_unique<CCaptureBlit>();

  for (const auto& request : requests)
  {
    const unsigned int width =
        request->spec.width ? request->spec.width : static_cast<unsigned int>(visible.Width());
    const unsigned int height =
        request->spec.height ? request->spec.height : static_cast<unsigned int>(visible.Height());

    CaptureResult result;
    if (m_captureBlit->Blit(visible, width, height, request->spec.format) &&
        m_captureBlit->Read(result))
    {
      result.color = GetOutputColorMetadata(*CServiceBroker::GetWinSystem());
      // the presented PQ is the content's during passthrough, so carry its
      // mastering metadata verbatim: the source peak an SDR tonemap needs.
      result.hasDisplayMetadata = frame.captureSourceMetadata.hasDisplayMetadata;
      result.displayMetadata = frame.captureSourceMetadata.displayMetadata;
      result.hasLightMetadata = frame.captureSourceMetadata.hasLightMetadata;
      result.lightMetadata = frame.captureSourceMetadata.lightMetadata;
      result.content = CaptureContent::VIDEO; // this tap delivers video-only
      captureService->Complete(request, std::move(result));
    }
    else
      captureService->Fail(request);
  }
}

CRenderManager::PresentationFrame CRenderManager::GetCurrentPresentation() const
{
  if (const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT))
    return *current;
  return PresentationFrame::ReservedPresentation();
}

CRenderManager::PresentationFrame CRenderManager::GetPastPresentation() const
{
  if (const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST))
    return *past;
  return {};
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> CRenderManager::
    BuildCurrentOutputAuthorizationCommandLocked(
        const PresentationFrame& frame,
        uint64_t timelineGeneration,
        const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease* retainedInput) const
{
  using namespace KODI::VIDEO;
  const auto reject = [&](const char* reason)
  {
    if (m_lastCurrentOutputAuthorizationFailureReason != reason)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
          "TRANSITION-CURRENT-AUTHORIZATION result=REJECTED reason={} frame={} "
          "epoch={} sequence={} timelineGeneration={} expectedTimelineGeneration={} "
          "currentHandle={}",
          reason, frame.handle.ToString(), frame.identity.epoch, frame.identity.sequence,
          frame.identity.timelineGeneration, timelineGeneration, m_current.ToString());
      m_lastCurrentOutputAuthorizationFailureReason = reason;
    }
    return std::optional<CurrentOutputAuthorizationCommand>{};
  };
  if (!frame.identity.IsPresentationAdmissible())
    return reject("FRAME_IDENTITY_NOT_ADMISSIBLE");
  if (frame.identity.timelineGeneration != timelineGeneration)
    return reject("TIMELINE_GENERATION_MISMATCH");
  if (!frame.handle.QueueIndexValid(m_QueueSize))
    return reject("FRAME_HANDLE_QUEUE_INVALID");
  if (!frame.handle.HasGeneration())
    return reject("FRAME_HANDLE_GENERATION_MISSING");
  if (retainedInput)
  {
    // This exception is only for the private candidate-only collection call above.
    // The lease cannot make a retained frame scheduler CURRENT or authorize presentation.
    if (GetRetainedCandidateFrameLocked(*retainedInput) != &frame)
      return reject("CANDIDATE_INPUT_RETENTION_NOT_CURRENT");
  }
  else if (m_current != frame.handle)
    return reject("FRAME_NOT_CURRENT");

  const RenderSlotRecord& slot = m_slots[frame.handle.index];
  if (!retainedInput && slot.state != RenderSlotState::PRESENT_CURRENT)
    return reject("SLOT_NOT_PRESENT_CURRENT");
  if (!slot.presentation)
    return reject("SLOT_PRESENTATION_ABSENT");
  if (slot.presentation->handle != frame.handle)
    return reject("SLOT_HANDLE_MISMATCH");
  if (slot.presentation->identity.epoch != frame.identity.epoch ||
      slot.presentation->identity.sequence != frame.identity.sequence ||
      slot.presentation->identity.timelineGeneration != frame.identity.timelineGeneration)
    return reject("SLOT_FRAME_IDENTITY_MISMATCH");

  const auto& policy = slot.presentation->colorPolicy;
  const auto publishedSnapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (policy.disposition != PolicyDisposition::SUPPORTED &&
      policy.disposition != PolicyDisposition::SAFE_FALLBACK)
    return reject("COLOR_POLICY_DISPOSITION_UNQUALIFIED");
  if (policy.rendererGeneration == 0)
    return reject("RENDERER_GENERATION_MISSING");
  if (policy.displayGeneration == 0)
    return reject("DISPLAY_GENERATION_MISSING");
  if (policy.settingsGeneration == 0)
    return reject("SETTINGS_GENERATION_MISSING");
  if (!publishedSnapshots)
    return reject("COLOR_POLICY_SNAPSHOTS_ABSENT");
  if (policy.rendererGeneration != publishedSnapshots->renderer.generation)
    return reject("RENDERER_GENERATION_STALE");
  if (policy.displayGeneration != publishedSnapshots->display.generation)
    return reject("DISPLAY_GENERATION_STALE");
  if (policy.settingsGeneration != publishedSnapshots->settings.generation)
    return reject("SETTINGS_GENERATION_STALE");
  if (!IsVideoColorOutputStateValid(policy.desiredOutput))
    return reject("OUTPUT_POLICY_INVALID");

  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::PRESENTATION,
                           slot.presentation->identity,
                           slot.presentation->handle,
                           policy.rendererGeneration,
                           policy.displayGeneration,
                           policy.settingsGeneration,
                           slot.presentation->targetUse,
                           std::nullopt};
  command.policy = {policy.desiredOutput, policy.rendererGeneration, policy.displayGeneration,
                    policy.settingsGeneration, policy.outputEnvironment};
  command.policy.execution = policy.execution;
  command.policy.safeFallbackExecution = policy.safeFallbackExecution;
  command.preparation = m_outputAdapterPreparation;

  // GUI preparation is a bootstrap participant, not a consequence of an
  // already-complete adapter tuple. HDR/HLG output needs the request before
  // the backend can build and publish its GUI FBO/resource. SDR retains the
  // ordinary direct GUI path and deliberately has no modern participant.
  const auto guiEncoding = ResolveGuiCompositeEncoding(command.policy.desiredOutput);
  if (!guiEncoding)
    return reject("GUI_ENCODING_UNRESOLVED");
  if (*guiEncoding != GuiCompositeEncoding::SDR_DIRECT)
  {
    command.guiPreparation =
        BuildGuiCompositePreparationRequest(command.authorization, command.policy);
    if (!command.guiPreparation)
      return reject("GUI_PREPARATION_INVALID");
  }
  m_lastCurrentOutputAuthorizationFailureReason.clear();
  return command;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CRenderManager::GetStableOutputAuthorizationCommandLocked() const
{
  std::unique_lock authorityLock(m_outputAuthorityMutex);
  if (const auto pending = m_outputAuthorizationMailbox.LatestCommand())
    return pending;
  return m_outputAuthority.CurrentCommand();
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> CRenderManager::
    BuildCanonicalIdleSdrSuccessorCommandLocked() const
{
  using namespace KODI::VIDEO;

  // Presentation admission is deliberately closed by the time this runs. The
  // existing SYSTEM_NEUTRAL authorization is the exact non-frame authority
  // for canonical idle SDR; use retained immutable display/settings facts,
  // never a stale picture or a reserved slot pretending to be a frame.
  const auto snapshots = m_colorPolicySnapshotOwner.GetLastPublished();
  if (!snapshots || !snapshots->HasValidGenerations() || !snapshots->hasOutputEnvironment ||
      !snapshots->outputEnvironment.HasAuthoritativeGuiFacts())
  {
    return std::nullopt;
  }

  VideoOutputColorState sdr;
  sdr.encoding = OutputEncoding::SDR_BT709;
  sdr.mode = VideoOutputMode::SDR;

  CurrentOutputAuthorizationCommand command;
  command.authorization = {OutputAuthorizationOwner::SYSTEM_NEUTRAL,
                           {},
                           RenderFrameHandle::ReservedPresentation(),
                           snapshots->renderer.generation,
                           snapshots->display.generation,
                           snapshots->settings.generation,
                           std::nullopt,
                           std::nullopt};
  command.policy = {sdr,
                    snapshots->renderer.generation,
                    snapshots->display.generation,
                    snapshots->settings.generation,
                    snapshots->outputEnvironment};
  // Mailbox/qualification generations are assigned by the existing mailbox
  // immediately before transport. Like presentation commands, this builder
  // therefore returns a structurally valid pre-publication command.
  return std::optional{std::move(command)};
}

void CRenderManager::RevokeOutputAuthorizationLocked(
    AuthorityRevocationSnapshot& snapshot,
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    std::optional<uint64_t> expectedQualificationGeneration,
    KODI::VIDEO::CurrentOutputInvalidationMode outputAuthorityInvalidationMode)
{
  using KODI::VIDEO::CurrentOutputInvalidationMode;
  using KODI::VIDEO::CurrentOutputMailboxEventType;
  using KODI::VIDEO::CurrentOutputMailboxResult;
  using KODI::VIDEO::VideoAuthorityRevocationScope;
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetFailureReason;
  using KODI::VIDEO::VideoAuthorityTargetObligation;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;
  using KODI::VIDEO::VideoAuthorityTargetResult;

  std::unique_lock authorityLock(m_outputAuthorityMutex);

  const auto pendingBefore = m_outputAuthorizationMailbox.Peek();
  const uint64_t observedGeneration =
      m_outputAuthorizationMailbox.QualificationGeneration();
  const uint64_t requestedGeneration =
      expectedQualificationGeneration.value_or(observedGeneration);

  snapshot.requestedOutputQualificationGeneration = requestedGeneration;
  snapshot.observedOutputQualificationGeneration = observedGeneration;
  snapshot.outputAuthorizationMailboxPendingBefore =
      m_outputAuthorizationMailbox.PendingCount();
  snapshot.outputAuthorityInvalidationPendingBefore =
      pendingBefore &&
      pendingBefore->type == CurrentOutputMailboxEventType::INVALIDATION;
  snapshot.outputAuthorityAuthorizationBefore =
      m_outputAuthority.CurrentCommand().has_value();

  auto complete =
      [&](VideoAuthorityTargetOutcome outcome,
          VideoAuthorityTargetObligation obligation =
              VideoAuthorityTargetObligation::NONE,
          VideoAuthorityTargetFailureReason failure =
              VideoAuthorityTargetFailureReason::NONE)
  {
    snapshot.outputAuthorityResult =
        VideoAuthorityTargetResult{
            VideoAuthorityRevocationTarget::OUTPUT_AUTHORIZATION,
            outcome,
            obligation,
            failure,
            std::nullopt};

    const auto pendingAfter = m_outputAuthorizationMailbox.Peek();
    snapshot.resultingOutputQualificationGeneration =
        m_outputAuthorizationMailbox.QualificationGeneration();
    snapshot.outputAuthorizationMailboxPendingAfterMutation =
        m_outputAuthorizationMailbox.PendingCount();
    snapshot.outputAuthorityInvalidationPendingAfterMutation =
        pendingAfter &&
        pendingAfter->type == CurrentOutputMailboxEventType::INVALIDATION;
    snapshot.outputAuthorityAuthorizationRetainedForDrain =
        m_outputAuthority.CurrentCommand().has_value();
  };

  if (KODI::VIDEO::ValidateVideoAuthorityRevocationRequest(request) !=
          KODI::VIDEO::VideoAuthorityRevocationValidationStatus::VALID ||
      !KODI::VIDEO::HasVideoAuthorityRevocationScopes(
          request.scopes, VideoAuthorityRevocationScope::OUTPUT_AUTHORITY))
  {
    complete(VideoAuthorityTargetOutcome::FAILED,
             VideoAuthorityTargetObligation::NONE,
             VideoAuthorityTargetFailureReason::INVALID_RESULT);
    return;
  }

  if (requestedGeneration == 0 || observedGeneration == 0)
  {
    complete(VideoAuthorityTargetOutcome::FAILED,
             VideoAuthorityTargetObligation::NONE,
             VideoAuthorityTargetFailureReason::STALE_IDENTITY);
    return;
  }

  if (requestedGeneration != observedGeneration)
  {
    complete(VideoAuthorityTargetOutcome::NO_OBLIGATION);
    return;
  }

  const bool commandPending =
      pendingBefore &&
      pendingBefore->type == CurrentOutputMailboxEventType::COMMAND;
  const bool invalidationPending =
      pendingBefore &&
      pendingBefore->type == CurrentOutputMailboxEventType::INVALIDATION;

  const auto& coordinator = m_outputAuthority.Coordinator();
  const bool authorityStatePresent =
      m_outputAuthority.CurrentCommand().has_value() ||
      coordinator.GetPending().has_value() ||
      coordinator.GetActive().has_value() ||
      !coordinator.GetRetiring().empty();
  const bool transferredSystemNeutralCommand =
      m_transferredCanonicalIdleSdrSuccessor &&
      m_transferredCanonicalIdleSdrSuccessor->authorization.owner ==
          KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL;

  // Activation-deferred and mixed-cause invalidations retain the original conservative
  // behaviour. A timeline-only exception must not survive coalescing with another cause.
  if (outputAuthorityInvalidationMode ==
          CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE &&
      m_outputAuthorizationMailbox.ActivationDeferred())
    outputAuthorityInvalidationMode = CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT;

  if (invalidationPending)
  {
    if (outputAuthorityInvalidationMode !=
        CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE)
      m_outputAuthorizationMailbox.DisallowPendingTimelineRebind();
    snapshot.drainOutputAuthorizationMailbox = true;
    complete(VideoAuthorityTargetOutcome::NO_OBLIGATION);
    return;
  }

  if (!commandPending && !authorityStatePresent && !transferredSystemNeutralCommand)
  {
    complete(VideoAuthorityTargetOutcome::NO_OBLIGATION);
    return;
  }

  // Bind this revocation to the coordinator authority that existed when it
  // was requested. A delayed mailbox drain must not discard a successor that
  // was physically promoted in the meantime.
  const auto invalidationProvenance =
      KODI::VIDEO::CurrentOutputInvalidationProvenance::Capture(coordinator);
  const auto invalidation = m_outputAuthorizationMailbox.Invalidate(
      outputAuthorityInvalidationMode, invalidationProvenance);
  if (invalidation == CurrentOutputMailboxResult::INVALIDATED ||
      invalidation == CurrentOutputMailboxResult::DEFERRED)
  {
    const auto active = coordinator.GetActive();
    const auto pending = coordinator.GetPending();
    const auto pendingCorrelation =
        pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
    const auto& state = invalidationProvenance.coordinator;
    const auto& currentCommand = m_outputAuthority.CurrentCommand();
    const auto* const currentAuthorization =
        currentCommand
            ? &*currentCommand
            : nullptr;
    CLog::LogF(LOGINFO,
               "AUTH_INVALIDATION state=QUEUED origin={} triggerSource={}:{}:{} "
               "triggerHandle={} activeSource={}:{}:{} candidateSource={}:{}:{} "
               "qualification={} mode={} mailbox={} "
               "coordinatorLifetime={} transition={} output={} activation={} resourceToken={} "
               "activeOwner={} activeCorrelation={}:{} pendingCorrelation={}:{}",
               KODI::VIDEO::ToString(request.event),
               currentAuthorization ? currentAuthorization->authorization.identity.epoch : 0,
               currentAuthorization ? currentAuthorization->authorization.identity.sequence : 0,
               currentAuthorization
                   ? currentAuthorization->authorization.identity.timelineGeneration
                   : 0,
               currentAuthorization ? currentAuthorization->authorization.handle.ToString() : "NONE",
               active ? active->authorization.identity.epoch : 0,
               active ? active->authorization.identity.sequence : 0,
               active ? active->authorization.identity.timelineGeneration : 0,
               pending ? pending->authorization.identity.epoch : 0,
               pending ? pending->authorization.identity.sequence : 0,
               pending ? pending->authorization.identity.timelineGeneration : 0,
               m_outputAuthorizationMailbox.QualificationGeneration(),
               static_cast<int>(outputAuthorityInvalidationMode),
               m_outputAuthorizationMailbox.PendingCount(),
               state.coordinatorLifetimeIdentity.value, state.transitionGeneration,
               state.outputGeneration, state.activationAttemptGeneration,
               state.resourceTokenGeneration, state.activeOwnerGeneration,
               active && active->transitionProvenance
                   ? active->transitionProvenance->coordinatorLifetimeIdentity.value
                   : 0,
               active && active->transitionProvenance
                   ? active->transitionProvenance->transitionGeneration
                   : 0,
               pendingCorrelation ? pendingCorrelation->coordinatorLifetimeIdentity.value : 0,
               pendingCorrelation ? pendingCorrelation->transitionGeneration : 0);
    snapshot.drainOutputAuthorizationMailbox = true;
    complete(VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
             VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
    return;
  }

  if (invalidation == CurrentOutputMailboxResult::GENERATION_EXHAUSTED)
    m_outputAuthorityDeferredDiagnostics |= OUTPUT_AUTHORITY_QUALIFICATION_EXHAUSTED;

  complete(VideoAuthorityTargetOutcome::FAILED,
           VideoAuthorityTargetObligation::NONE,
           VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED);
}

void CRenderManager::LogOutputAuthorizationRevocation(
    const AuthorityRevocationSnapshot& snapshot) const
{
  if (!snapshot.outputAuthorityResult)
    return;

  const auto& result = *snapshot.outputAuthorityResult;
  CLog::LogF(
      LOGDEBUG,
      "OUTPUT-AUTHORITY-REVOCATION event={} target={} requested={} observed={} resulting={} "
      "pendingBefore={} pendingAfterMutation={} invalidationBefore={} "
      "invalidationAfterMutation={} authorizationBefore={} retainedForDrain={} "
      "outcome={} cleanup=none",
      KODI::VIDEO::ToString(snapshot.event),
      KODI::VIDEO::ToString(result.target),
      snapshot.requestedOutputQualificationGeneration,
      snapshot.observedOutputQualificationGeneration,
      snapshot.resultingOutputQualificationGeneration,
      snapshot.outputAuthorizationMailboxPendingBefore,
      snapshot.outputAuthorizationMailboxPendingAfterMutation,
      snapshot.outputAuthorityInvalidationPendingBefore,
      snapshot.outputAuthorityInvalidationPendingAfterMutation,
      snapshot.outputAuthorityAuthorizationBefore,
      snapshot.outputAuthorityAuthorizationRetainedForDrain,
      KODI::VIDEO::ToString(result.outcome));
}

void CRenderManager::RevokeOutputPreparationCollectorLocked(
    AuthorityRevocationSnapshot& snapshot,
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    std::optional<uint64_t> expectedQualificationGeneration)
{
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetFailureReason;
  using KODI::VIDEO::VideoAuthorityTargetObligation;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;
  using KODI::VIDEO::VideoAuthorityTargetResult;

  const uint64_t observedGeneration =
      m_outputPreparationAuthority.QualificationGeneration();
  const uint64_t requestedGeneration =
      expectedQualificationGeneration.value_or(observedGeneration);

  snapshot.requestedOutputPreparationCollectorQualificationGeneration =
      requestedGeneration;
  snapshot.observedOutputPreparationCollectorQualificationGeneration =
      observedGeneration;
  snapshot.outputPreparationCollectorComponentsBefore =
      m_outputPreparationAuthority.StoredComponentCount();
  snapshot.outputPreparationAcceptedBefore =
      m_outputAdapterPreparation.has_value();

  auto complete =
      [&](VideoAuthorityTargetOutcome outcome,
          VideoAuthorityTargetObligation obligation =
              VideoAuthorityTargetObligation::NONE,
          VideoAuthorityTargetFailureReason failure =
              VideoAuthorityTargetFailureReason::NONE)
  {
    snapshot.outputPreparationCollectorResult =
        VideoAuthorityTargetResult{
            VideoAuthorityRevocationTarget::OUTPUT_PREPARATION_COLLECTOR,
            outcome,
            obligation,
            failure,
            std::nullopt};

    snapshot.resultingOutputPreparationCollectorQualificationGeneration =
      m_outputPreparationAuthority.QualificationGeneration();
    snapshot.outputPreparationCollectorComponentsAfter =
        m_outputPreparationAuthority.StoredComponentCount();
    snapshot.outputPreparationAcceptedAfter =
        m_outputAdapterPreparation.has_value();
  };

  const auto* rules =
      KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(request.event);
  const bool collectorMapped =
      rules &&
      std::any_of(
          rules->begin(), rules->end(),
          [](const auto& rule)
          {
            return rule.target ==
                   VideoAuthorityRevocationTarget::OUTPUT_PREPARATION_COLLECTOR;
          });

  if (KODI::VIDEO::ValidateVideoAuthorityRevocationRequest(request) !=
          KODI::VIDEO::VideoAuthorityRevocationValidationStatus::VALID ||
      !collectorMapped)
  {
    complete(VideoAuthorityTargetOutcome::FAILED,
             VideoAuthorityTargetObligation::NONE,
             VideoAuthorityTargetFailureReason::INVALID_RESULT);
    return;
  }

  if (requestedGeneration == 0 || observedGeneration == 0)
  {
    complete(VideoAuthorityTargetOutcome::FAILED,
             VideoAuthorityTargetObligation::NONE,
             VideoAuthorityTargetFailureReason::STALE_IDENTITY);
    return;
  }

  if (requestedGeneration != observedGeneration)
  {
    complete(VideoAuthorityTargetOutcome::NO_OBLIGATION);
    return;
  }

  // The qualification generation owns collector eligibility independently
  // of whether a component record or accepted aggregate is currently retained.
  // Closing an exact empty lifetime is required to reject publication work that
  // was copied before this revocation but has not reached the collector yet.
  if (observedGeneration == std::numeric_limits<uint64_t>::max())
  {
    complete(VideoAuthorityTargetOutcome::FAILED,
             VideoAuthorityTargetObligation::NONE,
             VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED);
    return;
  }

  m_outputPreparationAuthority.ResetQualification();
  m_outputAdapterPreparation.reset();
  m_outputPreparationSurfaceCollection = {};
  m_outputPreparationMetadataCollection = {};
  m_outputPreparationGuiCollection = {};
  m_outputPreparationTargetCollection = {};

  complete(VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
           VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
}

void CRenderManager::LogOutputPreparationCollectorRevocation(
    const AuthorityRevocationSnapshot& snapshot) const
{
  if (!snapshot.outputPreparationCollectorResult)
    return;

  const auto& result = *snapshot.outputPreparationCollectorResult;

  CLog::LogF(
      LOGDEBUG,
      "OUTPUT-PREPARATION-COLLECTOR-REVOCATION event={} target={} "
      "requested={} observed={} resulting={} components={}->{} "
      "accepted={}->{} outcome={} cleanup=none",
      KODI::VIDEO::ToString(snapshot.event),
      KODI::VIDEO::ToString(result.target),
      snapshot.requestedOutputPreparationCollectorQualificationGeneration,
      snapshot.observedOutputPreparationCollectorQualificationGeneration,
      snapshot.resultingOutputPreparationCollectorQualificationGeneration,
      snapshot.outputPreparationCollectorComponentsBefore,
      snapshot.outputPreparationCollectorComponentsAfter,
      snapshot.outputPreparationAcceptedBefore,
      snapshot.outputPreparationAcceptedAfter,
      KODI::VIDEO::ToString(result.outcome));
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::BeginAuthorityRevocationLocked(
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    bool preserveOutputPreparationCollector,
    KODI::VIDEO::CurrentOutputInvalidationMode outputAuthorityInvalidationMode)
{
  using KODI::VIDEO::VideoAuthorityRevocationScope;
  using KODI::VIDEO::VideoAuthorityRevocationTarget;

  if (KODI::VIDEO::ValidateVideoAuthorityRevocationRequest(request) !=
      KODI::VIDEO::VideoAuthorityRevocationValidationStatus::VALID)
  {
    return std::nullopt;
  }

  // A collector-originated OUTPUT_ADAPTER_CHANGE transfers a qualified
  // aggregate into accepted output state. That exact source collector lifetime
  // remains current so subsequent exact duplicate/resource publications retain
  // their established incremental semantics. No other event may request this
  // source-promotion exception.
  if (preserveOutputPreparationCollector &&
      (request.event !=
           KODI::VIDEO::VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE ||
       !m_outputAdapterPreparation))
  {
    return std::nullopt;
  }

  // On platform-activated outputs, a video timeline change revokes frame execution but does
  // not revoke the already committed physical output. Explicit shutdown and a presentation
  // reset with no physical target may discard coordinator authority. Keep this policy at the
  // common revocation boundary so
  // DiscardBuffer() and every flush entry point cannot disagree.
  if (request.event != KODI::VIDEO::VideoAuthorityRevocationEvent::SHUTDOWN &&
      KODI::VIDEO::HasVideoAuthorityRevocationScopes(
          request.scopes, KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY))
  {
    const auto* winSystem = CServiceBroker::GetWinSystem();
    if (winSystem && winSystem->UsesPlatformPresentationActivation())
    {
      // Preserve physical output authority across video execution revocation.
      // An explicit reset with no physical target in any lifecycle role has
      // no predecessor or outstanding target obligation to preserve.
      const auto targets = m_presentationTargetAuthority.Snapshot();
      const bool resetWithoutPhysicalTarget =
          request.event ==
              KODI::VIDEO::VideoAuthorityRevocationEvent::PRESENTATION_RESET &&
          !targets.active && !targets.preparing && !targets.retiring;
      outputAuthorityInvalidationMode =
          resetWithoutPhysicalTarget
              ? KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR
          : request.event == KODI::VIDEO::VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION
              ? KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE
              : KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT;
    }
  }

  const auto* rules =
      KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(request.event);
  if (!rules)
    return std::nullopt;

  // A newer frame-local output-authorization transaction does not revoke work
  // already admitted for an earlier exact frame. Tickets are invalidated by
  // lifecycle, source, policy, or physical-target authority changes instead.
  const bool revokeVideoWorkTickets = [&request]
  {
    using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
    switch (request.event)
    {
      case Event::TIMELINE_INVALIDATION:
      case Event::PRESENTATION_RESET:
      case Event::RENDERER_RECONFIGURE:
      case Event::SHUTDOWN:
      case Event::COLOR_POLICY_CHANGE:
      case Event::OUTPUT_ADAPTER_CHANGE:
      case Event::CURRENT_PRESENTATION_LOST:
      case Event::OWNERSHIP_CONTAINMENT:
      case Event::PLATFORM_CAPABILITY_LOSS:
      case Event::SURFACE_REPLACEMENT:
      case Event::FLUSH_INVALIDATE:
        return true;
      case Event::NEWER_OUTPUT_AUTHORIZATION:
      case Event::FLUSH_PRESERVE:
        return false;
    }
    return true;
  }();
  if (revokeVideoWorkTickets)
  {
    if (m_videoWorkTicketAuthorityGeneration == std::numeric_limits<uint64_t>::max())
      return std::nullopt;
    ++m_videoWorkTicketAuthorityGeneration;
  }

  const auto mapped =
      [rules](VideoAuthorityRevocationTarget target)
      {
        return std::any_of(
            rules->begin(), rules->end(),
            [target](const auto& rule) { return rule.target == target; });
      };

  AuthorityRevocationSnapshot snapshot;
  snapshot.event = request.event;
  snapshot.scopes = request.scopes;

  if (mapped(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION))
  {
    snapshot.admissionScopeRequested =
        KODI::VIDEO::HasVideoAuthorityRevocationScopes(
            request.scopes, VideoAuthorityRevocationScope::ADMISSION);
    snapshot.admissionOpenBefore = m_acceptingPresentations;
    snapshot.admissionClosurePendingBefore =
        m_admissionClosurePendingRevocation;

    for (int index = 1; index < m_QueueSize; ++index)
    {
      const RenderSlotRecord& slot = m_slots[index];
      if (slot.state != RenderSlotState::SUBMITTING)
        continue;

      if (!slot.presentation || slot.presentation->handle.index != index ||
          !slot.presentation->handle.HasGeneration())
      {
        snapshot.admissionCaptureValid = false;
        continue;
      }

      snapshot.submittingHandlesBefore.push_back(
          slot.presentation->handle);
    }
  }

  if (mapped(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION))
  {
    size_t currentCount{0};

    for (int index = 1; index < m_QueueSize; ++index)
    {
      const RenderSlotRecord& slot = m_slots[index];
      if (slot.state != RenderSlotState::PRESENT_CURRENT)
        continue;

      ++currentCount;
      if (!slot.presentation || slot.presentation->handle.index != index ||
          !slot.presentation->handle.HasGeneration())
      {
        snapshot.currentPresentationCaptureValid = false;
        continue;
      }

      snapshot.currentPresentationBefore =
          slot.presentation->handle;
    }

    if (currentCount > 1)
      snapshot.currentPresentationCaptureValid = false;

    if (snapshot.currentPresentationBefore)
    {
      if (m_current != *snapshot.currentPresentationBefore)
        snapshot.currentPresentationCaptureValid = false;
    }
    else if (m_current.QueueIndexValid(m_QueueSize) &&
             m_current.HasGeneration())
    {
      snapshot.currentPresentationCaptureValid = false;
    }
  }

  if (KODI::VIDEO::HasVideoAuthorityRevocationScopes(
          request.scopes, VideoAuthorityRevocationScope::PRESENTATION))
  {
    for (int index = 1; index < m_QueueSize; ++index)
    {
      const RenderSlotRecord& slot = m_slots[index];
      if (slot.state == RenderSlotState::RETIRING &&
          slot.retirementNotificationPending && slot.presentation)
      {
        snapshot.preexistingRetirementHandles.push_back(
            slot.presentation->handle);
      }
    }
  }

  if (mapped(
          VideoAuthorityRevocationTarget::OUTPUT_AUTHORIZATION))
  {
    RevokeOutputAuthorizationLocked(
        snapshot, request, std::nullopt, outputAuthorityInvalidationMode);
  }

  if (mapped(
          VideoAuthorityRevocationTarget::OUTPUT_PREPARATION_COLLECTOR))
  {
    if (preserveOutputPreparationCollector)
    {
      const uint64_t generation =
          m_outputPreparationAuthority.QualificationGeneration();
      const size_t components =
          m_outputPreparationAuthority.StoredComponentCount();
      const bool accepted =
          m_outputAdapterPreparation.has_value();

      snapshot.requestedOutputPreparationCollectorQualificationGeneration =
          generation;
      snapshot.observedOutputPreparationCollectorQualificationGeneration =
          generation;
      snapshot.resultingOutputPreparationCollectorQualificationGeneration =
          generation;
      snapshot.outputPreparationCollectorComponentsBefore = components;
      snapshot.outputPreparationCollectorComponentsAfter = components;
      snapshot.outputPreparationAcceptedBefore = accepted;
      snapshot.outputPreparationAcceptedAfter = accepted;
      snapshot.outputPreparationCollectorResult =
          KODI::VIDEO::VideoAuthorityTargetResult{
              VideoAuthorityRevocationTarget::
                  OUTPUT_PREPARATION_COLLECTOR,
              KODI::VIDEO::VideoAuthorityTargetOutcome::NO_OBLIGATION,
              KODI::VIDEO::VideoAuthorityTargetObligation::NONE,
              KODI::VIDEO::VideoAuthorityTargetFailureReason::NONE,
              std::nullopt};
    }
    else
    {
      RevokeOutputPreparationCollectorLocked(
          snapshot, request, std::nullopt);
    }
  }

  return snapshot;
}

void CRenderManager::FinalizeAuthorityRevocationLocked(
    AuthorityRevocationSnapshot& snapshot)
{
  using KODI::VIDEO::VideoAuthorityCleanupDiagnostic;
  using KODI::VIDEO::VideoAuthorityCleanupIdentity;
  using KODI::VIDEO::VideoAuthorityCleanupObligationSnapshot;
  using KODI::VIDEO::VideoAuthorityCleanupState;
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetFailureReason;
  using KODI::VIDEO::VideoAuthorityTargetObligation;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;
  using KODI::VIDEO::VideoAuthorityTargetResult;

  const auto* rules =
      KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(snapshot.event);
  if (!rules)
    return;

  const auto mapped =
      [rules](VideoAuthorityRevocationTarget target)
      {
        return std::any_of(
            rules->begin(), rules->end(),
            [target](const auto& rule) { return rule.target == target; });
      };

  const auto result =
      [](VideoAuthorityRevocationTarget target,
         VideoAuthorityTargetOutcome outcome,
         VideoAuthorityTargetObligation obligation =
             VideoAuthorityTargetObligation::NONE,
         VideoAuthorityTargetFailureReason failure =
             VideoAuthorityTargetFailureReason::NONE,
         std::optional<VideoAuthorityCleanupObligationSnapshot> cleanup =
             std::nullopt)
      {
        return VideoAuthorityTargetResult{
            target, outcome, obligation, failure, std::move(cleanup)};
      };

  if (mapped(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION) &&
      !snapshot.admissionSubmissionResult)
  {
    if (!snapshot.admissionCaptureValid)
    {
      snapshot.admissionSubmissionResult =
          result(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION,
                 VideoAuthorityTargetOutcome::FAILED,
                 VideoAuthorityTargetObligation::NONE,
                 VideoAuthorityTargetFailureReason::INVALID_RESULT);
    }
    else
    {
      bool submittingStillAuthorised{false};
      for (const RenderFrameHandle& handle :
           snapshot.submittingHandlesBefore)
      {
        if (!handle.QueueIndexValid(m_QueueSize) ||
            !handle.HasGeneration())
        {
          submittingStillAuthorised = true;
          break;
        }

        const RenderSlotRecord& slot = m_slots[handle.index];
        if (slot.state == RenderSlotState::SUBMITTING &&
            slot.presentation &&
            slot.presentation->handle == handle)
        {
          submittingStillAuthorised = true;
          break;
        }
      }

      const bool gateObligation =
          snapshot.admissionScopeRequested &&
          (snapshot.admissionOpenBefore ||
           snapshot.admissionClosurePendingBefore);
      const bool gateStillAuthorised =
          snapshot.admissionScopeRequested &&
          m_acceptingPresentations;
      const bool obligation =
          gateObligation ||
          !snapshot.submittingHandlesBefore.empty();

      if (submittingStillAuthorised || gateStillAuthorised)
      {
        snapshot.admissionSubmissionResult =
            result(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION,
                   VideoAuthorityTargetOutcome::FAILED,
                   VideoAuthorityTargetObligation::NONE,
                   VideoAuthorityTargetFailureReason::
                       LOGICAL_MUTATION_FAILED);
      }
      else if (obligation)
      {
        snapshot.admissionSubmissionResult =
            result(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION,
                   VideoAuthorityTargetOutcome::
                       LOGICAL_AUTHORITY_REVOKED,
                   VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);

        if (snapshot.admissionScopeRequested)
          m_admissionClosurePendingRevocation = false;
      }
      else
      {
        snapshot.admissionSubmissionResult =
            result(VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION,
                   VideoAuthorityTargetOutcome::NO_OBLIGATION);
      }
    }
  }

  if (mapped(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION) &&
      !snapshot.currentPresentationResult)
  {
    if (!snapshot.currentPresentationCaptureValid)
    {
      snapshot.currentPresentationResult =
          result(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION,
                 VideoAuthorityTargetOutcome::FAILED,
                 VideoAuthorityTargetObligation::NONE,
                 VideoAuthorityTargetFailureReason::INVALID_RESULT);
    }
    else if (!snapshot.currentPresentationBefore)
    {
      snapshot.currentPresentationResult =
          result(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION,
                 VideoAuthorityTargetOutcome::NO_OBLIGATION);
    }
    else
    {
      const RenderFrameHandle handle =
          *snapshot.currentPresentationBefore;
      bool exactLifetimePresent{false};
      RenderSlotState state{RenderSlotState::UNAVAILABLE};

      if (handle.QueueIndexValid(m_QueueSize) &&
          handle.HasGeneration())
      {
        const RenderSlotRecord& slot = m_slots[handle.index];
        exactLifetimePresent =
            slot.presentation &&
            slot.presentation->handle == handle;
        state = slot.state;
      }

      if (!exactLifetimePresent)
      {
        snapshot.currentPresentationResult =
            result(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION,
                   VideoAuthorityTargetOutcome::
                       LOGICAL_AUTHORITY_REVOKED,
                   VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
      }
      else if (state == RenderSlotState::RETIRING)
      {
        snapshot.currentPresentationResult =
            result(
                VideoAuthorityRevocationTarget::CURRENT_PRESENTATION,
                VideoAuthorityTargetOutcome::CLEANUP_PENDING,
                VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
                VideoAuthorityTargetFailureReason::NONE,
                VideoAuthorityCleanupObligationSnapshot{
                    VideoAuthorityRevocationTarget::
                        CURRENT_PRESENTATION,
                    VideoAuthorityCleanupState::PENDING,
                    VideoAuthorityCleanupIdentity{
                        static_cast<uint64_t>(handle.index),
                        handle.generation},
                    VideoAuthorityCleanupDiagnostic::BACKEND_RELEASE});
      }
      else
      {
        snapshot.currentPresentationResult =
            result(VideoAuthorityRevocationTarget::CURRENT_PRESENTATION,
                   VideoAuthorityTargetOutcome::FAILED,
                   VideoAuthorityTargetObligation::NONE,
                   VideoAuthorityTargetFailureReason::
                       LOGICAL_MUTATION_FAILED);
      }
    }
  }
}

CRenderManager::AuthorityRevocationExecutionResult
CRenderManager::ExecuteAuthorityRevocationFanoutUnlocked(
    const AuthorityRevocationSnapshot& snapshot, CBaseRenderer* renderer)
{
  using KODI::VIDEO::VideoAuthorityRevocationTarget;
  using KODI::VIDEO::VideoAuthorityTargetFailureReason;
  using KODI::VIDEO::VideoAuthorityTargetObligation;
  using KODI::VIDEO::VideoAuthorityTargetOutcome;
  using KODI::VIDEO::VideoAuthorityTargetResult;

  if (snapshot.drainOutputAuthorizationMailbox)
    DrainOutputAuthorizationMailbox();

  DeliverRendererRetirementNotifications(
      renderer, snapshot.rendererRetirementNotifications);

  LogPolicyInputSnapshotRevocation(snapshot);
  LogOutputAuthorizationRevocation(snapshot);
  LogOutputPreparationCollectorRevocation(snapshot);

  AuthorityRevocationExecutionResult execution;
  execution.transaction.event = snapshot.event;

  const auto* rules =
      KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(
          snapshot.event);

  const auto failed =
      [](VideoAuthorityRevocationTarget target)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::FAILED,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::INVALID_RESULT,
            std::nullopt};
      };

  if (rules)
  {
    execution.transaction.applicableTargets.reserve(rules->size());
    execution.transaction.targetResults.reserve(rules->size());

    for (const auto& rule : *rules)
    {
      execution.transaction.applicableTargets.push_back(rule.target);

      std::optional<VideoAuthorityTargetResult> local;
      switch (rule.target)
      {
        case VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION:
          local = snapshot.admissionSubmissionResult;
          break;
        case VideoAuthorityRevocationTarget::CURRENT_PRESENTATION:
          local = snapshot.currentPresentationResult;
          break;
        case VideoAuthorityRevocationTarget::
            POLICY_INPUT_SNAPSHOT_AUTHORITY:
          local = snapshot.policyInputSnapshotResult;
          break;
        case VideoAuthorityRevocationTarget::
            OUTPUT_AUTHORIZATION:
          local = snapshot.outputAuthorityResult;
          break;
        case VideoAuthorityRevocationTarget::
            OUTPUT_PREPARATION_COLLECTOR:
          local = snapshot.outputPreparationCollectorResult;
          break;
        case VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER:
        case VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX:
        case VideoAuthorityRevocationTarget::
            IMAGE_DESCRIPTION_ACTIVATION_MAILBOX:
        case VideoAuthorityRevocationTarget::
            ACTIVE_OUTPUT_RESOURCE_AUTHORITY:
        case VideoAuthorityRevocationTarget::
            CLEANUP_OBLIGATION_REPORTER:
        {
          const auto invocation =
              m_authorityDeferredTargets.Invoke(
                  {rule.target,
                   {snapshot.event, snapshot.scopes}});
          local = invocation.targetResult;
          break;
        }
      }

      execution.transaction.targetResults.push_back(
          local.value_or(failed(rule.target)));
    }
  }

  execution.summary =
      KODI::VIDEO::SummarizeVideoAuthorityRevocationTransaction(
          execution.transaction,
          KODI::VIDEO::VideoAuthorityBindingValidationProfile::
              PHASE_5_INTERFACES);

  for (const auto& targetResult :
       execution.transaction.targetResults)
  {
    const int cleanupState =
        targetResult.cleanup
            ? static_cast<int>(targetResult.cleanup->state)
            : 0;
    const uint64_t cleanupOwner =
        targetResult.cleanup && targetResult.cleanup->identity
            ? targetResult.cleanup->identity->ownerIdentity
            : 0;
    const uint64_t cleanupGeneration =
        targetResult.cleanup && targetResult.cleanup->identity
            ? targetResult.cleanup->identity->resourceGeneration
            : 0;
    const int cleanupDiagnostic =
        targetResult.cleanup
            ? static_cast<int>(targetResult.cleanup->diagnostic)
            : 0;

    CLog::LogF(
        LOGDEBUG,
        "VIDEOAUTHORITY-TARGET event={} target={} outcome={} "
        "obligation={} failure={} cleanupState={} "
        "cleanupOwner={} cleanupGeneration={} cleanupDiagnostic={}",
        KODI::VIDEO::ToString(snapshot.event),
        KODI::VIDEO::ToString(targetResult.target),
        KODI::VIDEO::ToString(targetResult.outcome),
        static_cast<int>(targetResult.obligation),
        static_cast<int>(targetResult.failureReason),
        cleanupState, cleanupOwner, cleanupGeneration,
        cleanupDiagnostic);
  }

  CLog::LogF(
      LOGDEBUG,
      "VIDEOAUTHORITY-AGGREGATE event={} scopes={} validation={} "
      "mappingValid={} logicalComplete={} revoked={} failed={} "
      "unavailableDeferred={} pendingCleanup={} "
      "outputAuthorityDrain={} retirementReason={} retirements={}",
      KODI::VIDEO::ToString(snapshot.event),
      KODI::VIDEO::ToString(snapshot.scopes),
      KODI::VIDEO::ToString(execution.summary.validation),
      execution.summary.mappingValid,
      execution.summary.logicalRevocationComplete,
      execution.summary.revokedTargets.size(),
      execution.summary.failedTargets.size(),
      execution.summary.unavailableDeferredTargets.size(),
      execution.summary.pendingCleanup.size(),
      snapshot.drainOutputAuthorizationMailbox,
      RetirementReasonName(snapshot.retirementReason),
      snapshot.rendererRetirementNotifications.size());

  return execution;
}

void CRenderManager::RevokePolicyInputSnapshotAuthorityLocked(
    AuthorityRevocationSnapshot& snapshot,
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    const KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple& expectedCurrent)
{
  snapshot.requestedPolicyInputSnapshot = expectedCurrent;
  const auto current = m_colorPolicySnapshotOwner.GetPublished();
  if (current)
    snapshot.observedPolicyInputSnapshot = KODI::VIDEO::GetAuthorityTuple(*current);
  snapshot.policyInputStateBefore = m_colorPolicySnapshotOwner.GetAuthorityState();
  snapshot.policyInputSnapshotResult = m_colorPolicySnapshotOwner.Revoke(request, expectedCurrent);
  snapshot.policyInputStateAfter = m_colorPolicySnapshotOwner.GetAuthorityState();
}

void CRenderManager::LogPolicyInputSnapshotRevocation(
    const AuthorityRevocationSnapshot& snapshot) const
{
  if (!snapshot.policyInputSnapshotResult || !snapshot.requestedPolicyInputSnapshot)
    return;
  const auto& result = *snapshot.policyInputSnapshotResult;
  const auto& requested = *snapshot.requestedPolicyInputSnapshot;
  CLog::LogF(
      LOGDEBUG,
      "POLICY-INPUT-REVOCATION event={} target={} requested={}/{}/{} observed={}/{}/{} "
      "outcome={} validity={}->{} cleanup=none",
      KODI::VIDEO::ToString(snapshot.event), KODI::VIDEO::ToString(result.target),
      requested.rendererGeneration, requested.displayGeneration, requested.settingsGeneration,
      snapshot.observedPolicyInputSnapshot
          ? snapshot.observedPolicyInputSnapshot->rendererGeneration
          : 0,
      snapshot.observedPolicyInputSnapshot ? snapshot.observedPolicyInputSnapshot->displayGeneration
                                           : 0,
      snapshot.observedPolicyInputSnapshot
          ? snapshot.observedPolicyInputSnapshot->settingsGeneration
          : 0,
      KODI::VIDEO::ToString(result.outcome), static_cast<int>(snapshot.policyInputStateBefore),
      static_cast<int>(snapshot.policyInputStateAfter));
}

void CRenderManager::SnapshotRendererRetirementWorkLocked(
    AuthorityRevocationSnapshot& snapshot, RendererRetirementReason reason)
{
  snapshot.retirementReason = reason;
  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (slot.state == RenderSlotState::RETIRING && slot.retirementNotificationPending &&
        slot.retirementReason == reason && slot.presentation &&
        std::find(snapshot.preexistingRetirementHandles.begin(),
                  snapshot.preexistingRetirementHandles.end(),
                  slot.presentation->handle) == snapshot.preexistingRetirementHandles.end())
    {
      snapshot.rendererRetirementNotifications.push_back(
          {*slot.presentation, slot.retirementReason});
    }
  }
}

KODI::VIDEO::VideoColorPolicySnapshots CRenderManager::PublishColorPolicySnapshotsLocked(
    KODI::VIDEO::VideoColorPolicySnapshots candidate,
    std::optional<AuthorityRevocationSnapshot>& revocation)
{
  const auto previous = m_colorPolicySnapshotOwner.GetPublished();
  const auto snapshots = m_colorPolicySnapshotOwner.Publish(std::move(candidate));
  if (previous &&
      (previous->renderer.generation != snapshots.renderer.generation ||
       previous->display.generation != snapshots.display.generation ||
       previous->settings.generation != snapshots.settings.generation))
  {
    revocation = BeginAuthorityRevocationLocked(
        {KODI::VIDEO::VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE,
         KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
             KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION |
             KODI::VIDEO::VideoAuthorityRevocationScope::POLICY_QUALIFICATION},
        false,
        KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT);
    if (revocation)
      RevokePolicyInputSnapshotAuthorityLocked(
          *revocation,
          {KODI::VIDEO::VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE,
           KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
               KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
               KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION |
               KODI::VIDEO::VideoAuthorityRevocationScope::POLICY_QUALIFICATION},
          KODI::VIDEO::GetAuthorityTuple(*previous));
  }
  return snapshots;
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::PublishOutputAdapterPreparationLocked(
    const KODI::VIDEO::VideoOutputAdapterPreparation& preparation,
    const char* origin)
{
  const auto previousPreparation = m_outputAdapterPreparation;
  if (previousPreparation)
  {
    const auto& old = *previousPreparation;
    const auto& next = preparation;
    const bool surfaceChanged = old.surface.generation != next.surface.generation ||
                                old.surface.encoding != next.surface.encoding ||
                                old.surface.channelDepth != next.surface.channelDepth ||
                                old.surface.range != next.surface.range ||
                                old.surface.nativeHlg != next.surface.nativeHlg;
    const bool metadataSemanticsChanged =
        old.metadata.encoding != next.metadata.encoding ||
        old.metadata.primaries != next.metadata.primaries ||
        old.metadata.transfer != next.metadata.transfer || old.metadata.range != next.metadata.range ||
        old.metadata.staticMetadata != next.metadata.staticMetadata ||
        old.metadata.nativeHlg != next.metadata.nativeHlg || old.metadata.kind != next.metadata.kind;
    const bool metadataResourceChanged =
        old.metadata.generation != next.metadata.generation ||
        old.metadata.preparedResourceGeneration != next.metadata.preparedResourceGeneration ||
        old.metadata.retainedRuntimeMetadata != next.metadata.retainedRuntimeMetadata;
    const bool targetChanged = old.target.generation != next.target.generation ||
                               old.target.executionContextGeneration !=
                                   next.target.executionContextGeneration ||
                               old.target.encoding != next.target.encoding ||
                               old.target.range != next.target.range ||
                               old.target.allocationWidth != next.target.allocationWidth ||
                               old.target.allocationHeight != next.target.allocationHeight ||
                               old.target.format != next.target.format ||
                               old.target.nativeHlg != next.target.nativeHlg;
    const bool guiSemanticsChanged = old.gui.generation != next.gui.generation ||
                                     old.gui.encoding != next.gui.encoding ||
                                     old.gui.sdrReferenceWhiteNits != next.gui.sdrReferenceWhiteNits ||
                                     old.gui.range != next.gui.range ||
                                     old.gui.nativeHlg != next.gui.nativeHlg;
    const bool guiResourceChanged =
        old.gui.preparedResourceGeneration != next.gui.preparedResourceGeneration;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
        "OUTPUT-ADAPTER-CHANGE operands origin={} "
        "surfaceChanged={} metadataSemanticsChanged={} metadataResourceChanged={} "
        "targetChanged={} guiSemanticsChanged={} guiResourceChanged={} "
        "oldSurface={}/{}/{}/{}/{} newSurface={}/{}/{}/{}/{} "
        "oldMetadata={}/{}/{}/{}/{}/{}/{}/{}/{} "
        "newMetadata={}/{}/{}/{}/{}/{}/{}/{}/{} "
        "oldTarget={}/{}/{}/{}/{}/{}/{}/{} newTarget={}/{}/{}/{}/{}/{}/{}/{} "
        "oldGui={}/{}/{}/{}/{}/{} newGui={}/{}/{}/{}/{}/{}",
        origin ? origin : "UNKNOWN", surfaceChanged, metadataSemanticsChanged,
        metadataResourceChanged, targetChanged,
        guiSemanticsChanged, guiResourceChanged, old.surface.generation,
        static_cast<int>(old.surface.encoding), old.surface.channelDepth,
        static_cast<int>(old.surface.range), static_cast<int>(old.surface.nativeHlg),
        next.surface.generation, static_cast<int>(next.surface.encoding), next.surface.channelDepth,
        static_cast<int>(next.surface.range), static_cast<int>(next.surface.nativeHlg),
        old.metadata.generation, old.metadata.preparedResourceGeneration,
        static_cast<int>(old.metadata.encoding), static_cast<int>(old.metadata.primaries),
        static_cast<int>(old.metadata.transfer), static_cast<int>(old.metadata.range),
        static_cast<int>(old.metadata.staticMetadata), static_cast<int>(old.metadata.nativeHlg),
        static_cast<int>(old.metadata.kind),
        next.metadata.generation, next.metadata.preparedResourceGeneration,
        static_cast<int>(next.metadata.encoding), static_cast<int>(next.metadata.primaries),
        static_cast<int>(next.metadata.transfer), static_cast<int>(next.metadata.range),
        static_cast<int>(next.metadata.staticMetadata), static_cast<int>(next.metadata.nativeHlg),
        static_cast<int>(next.metadata.kind),
        old.target.generation, old.target.executionContextGeneration,
        static_cast<int>(old.target.encoding), static_cast<int>(old.target.range),
        old.target.allocationWidth, old.target.allocationHeight, static_cast<int>(old.target.format),
        static_cast<int>(old.target.nativeHlg),
        next.target.generation, next.target.executionContextGeneration,
        static_cast<int>(next.target.encoding), static_cast<int>(next.target.range),
        next.target.allocationWidth, next.target.allocationHeight, static_cast<int>(next.target.format),
        static_cast<int>(next.target.nativeHlg),
        old.gui.generation, static_cast<int>(old.gui.encoding), old.gui.sdrReferenceWhiteNits,
        static_cast<int>(old.gui.range), static_cast<int>(old.gui.nativeHlg),
        old.gui.preparedResourceGeneration,
        next.gui.generation, static_cast<int>(next.gui.encoding), next.gui.sdrReferenceWhiteNits,
        static_cast<int>(next.gui.range), static_cast<int>(next.gui.nativeHlg),
        next.gui.preparedResourceGeneration);
  }
  m_outputAdapterPreparation = preparation;

  // The first complete collector aggregate establishes the physical output
  // tuple used by the already-current presentation authorization. There is no
  // previously accepted adapter tuple to replace, so treating that adoption as
  // OUTPUT_ADAPTER_CHANGE would revoke the very authorization that prepared
  // the first native activation before it reaches the native edge. A later
  // aggregate does replace an existing tuple and must retain the established
  // revocation path below.
  if (!previousPreparation)
    return std::nullopt;

  auto revocation = BeginAuthorityRevocationLocked(
      {KODI::VIDEO::VideoAuthorityRevocationEvent::
           OUTPUT_ADAPTER_CHANGE,
       KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               OUTPUT_AUTHORITY |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               PLATFORM_PREPARATION |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               OUTPUT_TRANSITION},
      true);

  if (!revocation)
  {
    m_outputAdapterPreparation = previousPreparation;
    return std::nullopt;
  }

  return revocation;
}

std::optional<KODI::VIDEO::OutputPreparationPublicationResult>
CRenderManager::ValidateOutputPreparationCollectorPublicationLocked(
    uint64_t expectedCollectorQualificationGeneration) const
{
  using KODI::VIDEO::OutputPreparationPublicationResult;
  using KODI::VIDEO::OutputPreparationPublicationStatus;

  if (expectedCollectorQualificationGeneration == 0)
  {
    return OutputPreparationPublicationResult{
        OutputPreparationPublicationStatus::INVALID, 0};
  }

  if (expectedCollectorQualificationGeneration !=
      m_outputPreparationAuthority.QualificationGeneration())
  {
    return OutputPreparationPublicationResult{
        OutputPreparationPublicationStatus::STALE, 0};
  }

  if (!m_acceptingPresentations ||
      m_schedulerLifecycle !=
          KODI::VIDEO::PresentationLifecycleState::RUNNING)
  {
    return OutputPreparationPublicationResult{
        OutputPreparationPublicationStatus::LIFECYCLE_CLOSED, 0};
  }

  return std::nullopt;
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::TryPromoteOutputAdapterPreparationLocked(const char* origin)
{
  const PresentationFrame current = GetCurrentPresentation();
  const uint64_t timelineGeneration = m_dvdClock.GetTimingSnapshot().timelineGeneration;
  const auto command =
      BuildCurrentOutputAuthorizationCommandLocked(current, timelineGeneration);
  if (!command)
    return std::nullopt;

  const auto prepared = m_outputPreparationAuthority.PrepareForCurrentTarget(
      command->authorization, command->policy.desiredOutput, command->policy.outputEnvironment);
  LogOutputPreparationTransitionLocked(*command, prepared.status, false);
  if (!prepared.IsValid())
  {
    return std::nullopt;
  }

  if (m_outputAdapterPreparation &&
      HasSameOutputAdapterPreparation(*m_outputAdapterPreparation, prepared.preparation))
    return std::nullopt;

  if (m_outputAdapterPreparation &&
      KODI::VIDEO::HasSameOutputAdapterEnvironment(*m_outputAdapterPreparation,
                                                   prepared.preparation))
  {
    // The exact per-frame T publication advanced, but the persistent output environment and
    // target realization contract did not. Keep the newest qualification facts without
    // invalidating the output coordinator or creating a new transition correlation.
    m_outputAdapterPreparation = prepared.preparation;
    return std::nullopt;
  }

  if (m_outputAdapterPreparation &&
      HasSameNonGuiOutputAdapterPreparation(*m_outputAdapterPreparation, prepared.preparation))
  {
    // A GUI candidate became genuinely READY (or its GUI contract changed)
    // while the physical display/surface/image/render-target relationship is
    // unchanged. Keep the updated immutable GUI participant facts available
    // to the current command, but do not revoke that exact active output. The
    // caller dispatches the existing F-01 equivalent-successor command, which
    // revalidates and commits the GUI participant under the sole coordinator.
    m_outputAdapterPreparation = prepared.preparation;
    return std::nullopt;
  }

  return PublishOutputAdapterPreparationLocked(prepared.preparation, origin);
}

void CRenderManager::LogOutputPreparationTransitionLocked(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& current,
    KODI::VIDEO::VideoOutputPreparationStatus status,
    bool imageDescriptionRequested)
{
  using namespace KODI::VIDEO;

  uint64_t stableMailboxGeneration{0};
  uint64_t stableQualificationGeneration{0};
  if (const auto stable = GetStableOutputAuthorizationCommandLocked())
  {
    stableMailboxGeneration = stable->mailboxGeneration;
    stableQualificationGeneration = stable->qualificationGeneration;
  }

  const OutputPreparationComponentMask components =
      m_outputPreparationAuthority.StoredComponentMask();
  const OutputPreparationDiagnosticState state{stableMailboxGeneration,
                                                stableQualificationGeneration,
                                                components,
                                                status,
                                                imageDescriptionRequested};
  if (m_outputPreparationDiagnosticState &&
      m_outputPreparationDiagnosticState->stableMailboxGeneration ==
          state.stableMailboxGeneration &&
      m_outputPreparationDiagnosticState->stableQualificationGeneration ==
          state.stableQualificationGeneration &&
      m_outputPreparationDiagnosticState->components == state.components &&
      m_outputPreparationDiagnosticState->status == state.status &&
      m_outputPreparationDiagnosticState->imageDescriptionRequested ==
          state.imageDescriptionRequested)
  {
    return;
  }
  m_outputPreparationDiagnosticState = state;

  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
      "OUTPUT-PREPARATION state=EVALUATE stableMailbox={} stableQualification={} "
      "currentIdentity={}:{}:{} currentHandle={} components={}",
      stableMailboxGeneration, stableQualificationGeneration, current.authorization.identity.epoch,
      current.authorization.identity.sequence, current.authorization.identity.timelineGeneration,
      current.authorization.handle.ToString(), ToString(components));
  if (imageDescriptionRequested)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::ALWAYS, LOGINFO,
        "OUTPUT-PREPARATION state=IMAGE_DESCRIPTION_REQUESTED stableMailbox={} "
        "stableQualification={} components={}",
        stableMailboxGeneration, stableQualificationGeneration, ToString(components));
  }
  else if (status == VideoOutputPreparationStatus::VALID)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
        "OUTPUT-PREPARATION state=ACCEPTED stableMailbox={} stableQualification={} components={}",
        stableMailboxGeneration, stableQualificationGeneration, ToString(components));
  }
  else if (status == VideoOutputPreparationStatus::INVALID_AUTHORIZATION ||
           status == VideoOutputPreparationStatus::INVALID_OUTPUT_STATE ||
           status == VideoOutputPreparationStatus::STALE_RENDER_TARGET ||
           status == VideoOutputPreparationStatus::INCOHERENT_FACTS ||
           status == VideoOutputPreparationStatus::STATIC_METADATA_UNSUPPORTED ||
           status == VideoOutputPreparationStatus::NATIVE_HLG_UNSUPPORTED)
  {
    // Incoherent facts are the ordinary interval while a mailbox advances during an output
    // transition; the next preparation observes the settled generation.
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT,
        status == VideoOutputPreparationStatus::INCOHERENT_FACTS ? LOGDEBUG : LOGWARNING,
        "OUTPUT-PREPARATION state=REJECTED reason={} stableMailbox={} stableQualification={} "
        "components={}",
        ToString(status), stableMailboxGeneration, stableQualificationGeneration,
        ToString(components));
  }
  else
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
        "OUTPUT-PREPARATION state=WAITING missing={} stableMailbox={} stableQualification={} "
        "components={}",
        ToString(status), stableMailboxGeneration, stableQualificationGeneration,
        ToString(components));
  }
}

std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>
CRenderManager::BuildOutputImageDescriptionPreparationCommandLocked(const char* origin)
{
  using namespace KODI::VIDEO;
  uint64_t activeMetadataOwner{};
  uint64_t activeMetadataCreationOwner{};
  uint64_t activeMetadataResourceGeneration{};
  uint64_t activeMetadataToken{};
  uint64_t activeMetadataLifecycle{};
  uint64_t activeMetadataCorrelationLifetime{};
  uint64_t activeMetadataCorrelationGeneration{};
  {
    std::unique_lock platformLock(m_outputImageDescriptionPreparationPlatformMutex);
    if (m_outputImageDescriptionPreparationPlatform.expired())
      return std::nullopt;
  }

  if (!m_acceptingPresentations ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING)
    return std::nullopt;

  const PresentationFrame currentFrame = GetCurrentPresentation();
  const auto current = BuildCurrentOutputAuthorizationCommandLocked(
      currentFrame, m_dvdClock.GetTimingSnapshot().timelineGeneration);
  std::optional<CurrentOutputAuthorizationCommand> exactOutputCommand;
  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    exactOutputCommand = m_outputAuthority.CurrentCommand();
    if (const auto pendingCommand = m_outputAuthorizationMailbox.LatestCommand())
      exactOutputCommand = pendingCommand;
  }
  const auto surface = m_outputPreparationAuthority.StoredSurfacePreparation();
  if (!current)
    return std::nullopt;
  if (!exactOutputCommand)
    return std::nullopt;
  if (!exactOutputCommand->IsTransportValid())
    return std::nullopt;
  if (!HasSameQualifiedOutputPolicyContract(exactOutputCommand->policy, current->policy))
    return std::nullopt;
  const auto qualification =
      GetOutputImageDescriptionPreparationQualification(exactOutputCommand->policy);
  if (!qualification)
    return std::nullopt;
  if (!surface)
    return std::nullopt;
  if (surface->availability != OutputPreparationAvailability::AVAILABLE)
    return std::nullopt;
  if (!surface->range)
    return std::nullopt;
  uint64_t executionContextGeneration{0};
  if (*qualification ==
      OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET)
  {
    const auto executionContext =
        m_outputPreparationAuthority.StoredRenderTargetExecutionContextGeneration();
    if (!executionContext)
      return std::nullopt;
    if (!m_outputPreparationAuthority.HasExactRenderTargetQualification(current->authorization,
                                                                         *executionContext))
      return std::nullopt;
    executionContextGeneration = *executionContext;
  }

  const auto parameters = BuildOutputImageDescriptionPreparationContract(
      exactOutputCommand->policy.desiredOutput, *surface->range);
  if (!parameters)
    return std::nullopt;
  if (parameters->encoding != surface->encoding)
    return std::nullopt;

  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    if (m_outputAuthority.HasActiveRuntimeMetadataFor(*exactOutputCommand, *parameters))
      return std::nullopt;
    if (m_outputAdapterPreparation && m_outputAdapterPreparation->metadata.retainedRuntimeMetadata &&
        currentFrame.workTicket && !currentFrame.workTicketRevoked &&
        IsVideoPresentationWorkAuthorityCurrentLocked(*currentFrame.workTicket))
    {
      const auto physical = m_presentationTargetAuthority.Snapshot();
      if (physical.active && physical.active->AdmitsNewUse() && !physical.preparing)
      {
        const auto metadata = m_outputAuthority.ObserveRetainedPqTimelineMetadata(
            *current, *currentFrame.workTicket,
            {physical.active->generation, physical.active->identity});
        if (metadata && metadata->retainedRuntimeMetadata ==
                            m_outputAdapterPreparation->metadata.retainedRuntimeMetadata &&
            metadata->preparedResourceGeneration ==
                m_outputAdapterPreparation->metadata.preparedResourceGeneration &&
            HasSameQualifiedPhysicalAuthorization(current->authorization,
                                                  exactOutputCommand->authorization))
          return std::nullopt;
      }
    }
    if (const auto* binding = m_outputAuthority.MetadataOwnerBinding())
    {
      activeMetadataOwner = binding->ownerInstanceIdentity
                                ? binding->ownerInstanceIdentity->value
                                : 0;
      activeMetadataCreationOwner = binding->creationOwnerInstanceIdentity
                                        ? binding->creationOwnerInstanceIdentity->value
                                        : 0;
      activeMetadataResourceGeneration = binding->ownerResourceGeneration.value_or(0);
      activeMetadataToken = binding->requirement.token
                                ? binding->requirement.token->generation
                                : 0;
      activeMetadataLifecycle = static_cast<uint64_t>(binding->lifecycle);
      activeMetadataCorrelationLifetime =
          binding->correlation ? binding->correlation->coordinatorLifetimeIdentity.value : 0;
      activeMetadataCorrelationGeneration =
          binding->correlation ? binding->correlation->transitionGeneration : 0;
    }
  }

  OutputImageDescriptionPreparationCommand command{
      exactOutputCommand->authorization,
      exactOutputCommand->policy.desiredOutput,
      *parameters,
      exactOutputCommand->mailboxGeneration,
      exactOutputCommand->qualificationGeneration,
      m_outputPreparationAuthority.QualificationGeneration(),
      *qualification,
      executionContextGeneration,
      0,
      m_outputAdapterPreparation ? m_outputAdapterPreparation->gui.preparedResourceGeneration : 0};
  if (!command.outputCommandMailboxGeneration || !command.transitionGeneration ||
      !command.collectorQualificationGeneration ||
      (command.qualificationMode ==
           OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET &&
       !command.executionContextGeneration))
    return std::nullopt;

  if (m_lastOutputImageDescriptionPreparationCommand &&
      HasSameOutputImageDescriptionPreparationIntent(
          *m_lastOutputImageDescriptionPreparationCommand, command))
    return std::nullopt;
  if (m_outputImageDescriptionPreparationRequestGeneration ==
      std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  command.requestGeneration = ++m_outputImageDescriptionPreparationRequestGeneration;
  if (!command.IsValid())
    return std::nullopt;
  m_lastOutputImageDescriptionPreparationCommand = command;
  const auto& outputAuthorization = *exactOutputCommand;
  const auto* const candidateScope = outputAuthorization.candidatePreparationScope
                                        ? &*outputAuthorization.candidatePreparationScope
                                        : nullptr;
  const auto* const runtimeScope = outputAuthorization.runtimeOutputCandidateScope
                                      ? &*outputAuthorization.runtimeOutputCandidateScope
                                      : nullptr;
  const uint64_t environmentDisplay = candidateScope
                                          ? candidateScope->outputEnvironment.displayGeneration
                                          : runtimeScope ? runtimeScope->outputEnvironment.displayGeneration
                                                         : 0;
  const uint64_t environmentSettings = candidateScope
                                           ? candidateScope->outputEnvironment.settingsGeneration
                                           : runtimeScope ? runtimeScope->outputEnvironment.settingsGeneration
                                                          : 0;
  const uint64_t outputPolicyAuthority = candidateScope
                                            ? candidateScope->outputPolicy.authorityIdentity
                                            : runtimeScope ? runtimeScope->outputPolicy.authorityIdentity
                                                           : 0;
  const uint64_t outputPolicyGeneration = candidateScope
                                              ? candidateScope->outputPolicy.generation
                                              : runtimeScope ? runtimeScope->outputPolicy.generation
                                                             : 0;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
      "IMAGE-DESCRIPTION-LIFECYCLE phase=CREATE origin={} request={} owner={} source={}:{}:{} "
      "handle={} authGen={}/{}/{} mailbox={} transition={} collector={} target={}/{}/{} "
      "output={}/{} parameters={}/{}/{}/{} candidateOwner={} candidateRuntime={} "
      "candidateExecution={} candidateImageDescription={} candidateTarget={} guiResource={} "
      "scopeSource={}:{}:{} intent={} "
      "environment={}/{} policy={}:{} activeMetadata={}/{}/{}/{}/{} correlation={}:{} "
      "runtimeRequest={}",
      origin ? origin : "UNKNOWN", command.requestGeneration,
      static_cast<int>(outputAuthorization.authorization.owner),
      outputAuthorization.authorization.identity.epoch,
      outputAuthorization.authorization.identity.sequence,
      outputAuthorization.authorization.identity.timelineGeneration,
      outputAuthorization.authorization.handle.ToString(),
      outputAuthorization.authorization.rendererGeneration,
      outputAuthorization.authorization.displayGeneration,
      outputAuthorization.authorization.settingsGeneration,
      command.outputCommandMailboxGeneration, command.transitionGeneration,
      command.collectorQualificationGeneration,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetGeneration.value
          : 0,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetIdentity.surface.generation
          : 0,
      command.authorization.targetUse
          ? command.authorization.targetUse->targetIdentity.drawable.value
          : 0,
      command.authorization.targetUse
          ? static_cast<int>(command.authorization.targetUse->targetIdentity.output.targetEncoding)
          : static_cast<int>(OutputEncoding::INVALID),
      command.authorization.targetUse
          ? static_cast<int>(command.authorization.targetUse->targetIdentity.output.surfaceEncoding)
          : static_cast<int>(OutputSurfaceEncoding::SDR),
      static_cast<int>(command.parameters.encoding), static_cast<int>(command.parameters.primaries),
      static_cast<int>(command.parameters.transfer), static_cast<int>(command.parameters.range),
      candidateScope ? candidateScope->runtimeCandidateOwner.value : 0,
      candidateScope ? candidateScope->runtimeGeneration : 0,
      candidateScope ? candidateScope->executionContextGeneration : 0,
      candidateScope ? candidateScope->imageDescriptionResourceGeneration : 0,
      candidateScope ? candidateScope->presentationGeneration.value : 0,
      command.guiPreparedResourceGeneration,
      candidateScope ? candidateScope->sourceIdentity.epoch : 0,
      candidateScope ? candidateScope->sourceIdentity.sequence : 0,
      candidateScope ? candidateScope->sourceIdentity.timelineGeneration : 0,
      candidateScope ? candidateScope->intentGeneration : 0,
      environmentDisplay, environmentSettings, outputPolicyAuthority, outputPolicyGeneration,
      activeMetadataOwner, activeMetadataCreationOwner, activeMetadataResourceGeneration,
      activeMetadataToken, activeMetadataLifecycle,
      activeMetadataCorrelationLifetime, activeMetadataCorrelationGeneration,
      outputAuthorization.authorization.runtimeOutputRequest
          ? outputAuthorization.authorization.runtimeOutputRequest->generation
          : 0);
  LogOutputPreparationTransitionLocked(
      *current, VideoOutputPreparationStatus::MISSING_OUTPUT_METADATA, true);
  return command;
}

void CRenderManager::NotifyOwnerOutputAuthorizationMailbox()
{
  if (!m_outputAuthorizationMailboxServicePending.load(std::memory_order_acquire) ||
      m_outputAuthorizationMailboxActivationDeferred.load(std::memory_order_acquire))
    return;
  const auto* const winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->UsesNativeOwnerMediaExecution())
    return;
  const auto port = CServiceBroker::GetAppPort();
  if (port)
    port->NotifyWorkAvailable(ApplicationWakeReason::OUTPUT_AUTHORITY_MAILBOX);
}

KODI::VIDEO::CurrentOutputMailboxResult CRenderManager::PublishOutputAuthorizationCommandLocked(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  KODI::VIDEO::CurrentOutputMailboxResult result;
  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    result = m_outputAuthorizationMailbox.Publish(command);
    if (result == KODI::VIDEO::CurrentOutputMailboxResult::GENERATION_EXHAUSTED ||
        result == KODI::VIDEO::CurrentOutputMailboxResult::ALLOCATION_FAILED)
      m_outputAuthorityDeferredDiagnostics |= OUTPUT_AUTHORITY_MAILBOX_EXHAUSTED;
    m_outputAuthorizationMailboxServicePending.store(true, std::memory_order_release);
  }
  NotifyOwnerOutputAuthorizationMailbox();
  return result;
}

std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
CRenderManager::PublishOutputAuthorizationCommandAndCopyLocked(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
{
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> published;
  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    const auto result = m_outputAuthorizationMailbox.Publish(command);
    if (result != KODI::VIDEO::CurrentOutputMailboxResult::DEFERRED &&
        result != KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED)
      m_outputAuthorityDeferredDiagnostics |= OUTPUT_AUTHORITY_MAILBOX_EXHAUSTED;
    else if (result == KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED)
      published = m_outputAuthorizationMailbox.LatestCommand();
    m_outputAuthorizationMailboxServicePending.store(true, std::memory_order_release);
  }
  NotifyOwnerOutputAuthorizationMailbox();
  return published;
}

void CRenderManager::DrainOutputAuthorizationMailbox(const std::function<void()>& afterPreparation,
                                              const std::function<void()>& beforeDiagnostic)
{
  const ScopeExit refreshMailboxServicePending([this]
  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    m_outputAuthorizationMailboxServicePending.store(
        !m_outputAuthorizationMailbox.Empty() || m_outputAuthorityDeferredDiagnostics != 0,
        std::memory_order_release);
  });

  while (true)
  {
    std::optional<KODI::VIDEO::CurrentOutputMailboxEvent> event;
    bool needsTimelineRebindWitness{false};
    uint8_t deferredDiagnostics{0};
    {
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      if (m_outputAuthorizationMailbox.ActivationDeferred())
        return;
      event = m_outputAuthorizationMailbox.Peek();
      needsTimelineRebindWitness = m_outputAuthority.NeedsTimelineRebindWitness();
      deferredDiagnostics = m_outputAuthorityDeferredDiagnostics;
      m_outputAuthorityDeferredDiagnostics = 0;
    }

    if (deferredDiagnostics != 0)
    {
      if (beforeDiagnostic)
        beforeDiagnostic();
      if ((deferredDiagnostics & OUTPUT_AUTHORITY_QUALIFICATION_EXHAUSTED) != 0)
        CLog::LogF(LOGWARNING, "OUTPUT-AUTHORITY qualification generation exhausted");
      if ((deferredDiagnostics & OUTPUT_AUTHORITY_MAILBOX_EXHAUSTED) != 0)
        CLog::LogF(LOGWARNING, "OUTPUT-AUTHORITY mailbox generation exhausted");
    }
    if (!event)
      return;

    // Activation-deferred commands are retained in FIFO order, but have not crossed the
    // platform authorization handoff yet. Deliver only the front event and leave it queued if
    // the platform cannot accept it; returning here avoids consuming or spinning on that event.
    if (event->requiresPlatformHandoff)
    {
      if (!event->command || !event->command->IsTransportValid())
        return;
      auto* winSystem = CServiceBroker::GetWinSystem();
      if (!winSystem)
        return;
      const auto status = winSystem->DeliverCurrentOutputAuthorizationCommandWithStatus(
          *event->command);
      using DeliveryStatus =
          KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
      if (status == DeliveryStatus::STALE)
      {
        // The platform has authoritatively rejected this exact deferred transition command:
        // its pending coordinator transaction has already been superseded or promoted. Keep
        // the newer coordinator/physical record untouched, but terminalize this FIFO transport
        // entry so later valid commands are not permanently blocked behind it.
        bool consumed{false};
        {
          std::unique_lock authorityLock(m_outputAuthorityMutex);
          if (m_outputAuthorizationMailbox.ActivationDeferred())
            return;
          consumed = m_outputAuthorizationMailbox.Matches(*event) &&
                     m_outputAuthorizationMailbox.Consume(*event);
        }
        if (!consumed)
          return;
        CLog::LogF(LOGINFO,
                   "OUTPUT-AUTHORITY deferred-command result=TERMINAL_STALE mailbox={} "
                   "qualification={}",
                   event->command->mailboxGeneration, event->qualificationGeneration);
        continue;
      }
      if (status != DeliveryStatus::ACCEPTED && status != DeliveryStatus::DUPLICATE &&
          status != DeliveryStatus::PENDING)
        return;
    }

    const auto prepared = KODI::VIDEO::PrepareVideoOutputAuthorityEvent(*event);
    if (afterPreparation)
      afterPreparation();

    std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> exactActiveTarget;
    using InvalidationMode = KODI::VIDEO::CurrentOutputInvalidationMode;
    using MailboxEventType = KODI::VIDEO::CurrentOutputMailboxEventType;
    if ((event->type == MailboxEventType::INVALIDATION &&
         (event->invalidationMode == InvalidationMode::REQUALIFY_COMMITTED_OUTPUT ||
          event->invalidationMode == InvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE)) ||
        (event->type == MailboxEventType::COMMAND &&
         (needsTimelineRebindWitness ||
          (event->command && event->command->preparation &&
           event->command->preparation->metadata.retainedRuntimeMetadata))))
    {
      const auto presentation = m_presentationTargetAuthority.Snapshot();
      const bool retainedMetadata = event->command && event->command->preparation &&
          event->command->preparation->metadata.retainedRuntimeMetadata.has_value();
      if (presentation.active && presentation.active->AdmitsNewUse() &&
          (!retainedMetadata || !presentation.preparing))
        exactActiveTarget = KODI::VIDEO::PresentationTargetUseCorrelation{
            presentation.active->generation, presentation.active->identity};
    }

    std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> exactCurrentCandidateTarget;
    if (event->type == KODI::VIDEO::CurrentOutputMailboxEventType::COMMAND && event->command &&
        event->command->candidatePreparationScope && event->command->authorization.targetUse)
    {
      auto* winSystem = CServiceBroker::GetWinSystem();
      bool candidateTargetCurrent{false};
      if (winSystem && event->command->candidateFrameAuthorization)
        candidateTargetCurrent = winSystem->IsOutputPreparationCandidateFrameCurrent(
            *event->command->candidateFrameAuthorization);
      else if (winSystem)
        candidateTargetCurrent = winSystem->IsOutputPreparationCandidateCurrent(
            *event->command->candidatePreparationScope);
      if (candidateTargetCurrent)
        exactCurrentCandidateTarget = event->command->authorization.targetUse;
    }

    KODI::VIDEO::VideoOutputAuthorityObservation observation;
    bool committed{false};
    {
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      if (m_outputAuthorizationMailbox.ActivationDeferred())
        return;
      if (!m_outputAuthorizationMailbox.Matches(*event))
      {
        observation.classification = KODI::VIDEO::VideoOutputAuthorityClassification::REJECTED;
        observation.reason = KODI::VIDEO::VideoOutputAuthorityReason::STALE_MAILBOX_GENERATION;
        observation.shouldLog = true;
      }
      else
      {
        observation = m_outputAuthority.CommitPrepared(
            prepared, event->qualificationGeneration, exactActiveTarget,
            exactCurrentCandidateTarget);
        if (observation.reason != KODI::VIDEO::VideoOutputAuthorityReason::GENERATION_EXHAUSTED)
        committed = m_outputAuthorizationMailbox.Consume(*event);
      }
    }

    bool candidateCorrelationBound{true};
    if (committed && observation.correlation && event->command &&
        event->command->candidatePreparationScope)
    {
      auto* winSystem = CServiceBroker::GetWinSystem();
      if (event->command->candidateFrameAuthorization)
      {
        const auto& frameAuthorization = *event->command->candidateFrameAuthorization;
        candidateCorrelationBound = winSystem &&
            winSystem->IsOutputPreparationCandidateFrameCurrent(frameAuthorization) &&
            m_outputPreparationAuthority.BindCandidateCorrelation(frameAuthorization,
                                                                  *observation.correlation);
      }
      else
      {
        candidateCorrelationBound = winSystem &&
            winSystem->IsOutputPreparationCandidateCurrent(
                *event->command->candidatePreparationScope) &&
            m_outputPreparationAuthority.BindCandidateCorrelation(
                *event->command->candidatePreparationScope, *observation.correlation);
      }
      if (!candidateCorrelationBound)
        CLog::Log(LOGERROR,
                  "OUTPUT-CANDIDATE-QUALIFICATION correlation rejected stale candidate scope");
    }

    // Bind only exact changed metadata/GUI owner evidence to the transition produced by this
    // committed command. The owner generations below remain provenance; the authority/coordinator
    // allocates their separate opaque resource tokens.
    if (committed && observation.correlation && candidateCorrelationBound)
    {
      if (auto* winSystem = CServiceBroker::GetWinSystem())
      {
        const auto* desiredOutput = event->command ? &event->command->policy.desiredOutput : nullptr;
        if (observation.coordinatorRequest && event->command)
          winSystem->OnVideoOutputTransitionRequested(
              *observation.coordinatorRequest, event->command->authorization, desiredOutput, *this);
      }
    }

    if (event->command && event->command->candidatePreparationScope)
    {
      const auto* prep = event->command->preparation ? &*event->command->preparation : nullptr;
      KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING,
                "OUTPUT-AUTHORITY-OWNER-PROBE committed={} correlation={} candidateBound={} "
                "preparation={} metadataKind={} metadataGen={} guiEncoding={} guiGen={} "
                "transitionRequest={}",
                committed, observation.correlation.has_value(), candidateCorrelationBound,
                prep != nullptr, prep ? static_cast<int>(prep->metadata.kind) : -1,
                prep ? prep->metadata.preparedResourceGeneration : 0,
                prep ? static_cast<int>(prep->gui.encoding) : -1,
                prep ? prep->gui.preparedResourceGeneration : 0,
                observation.coordinatorRequest.has_value());
    }
    if (committed && event->command && event->command->preparation && observation.correlation)
    {
      const auto& command = *event->command;
      const auto& preparation = *command.preparation;
      std::optional<uint64_t> metadataOwnerGeneration;
      bool metadataReadyEvidence{false};
      if (preparation.metadata.kind ==
              KODI::VIDEO::OutputMetadataPreparationKind::NATIVE_SDR &&
          preparation.metadata.preparedResourceGeneration == 0)
      {
        metadataReadyEvidence = true;
      }
      else if (command.candidatePreparationScope &&
               KODI::VIDEO::IsGamescopeWsiHdr10MetadataWithoutDescription(
                   *command.candidatePreparationScope, preparation.metadata))
      {
        // WSI-owned PQ has a validated candidate witness, not a Kodi image-description
        // object. Report NOT_REQUIRED for precisely this candidate correlation.
        metadataReadyEvidence = true;
      }
      else if (preparation.metadata.kind ==
                   KODI::VIDEO::OutputMetadataPreparationKind::PREPARED_RESOURCE &&
               preparation.metadata.preparedResourceGeneration != 0 &&
               !preparation.metadata.retainedRuntimeMetadata)
      {
        // This immutable adapter preparation is only promoted by the collector after the exact
        // image-description READY publication has passed owner/request qualification.
        metadataOwnerGeneration = preparation.metadata.preparedResourceGeneration;
        metadataReadyEvidence = true;
      }

      std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> guiOwnerResource;
      bool guiReadyEvidence{false};
      // A candidate-scoped SDR_DIRECT GUI is the candidate's own composition graph, published
      // with that runtime's generation rather than 0; it has no separate participant snapshot.
      const bool directCandidateGraphGui =
          command.candidatePreparationScope && command.candidatePreparationScope->IsValid() &&
          preparation.gui.encoding == KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT &&
          (preparation.gui.preparedResourceGeneration == 0 ||
           preparation.gui.preparedResourceGeneration ==
               command.candidatePreparationScope->runtimeGeneration);
      if (directCandidateGraphGui ||
          (preparation.gui.encoding == KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT &&
           preparation.gui.preparedResourceGeneration == 0))
      {
        guiReadyEvidence = true;
      }
      else if (preparation.gui.preparedResourceGeneration != 0 && command.guiPreparation)
      {
        if (const auto* winSystem = CServiceBroker::GetWinSystem())
        {
          const auto snapshot = winSystem->GetGuiCompositeParticipantSnapshot();
          if (snapshot && snapshot->ready &&
              KODI::VIDEO::SameGuiCompositePreparationRequest(
                  snapshot->ready->request, *command.guiPreparation) &&
              snapshot->ready->resource.generation ==
                  preparation.gui.preparedResourceGeneration)
          {
            guiOwnerResource = snapshot->ready->resource;
            guiReadyEvidence = true;
          }
          else if (snapshot && command.candidatePreparationScope &&
                   command.candidatePreparationScope->IsValid() &&
                   preparation.gui.preparedResourceGeneration ==
                       command.candidatePreparationScope->runtimeGeneration &&
                   KODI::VIDEO::IsExactReusableActiveGuiCompositeRequalification(
                       *snapshot, *command.guiPreparation))
          {
            // The platform GUI participant may legitimately reuse its exact ACTIVE physical
            // resource for this request. The new Vulkan runtime still owns a distinct GUI
            // composition resource, so bind that candidate graph (not the predecessor's
            // ColorManager resource) to this output-transition correlation.
            const auto& scope = *command.candidatePreparationScope;
            guiOwnerResource = KODI::VIDEO::GuiCompositeResourceIdentity{
                scope.runtimeGeneration, scope.runtimeCandidateOwner};
            guiReadyEvidence = true;
          }
        }
      }

      if (metadataReadyEvidence || guiReadyEvidence)
      {
        std::unique_lock authorityLock(m_outputAuthorityMutex);
        if (metadataReadyEvidence)
        {
          const auto metadataStatus = m_outputAuthority.ReportMetadataOwnerReady(
              *observation.correlation, metadataOwnerGeneration);
          if (command.candidatePreparationScope)
            KODI_OUTPUT_TRANSITION_DIAG_LOG(LOGWARNING, "OUTPUT-AUTHORITY-OWNER kind=METADATA status={}",
                      static_cast<int>(metadataStatus));
        }
        // A candidate-scoped SDR_DIRECT composition graph is the GUI owner itself. The
        // platform transition callback registers that exact runtime owner before this generic
        // adapter evidence runs; reporting a resource-less GUI fact here would conflict with
        // the concrete candidate graph binding.
        const bool directCandidateGraphOwner = directCandidateGraphGui;
        if (guiReadyEvidence && !directCandidateGraphOwner)
          static_cast<void>(m_outputAuthority.ReportGuiOwnerReady(
              *observation.correlation, guiOwnerResource));
        else if (guiReadyEvidence && directCandidateGraphOwner &&
                 command.candidatePreparationScope->IsValid())
        {
          // Report the candidate's own composition graph as the exact GUI owner while this
          // command is current, so the authority's candidate-scoped validation can qualify it.
          const auto& scope = *command.candidatePreparationScope;
          const auto status = m_outputAuthority.ReportGuiOwnerReady(
              *observation.correlation,
              KODI::VIDEO::GuiCompositeResourceIdentity{scope.runtimeGeneration,
                                                        scope.runtimeCandidateOwner});
          KODI_OUTPUT_TRANSITION_DIAG_LOG(
              LOGINFO, "OUTPUT-AUTHORITY-OWNER kind=GUI_DIRECT_CANDIDATE status={} owner={} runtime={}",
              static_cast<int>(status), scope.runtimeCandidateOwner.value, scope.runtimeGeneration);
        }
      }
    }

    if (beforeDiagnostic)
      beforeDiagnostic();
    if (observation.reason == KODI::VIDEO::VideoOutputAuthorityReason::GENERATION_EXHAUSTED)
    {
      CLog::LogF(LOGWARNING, "OUTPUT-AUTHORITY observation generation exhausted");
      return;
    }
    if (!committed &&
        observation.reason != KODI::VIDEO::VideoOutputAuthorityReason::STALE_MAILBOX_GENERATION)
    {
      CLog::LogF(LOGERROR, "OUTPUT-AUTHORITY serialized mailbox consume failed");
      return;
    }
    if (!observation.shouldLog)
      continue;

    if (event->command)
    {
      const auto& command = *event->command;
      const auto& generations = command.policy;
      const auto adapterGenerations =
          command.preparation
              ? KODI::VIDEO::VideoOutputContractGenerations{generations.rendererGeneration,
                                                            generations.displayGeneration,
                                                            generations.settingsGeneration,
                                                            command.preparation->surface.generation,
                                                            command.preparation->metadata
                                                                .generation,
                                                            command.preparation->metadata
                                                                .preparedResourceGeneration,
                                                            command.preparation->target.generation,
                                                            command.preparation->target
                                                                .executionContextGeneration,
                                                            command.preparation->gui.generation,
                                                            command.preparation->gui
                                                                .preparedResourceGeneration}
              : KODI::VIDEO::VideoOutputContractGenerations{};
      CLog::LogF(
          LOGDEBUG,
          "OUTPUT-AUTHORITY identity={}:{}:{} handle={} policy={}/{}/{} "
          "adapters={}/{}/{}/{}/{}/{}/{} "
          "output={} classification={} reason={} build={}",
          command.authorization.identity.epoch, command.authorization.identity.sequence,
          command.authorization.identity.timelineGeneration,
          command.authorization.handle.ToString(), generations.rendererGeneration,
          generations.displayGeneration, generations.settingsGeneration,
          adapterGenerations.surfaceAdapterGeneration, adapterGenerations.metadataAdapterGeneration,
          adapterGenerations.metadataPreparedResourceGeneration,
          adapterGenerations.renderTargetAdapterGeneration,
          adapterGenerations.executionContextGeneration, adapterGenerations.guiAdapterGeneration,
          adapterGenerations.guiPreparedResourceGeneration,
          static_cast<int>(generations.desiredOutput.encoding),
          static_cast<int>(observation.classification), static_cast<int>(observation.reason),
          static_cast<int>(observation.buildStatus));
    }
    else
    {
      CLog::LogF(LOGDEBUG, "OUTPUT-AUTHORITY invalidation={} classification={} reason={}",
                 event->qualificationGeneration, static_cast<int>(observation.classification),
                 static_cast<int>(observation.reason));
    }
  }
}

bool CRenderManager::ServiceOutputAuthorizationMailbox()
{
  if (!m_outputAuthorizationMailboxServicePending.load(std::memory_order_acquire) ||
      m_outputAuthorizationMailboxActivationDeferred.load(std::memory_order_acquire))
    return false;
  DrainOutputAuthorizationMailbox();
  return true;
}

bool CRenderManager::IsVideoOutputPreparationIntentCurrent(
    const KODI::VIDEO::VideoOutputPreparationRequest& request) const
{
  if (!request.IsValid())
    return false;

  // Same authorities as IsVideoOutputPreparationRequestCurrent(), but scoped to the preparation
  // intent rather than the individual decoded picture: m_lastVideoOutputPreparationRequest
  // advances on every submitted picture while the runtime preparation it names is shared by
  // consecutive pictures (see VideoOutputPreparationRequest::SameIntent).
  std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
  const auto& last = m_lastVideoOutputPreparationRequest;
  if (!last || !last->SameIntent(request) || last->intentGeneration != request.intentGeneration ||
      last->sourceIdentity.sequence < request.sourceIdentity.sequence ||
      !m_pRenderer ||
      m_pRenderer->GetRendererExecutionGeneration() != request.rendererExecutionGeneration ||
      m_schedulerLifecycleGeneration != request.rendererLifecycleGeneration ||
      !m_acceptingPresentations || m_terminalShutdownPending ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      m_dvdClock.GetTimelineGeneration() != request.sourceIdentity.timelineGeneration ||
      m_sourceLifetimeAuthority !=
          ::VideoSourceLifetimeIdentity{request.sourceIdentity.epoch,
                                        request.sourceIdentity.timelineGeneration})
    return false;

  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  return snapshots && snapshots->HasValidGenerations() &&
         snapshots->renderer.generation == request.rendererPolicyGeneration &&
         snapshots->display.generation == request.displayPolicyGeneration &&
         snapshots->settings.generation == request.settingsPolicyGeneration;
}

CRenderManager::PresentationSnapshot CRenderManager::GetPresentationSnapshot() const
{
  std::unique_lock lock(m_presentlock);
  return {GetCurrentPresentation(), m_past, m_presentstep};
}

bool CRenderManager::CanSkipPlayerGuiPassForRetainedVideo(bool* subtitleWork) const
{
  if (subtitleWork)
    *subtitleWork = false;
  if (!ValidateRendererLifecycleThread())
    return false;

  auto* winSystem = CServiceBroker::GetWinSystem();
  const bool compatibilityWayland = winSystem && !winSystem->UsesNativeOwnerMediaExecution() &&
                                    winSystem->GetName() == "wayland";
  const bool qualifiedComposite = compatibilityWayland && winSystem->CanRetainGuiForVideo();
  const auto reject = [compatibilityWayland](const char* reason)
  {
    if (compatibilityWayland)
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG, "GL-PLAYER-GUI-RETENTION result=REJECT reason={}", reason);
    return false;
  };

  std::unique_lock stateLock(m_statelock);
  std::unique_lock presentationLock(m_presentlock);

  if (m_renderState != STATE_CONFIGURED || !m_pRenderer)
    return reject("renderer-unconfigured");
  if (!m_pRenderer->SupportsIndependentPlayerGuiReuse() || m_pRenderer->IsGuiLayer())
    return reject("renderer-gui-ordering");
  if (!m_acceptingPresentations || m_terminalShutdownPending ||
      m_ownershipInvariantFailed || m_admissionClosurePendingRevocation ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      !m_showVideo.load())
    return reject("scheduler-lifecycle");

  // An independently composed GUI target does not imply a video plane.
  // Keep native plane admission unchanged and require the exact backend
  // publication for compatibility compositing into the main framebuffer.
  if (!m_pRenderer->HasVideoPlane() &&
      (!qualifiedComposite || m_pRenderer->VideoBypassesFramebuffer()))
    return reject("composite-or-framebuffer-topology");

  const auto current = GetCurrentPresentation();
  if (!current.handle.QueueIndexValid(m_QueueSize) ||
      !current.handle.HasGeneration() ||
      !current.identity.IsPresentationAdmissible() ||
      current.identity.timelineGeneration != m_dvdClock.GetTimelineGeneration())
    return reject("current-picture");

  auto* renderSystem = CServiceBroker::GetRenderSystem();
  const bool nativeSubtitleRetention = winSystem && renderSystem &&
      winSystem->UsesNativeOwnerMediaExecution() &&
      renderSystem->GetRenderBackend() == RenderBackend::VULKAN &&
      winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF;
  if (nativeSubtitleRetention)
  {
    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    const auto observed = m_overlays.ObservedGuiContent(current.handle.index, src, dst, view);
    const bool required = !observed ||
        !renderSystem->HasCurrentGuiSubtitleContent(observed->epoch, observed->revision);
    if (subtitleWork)
      *subtitleWork = required;
    if (required)
      return false;
  }
  else if (m_overlays.HasVisibleOverlay(current.handle.index))
    return reject("visible-player-overlay");

  if (m_renderDebug || m_renderedDebugOverlay)
    return reject("player-debug-overlay");
  if (m_bTriggerUpdateResolution)
    return reject("resolution-change");
  if (qualifiedComposite && m_forceNext)
    return reject("forced-selection");
  if (qualifiedComposite && m_hasCaptures.load(std::memory_order_acquire))
    return reject("player-capture");
  if (qualifiedComposite && m_processingReexecutionRequested.load(std::memory_order_acquire))
    return reject("processing-reexecution");

  // Preserve the GUI-side output-preparation collector whenever the
  // output authority has unresolved transition or mailbox obligations.
  // Existing lock order: state -> presentation -> output authority.
  std::lock_guard authorityLock(m_outputAuthorityMutex);
  const auto& coordinator = m_outputAuthority.Coordinator();

  if (coordinator.GetPending())
    return reject("output-pending");
  if (!coordinator.GetRetiring().empty())
    return reject("output-retiring");
  if (m_outputAuthorizationMailbox.PendingCount() != 0)
    return reject("output-mailbox-pending");
  if (m_outputAuthorizationMailbox.ActivationDeferral())
    return reject("output-activation-deferred");
  return true;
}

bool CRenderManager::HasVisibleOverlay() const
{
  const PresentationSnapshot snapshot = GetPresentationSnapshot();

  return snapshot.current.handle.QueueIndexValid(m_QueueSize) &&
         m_overlays.HasVisibleOverlay(snapshot.current.handle.index);
}

void CRenderManager::RenderCapture(CRenderCapture* capture)
{
  if (!ValidateRendererLifecycleThread())
  {
    CLog::LogF(LOGERROR, "renderer capture rejected from a non-owner thread");
    capture->SetState(CAPTURESTATE_FAILED);
    return;
  }

  const PresentationSnapshot snapshot = GetPresentationSnapshot();

  if (!m_pRenderer || !snapshot.current.handle.QueueIndexValid(m_QueueSize) ||
      !m_pRenderer->RenderCapture(snapshot.current.handle, capture))
  {
    capture->SetState(CAPTURESTATE_FAILED);
  }
}

void CRenderManager::RemoveCaptures()
{
  std::unique_lock lock(m_captCritSect);

  while (m_captureWaitCounter > 0)
  {
    for (auto entry : m_captures)
    {
      entry.second->GetEvent().Set();
    }
    CSingleExit lockexit(m_captCritSect);
    KODI::TIME::Sleep(10ms);
  }

  for (auto entry : m_captures)
  {
    delete entry.second;
  }
  m_captures.clear();
  m_hasCaptures.store(false, std::memory_order_release);
}

void CRenderManager::SetViewMode(int iViewMode)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->SetViewMode(iViewMode);
  m_playerPort->VideoParamsChange();
}

RESOLUTION CRenderManager::GetResolution()
{
  RESOLUTION res = CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution();

  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_UNCONFIGURED)
    return res;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
    res = CResolutionUtils::ChooseBestResolution(m_fps, m_picture.iWidth, m_picture.iHeight,
                                                 !m_picture.stereoMode.empty());

  return res;
}

void CRenderManager::Render(bool clear, DWORD flags, DWORD alpha, bool gui)
{
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH RM_RENDER_ENTER gui={} show={} rendererPresent={} "
      "rendererConfigured=deferred",
      gui, m_showVideo.load(), m_pRenderer != nullptr);
  if (!ValidateRendererLifecycleThread())
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-FRAME-DISPATCH RM_RENDER_SKIP predicate=LIFECYCLE_THREAD");
    CLog::LogF(LOGERROR, "renderer use rejected from a non-owner thread");
    return;
  }

  const PresentationSnapshot snapshot = GetPresentationSnapshot();
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH RM_RENDER_SNAPSHOT current={}",
                             snapshot.current.handle.ToString());

  if (KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
  {
    const bool currentValid = snapshot.current.handle.QueueIndexValid(m_QueueSize) &&
                              snapshot.current.handle.HasGeneration();
    const bool pastValid = snapshot.past.QueueIndexValid(m_QueueSize) &&
                           snapshot.past.HasGeneration();
    const KODI::VIDEO::PresentationCadenceOwnership ownership{
        currentValid ? snapshot.current.handle.index : -1,
        currentValid ? snapshot.current.handle.generation : 0,
        currentValid ? KODI::VIDEO::PresentationCadenceSlotState::PRESENT_CURRENT
                     : KODI::VIDEO::PresentationCadenceSlotState::NONE,
        pastValid ? snapshot.past.index : -1,
        pastValid ? snapshot.past.generation : 0,
        pastValid ? KODI::VIDEO::PresentationCadenceSlotState::PRESENT_PAST
                  : KODI::VIDEO::PresentationCadenceSlotState::NONE};
    KODI::VIDEO::CPresentationCadenceTrace::RecordOwnership(ownership);
    const auto serials = KODI::VIDEO::CPresentationCadenceTrace::CurrentSerials();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-CADENCE render-manager-render loop={} swap={} current={} currentState={} "
        "past={} pastState={} step={} renderingVideo={} renderingVideoLayer={}",
        serials.renderLoopSerial, serials.swapSerial, snapshot.current.handle.ToString(),
        KODI::VIDEO::PresentationCadenceSlotStateName(ownership.currentState),
        snapshot.past.ToString(),
        KODI::VIDEO::PresentationCadenceSlotStateName(ownership.pastState),
        static_cast<int>(snapshot.step), m_showVideo.load(),
        m_pRenderer->VideoBypassesFramebuffer());
  }

  CSingleExit exitLock(CServiceBroker::GetWinSystem()->GetGfxContext());

  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_CONFIGURED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-FRAME-DISPATCH RM_RENDER_SKIP predicate=NOT_CONFIGURED");
      return;
    }
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH RM_RENDER_CONFIGURED");
  }

  if (!gui)
  {
    const bool isGuiLayer = m_pRenderer->IsGuiLayer();
    if (isGuiLayer)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO, "VULKAN-FRAME-DISPATCH RM_RENDER_SKIP predicate=GUI_LAYER_NON_GUI_CALL");
      return;
    }
  }

  // A rejected physical HDR transition may have restored an SDR surface for
  // application controls. Keep that GUI path alive, but do not render the
  // failed video's qualified target into it.
  const bool videoPresentationBlocked =
      CServiceBroker::GetWinSystem()->IsVideoOutputPresentationBlocked();
  const bool rendererGuiLayerForTrace = m_pRenderer->IsGuiLayer();
  const bool videoFrameSelected = snapshot.current.handle.QueueIndexValid(m_QueueSize) &&
                                  snapshot.current.handle.HasGeneration();
  const bool showVideo = m_showVideo.load();
  const int activeWindow = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
  const bool fullscreenVideo = CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo();
  if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
          KODI::UTILS::VulkanBackgroundVideoTraceSite::RENDER_MANAGER, activeWindow,
          fullscreenVideo))
  {
    CLog::Log(LOGDEBUG,
              "VULKAN-BACKGROUND-VIDEO stage=RENDER_MANAGER gui={} isGuiLayer={} "
              "frameSelected={} showVideo={} frame={}:{}:{} handle={} videoPresentationBlocked={} "
              "drawEligible={} window={} fullscreenVideo={}",
              gui, rendererGuiLayerForTrace, videoFrameSelected, showVideo,
              snapshot.current.identity.epoch, snapshot.current.identity.sequence,
              snapshot.current.identity.timelineGeneration, snapshot.current.handle.ToString(),
              videoPresentationBlocked,
              !videoPresentationBlocked && (!gui || rendererGuiLayerForTrace) && videoFrameSelected,
              activeWindow, fullscreenVideo);
  }
  bool videoDrawn = false;
  if (videoPresentationBlocked && snapshot.current.handle.QueueIndexValid(m_QueueSize))
  {
    // The frame is held, not lost, until the physical output contract for it is current.
    CLog::LogF(LOGDEBUG, "VIDEOPRESENT draw rejected by physical video-output authority frame={}",
               snapshot.current.ToString());

    // The physical output contract has not activated yet, so no video may be
    // drawn into the current surface. A qualified renderer may nevertheless
    // build its exact off-screen target. That target is the missing producer
    // fact needed to prepare the image description for the retained stable
    // output authority; it is not presentation admission.
    PrepareQualifiedOutputTargetBeforePresentationAdmission(snapshot.current);
  }
  else if ((!gui || m_pRenderer->IsGuiLayer()) &&
           snapshot.current.handle.QueueIndexValid(m_QueueSize))
  {
    if (snapshot.current.presentMethod == PRESENT_METHOD_BOB)
      PresentFields(snapshot, clear, flags, alpha);
    else if (snapshot.current.presentMethod == PRESENT_METHOD_BLEND)
      PresentBlend(snapshot, clear, flags, alpha);
    else
      PresentSingle(snapshot, clear, flags, alpha);

    videoDrawn = true;
  }

  // GUI_CONTROL deliberately blocks qualified video drawing, not the
  // application control plane. The replacement surface is real and
  // presentable for GUI work while the exact successor waits for image-
  // description preparation/activation.
  if (videoDrawn)
    ServiceVideoCaptures(snapshot.current);

  // HDR overlays are part of the video-only pass. Keep capture servicing
  // before this point so video capture remains video-only, matching upstream.
  if (videoDrawn && !gui &&
      snapshot.current.handle.QueueIndexValid(m_QueueSize))
  {
    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
    m_overlays.RenderHDROverlays(snapshot.current.handle.index);
  }
  if (gui)
  {
    if (!m_pRenderer->IsGuiLayer())
      m_pRenderer->Update();

    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
    if (snapshot.current.handle.QueueIndexValid(m_QueueSize))
    {
      const auto subtitle = m_overlays.RenderGuiWithProvenance(snapshot.current.handle.index);
      auto* renderSystem = CServiceBroker::GetRenderSystem();
      auto* winSystem = CServiceBroker::GetWinSystem();
      if (renderSystem && winSystem && winSystem->UsesNativeOwnerMediaExecution())
      {
        const bool qualified = fullscreenVideo && !videoPresentationBlocked &&
                               m_pRenderer->SupportsIndependentPlayerGuiReuse() &&
                               m_pRenderer->HasVideoPlane() && !m_pRenderer->IsGuiLayer() &&
                               snapshot.current.handle.HasGeneration() &&
                               winSystem->GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
                               subtitle.has_value();
        // A failed or unqualified pass must revoke an earlier claim in the same recording.
        (void)renderSystem->RecordGuiSubtitleContent(qualified ? subtitle->epoch : 0,
                                                      qualified ? subtitle->revision : 0);
      }
    }

    if (m_renderDebug)
    {
      if (m_renderDebugVideo)
      {
        if (snapshot.current.handle.QueueIndexValid(m_QueueSize))
        {
          DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(snapshot.current.handle);
          DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();

          m_debugRenderer.SetInfo(video, render);
        }
      }
      else
      {
        DEBUG_INFO_PLAYER info;

        m_playerPort->GetDebugInfo(info.audio, info.video, info.player);

        double refreshrate, clockspeed;
        int missedvblanks;
        info.vsync = StringUtils::Format("VSyncOff: {:.1f} latency: {:.3f}  ",
                                         m_clockSync.m_syncOffset / 1000,
                                         DVD_TIME_TO_MSEC(m_displayLatency) / 1000.0f);
        if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
        {
          info.vsync += StringUtils::Format("VSync: refresh:{:.3f} missed:{} speed:{:.3f}%",
                                            refreshrate, missedvblanks, clockspeed * 100);
        }

        m_debugRenderer.SetInfo(info);
      }

      m_debugRenderer.Render(src, dst, view);

      m_debugTimer.Set(1000ms);
      m_renderedDebugOverlay = true;
    }

    // A blocked video pass cannot be the sole wake source for the exact
    // successor. GUI work executes on the current render thread and may
    // publish the replacement surface/GUI facts together with an already
    // existing exact render target. The collector still rejects anything
    // that does not match the current frame and qualification lifetime.
    CollectOutputPreparationProducerSnapshotsAfterRender(snapshot.current);
  }

  {
    std::unique_lock lock(m_presentlock);

    ++m_renderCount;
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH RM_RENDER_DISPATCH handle={}",
                               snapshot.current.handle.ToString());

    if (m_current == snapshot.current.handle)
    {
      if (m_presentstep == PRESENT_FRAME)
      {
        if (snapshot.current.presentMethod == PRESENT_METHOD_BOB)
        {
          m_presentstep = PRESENT_FRAME2;
        }
        else
        {
          m_presentstep = PRESENT_IDLE;

          if (m_past.QueueIndexValid(m_QueueSize) && m_past.HasGeneration() &&
              !UsesQualifiedPresentationDrawContract(m_pRenderer))
          {
            RetirePastAfterCompatibilityPassLocked();
          }
        }
      }
      else if (m_presentstep == PRESENT_FRAME2)
      {
        m_presentstep = PRESENT_IDLE;
      }

      if (m_presentstep == PRESENT_IDLE && !m_queued.empty())
        m_presentstep = PRESENT_READY;
    }
    else
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                                 "FRAMEOWNER render snapshot superseded rendered={} current={}",
                                 snapshot.current.handle.ToString(), m_current.ToString());
    }

    m_presentevent.notifyAll();
  }

}

bool CRenderManager::IsGuiLayer()
{
  {
    std::unique_lock lock(m_statelock);

    if (!m_pRenderer)
      return false;

    const PresentationSnapshot snapshot = GetPresentationSnapshot();

    if ((m_pRenderer->IsGuiLayer() && IsPresenting()) || m_renderedDebugOverlay ||
        (snapshot.current.handle.QueueIndexValid(m_QueueSize) &&
         m_overlays.HasVisibleOverlay(snapshot.current.handle.index)))
      return true;

    if (m_renderDebug && m_debugTimer.IsTimePast())
      return true;
  }
  return false;
}

std::optional<CRenderManager::FrameRealizationFailureObservation>
CRenderManager::GetFrameRealizationFailureObservation(
    uint64_t expectedTimelineGeneration,
    uint64_t afterSerial) const
{
  std::unique_lock lock(m_presentlock);

  if (!m_lastFrameRealizationFailureObservation.has_value())
    return std::nullopt;

  const FrameRealizationFailureObservation& observation =
      *m_lastFrameRealizationFailureObservation;

  if (!observation.IsValid() ||
      observation.identity.timelineGeneration !=
          expectedTimelineGeneration ||
      observation.serial <= afterSerial)
  {
    return std::nullopt;
  }

  return observation;
}

bool CRenderManager::HandleRendererFrameRealizationResult(
    const RendererFrameRealizationResult& result)
{
  const bool importedSuccess = result.HasImportedRepresentation();
  if (!importedSuccess && !result.IsPreGpuFailure())
    return false;

  std::unique_lock lock(m_presentlock);

  const RenderFrameHandle& handle = result.handle;
  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "FRAME-REALIZATION invalid failure result handle={} reason={}",
               handle.ToString(), static_cast<int>(result.reason));
    return false;
  }

  if (m_current != handle)
  {
    CLog::LogF(LOGDEBUG,
               "FRAME-REALIZATION stale failure ignored handle={} current={} reason={}",
               handle.ToString(), m_current.ToString(),
               static_cast<int>(result.reason));
    return false;
  }

  if (importedSuccess &&
      result.rendererExecutionGeneration != m_rendererExecutionGeneration)
  {
    CLog::LogF(LOGDEBUG,
               "FRAME-REALIZATION stale imported representation ignored handle={} resultGeneration={} currentGeneration={}",
               handle.ToString(), result.rendererExecutionGeneration, m_rendererExecutionGeneration);
    return false;
  }

  const auto current = GetSlotPresentation(handle, RenderSlotState::PRESENT_CURRENT);
  if (!current.has_value() ||
      current->identity.epoch != result.identity.epoch ||
      current->identity.sequence != result.identity.sequence ||
      current->identity.timelineGeneration != result.identity.timelineGeneration)
  {
    CLog::LogF(
        LOGWARNING,
        "FRAME-REALIZATION identity mismatch ignored handle={} resultIdentity={}:{}:{} reason={}",
        handle.ToString(), result.identity.epoch, result.identity.sequence,
        result.identity.timelineGeneration, static_cast<int>(result.reason));
    return false;
  }

  if (m_backendHandles[handle.index] != handle)
  {
    CLog::LogF(
        LOGERROR,
        "FRAME-REALIZATION backend ownership mismatch handle={} backend={} reason={}",
        handle.ToString(), m_backendHandles[handle.index].ToString(),
        static_cast<int>(result.reason));
    return false;
  }

  if (importedSuccess)
  {
    m_slots[handle.index].presentation->importedRepresentation = result.importedRepresentation;
    m_slots[handle.index].presentation->rendererExecution = result;
    lock.unlock();
    KODI::VIDEO::VideoRuntimeQualificationEvidence evidence;
    evidence.event = "render-success";
    evidence.outcome = KODI::VIDEO::VideoRuntimeQualificationOutcome::PASS;
    evidence.renderQualified = true;
    ObserveVideoRuntimeQualification(GetVideoPresentationInfo(), std::move(evidence), &result);
    return true;
  }

  CLog::LogF(
      LOGWARNING,
      "FRAME-REALIZATION pre-GPU failure handle={} identity={}:{}:{} reason={} action=retire",
      handle.ToString(), result.identity.epoch, result.identity.sequence,
      result.identity.timelineGeneration, static_cast<int>(result.reason));

  KODI::VIDEO::VideoPresentationInfo failureInfo;
  failureInfo.valid = true;
  failureInfo.current = true;
  failureInfo.identity = current->identity;
  failureInfo.handle = current->handle;
  failureInfo.sourcePacketSequence = current->sourcePacketSequence;
  failureInfo.decoderRoute = current->decoderRoute;
  failureInfo.source = MakeQualifiedVideoSource(
      current->identity, current->sourceColorState, current->sourceCodedFormat,
      current->sourceScanState,
      current->sourceTemporalState, current->sourceDisplayGeometry);
  failureInfo.executionScanState = current->executionScanState;
  failureInfo.stereoMode = current->stereoMode;
  failureInfo.colorPolicy = current->colorPolicy;
  failureInfo.qualifiedResources = current->qualifiedResources;
  failureInfo.rendererCapabilities.rendererExecutionGeneration =
      m_rendererExecutionGeneration;

  if (!RetirePresentationFrame(
          *current, RendererRetirementReason::FRAME_REALIZATION_FAILED))
  {
    CLog::LogF(LOGERROR,
               "FRAME-REALIZATION logical retirement failed handle={} reason={}",
               handle.ToString(), static_cast<int>(result.reason));
    return false;
  }

  if (result.HasRouteFailure())
  {
    ++m_frameRealizationFailureObservationSerial;

    // uint64_t wrap is practically unreachable, but zero is reserved as the
    // invalid/unpublished observation value.
    if (m_frameRealizationFailureObservationSerial == 0)
      m_frameRealizationFailureObservationSerial = 1;

    FrameRealizationFailureObservation observation{
        m_frameRealizationFailureObservationSerial,
        result.reason,
        result.routeFailure,
        result.routeKind,
        result.resourceRole,
        result.handle,
        result.identity};

    const KODI::VIDEO::QualifiedVideoResourceFacts*
        failedResource{nullptr};

    switch (result.resourceRole)
    {
      case RendererRealizationResourceRole::PRIMARY:
        failedResource = &current->qualifiedResources.primary;
        break;

      case RendererRealizationResourceRole::AUXILIARY:
        failedResource = &current->qualifiedResources.auxiliary;
        break;

      case RendererRealizationResourceRole::NONE:
        break;
    }

    if (failedResource)
    {
      observation.sourceLayoutKind =
          failedResource->sourceLayoutKind;

      observation.resourceRequirement =
          failedResource->requirement;
    }

    m_lastFrameRealizationFailureObservation = observation;

    CLog::LogF(
        LOGWARNING,
        "FRAME-REALIZATION policy evidence serial={} handle={} "
        "identity={}:{}:{} realizationReason={} routeFailure={} "
        "routeKind={} resourceRole={} sourceLayout={} "
        "resourceRequirement={}",
        observation.serial,
        observation.handle.ToString(),
        observation.identity.epoch,
        observation.identity.sequence,
        observation.identity.timelineGeneration,
        static_cast<int>(observation.realizationReason),
        static_cast<int>(observation.routeFailure),
        static_cast<int>(observation.routeKind),
        static_cast<int>(observation.resourceRole),
        static_cast<int>(observation.sourceLayoutKind),
        static_cast<int>(observation.resourceRequirement));
  }

  m_presentstep = m_queued.empty() ? PRESENT_IDLE : PRESENT_READY;
  m_presentevent.notifyAll();
  lock.unlock();
  KODI::VIDEO::VideoRuntimeQualificationEvidence evidence;
  evidence.event = "render-failure";
  evidence.outcome = KODI::VIDEO::VideoRuntimeQualificationOutcome::FAIL;
  evidence.failure = "pre_gpu_reason_" + std::to_string(static_cast<int>(result.reason));
  ObserveVideoRuntimeQualification(failureInfo, std::move(evidence), &result);
  return true;
}

void CRenderManager::StageQualifiedVideoDraw(const RendererFrameRealizationResult& result,
                                             const PresentationFrame& frame)
{
  if (!result.HasPresentationDraw())
    return;

  std::optional<KODI::VIDEO::QualifiedVideoDrawToken> token;
  {
    std::unique_lock lock(m_presentlock);
    if (m_current != result.presentationDraw->handle ||
        frame.identity.epoch != result.presentationDraw->identity.epoch ||
        frame.identity.sequence != result.presentationDraw->identity.sequence ||
        frame.identity.timelineGeneration != result.presentationDraw->identity.timelineGeneration)
    {
      CLog::LogF(LOGDEBUG, "FS8W edge=STAGE result=REJECT reason=current-mismatch");
      return;
    }

    RetirePastAfterExactCurrentPresentationDrawLocked(frame, *result.presentationDraw);

    const auto stableCommand = GetStableOutputAuthorizationCommandLocked();
    const auto surface = m_outputPreparationAuthority.StoredSurfacePreparation();
    if (!stableCommand || !stableCommand->IsTransportValid() ||
        !surface || surface->availability != KODI::VIDEO::OutputPreparationAvailability::AVAILABLE ||
        surface->publicationGeneration == 0 || !m_outputAdapterPreparation ||
        m_outputAdapterPreparation->surface.generation == 0 ||
        m_outputPreparationSurfaceCollection.collectorQualificationGeneration !=
            m_outputPreparationAuthority.QualificationGeneration() ||
        m_outputPreparationSurfaceCollection.producerPublicationGeneration !=
            surface->publicationGeneration ||
        m_outputAdapterPreparation->surface.channelDepth != surface->channelDepth ||
        m_outputAdapterPreparation->surface.encoding != surface->encoding ||
        !surface->range || m_outputAdapterPreparation->surface.range != *surface->range ||
        m_outputAdapterPreparation->surface.nativeHlg != surface->nativeHlg)
    {
      CLog::LogF(LOGDEBUG, "FS8W edge=STAGE result=REJECT reason=output-evidence-mismatch command={} surface={} adapter={}",
                 stableCommand ? "yes" : "no", surface ? "yes" : "no",
                 m_outputAdapterPreparation ? "yes" : "no");
      return;
    }

    token = KODI::VIDEO::QualifiedVideoDrawToken{result.presentationDraw->identity,
                                                 result.presentationDraw->handle,
                                                 result.presentationDraw->rendererExecutionGeneration,
                                                 *stableCommand};
  }

  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem || !winSystem->StageQualifiedVideoDrawForNextPresent(*token))
  {
    CLog::LogF(LOGDEBUG, "FS8Q video draw token rejected identity={}:{}:{} handle={}",
               token->identity.epoch, token->identity.sequence,
               token->identity.timelineGeneration, token->handle.ToString());
  }
}

void CRenderManager::RetirePastAfterCompatibilityPassLocked()
{
  const PresentationFrame past = GetPastPresentation();
  if (!past.handle.HasGeneration())
    return;

  // Compatibility rendering can finish a logical PRESENT_FRAME step without
  // producing or submitting a native output. A ticketed predecessor retained
  // for asynchronous presentation must not lose authority at that boundary.
  // Ordinary synchronous draws and all obsolete predecessors keep their
  // existing retirement path.
  if (m_acceptingPresentations && !m_ownershipInvariantFailed &&
      !m_admissionClosurePendingRevocation &&
      m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
      past.presentMethod == PRESENT_METHOD_SINGLE &&
      GetPlaybackModeLocked(m_dvdClock.GetTimingSnapshot()) ==
          KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD &&
      IsExactUnpresentedOutputPredecessorLocked(past, RenderSlotState::PRESENT_PAST))
    return;

  RetirePresentationFrame(past, RendererRetirementReason::PRESENTATION_SUPERSEDED);
}

void CRenderManager::RetirePastAfterExactCurrentPresentationDrawLocked(
    const PresentationFrame& current, const RendererPresentationDrawObservation& draw)
{
  if (!UsesQualifiedPresentationDrawContract(m_pRenderer) || !draw.IsValid() ||
      draw.handle != current.handle || draw.identity.epoch != current.identity.epoch ||
      draw.identity.sequence != current.identity.sequence ||
      draw.identity.timelineGeneration != current.identity.timelineGeneration ||
      draw.rendererExecutionGeneration != m_rendererExecutionGeneration ||
      m_current != current.handle)
    return;

  const auto currentSlot = GetSlotPresentation(current.handle, RenderSlotState::PRESENT_CURRENT);
  if (!currentSlot || currentSlot->handle != current.handle ||
      currentSlot->identity.epoch != current.identity.epoch ||
      currentSlot->identity.sequence != current.identity.sequence ||
      currentSlot->identity.timelineGeneration != current.identity.timelineGeneration)
    return;

  if (current.presentMethod == PRESENT_METHOD_BOB && m_presentstep == PRESENT_FRAME)
    return;

  if (!m_past.QueueIndexValid(m_QueueSize) || !m_past.HasGeneration())
    return;

  const PresentationFrame past = GetPastPresentation();
  if (past.handle.HasGeneration())
  {
    RetirePresentationFrame(past, RendererRetirementReason::PRESENTATION_SUPERSEDED);
  }
}

/* simple present method */
class CRenderManager::PresentationAuthorizationValidator final
  : public IRendererPresentationAuthorizationValidator
{
public:
  PresentationAuthorizationValidator(const CRenderManager& manager,
                                     RendererPresentationAuthorization authorization)
    : m_manager(manager), m_authorization(std::move(authorization))
  {
  }

  bool IsCurrent(const RendererPresentationAuthorization& authorization) const override
  {
    const bool sameIdentity =
        authorization.identity.epoch == m_authorization.identity.epoch &&
        authorization.identity.sequence == m_authorization.identity.sequence &&
        authorization.identity.timelineGeneration == m_authorization.identity.timelineGeneration;
    if (!sameIdentity ||
        authorization.handle != m_authorization.handle ||
        authorization.rendererExecutionGeneration != m_authorization.rendererExecutionGeneration)
    {
      return false;
    }
    if (!m_manager.ValidatePresentationTargetUse(authorization))
      return false;
    std::unique_lock lock(m_manager.m_presentlock);
    return m_manager.m_current == authorization.handle;
  }

private:
  const CRenderManager& m_manager;
  RendererPresentationAuthorization m_authorization;
};

KODI::VIDEO::PresentationTargetUseQualification
CRenderManager::AuthorizePresentationTargetUse(const PresentationFrame& frame)
{
  using namespace KODI::VIDEO;

  const auto participant = GetPresentationTargetRealizationObservation();
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetSlotPresentation(frame.handle, RenderSlotState::PRESENT_CURRENT);
    if (!current || current->identity.epoch != frame.identity.epoch ||
        current->identity.sequence != frame.identity.sequence ||
        current->identity.timelineGeneration != frame.identity.timelineGeneration ||
        current->handle != frame.handle)
      return PresentationTargetUseQualification::FRAME_NOT_CURRENT;
  }

  if (!participant.IsParticipating())
    return PresentationTargetUseQualification::LEGACY_COMPATIBILITY;

  PresentationTargetCoordinatorSnapshot target;
  std::optional<PresentationTargetUseCorrelation> existing;
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetSlotPresentation(frame.handle, RenderSlotState::PRESENT_CURRENT);
    if (!current || current->identity.epoch != frame.identity.epoch ||
        current->identity.sequence != frame.identity.sequence ||
        current->identity.timelineGeneration != frame.identity.timelineGeneration ||
        current->handle != frame.handle)
      return PresentationTargetUseQualification::FRAME_NOT_CURRENT;
    existing = current->targetUse;
    target = m_presentationTargetAuthority.Snapshot();
  }

  const auto qualification = QualifyPresentationTargetUse(
      target, existing, participant, participant.rendererExecutionGeneration);
  if (qualification != PresentationTargetUseQualification::AUTHORIZED)
    return qualification;

  std::unique_lock lock(m_presentlock);
  const auto current = GetSlotPresentation(frame.handle, RenderSlotState::PRESENT_CURRENT);
  const auto currentTarget = m_presentationTargetAuthority.Snapshot();
  if (!current || current->identity.epoch != frame.identity.epoch ||
      current->identity.sequence != frame.identity.sequence ||
      current->identity.timelineGeneration != frame.identity.timelineGeneration ||
      current->handle != frame.handle)
    return PresentationTargetUseQualification::FRAME_NOT_CURRENT;
  const auto finalQualification = QualifyPresentationTargetUse(
      currentTarget, current->targetUse, participant, participant.rendererExecutionGeneration);
  if (finalQualification != PresentationTargetUseQualification::AUTHORIZED)
    return finalQualification;
  if (!current->targetUse)
  {
    m_slots[frame.handle.index].presentation->targetUse =
        PresentationTargetUseCorrelation{currentTarget.active->generation,
                                         currentTarget.active->identity};
  }
  return PresentationTargetUseQualification::AUTHORIZED;
}

KODI::VIDEO::PresentationTargetUseQualification
CRenderManager::AuthorizePresentationTargetUseWithBootstrap(const PresentationFrame& frame)
{
  using KODI::VIDEO::PresentationTargetUseQualification;

  const auto before = AuthorizePresentationTargetUse(frame);
  if (!KODI::VIDEO::IsPresentationTargetUseBootstrapRecoverable(before))
    return before;

  PrepareQualifiedOutputTargetBeforePresentationAdmission(frame);
  const auto after = AuthorizePresentationTargetUse(frame);
  CLog::LogF(LOGDEBUG,
             "PRESENTATION-TARGET-BOOTSTRAP frame={} before={} after={}",
             frame.handle.ToString(), static_cast<int>(before), static_cast<int>(after));
  return after;
}

bool CRenderManager::ValidatePresentationTargetUse(
    const RendererPresentationAuthorization& authorization) const
{
  using namespace KODI::VIDEO;

  const auto participant = GetPresentationTargetRealizationObservation();
  PresentationTargetCoordinatorSnapshot target;
  {
    std::unique_lock lock(m_presentlock);
    if (m_current != authorization.handle)
      return false;
    target = m_presentationTargetAuthority.Snapshot();
  }

  if (!participant.IsParticipating())
    return !authorization.targetUse.has_value();
  if (!authorization.targetUse ||
      participant.rendererExecutionGeneration != authorization.rendererExecutionGeneration)
    return false;

  if (QualifyPresentationTargetUse(target, authorization.targetUse, participant,
                                   authorization.rendererExecutionGeneration) !=
      PresentationTargetUseQualification::AUTHORIZED)
    return false;

  std::unique_lock lock(m_presentlock);
  if (m_current != authorization.handle)
    return false;
  return QualifyPresentationTargetUse(m_presentationTargetAuthority.Snapshot(),
                                     authorization.targetUse, participant,
                                     authorization.rendererExecutionGeneration) ==
         PresentationTargetUseQualification::AUTHORIZED;
}

void CRenderManager::PresentSingle(const PresentationSnapshot& snapshot,
                                   bool clear,
                                   DWORD flags,
                                   DWORD alpha)
{
  const auto targetUse = AuthorizePresentationTargetUseWithBootstrap(snapshot.current);
  if (targetUse != KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED &&
      targetUse != KODI::VIDEO::PresentationTargetUseQualification::LEGACY_COMPATIBILITY)
  {
    return;
  }
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> correlation;
  if (targetUse == KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED)
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetSlotPresentation(snapshot.current.handle, RenderSlotState::PRESENT_CURRENT);
    if (!current || !current->targetUse)
    {
      return;
    }
    correlation = current->targetUse;
  }
  const RendererPresentationAuthorization authorization{snapshot.current.identity,
                                                         snapshot.current.handle,
                                                         m_pRenderer->GetRendererExecutionGeneration(),
                                                         correlation};
  PresentationAuthorizationValidator validator(*this, authorization);
  RendererFrameRealizationResult realization;
  const auto renderUpdate = [&](bool renderClear, unsigned int renderFlags,
                                unsigned int renderAlpha) {
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, snapshot.current.identity,
        snapshot.current.handle, snapshot.current.pts, snapshot.current.workTicket,
        authorization.rendererExecutionGeneration);
    auto result = m_pRenderer->RenderUpdate(snapshot.current.handle, snapshot.past, renderClear,
                                            renderFlags, renderAlpha, authorization, validator);
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_END, static_cast<uint16_t>(result.status),
        snapshot.current.identity, snapshot.current.handle, snapshot.current.pts,
        snapshot.current.workTicket, authorization.rendererExecutionGeneration);
    return result;
  };

  if (KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
  {
    const auto serials = KODI::VIDEO::CPresentationCadenceTrace::CurrentSerials();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-CADENCE render-manager-present-single loop={} swap={} current={} past={} "
        "identity={}:{}:{} authorization=true",
        serials.renderLoopSerial, serials.swapSerial, snapshot.current.handle.ToString(),
        snapshot.past.ToString(), snapshot.current.identity.epoch,
        snapshot.current.identity.sequence, snapshot.current.identity.timelineGeneration);
  }

  if (snapshot.current.presentField == FS_BOT)
  {
    realization = renderUpdate(clear, flags | RENDER_FLAG_BOT, alpha);
  }
  else if (snapshot.current.presentField == FS_TOP)
  {
    realization = renderUpdate(clear, flags | RENDER_FLAG_TOP, alpha);
  }
  else
  {
    realization = renderUpdate(clear, flags, alpha);
  }

  static_cast<void>(HandleRendererFrameRealizationResult(realization));
  CollectOutputPreparationProducerSnapshotsAfterRender(snapshot.current);
  StageQualifiedVideoDraw(realization, snapshot.current);
}

/* new simpler method of handling interlaced material, *
 * we just render the two fields right after each other */
void CRenderManager::PresentFields(const PresentationSnapshot& snapshot,
                                   bool clear,
                                   DWORD flags,
                                   DWORD alpha)
{
  const auto targetUse = AuthorizePresentationTargetUseWithBootstrap(snapshot.current);
  if (targetUse != KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED &&
      targetUse != KODI::VIDEO::PresentationTargetUseQualification::LEGACY_COMPATIBILITY)
    return;
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> correlation;
  if (targetUse == KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED)
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetSlotPresentation(snapshot.current.handle, RenderSlotState::PRESENT_CURRENT);
    if (!current || !current->targetUse)
      return;
    correlation = current->targetUse;
  }
  const RendererPresentationAuthorization authorization{snapshot.current.identity,
                                                         snapshot.current.handle,
                                                         m_pRenderer->GetRendererExecutionGeneration(),
                                                         correlation};
  PresentationAuthorizationValidator validator(*this, authorization);
  RendererFrameRealizationResult realization;
  const auto renderUpdate = [&](bool renderClear, unsigned int renderFlags,
                                unsigned int renderAlpha) {
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, snapshot.current.identity,
        snapshot.current.handle, snapshot.current.pts, snapshot.current.workTicket,
        authorization.rendererExecutionGeneration);
    auto result = m_pRenderer->RenderUpdate(snapshot.current.handle, snapshot.past, renderClear,
                                            renderFlags, renderAlpha, authorization, validator);
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_END, static_cast<uint16_t>(result.status),
        snapshot.current.identity, snapshot.current.handle, snapshot.current.pts,
        snapshot.current.workTicket, authorization.rendererExecutionGeneration);
    return result;
  };

  const uint8_t ordinal = snapshot.step == PRESENT_FRAME ? 0 : 1;
  const auto fieldSample = KODI::VIDEO::ResolveVideoFieldExecutionSample(
      snapshot.current.fieldRequirement, snapshot.current.identity, ordinal);
  if (!fieldSample)
    return;

  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  if (snapshot.current.workTicket)
  {
    fieldOutputOperation = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
        snapshot.current.fieldRequirement, snapshot.current.identity,
        snapshot.current.workTicket->rendererExecutionGeneration,
        snapshot.current.workTicket->runtimeGeneration, ordinal);
    if (!fieldOutputOperation)
      return;
  }
  {
    std::unique_lock lock(m_presentlock);
    if (m_presentstep != snapshot.step || !snapshot.current.handle.QueueIndexValid(m_QueueSize))
      return;
    auto& slot = m_slots[snapshot.current.handle.index];
    if (slot.state != RenderSlotState::PRESENT_CURRENT || !slot.presentation ||
        slot.presentation->handle != snapshot.current.handle ||
        slot.presentation->identity != snapshot.current.identity ||
        slot.presentation->workTicket != snapshot.current.workTicket)
      return;
    slot.presentation->selectedFieldSample = *fieldSample;
    slot.presentation->selectedFieldOutputOperation = fieldOutputOperation;
  }

  const unsigned int fieldFlag = fieldSample->IsTopField() ? RENDER_FLAG_TOP : RENDER_FLAG_BOT;
  const unsigned int passFlag = ordinal == 0 ? RENDER_FLAG_FIELD0 : RENDER_FLAG_FIELD1;
  realization = renderUpdate(clear, flags | fieldFlag | passFlag, alpha);

  static_cast<void>(HandleRendererFrameRealizationResult(realization));
  auto renderedField = snapshot.current;
  renderedField.selectedFieldSample = fieldSample;
  renderedField.selectedFieldOutputOperation = fieldOutputOperation;
  CollectOutputPreparationProducerSnapshotsAfterRender(renderedField);
  StageQualifiedVideoDraw(realization, snapshot.current);
}

void CRenderManager::PresentBlend(const PresentationSnapshot& snapshot,
                                  bool clear,
                                  DWORD flags,
                                  DWORD alpha)
{
  const auto targetUse = AuthorizePresentationTargetUseWithBootstrap(snapshot.current);
  if (targetUse != KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED &&
      targetUse != KODI::VIDEO::PresentationTargetUseQualification::LEGACY_COMPATIBILITY)
    return;
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> correlation;
  if (targetUse == KODI::VIDEO::PresentationTargetUseQualification::AUTHORIZED)
  {
    std::unique_lock lock(m_presentlock);
    const auto current = GetSlotPresentation(snapshot.current.handle, RenderSlotState::PRESENT_CURRENT);
    if (!current || !current->targetUse)
      return;
    correlation = current->targetUse;
  }
  const RendererPresentationAuthorization authorization{snapshot.current.identity,
                                                         snapshot.current.handle,
                                                         m_pRenderer->GetRendererExecutionGeneration(),
                                                         correlation};
  PresentationAuthorizationValidator validator(*this, authorization);
  RendererFrameRealizationResult realization;
  const auto renderUpdate = [&](bool renderClear, unsigned int renderFlags,
                                unsigned int renderAlpha) {
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_BEGIN, 0, snapshot.current.identity,
        snapshot.current.handle, snapshot.current.pts, snapshot.current.workTicket,
        authorization.rendererExecutionGeneration);
    auto result = m_pRenderer->RenderUpdate(snapshot.current.handle, snapshot.past, renderClear,
                                            renderFlags, renderAlpha, authorization, validator);
    RecordRendererComparisonRenderBoundary(
        KODI::UTILS::FlightEvent::SPAN_END, static_cast<uint16_t>(result.status),
        snapshot.current.identity, snapshot.current.handle, snapshot.current.pts,
        snapshot.current.workTicket, authorization.rendererExecutionGeneration);
    return result;
  };

  if (snapshot.current.presentField == FS_BOT)
  {
    realization = renderUpdate(clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_NOOSD, alpha);
    if (HandleRendererFrameRealizationResult(realization))
    {
      CollectOutputPreparationProducerSnapshotsAfterRender(snapshot.current);
      StageQualifiedVideoDraw(realization, snapshot.current);
      return;
    }

    realization = renderUpdate(false, flags | RENDER_FLAG_TOP, alpha / 2);
  }
  else
  {
    realization = renderUpdate(clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_NOOSD, alpha);
    if (HandleRendererFrameRealizationResult(realization))
    {
      CollectOutputPreparationProducerSnapshotsAfterRender(snapshot.current);
      StageQualifiedVideoDraw(realization, snapshot.current);
      return;
    }

    realization = renderUpdate(false, flags | RENDER_FLAG_BOT, alpha / 2);
  }

  static_cast<void>(HandleRendererFrameRealizationResult(realization));
  CollectOutputPreparationProducerSnapshotsAfterRender(snapshot.current);
  StageQualifiedVideoDraw(realization, snapshot.current);
}

void CRenderManager::UpdateLatencyTweak()
{
  float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const bool isHDREnabled = CServiceBroker::GetWinSystem()->GetOSHDRStatus() == HDR_STATUS::HDR_ON;

  float refresh = fps;
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution() == RES_WINDOW)
    refresh = 0; // No idea about refresh rate when windowed, just get the default latency
  m_latencyTweak = static_cast<double>(
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->GetLatencyTweak(refresh,
                                                                                     isHDREnabled));
}

void CRenderManager::UpdateResolution()
{
  if (m_bTriggerUpdateResolution)
  {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() &&
        CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
    {
      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
              CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF &&
          m_fps > 0.0f)
      {
        auto* const winSystem = CServiceBroker::GetWinSystem();
        const auto backend = winSystem
                                 ? winSystem->GetPhysicalDisplayAdaptationBackendStatus()
                                 : KODI::WINDOWING::PhysicalDisplayAdaptationBackendStatus{};
        if (KODI::WINDOWING::UsesNativePlaybackDisplayAdaptation(backend))
        {
          if (auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>())
            appPlayer->RequestPlaybackDisplayAdaptationEvaluation();
        }
        else if (winSystem)
        {
          RESOLUTION res = CResolutionUtils::ChooseBestResolution(
              m_fps, m_picture.iWidth, m_picture.iHeight, !m_picture.stereoMode.empty());
          winSystem->GetGfxContext().SetVideoResolution(res, false);
        }
        UpdateLatencyTweak();
        if (m_pRenderer)
          m_pRenderer->Update();
      }
      m_bTriggerUpdateResolution = false;
      m_playerPort->VideoParamsChange();
    }
  }
}

void CRenderManager::TriggerUpdateResolution(float fps,
                                             int width,
                                             int height,
                                             std::string& stereomode)
{
  if (width)
  {
    m_fps = fps;
    m_picture.iWidth = width;
    m_picture.iHeight = height;
    m_picture.stereoMode = stereomode;
  }
  m_bTriggerUpdateResolution = true;
  NotifyOwnerMediaMaintenance();
}

void CRenderManager::ToggleDebug()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = false;
}

void CRenderManager::ToggleDebugVideo()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = true;
}

void CRenderManager::SetSubtitleVerticalPosition(int value, bool save)
{
  m_overlays.SetSubtitleVerticalPosition(value, save);
  NotifyOwnerMediaMaintenance();
}

std::optional<CRenderManager::PresentationReservation> CRenderManager::ReservePresentationLocked(
    const VideoPictureIdentity& identity)
{
  if (!m_acceptingPresentations ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
      !identity.IsPresentationAdmissible())
    return std::nullopt;

  const std::optional<int> freeSlot = FindFreeSlotIndex();
  if (!freeSlot.has_value())
    return std::nullopt;

  // Allocate a 64-bit ownership incarnation independently of the slot index.
  // Zero is reserved for invalid/special handles, so wrap must consume and
  // skip zero rather than publish it as an ownership generation.
  uint64_t generation = m_nextPictureGeneration++;
  if (generation == 0)
    generation = m_nextPictureGeneration++;

  const RenderFrameHandle handle{*freeSlot, generation};
  const PresentationFrame reservedFrame = PresentationFrame::Create(
      identity, 0, handle, {}, {}, {}, {}, {}, "", DVD_NOPTS_VALUE, FS_NONE, PRESENT_METHOD_SINGLE);

  if (TransitionSlot(reservedFrame, RenderSlotState::FREE, RenderSlotState::SUBMITTING,
                     RenderSlotTransitionReason::SUBMISSION_RESERVATION) !=
      RenderSlotTransitionResult::SUCCESS)
  {
    return std::nullopt;
  }

  return PresentationReservation{handle, identity};
}

std::optional<CRenderManager::PresentationReservation> CRenderManager::ReservePresentation(
    const VideoPictureIdentity& identity)
{
  std::unique_lock lock(m_presentlock);
  return ReservePresentationLocked(identity);
}

KODI::VIDEO::VideoColorPolicySnapshots CRenderManager::BuildColorPolicySnapshotCandidate()
{
  KODI::VIDEO::VideoColorPolicySnapshots candidate;

  // Without an active window system there is no display backend from which to
  // obtain this modern capability contract. Preserve the explicit legacy
  // compatibility route; an in-scope backend that cannot query its output
  // reports UNKNOWN instead.
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::UNSUPPORTED};
  candidate.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::UNSUPPORTED;

  auto* winSystem = CServiceBroker::GetWinSystem();
  if (winSystem)
  {
    auto environment = winSystem->ResolveVideoColorPolicyEnvironment();
    candidate.display = std::move(environment.display);
    candidate.outputEnvironment = std::move(environment.outputEnvironment);
    candidate.hasOutputEnvironment = environment.hasOutputEnvironment;
    query = candidate.outputEnvironment.displayQuery;
  }

  const auto graphicsAuthority = CServiceBroker::GetGraphicsSessionAuthority();
  const auto graphicsSession = graphicsAuthority ? graphicsAuthority->Snapshot() : std::nullopt;
  const std::string activeWindowSystem = winSystem ? winSystem->GetName() : std::string{};
  const bool integratedLibplaceboSession =
      graphicsSession && graphicsSession->IsActive() && graphicsAuthority->IsCurrent(*graphicsSession) &&
      graphicsSession->WindowSystem() == activeWindowSystem &&
      (activeWindowSystem == "wayland" || activeWindowSystem == "wayland-vulkan");

  KODI::VIDEO::RendererPreference requestedRendererPreference;
  if (integratedLibplaceboSession)
  {
    requestedRendererPreference = KODI::VIDEO::RendererPreference::AUTO;
  }
  else
  {
    const int renderMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
    switch (renderMethod)
    {
      case RENDER_METHOD_GLSL:
      case RENDER_METHOD_SOFTWARE:
        requestedRendererPreference = KODI::VIDEO::RendererPreference::DIRECT;
        break;
      case RENDER_METHOD_LIBPLACEBO:
      case RENDER_METHOD_STANDALONE_LIBPLACEBO:
        requestedRendererPreference = KODI::VIDEO::RendererPreference::COLOR_PROCESSOR;
        break;
      case RENDER_METHOD_AUTO:
      default:
        requestedRendererPreference = KODI::VIDEO::RendererPreference::AUTO;
        break;
    }
  }
  // The committed Vulkan/OpenGL Wayland session uses its libplacebo renderer. Historical
  // render-method values are retained for other platforms but cannot override that contract.
  candidate.settings.rendererPreference =
      KODI::VIDEO::ResolveRendererPreferenceForIntegratedLibplaceboSession(
          integratedLibplaceboSession, requestedRendererPreference);

  const CVideoSettings videoSettings =
      m_playerPort ? m_playerPort->GetVideoSettings() : CVideoSettings{};
  switch (videoSettings.m_ToneMapMethod)
  {
    case VS_TONEMAPMETHOD_REINHARD:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::REINHARD;
      break;
    case VS_TONEMAPMETHOD_ACES:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::ACES;
      break;
    case VS_TONEMAPMETHOD_HABLE:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
      break;
    case VS_TONEMAPMETHOD_SPLINE:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::SPLINE;
      break;
    case VS_TONEMAPMETHOD_BT2390:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::BT2390;
      break;
    case VS_TONEMAPMETHOD_OFF:
    default:
      candidate.settings.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::OFF;
      break;
  }
  // A stored parameter belongs to the method it was saved with (1.0 is the Off/Hable value).
  // Carried over to a method whose range excludes it, it is the method's default, not a
  // reason to refuse the method.
  candidate.settings.toneMapParameter =
      KODI::VIDEO::IsVideoToneMapParameterValid(candidate.settings.toneMapMethod,
                                                videoSettings.m_ToneMapParam)
          ? videoSettings.m_ToneMapParam
          : static_cast<float>(
                KODI::VIDEO::GetDefaultVideoToneMapParameter(candidate.settings.toneMapMethod));
  candidate.settings.p81ReshapePreference = GetP81RouteOverride();

  switch (videoSettings.m_PeakDetectionPreference)
  {
    case VS_PEAKDETECTION_OFF:
      candidate.settings.peakDetectionPreference =
          KODI::VIDEO::VideoPeakDetectionPreference::OFF;
      break;
    case VS_PEAKDETECTION_ON:
      candidate.settings.peakDetectionPreference =
          KODI::VIDEO::VideoPeakDetectionPreference::ON;
      break;
    case VS_PEAKDETECTION_AUTO:
    default:
      candidate.settings.peakDetectionPreference =
          KODI::VIDEO::VideoPeakDetectionPreference::AUTO;
      break;
  }

  // The per-file Kodi scaling method is the scaler preference. Only methods
  // that name a qualified libplacebo preset map; every other value keeps the
  // qualified default.
  candidate.settings.scalerPreset =
      KODI::VIDEO::LIBPLACEBO::ScalerPresetForScalingMethod(videoSettings.m_ScalingMethod);
  // The per-file brightness and contrast sliders. Policy decides whether the route executes them.
  candidate.settings.pictureAdjustment = {videoSettings.m_Brightness, videoSettings.m_Contrast};
  switch (videoSettings.m_DebandPreset)
  {
    case VS_DEBAND_LOW:
      candidate.settings.debandPreset = KODI::VIDEO::VideoDebandPreset::LOW;
      break;
    case VS_DEBAND_MEDIUM:
      candidate.settings.debandPreset = KODI::VIDEO::VideoDebandPreset::MEDIUM;
      break;
    case VS_DEBAND_HIGH:
      candidate.settings.debandPreset = KODI::VIDEO::VideoDebandPreset::HIGH;
      break;
    case VS_DEBAND_OFF:
    default:
      candidate.settings.debandPreset = KODI::VIDEO::VideoDebandPreset::OFF;
      break;
  }

  if (!winSystem)
  {
    candidate.outputEnvironment.displayQuery = query;
    candidate.hasOutputEnvironment = false;
  }
  return candidate;
}

bool CRenderManager::IsDecodedDisplayAdaptationSourceCurrent(const VideoPictureIdentity& picture)
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
  return picture.IsPresentationAdmissible() &&
         m_dvdClock.GetTimelineGeneration() == picture.timelineGeneration &&
         m_sourceLifetimeAuthority == VideoSourceLifetimeIdentity::FromPicture(picture);
}

KODI::VIDEO::VideoColorPolicyResult CRenderManager::ResolveColorPolicy(
    const VideoPicture& picture, KODI::WINDOWING::PlaybackVideoContentEvidence* adaptationEvidence)
{
  KODI::VIDEO::VideoColorPolicySnapshots coherentCandidate =
      BuildColorPolicySnapshotCandidate();
  {
    std::unique_lock stateLock(m_statelock);
    if (m_pRenderer)
      coherentCandidate.renderer = m_pRenderer->GetPlanningColorCapabilities();
  }

  KODI::VIDEO::VideoColorPolicySnapshots snapshots;
  std::optional<AuthorityRevocationSnapshot> revocation;
  {
    std::unique_lock presentLock(m_presentlock);
    snapshots = PublishColorPolicySnapshotsLocked(std::move(coherentCandidate), revocation);
  }
  if (revocation)
  {
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
    CLog::LogF(LOGDEBUG, "VIDEOCOLOR published {}", KODI::VIDEO::ToString(snapshots));
  }
  // Prospective policy must consume the published generations, never the raw candidate.
  if (adaptationEvidence)
  {
    using namespace KODI::WINDOWING;
    using KODI::VIDEO::ProspectiveNativeColourRequirement;
    adaptationEvidence->nativeColourRequirement = {};
    const auto* winSystem = CServiceBroker::GetWinSystem();
    const auto backend = winSystem ? winSystem->GetPhysicalDisplayAdaptationBackendStatus()
                                   : PhysicalDisplayAdaptationBackendStatus{};
    const auto physical = backend.supported
                              ? winSystem->GetQualifiedPhysicalDisplaySnapshot()
                              : nullptr;
    const auto scan = KODI::VIDEO::ResolveExecutionSourceScanMode(picture.executionScanState);
    if (physical && CanQualifyProspectiveNativeColour(backend, *physical) && scan)
    {
      std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
      const auto currentPolicy = m_colorPolicySnapshotOwner.GetPublished();
      const auto lifetime = VideoSourceLifetimeIdentity::FromPicture(picture.identity);
      if (currentPolicy && snapshots.HasValidGenerations() &&
          KODI::VIDEO::GetAuthorityTuple(*currentPolicy) ==
              KODI::VIDEO::GetAuthorityTuple(snapshots) &&
          !m_terminalShutdownPending && m_acceptingPresentations && m_pRenderer &&
          m_renderState == STATE_CONFIGURED && picture.identity.IsPresentationAdmissible() &&
          m_sourceLifetimeAuthority == lifetime &&
          m_dvdClock.GetTimelineGeneration() == picture.identity.timelineGeneration &&
          m_configuredCadenceSourceLifetime == lifetime &&
          m_pRenderer->GetRendererExecutionGeneration() != 0 &&
          KODI::VIDEO::HasSameRendererColorCapabilities(
              snapshots.renderer, m_pRenderer->GetPlanningColorCapabilities()))
      {
        if (adaptationEvidence->effectivePresentationCadence.value !=
            ExactPositiveRationalFromFloat(m_fps))
          adaptationEvidence->effectivePresentationCadence = {};
        const auto requirement = KODI::VIDEO::ResolveProspectiveNativeColourRequirement(
            {picture.sourceColorState, *scan}, snapshots.renderer,
            snapshots.settings, physical->currentObservation->colour.hdrSupported == true);
        std::optional<PlaybackNativeColourRequirement> route;
        switch (requirement)
        {
          case ProspectiveNativeColourRequirement::PRESERVE:
            route = PlaybackNativeColourRequirement::PRESERVE;
            break;
          case ProspectiveNativeColourRequirement::REQUIRE_SDR:
            route = PlaybackNativeColourRequirement::REQUIRE_SDR;
            break;
          case ProspectiveNativeColourRequirement::REQUIRE_HDR:
            route = PlaybackNativeColourRequirement::REQUIRE_HDR;
            break;
          case ProspectiveNativeColourRequirement::UNDETERMINED:
            // A completed evaluation may authorize preserving native colour, but never
            // a colour mutation. Missing physical/source qualification remains absent.
            route = PlaybackNativeColourRequirement::NO_NATIVE_ROUTE;
            break;
        }
        if (route)
          adaptationEvidence->nativeColourRequirement = {
              route, PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
              PlaybackEvidenceQualification::QUALIFIED};
      }
      else
        adaptationEvidence->effectivePresentationCadence = {};
    }
    else
      adaptationEvidence->effectivePresentationCadence = {};
  }

  const auto scanMode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(picture.executionScanState);
  const auto recordPolicyDecision = [&picture](
                                        const KODI::VIDEO::VideoColorPolicyResult& policy)
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;

    const uint64_t policyInputs =
        static_cast<uint64_t>(policy.hdrOutputPreference) |
        (static_cast<uint64_t>(policy.hdrOutputRouteEnabled) << 8U) |
        (static_cast<uint64_t>(policy.toneMapPreference) << 16U) |
        (static_cast<uint64_t>(policy.sdrOutputRouteRequired) << 24U) |
        (static_cast<uint64_t>(policy.colorProcessorAllowed) << 25U) |
        (static_cast<uint64_t>(policy.canToneMapEvaluated) << 26U) |
        (static_cast<uint64_t>(policy.canToneMap) << 27U);
    const uint64_t policyOutcome =
        static_cast<uint64_t>(policy.disposition) |
        (static_cast<uint64_t>(policy.execution) << 8U) |
        (static_cast<uint64_t>(policy.safeFallbackExecution) << 16U);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(policy.disposition),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::POLICY_DECISION),
        {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
         policy.rendererGeneration, policy.displayGeneration, policy.settingsGeneration,
         static_cast<uint64_t>(picture.sourceColorState.classification), policyInputs,
         policyOutcome, static_cast<uint64_t>(policy.reason),
         static_cast<uint64_t>(policy.desiredOutput.encoding),
         static_cast<uint64_t>(policy.processing.toneMap)});
  };

  if (!scanMode)
  {
    KODI::VIDEO::VideoColorPolicyResult policy;
    const bool structurallyValid = picture.executionScanState.IsStructurallyValid();

    policy.disposition = structurallyValid
                             ? KODI::VIDEO::PolicyDisposition::UNSUPPORTED
                             : KODI::VIDEO::PolicyDisposition::INVALID_INPUT;
    policy.execution = KODI::VIDEO::ColorExecutionDisposition::REJECT;
    policy.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::NONE;
    policy.reason = structurallyValid
                        ? KODI::VIDEO::PolicyReason::UNKNOWN_SOURCE
                        : KODI::VIDEO::PolicyReason::INVALID_SOURCE;
    policy.rendererGeneration = snapshots.renderer.generation;
    policy.displayGeneration = snapshots.display.generation;
    policy.settingsGeneration = snapshots.settings.generation;
    policy.hdrOutputPreference = snapshots.settings.hdrOutputPreference;
    policy.hdrOutputRouteEnabled = snapshots.display.hdrOutputRouteEnabled;
    policy.sdrOutputRouteRequired =
        snapshots.settings.hdrOutputPreference == KODI::VIDEO::HdrOutputPreference::FORCE_SDR ||
        !snapshots.display.hdrOutputRouteEnabled ||
        snapshots.display.compositorOutputHdrState == std::optional<bool>{false};
    policy.toneMapPreference = snapshots.settings.toneMapMethod;

    if (snapshots.hasOutputEnvironment)
      policy.outputEnvironment = snapshots.outputEnvironment;

    recordPolicyDecision(policy);
    return policy;
  }

  auto policy = KODI::VIDEO::ResolveVideoColorPolicy({picture.sourceColorState, *scanMode},
                                                       snapshots.renderer, snapshots.display,
                                                       snapshots.settings);
  recordPolicyDecision(policy);
  if (snapshots.hasOutputEnvironment)
    policy.outputEnvironment = snapshots.outputEnvironment;

  // Keep the decoded source result truthful (SDR), but select a separate output-processing
  // route only when the exact owner-thread-published application request, content publication,
  // environment, and preparation intent all still name this source lifetime.
  if (picture.sourceColorState.classification !=
          KODI::VIDEO::VideoSourceClassification::SDR ||
      policy.execution != KODI::VIDEO::ColorExecutionDisposition::DIRECT ||
      policy.desiredOutput.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709 ||
      policy.desiredOutput.mode != KODI::VIDEO::VideoOutputMode::SDR ||
      !picture.sourceColorState.IsStructurallyValid() ||
      !KODI::VIDEO::HasLinearSdrRouteColorimetry(picture.sourceColorState) ||
      picture.sourceColorState.encoding.range == KODI::VIDEO::VideoColorRange::UNKNOWN ||
      picture.sourceColorState.staticMetadata.masteringDisplay ||
      picture.sourceColorState.staticMetadata.contentLight ||
      picture.sourceColorState.HasUsableDynamicMetadata())
    return policy;

  const bool sourceImportable =
      *scanMode == KODI::VIDEO::SourceScanMode::INTERLACED
          ? snapshots.renderer.sourceImport ==
                KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE
          : snapshots.renderer.sourceImport ==
                    KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
                snapshots.renderer.sourceImport ==
                    KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE;
  if (!sourceImportable ||
      snapshots.settings.rendererPreference == KODI::VIDEO::RendererPreference::DIRECT ||
      snapshots.settings.rendererPreference == KODI::VIDEO::RendererPreference::NATIVE_PLATFORM)
    return policy;

  const auto applicationPolicy = CServiceBroker::GetAppComponents()
                                     .GetComponent<CApplicationPresentationPolicy>();
  const auto applicationRequest = applicationPolicy ? applicationPolicy->CurrentRequest()
                                                     : std::nullopt;
  if (!applicationRequest ||
      applicationRequest->domain != KODI::WINDOWING::RuntimeOutputDomain::HDR ||
      applicationRequest->participants != KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI)
    return policy;

  std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication> sourceRequirement;
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest> preparation;
  {
    std::lock_guard lifecycleLock(m_rendererLifecycleMutex);
    sourceRequirement = m_lastRuntimeContentRequirementPublication;
    preparation = m_lastVideoOutputPreparationRequest;
  }
  if (!sourceRequirement || !preparation || !preparation->outputProcessingIntent ||
      !IsRuntimeContentRequirementPublicationCurrent(*sourceRequirement) ||
      !IsVideoOutputPreparationRequestCurrent(*preparation))
    return policy;

  const auto& intent = *preparation->outputProcessingIntent;
  if (!intent.IsValid() || intent.applicationRequest != *applicationRequest ||
      intent.sourceRequirement != *sourceRequirement ||
      sourceRequirement->requirement !=
          KODI::WINDOWING::RuntimeContentRequirement::SDR ||
      sourceRequirement->sourceEpoch != picture.identity.epoch ||
      sourceRequirement->sourceSequence > picture.identity.sequence ||
      sourceRequirement->timelineGeneration != picture.identity.timelineGeneration ||
      sourceRequirement->rendererPolicyGeneration != policy.rendererGeneration ||
      sourceRequirement->displayPolicyGeneration != policy.displayGeneration ||
      sourceRequirement->settingsPolicyGeneration != policy.settingsGeneration ||
      preparation->sourceIdentity.epoch != sourceRequirement->sourceEpoch ||
      preparation->sourceIdentity.timelineGeneration != sourceRequirement->timelineGeneration ||
      preparation->rendererLifecycleGeneration !=
          sourceRequirement->rendererLifecycleGeneration ||
      preparation->rendererExecutionGeneration !=
          sourceRequirement->rendererExecutionGeneration ||
      preparation->rendererPolicyGeneration != sourceRequirement->rendererPolicyGeneration ||
      preparation->displayPolicyGeneration != sourceRequirement->displayPolicyGeneration ||
      preparation->settingsPolicyGeneration != sourceRequirement->settingsPolicyGeneration ||
      !policy.outputEnvironment || !policy.outputEnvironment->HasAuthoritativeGuiFacts() ||
      policy.outputEnvironment->Identity() != intent.outputEnvironment ||
      policy.outputEnvironment->range != intent.outputRange ||
      policy.outputEnvironment->guiReferenceWhiteNits != intent.guiReferenceWhiteNits ||
      policy.outputEnvironment->guiReferenceWhiteProvenance !=
          intent.guiReferenceWhiteProvenance ||
      !preparation->desiredOutputState.renderTarget.peakLuminanceNits ||
      intent.guiReferenceWhiteNits >
          *preparation->desiredOutputState.renderTarget.peakLuminanceNits ||
      preparation->desiredOutputState.renderTarget.mode !=
          KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      preparation->desiredOutputState.outputSignal.decision !=
          KODI::VIDEO::OutputStaticMetadataDecision::OMIT)
    return policy;

  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::NONE;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;
  policy.processing = {};
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.colorMap.mode =
      KODI::VIDEO::VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  policy.desiredOutput = preparation->desiredOutputState;
  policy.outputProcessingIntent = intent;
  return policy;
}

void CRenderManager::PublishQualifiedRuntimeContentRequirement(
    const VideoPicture& picture, const KODI::VIDEO::VideoColorPolicyResult& colorPolicy)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;

  const auto transport = ValidateColorPolicyTransport(picture.sourceColorState, colorPolicy);
  if (transport != ColorPolicyTransportStatus::VALID_DIRECT &&
      transport != ColorPolicyTransportStatus::VALID_QUALIFIED &&
      transport != ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT &&
      transport != ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED)
    return;
  if (!picture.identity.IsPresentationAdmissible())
    return;

  // This publication describes what the source requires, not the output domain
  // selected to render it. In particular, an SDR source may be processed into
  // PQ because the application GUI policy requests HDR; publishing that chosen
  // PQ output as an HDR source would invalidate the SDR-to-PQ processing intent
  // on the next frame and make the policy oscillate.
  RuntimeContentRequirement requirement{RuntimeContentRequirement::NONE};
  switch (picture.sourceColorState.classification)
  {
    case VideoSourceClassification::SDR:
      requirement = RuntimeContentRequirement::SDR;
      break;
    case VideoSourceClassification::HDR10:
    case VideoSourceClassification::HLG:
    case VideoSourceClassification::HDR10_PLUS:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      // An HDR source Kodi tone-maps to SDR needs no HDR output. Requiring HDR here would
      // request an HDR VIDEO_GUI domain that no PQ preparation intent will ever satisfy.
      // The policy chose SDR from the output's state, not from this request, so it is stable.
      requirement = colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
                            (colorPolicy.processing.toneMap == ToneMapMode::HDR_TO_SDR ||
                             colorPolicy.processing.toneMap == ToneMapMode::HLG_TO_SDR)
                        ? RuntimeContentRequirement::SDR
                        : RuntimeContentRequirement::HDR;
      break;
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
      return;
    default:
      return;
  }

  // A qualified SDR-to-PQ policy already names the exact content publication used to
  // prepare its HDR route. Sample the application request before taking renderer locks.
  const auto applicationPolicy = colorPolicy.outputProcessingIntent
                                     ? CServiceBroker::GetAppComponents().GetComponent<
                                           CApplicationPresentationPolicy>()
                                     : nullptr;
  const auto applicationRequest = applicationPolicy ? applicationPolicy->CurrentRequest()
                                                     : std::nullopt;

  RuntimeContentRequirementPublication publication;
  {
    std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
    if (!m_acceptingPresentations || m_terminalShutdownPending || !m_pRenderer ||
        m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
        m_schedulerLifecycleGeneration == 0 || m_pRenderer->GetRendererExecutionGeneration() == 0 ||
        m_dvdClock.GetTimelineGeneration() != picture.identity.timelineGeneration ||
        m_sourceLifetimeAuthority != VideoSourceLifetimeIdentity::FromPicture(picture.identity))
      return;

    const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
    if (!snapshots || !snapshots->HasValidGenerations() ||
        colorPolicy.rendererGeneration != snapshots->renderer.generation ||
        colorPolicy.displayGeneration != snapshots->display.generation ||
        colorPolicy.settingsGeneration != snapshots->settings.generation)
      return;

    // ResolveColorPolicy precedes this publication and AddVideoPicture follows it. Do not
    // invalidate the very processing intent the next submission will consume merely because
    // another compatible picture arrived. The content publication is an anchor for the
    // preparation contract; the actual picture still needs its own exact execution ticket.
    const auto& processing = colorPolicy.outputProcessingIntent;
    const auto& preparation = m_lastVideoOutputPreparationRequest;
    const bool reuseSdrToPqPublication =
        requirement == RuntimeContentRequirement::SDR &&
        transport == ColorPolicyTransportStatus::VALID_QUALIFIED && processing &&
        applicationRequest && *applicationRequest == processing->applicationRequest &&
        m_lastRuntimeContentRequirementPublication &&
        processing->sourceRequirement == *m_lastRuntimeContentRequirementPublication &&
        preparation && preparation->IsValid() &&
        preparation->outputProcessingIntent == processing &&
        preparation->intentGeneration == processing->preparationIntentGeneration &&
        preparation->sourceIdentity.epoch == picture.identity.epoch &&
        preparation->sourceIdentity.timelineGeneration == picture.identity.timelineGeneration &&
        preparation->sourceIdentity.sequence <= picture.identity.sequence &&
        snapshots->hasOutputEnvironment &&
        snapshots->outputEnvironment.Identity() == processing->outputEnvironment &&
        colorPolicy.outputEnvironment &&
        HasSameOutputEnvironmentSnapshot(*colorPolicy.outputEnvironment,
                                         snapshots->outputEnvironment);

    if (m_lastRuntimeContentRequirementPublication &&
        m_lastRuntimeContentRequirementPublication->requirement == requirement &&
        m_lastRuntimeContentRequirementPublication->sourceEpoch == picture.identity.epoch &&
        (m_lastRuntimeContentRequirementPublication->sourceSequence == picture.identity.sequence ||
         (reuseSdrToPqPublication &&
          m_lastRuntimeContentRequirementPublication->sourceSequence < picture.identity.sequence)) &&
        m_lastRuntimeContentRequirementPublication->timelineGeneration ==
            picture.identity.timelineGeneration &&
        m_lastRuntimeContentRequirementPublication->rendererLifecycleGeneration ==
            m_schedulerLifecycleGeneration &&
        m_lastRuntimeContentRequirementPublication->rendererExecutionGeneration ==
            m_pRenderer->GetRendererExecutionGeneration() &&
        m_lastRuntimeContentRequirementPublication->rendererPolicyGeneration ==
            colorPolicy.rendererGeneration &&
        m_lastRuntimeContentRequirementPublication->displayPolicyGeneration ==
            colorPolicy.displayGeneration &&
        m_lastRuntimeContentRequirementPublication->settingsPolicyGeneration ==
            colorPolicy.settingsGeneration)
      return;

    if (m_runtimeContentRequirementPublicationGeneration == std::numeric_limits<uint64_t>::max())
      return;
    publication = {requirement,
                   ++m_runtimeContentRequirementPublicationGeneration,
                   picture.identity.epoch,
                   picture.identity.sequence,
                   picture.identity.timelineGeneration,
                   m_schedulerLifecycleGeneration,
                   m_pRenderer->GetRendererExecutionGeneration(),
                   colorPolicy.rendererGeneration,
                   colorPolicy.displayGeneration,
                   colorPolicy.settingsGeneration};
    if (!publication.IsValid())
      return;
    m_lastRuntimeContentRequirementPublication = publication;
    m_sdrContentRecoveryEvidence.reset();
    m_nativeHdrContentOutputState.reset();
    if (requirement == RuntimeContentRequirement::HDR &&
        colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
        colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
        !colorPolicy.outputProcessingIntent &&
        IsVideoColorOutputStateValid(colorPolicy.desiredOutput) &&
        snapshots->hasOutputEnvironment && colorPolicy.outputEnvironment &&
        colorPolicy.outputEnvironment->Identity() == snapshots->outputEnvironment.Identity() &&
        HasSameOutputEnvironmentSnapshot(*colorPolicy.outputEnvironment,
                                         snapshots->outputEnvironment))
      m_nativeHdrContentOutputState = colorPolicy.desiredOutput;
    if (requirement == RuntimeContentRequirement::SDR)
    {
      if (picture.sourceColorState.classification == VideoSourceClassification::SDR)
        m_sdrContentRecoveryEvidence = SdrContentRecoveryEvidence{publication, std::nullopt};
      else if (const auto scan = ResolveExecutionSourceScanMode(picture.executionScanState))
        m_sdrContentRecoveryEvidence =
            SdrContentRecoveryEvidence{publication, picture.sourceColorState, *scan};
    }
  }

  if (auto* const winSystem = CServiceBroker::GetWinSystem())
    winSystem->OnRuntimeContentRequirementChanged(publication);
}

std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication>
CRenderManager::RequalifySdrContentRequirementForDisplay()
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;

  std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
  if (!m_lastRuntimeContentRequirementPublication ||
      !m_sdrContentRecoveryEvidence ||
      m_sdrContentRecoveryEvidence->publication != *m_lastRuntimeContentRequirementPublication)
    return std::nullopt;

  auto publication = *m_lastRuntimeContentRequirementPublication;
  if (!publication.IsValid() ||
      publication.requirement != RuntimeContentRequirement::SDR ||
      !m_pRenderer || !m_acceptingPresentations || m_terminalShutdownPending ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_schedulerLifecycleGeneration != publication.rendererLifecycleGeneration ||
      m_pRenderer->GetRendererExecutionGeneration() !=
          publication.rendererExecutionGeneration ||
      m_dvdClock.GetTimelineGeneration() != publication.timelineGeneration ||
      m_sourceLifetimeAuthority !=
          VideoSourceLifetimeIdentity{publication.sourceEpoch,
                                      publication.timelineGeneration})
    return std::nullopt;

  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (!snapshots || !snapshots->HasValidGenerations() ||
      !snapshots->hasOutputEnvironment ||
      snapshots->renderer.generation != publication.rendererPolicyGeneration ||
      snapshots->settings.generation != publication.settingsPolicyGeneration ||
      !snapshots->outputEnvironment.IsValidForDisplay(snapshots->display.generation) ||
      !snapshots->outputEnvironment.HasAuthoritativeGuiFacts())
    return std::nullopt;

  if (snapshots->display.generation == publication.displayPolicyGeneration)
    return publication;

  if (snapshots->display.generation < publication.displayPolicyGeneration ||
      m_runtimeContentRequirementPublicationGeneration ==
          std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  // An HDR source which was tone-mapped to SDR is not intrinsically SDR. Re-resolve its
  // exact retained semantic facts before carrying the requirement across a display change.
  // If the new environment qualifies PQ (or rejects the route), do not resurrect SDR.
  if (const auto& source = m_sdrContentRecoveryEvidence->toneMappedSource)
  {
    auto policy = ResolveVideoColorPolicy({*source, m_sdrContentRecoveryEvidence->scanMode},
                                         snapshots->renderer, snapshots->display,
                                         snapshots->settings);
    policy.outputEnvironment = snapshots->outputEnvironment;
    const auto transport = ValidateColorPolicyTransport(*source, policy);
    if ((transport != ColorPolicyTransportStatus::VALID_DIRECT &&
         transport != ColorPolicyTransportStatus::VALID_QUALIFIED &&
         transport != ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT &&
         transport != ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED) ||
        policy.desiredOutput.encoding != OutputEncoding::SDR_BT709 ||
        policy.desiredOutput.mode != VideoOutputMode::SDR ||
        (policy.processing.toneMap != ToneMapMode::HDR_TO_SDR &&
         policy.processing.toneMap != ToneMapMode::HLG_TO_SDR))
      return std::nullopt;
  }

  publication.displayPolicyGeneration = snapshots->display.generation;
  ++m_runtimeContentRequirementPublicationGeneration;

  // The second aggregate member is the immutable publication generation.
  // Construct a fresh publication using the same layout as the producer.
  publication = RuntimeContentRequirementPublication{
      publication.requirement,
      m_runtimeContentRequirementPublicationGeneration,
      publication.sourceEpoch,
      publication.sourceSequence,
      publication.timelineGeneration,
      publication.rendererLifecycleGeneration,
      publication.rendererExecutionGeneration,
      publication.rendererPolicyGeneration,
      publication.displayPolicyGeneration,
      publication.settingsPolicyGeneration};

  if (!publication.IsValid())
    return std::nullopt;

  m_lastRuntimeContentRequirementPublication = publication;
  m_sdrContentRecoveryEvidence->publication = publication;
  return publication;
}

bool CRenderManager::IsRuntimeContentRequirementPublicationCurrent(
    const KODI::WINDOWING::RuntimeContentRequirementPublication& publication) const
{
  using namespace KODI::VIDEO;
  if (!publication.IsValid())
    return false;

  std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
  if (!m_lastRuntimeContentRequirementPublication ||
      *m_lastRuntimeContentRequirementPublication != publication || !m_pRenderer ||
      !m_acceptingPresentations || m_terminalShutdownPending ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_schedulerLifecycleGeneration != publication.rendererLifecycleGeneration ||
      m_pRenderer->GetRendererExecutionGeneration() != publication.rendererExecutionGeneration ||
      m_dvdClock.GetTimelineGeneration() != publication.timelineGeneration ||
      m_sourceLifetimeAuthority !=
          VideoSourceLifetimeIdentity{publication.sourceEpoch, publication.timelineGeneration})
    return false;

  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  return snapshots && snapshots->HasValidGenerations() &&
         snapshots->renderer.generation == publication.rendererPolicyGeneration &&
         snapshots->display.generation == publication.displayPolicyGeneration &&
         snapshots->settings.generation == publication.settingsPolicyGeneration;
}

bool CRenderManager::IsVideoOutputPreparationRequestCurrent(
    const KODI::VIDEO::VideoOutputPreparationRequest& request) const
{
  if (!request.IsValid())
    return false;
  if (request.applicationOutputRequest)
  {
    const auto applicationPolicy =
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
    if (!applicationPolicy || applicationPolicy->CurrentRequest() != request.applicationOutputRequest)
      return false;
  }

  // Match the exact three authorities carried by the request while preventing renderer detach or
  // policy/lifecycle publication from interleaving with the check.
  std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
  if (!m_lastVideoOutputPreparationRequest || *m_lastVideoOutputPreparationRequest != request ||
      m_lastVideoOutputPreparationRequest->sourceIdentity != request.sourceIdentity ||
      !m_pRenderer || m_pRenderer->GetRendererExecutionGeneration() !=
                          request.rendererExecutionGeneration ||
      m_schedulerLifecycleGeneration != request.rendererLifecycleGeneration ||
      !m_acceptingPresentations ||
      m_dvdClock.GetTimelineGeneration() != request.sourceIdentity.timelineGeneration)
    return false;

  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  return snapshots && snapshots->HasValidGenerations() &&
         snapshots->renderer.generation == request.rendererPolicyGeneration &&
         snapshots->display.generation == request.displayPolicyGeneration &&
         snapshots->settings.generation == request.settingsPolicyGeneration;
}

std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
CRenderManager::CreateNativeHdrVideoOutputPreparationRequest(
    const KODI::WINDOWING::RuntimeContentRequirementPublication& publication,
    const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest)
{
  using namespace KODI::VIDEO;
  if (publication.requirement != KODI::WINDOWING::RuntimeContentRequirement::HDR ||
      applicationRequest.domain != KODI::WINDOWING::RuntimeOutputDomain::HDR)
    return std::nullopt;

  const auto policy =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
  if (!publication.IsValid() || !policy || policy->CurrentRequest() != applicationRequest)
    return std::nullopt;

  std::optional<VideoOutputColorState> output;
  {
    std::lock_guard lock(m_rendererLifecycleMutex);
    if (m_lastRuntimeContentRequirementPublication != publication)
      return std::nullopt;
    output = m_nativeHdrContentOutputState;
  }
  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (!output || !snapshots || !snapshots->hasOutputEnvironment ||
      !snapshots->outputEnvironment.range)
    return std::nullopt;
  const auto description = BuildOutputImageDescriptionPreparationContract(
      *output, *snapshots->outputEnvironment.range);
  if (!description)
    return std::nullopt;
  // The common builder rechecks the publication and all environment generations under lock.
  return CreateVideoOutputPreparationRequestForOutput(
      publication, applicationRequest, snapshots->outputEnvironment, *output, *description);
}

std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
CRenderManager::CreateVideoOutputPreparationRequestForOutput(
    const KODI::WINDOWING::RuntimeContentRequirementPublication& publication,
    const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest,
    const KODI::VIDEO::OutputEnvironmentSnapshot& outputEnvironment,
    KODI::VIDEO::VideoOutputColorState desiredOutputState,
    KODI::VIDEO::OutputImageDescriptionContract outputImageDescription)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::RuntimeContentRequirement;

  // An SDR source may either request native SDR VIDEO_GUI output, or participate in the
  // existing application-requested HDR composite. The source qualification remains SDR; the
  // output description comes from the exact application/output policy contract.
  const bool nativeHdr = publication.requirement == RuntimeContentRequirement::HDR;
  if (!publication.IsValid() ||
      (publication.requirement != RuntimeContentRequirement::SDR && !nativeHdr) ||
      (nativeHdr && applicationRequest.domain != KODI::WINDOWING::RuntimeOutputDomain::HDR) ||
      !applicationRequest.IsValid() ||
      applicationRequest.participants !=
          KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI ||
      !outputEnvironment.HasAuthoritativeGuiFacts() ||
      !outputEnvironment.IsValidForDisplay(publication.displayPolicyGeneration) ||
      !IsVideoColorOutputStateValid(desiredOutputState) ||
      outputImageDescription.range != *outputEnvironment.range)
    return std::nullopt;

  const auto domain =
      ExpectedVideoGuiDomainContract(desiredOutputState.encoding, desiredOutputState.mode);
  if (!domain ||
      (applicationRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
       (!domain->imageDescriptionResourceRequired ||
        desiredOutputState.renderTarget.mode !=
            VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
        !outputImageDescription.staticMetadata.IsStructurallyValid() ||
        !HasSameStaticHdrMetadata(desiredOutputState.outputSignal.staticMetadata,
                                  outputImageDescription.staticMetadata))) ||
      (applicationRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
       (domain->imageDescriptionResourceRequired ||
        outputImageDescription.staticMetadata.masteringDisplay ||
        outputImageDescription.staticMetadata.contentLight ||
        desiredOutputState.outputSignal.staticMetadata.masteringDisplay ||
        desiredOutputState.outputSignal.staticMetadata.contentLight)) ||
      (applicationRequest.domain != KODI::WINDOWING::RuntimeOutputDomain::HDR &&
       applicationRequest.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR) ||
      outputImageDescription.encoding != domain->surfaceEncoding ||
      outputImageDescription.primaries != domain->primaries ||
      outputImageDescription.transfer != domain->transfer)
    return std::nullopt;

  std::scoped_lock lock(m_rendererLifecycleMutex, m_statelock, m_presentlock);
  if (!m_lastRuntimeContentRequirementPublication ||
      *m_lastRuntimeContentRequirementPublication != publication || !m_pRenderer ||
      !m_acceptingPresentations || m_terminalShutdownPending ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_schedulerLifecycleGeneration != publication.rendererLifecycleGeneration ||
      m_pRenderer->GetRendererExecutionGeneration() !=
          publication.rendererExecutionGeneration ||
      m_dvdClock.GetTimelineGeneration() != publication.timelineGeneration ||
      m_sourceLifetimeAuthority !=
          VideoSourceLifetimeIdentity{publication.sourceEpoch, publication.timelineGeneration})
    return std::nullopt;

  const auto snapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (!snapshots || !snapshots->HasValidGenerations() ||
      snapshots->renderer.generation != publication.rendererPolicyGeneration ||
      snapshots->display.generation != publication.displayPolicyGeneration ||
      snapshots->settings.generation != publication.settingsPolicyGeneration ||
      !snapshots->hasOutputEnvironment ||
      snapshots->outputEnvironment.Identity() != outputEnvironment.Identity() ||
      snapshots->outputEnvironment.range != outputEnvironment.range ||
      snapshots->outputEnvironment.guiReferenceWhiteNits !=
          outputEnvironment.guiReferenceWhiteNits ||
      snapshots->outputEnvironment.guiReferenceWhiteProvenance !=
          outputEnvironment.guiReferenceWhiteProvenance ||
      snapshots->renderer.renderTargetMode !=
          desiredOutputState.renderTarget.mode)
    return std::nullopt;
  if (domain->imageDescriptionResourceRequired &&
      (!snapshots->display.hdrOutputRouteEnabled || !snapshots->display.pqBt2020 ||
       snapshots->display.peakLuminanceNits !=
           desiredOutputState.renderTarget.peakLuminanceNits))
    return std::nullopt;

  if (nativeHdr)
  {
    if (!m_nativeHdrContentOutputState)
      return std::nullopt;
    const auto exactDescription = BuildOutputImageDescriptionPreparationContract(
        *m_nativeHdrContentOutputState, *outputEnvironment.range);
    if (!exactDescription ||
        !HasSameOutputImageDescriptionContract(outputImageDescription, *exactDescription))
      return std::nullopt;
    // Do not allow a caller to substitute another source's output signal or luminance facts.
    desiredOutputState = *m_nativeHdrContentOutputState;
  }

  VideoOutputPreparationRequest request;
  request.sourceIdentity = {publication.sourceEpoch, publication.sourceSequence,
                            publication.timelineGeneration};
  request.rendererLifecycleGeneration = publication.rendererLifecycleGeneration;
  request.rendererExecutionGeneration = publication.rendererExecutionGeneration;
  request.rendererPolicyGeneration = publication.rendererPolicyGeneration;
  request.displayPolicyGeneration = publication.displayPolicyGeneration;
  request.settingsPolicyGeneration = publication.settingsPolicyGeneration;
  request.desiredOutputState = std::move(desiredOutputState);
  request.desiredEncoding = request.desiredOutputState.encoding;
  request.desiredMode = request.desiredOutputState.mode;
  request.outputImageDescription = std::move(outputImageDescription);
  if (domain->imageDescriptionResourceRequired && !nativeHdr)
    request.outputProcessingIntent = VideoOutputProcessingIntent{
        applicationRequest, publication, outputEnvironment.Identity(), *outputEnvironment.range,
        *outputEnvironment.guiReferenceWhiteNits, outputEnvironment.guiReferenceWhiteProvenance, 0};
  else
    request.applicationOutputRequest = applicationRequest;

  if (nativeHdr && m_lastVideoOutputPreparationRequest &&
      request.SameIntent(*m_lastVideoOutputPreparationRequest) &&
      m_lastVideoOutputPreparationRequest->sourceIdentity.sequence > request.sourceIdentity.sequence)
    return std::nullopt;
  if (m_lastVideoOutputPreparationRequest &&
      request.SamePreparationContract(*m_lastVideoOutputPreparationRequest))
    request.intentGeneration = m_lastVideoOutputPreparationRequest->intentGeneration;
  else
  {
    if (m_videoOutputPreparationIntentGeneration == std::numeric_limits<uint64_t>::max())
      return std::nullopt;
    request.intentGeneration = ++m_videoOutputPreparationIntentGeneration;
  }
  if (request.outputProcessingIntent)
    request.outputProcessingIntent->preparationIntentGeneration = request.intentGeneration;
  if (!request.IsValid())
    return std::nullopt;
  m_lastVideoOutputPreparationRequest = request;
  return request;
}

KODI::VIDEO::VideoAuthorityTargetResult CRenderManager::RevokePolicyInputSnapshotAuthority(
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    const KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple& expectedCurrent)
{
  AuthorityRevocationSnapshot snapshot;
  snapshot.event = request.event;
  snapshot.scopes = request.scopes;
  {
    std::unique_lock presentLock(m_presentlock);
    RevokePolicyInputSnapshotAuthorityLocked(snapshot, request, expectedCurrent);
  }
  LogPolicyInputSnapshotRevocation(snapshot);
  return *snapshot.policyInputSnapshotResult;
}

KODI::VIDEO::VideoAuthorityTargetResult CRenderManager::RevokeOutputAuthorization(
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    uint64_t expectedQualificationGeneration)
{
  AuthorityRevocationSnapshot snapshot;
  snapshot.event = request.event;
  snapshot.scopes = request.scopes;
  {
    std::unique_lock presentLock(m_presentlock);
    RevokeOutputAuthorizationLocked(
        snapshot, request, expectedQualificationGeneration);
  }

  if (snapshot.drainOutputAuthorizationMailbox)
    DrainOutputAuthorizationMailbox();

  LogOutputAuthorizationRevocation(snapshot);

  return snapshot.outputAuthorityResult.value_or(
      KODI::VIDEO::VideoAuthorityTargetResult{
          KODI::VIDEO::VideoAuthorityRevocationTarget::OUTPUT_AUTHORIZATION,
          KODI::VIDEO::VideoAuthorityTargetOutcome::FAILED,
          KODI::VIDEO::VideoAuthorityTargetObligation::NONE,
          KODI::VIDEO::VideoAuthorityTargetFailureReason::INVALID_RESULT,
          std::nullopt});
}

uint64_t CRenderManager::OutputPreparationCollectorQualificationGeneration() const
{
  std::unique_lock presentLock(m_presentlock);
  return m_outputPreparationAuthority.QualificationGeneration();
}

KODI::VIDEO::VideoAuthorityTargetResult
CRenderManager::RevokeOutputPreparationCollector(
    const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
    uint64_t expectedQualificationGeneration)
{
  AuthorityRevocationSnapshot snapshot;
  snapshot.event = request.event;
  snapshot.scopes = request.scopes;

  {
    std::unique_lock presentLock(m_presentlock);
    RevokeOutputPreparationCollectorLocked(
        snapshot, request, expectedQualificationGeneration);
  }

  LogOutputPreparationCollectorRevocation(snapshot);

  return snapshot.outputPreparationCollectorResult.value_or(
      KODI::VIDEO::VideoAuthorityTargetResult{
          KODI::VIDEO::VideoAuthorityRevocationTarget::
              OUTPUT_PREPARATION_COLLECTOR,
          KODI::VIDEO::VideoAuthorityTargetOutcome::FAILED,
          KODI::VIDEO::VideoAuthorityTargetObligation::NONE,
          KODI::VIDEO::VideoAuthorityTargetFailureReason::INVALID_RESULT,
          std::nullopt});
}

bool CRenderManager::CancelPresentation(const PresentationReservation& reservation)
{
  std::unique_lock lock(m_presentlock);
  if (!reservation.IsValid())
    return false;

  const auto frame = GetSlotPresentation(reservation.handle, RenderSlotState::SUBMITTING);
  if (!frame.has_value() || frame->identity.epoch != reservation.identity.epoch ||
      frame->identity.sequence != reservation.identity.sequence ||
      frame->identity.timelineGeneration != reservation.identity.timelineGeneration)
  {
    return false;
  }

  return CancelSubmission(*frame);
}

bool CRenderManager::CancelSubmission(const PresentationFrame& frame)
{
  const auto validation =
      ValidateSlotTransition(frame, RenderSlotState::SUBMITTING, RenderSlotState::FREE,
                             RenderSlotTransitionReason::SUBMISSION_CANCELLATION);
  if (validation != RenderSlotTransitionResult::SUCCESS)
    return false;

  const RenderFrameHandle& backendHandle = m_backendHandles[frame.handle.index];
  if (backendHandle.HasGeneration() && backendHandle != frame.handle)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY cancellation backend mismatch slot={} incoming={} backend={}",
               frame.handle.index, frame.handle.ToString(), backendHandle.ToString());
    return false;
  }

  CommitSlotTransition(frame, RenderSlotState::FREE);
  InvalidateBackendHandle(frame.handle);

  CLog::LogF(LOGDEBUG, "SLOTREGISTRY transition slot={} generation={} {}->{} reason={}",
             frame.handle.index, frame.handle.generation,
             static_cast<int>(RenderSlotState::SUBMITTING),
             static_cast<int>(RenderSlotState::FREE),
             SlotTransitionReasonName(RenderSlotTransitionReason::SUBMISSION_CANCELLATION));

  m_presentevent.notifyAll();
  return true;
}

CRenderManager::PictureSubmissionOutcome CRenderManager::AddVideoPicture(
    const VideoPicture& picture,
    volatile std::atomic_bool& bStop,
    EINTERLACEMETHOD deintMethod,
    PresentationRequestType request,
    const PresentationReservation& reservation)
{
  return AddVideoPicture(picture, bStop, deintMethod, request, reservation,
                         ResolveColorPolicy(picture));
}

CRenderManager::PictureSubmissionOutcome CRenderManager::AddVideoPicture(
    const VideoPicture& picture,
    volatile std::atomic_bool& bStop,
    EINTERLACEMETHOD deintMethod,
    PresentationRequestType request,
    const PresentationReservation& reservation,
    const KODI::VIDEO::VideoColorPolicyResult& colorPolicy)
{
  // Flight detail 31 records CPU-side AddVideoPicture intervals. Stages 1/2
  // bracket presentation-lock acquisition; 2/3 bracket its held interval;
  // 4/5 bracket renderer-lifecycle-lock acquisition; 5/8 bracket its held
  // interval; 6/7 bracket SubmitVideoPicture; and 9/10 bracket presentation-
  // lock reacquisition. Stages before ticket minting are joined by exact source
  // and reserved handle generation; later stages also carry the immutable
  // ticket identity. This is observational only and does not affect admission.
  const auto recordSubmissionStage = [&](uint16_t stage,
                                        uint64_t ticketAuthority = 0,
                                        uint64_t ticketValue = 0) noexcept {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER,
        KODI::UTILS::FlightEvent::STATE, stage, 31,
        {picture.identity.epoch, picture.identity.sequence,
         picture.identity.timelineGeneration, static_cast<uint64_t>(reservation.handle.index),
         reservation.handle.generation, ticketAuthority, ticketValue, 0, 0, 0, 0, 0});
  };
  recordSubmissionStage(1);
  std::unique_lock lock(m_presentlock);
  recordSubmissionStage(2);

  const auto executionScanMode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(picture.executionScanState);

  auto colorTransport =
      KODI::VIDEO::ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION;
  bool directColorTransport{false};
  bool qualifiedColorTransport{false};
  bool rendererObserved{false};
  bool rendererPresent{false};
  bool signalSubmissionCalled{false};
  auto signalSubmission =
      KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  bool submitVideoPictureCalled{false};
  bool vd5AdmissionLogged{false};
  std::optional<KODI::VIDEO::RendererQualifiedExecutionAdmission> qualifiedExecutionAdmission;
  std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>
      candidateFrameExecutionAuthorization;
  RendererSubmissionResult submission{
      RendererSubmissionStatus::BACKEND_ERROR,
      RendererSubmissionDisposition::CALLER_RETAINED};
  const uint64_t submissionLifecycleGeneration = m_schedulerLifecycleGeneration;
  bool presentationAuthorized{false};
  bool qualifiedExecutionRejected{false};
  bool graphOperationBusy{false};
  bool runtimePreparationPending{false};
  bool runtimeTransitionPending{false};
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest> queuedPreparationRequest;
  bool preparationRequestAccepted{false};
  bool preparationRequiresImmediateOwner{false};

  const auto logVd5Admission = [&](const char* result, const char* reason,
                                   bool outputQualified, bool executionQualified)
  {
    if (!picture.vulkanDecodedPicture || vd5AdmissionLogged)
      return;
    vd5AdmissionLogged = true;
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-RM-ADMISSION frame={}:{}:{} handle={} carrier=true outputQualified={} "
        "executionQualified={} result={} reason={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        reservation.handle.ToString(), outputQualified, executionQualified, result, reason);
  };

  const auto rejectSubmission =
      [&](PictureSubmissionResult result) -> PictureSubmissionOutcome
  {
    logVd5Admission("reject", Vd5SubmissionResultName(result),
                    KODI::VIDEO::IsVideoColorOutputStateValid(colorPolicy.desiredOutput), false);
    const auto currentSnapshots = m_colorPolicySnapshotOwner.GetPublished();
    const uint64_t currentTimelineGeneration = m_dvdClock.GetTimelineGeneration();
    const PresentationResourceSnapshot resources = GetResourceSnapshotLocked();
    const int diagnosticLevel =
        result == PictureSubmissionResult::BACKEND_CAPACITY_BLOCKED ||
                result == PictureSubmissionResult::GRAPH_OPERATION_BUSY ||
                result == PictureSubmissionResult::RUNTIME_PREPARATION_PENDING ||
                result == PictureSubmissionResult::RUNTIME_TRANSITION_PENDING ||
                result == PictureSubmissionResult::FIELD_EXECUTION_UNQUALIFIED
            ? LOGDEBUG
            : LOGWARNING;
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        diagnosticLevel,
        "SUBMISSION-DIAG result={} handle={} identity={}:{} timeline={} "
        "transport=direct:{}/qualified:{}/status:{} policySupplied={}/{}/{} "
        "policyCurrent={}/{}/{} output={}/{} rendererObserved={} rendererPresent={} "
        "signalCalled={} "
        "signalResult={} submitCalled={} backendStatus={} backendDisposition={} "
        "semantic=source:{}/disposition:{}/execution:{}/fallbackExecution:{}/reason:{} "
        "processing=path:{}/reshape:{}/toneMap:{}/dynamicMetadata:{}/colorMap:{}/peakDetection:{} "
        "outputSignal=decision:{}/equivalence:{} "
        "presentationAuthorized={} admission={} lifecycle={}/{} "
        "submissionLifecycleGeneration={} timelineCurrent={} "
        "authorizationPolicyCurrent={}/{}/{} resources={}/{}/{}/{}/{}/{}",
        static_cast<int>(result), reservation.handle.ToString(), picture.identity.epoch,
        picture.identity.sequence, picture.identity.timelineGeneration, directColorTransport,
        qualifiedColorTransport, static_cast<int>(colorTransport), colorPolicy.rendererGeneration,
        colorPolicy.displayGeneration, colorPolicy.settingsGeneration,
        currentSnapshots ? currentSnapshots->renderer.generation : 0,
        currentSnapshots ? currentSnapshots->display.generation : 0,
        currentSnapshots ? currentSnapshots->settings.generation : 0,
        static_cast<int>(colorPolicy.desiredOutput.encoding),
        static_cast<int>(colorPolicy.desiredOutput.mode), rendererObserved, rendererPresent,
        signalSubmissionCalled, static_cast<int>(signalSubmission), submitVideoPictureCalled,
        static_cast<int>(submission.status), static_cast<int>(submission.disposition),
        static_cast<int>(picture.sourceColorState.classification),
        static_cast<int>(colorPolicy.disposition), static_cast<int>(colorPolicy.execution),
        static_cast<int>(colorPolicy.safeFallbackExecution), static_cast<int>(colorPolicy.reason),
        static_cast<int>(colorPolicy.processing.path),
        static_cast<int>(colorPolicy.processing.dolbyVisionReshape),
        static_cast<int>(colorPolicy.processing.toneMap),
        static_cast<int>(colorPolicy.processing.dynamicMetadata),
        static_cast<int>(colorPolicy.processing.colorMap.mode),
        static_cast<int>(colorPolicy.processing.colorMap.peakDetection),
        static_cast<int>(colorPolicy.desiredOutput.outputSignal.decision),
        static_cast<int>(colorPolicy.desiredOutput.outputSignal.equivalence),
        presentationAuthorized, m_acceptingPresentations, static_cast<int>(m_schedulerLifecycle),
        m_schedulerLifecycleGeneration, submissionLifecycleGeneration, currentTimelineGeneration,
        currentSnapshots ? currentSnapshots->renderer.generation : 0,
        currentSnapshots ? currentSnapshots->display.generation : 0,
        currentSnapshots ? currentSnapshots->settings.generation : 0, resources.logicalFreeSlots,
        resources.reservationSlots, resources.retiringLifetimes,
        static_cast<int>(resources.backendCapacity), static_cast<int>(resources.producerBlock),
        resources.admissionOpen);
    return {result, resources};
  };

  const auto cancelExactReservation = [this, &reservation] {
    if (!reservation.IsValid())
      return false;

    const auto frame =
        GetSlotPresentation(reservation.handle, RenderSlotState::SUBMITTING);
    if (!frame.has_value() ||
        frame->identity.epoch != reservation.identity.epoch ||
        frame->identity.sequence != reservation.identity.sequence ||
        frame->identity.timelineGeneration != reservation.identity.timelineGeneration)
    {
      return false;
    }

    return CancelSubmission(*frame);
  };
  ScopeExit reservationLease{[&cancelExactReservation] {
    cancelExactReservation();
  }};

  if (!m_acceptingPresentations ||
      m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING)
  {
    cancelExactReservation();
    return rejectSubmission(PictureSubmissionResult::ADMISSION_CLOSED);
  }

  if (!picture.identity.IsPresentationAdmissible())
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGERROR,
                               "FRAMEOWNER refusing picture with invalid identity epoch={} "
                               "sequence={} timeline={}",
                               picture.identity.epoch, picture.identity.sequence,
                               picture.identity.timelineGeneration);
    cancelExactReservation();
    return rejectSubmission(PictureSubmissionResult::INVALID_IDENTITY);
  }

  // WaitForBuffer returns an invalid reservation only when an already queued
  // or current paused presentation satisfies this request. A valid reservation
  // is itself SUBMITTING and must not be mistaken for completed admission.
  if (!reservation.IsValid() && IsPausedPresentationSatisfied(picture.identity, request))
  {
    CLog::LogF(LOGDEBUG,
               "SLOTREGISTRY paused presentation already satisfied "
               "epoch={} timeline={}",
               picture.identity.epoch, picture.identity.timelineGeneration);

    return {PictureSubmissionResult::ALREADY_SATISFIED, GetResourceSnapshotLocked()};
  }

  if (!reservation.IsValid() || reservation.identity.epoch != picture.identity.epoch ||
      reservation.identity.sequence != picture.identity.sequence ||
      reservation.identity.timelineGeneration != picture.identity.timelineGeneration)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY refusing picture without matching reservation "
               "handle={} picture={}:{} timeline={}",
               reservation.handle.ToString(), picture.identity.epoch, picture.identity.sequence,
               picture.identity.timelineGeneration);
    cancelExactReservation();
    return rejectSubmission(PictureSubmissionResult::STALE_RESERVATION);
  }

  const RenderFrameHandle handle = reservation.handle;
  const int index = handle.index;
  const uint64_t generation = handle.generation;
  const std::optional<PresentationFrame> reservedFrame =
      GetSlotPresentation(handle, RenderSlotState::SUBMITTING);
  if (!reservedFrame.has_value() || reservedFrame->identity.epoch != picture.identity.epoch ||
      reservedFrame->identity.sequence != picture.identity.sequence ||
      reservedFrame->identity.timelineGeneration != picture.identity.timelineGeneration)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY refusing stale presentation reservation handle={}",
               handle.ToString());
    return rejectSubmission(PictureSubmissionResult::STALE_RESERVATION);
  }

  std::vector<KODI::VIDEO::PresentationOneShotFrontierEntry> queuedFrontier;
  queuedFrontier.reserve(m_queued.size());
  for (const auto& queuedHandle : m_queued)
  {
    const auto queuedFrame = GetSlotPresentation(queuedHandle, RenderSlotState::QUEUED);
    if (!queuedFrame)
      continue;

    KODI::VIDEO::PresentationOneShotIntent intent{
        KODI::VIDEO::PresentationOneShotIntent::NONE};
    switch (queuedFrame->request)
    {
      case PresentationRequestType::FRAME_ADVANCE:
        intent = KODI::VIDEO::PresentationOneShotIntent::FRAME_ADVANCE;
        break;
      case PresentationRequestType::RECOVERY:
        intent = KODI::VIDEO::PresentationOneShotIntent::RECOVERY;
        break;
      case PresentationRequestType::NORMAL:
        break;
    }
    queuedFrontier.push_back({intent, queuedFrame->pts});
  }

  KODI::VIDEO::PresentationOneShotIntent incomingIntent{
      KODI::VIDEO::PresentationOneShotIntent::NONE};
  switch (request)
  {
    case PresentationRequestType::FRAME_ADVANCE:
      incomingIntent = KODI::VIDEO::PresentationOneShotIntent::FRAME_ADVANCE;
      break;
    case PresentationRequestType::RECOVERY:
      incomingIntent = KODI::VIDEO::PresentationOneShotIntent::RECOVERY;
      break;
    case PresentationRequestType::NORMAL:
      break;
  }

  const bool reversePlayback = m_dvdClock.GetTimingSnapshot().playbackSpeed < 0.0;
  if (KODI::VIDEO::QualifyOneShotFrontierAdmission(
          reversePlayback, incomingIntent, picture.pts, queuedFrontier) ==
      KODI::VIDEO::PresentationOneShotFrontierDecision::REJECT_ONE_SHOT_FRONTIER_CROSSING)
  {
    const auto& barrier = queuedFrontier.front();
    CLog::LogF(LOGDEBUG,
               "SCHEDULER-ORDER one-shot-barrier-reject incomingHandle={} "
               "incomingIdentity={}:{}:{} incomingRequest={} incomingPts={} "
               "barrierRequest={} barrierPts={} direction={}",
               handle.ToString(), picture.identity.epoch, picture.identity.sequence,
               picture.identity.timelineGeneration, static_cast<int>(request), picture.pts,
               static_cast<int>(barrier.intent), barrier.pts,
               reversePlayback ? "REVERSE" : "FORWARD");
    return rejectSubmission(PictureSubmissionResult::ONE_SHOT_ORDER_REJECTED);
  }

  if (!picture.sourceColorState.IsStructurallyValid())
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGERROR,
        "FRAMEOWNER refusing picture with structurally invalid source color state "
        "handle={} epoch={} sequence={} timeline={}",
        handle.ToString(), picture.identity.epoch, picture.identity.sequence,
        picture.identity.timelineGeneration);
    CancelSubmission(*reservedFrame);
    return rejectSubmission(PictureSubmissionResult::INVALID_SOURCE_COLOR_STATE);
  }

  const auto publishedSnapshots = m_colorPolicySnapshotOwner.GetPublished();
  if (!publishedSnapshots ||
      colorPolicy.rendererGeneration != publishedSnapshots->renderer.generation ||
      colorPolicy.displayGeneration != publishedSnapshots->display.generation ||
      colorPolicy.settingsGeneration != publishedSnapshots->settings.generation)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGERROR,
        "FRAMEOWNER refusing stale color policy handle={} supplied={}/{}/{} current={}/{}/{}",
        handle.ToString(), colorPolicy.rendererGeneration, colorPolicy.displayGeneration,
        colorPolicy.settingsGeneration,
        publishedSnapshots ? publishedSnapshots->renderer.generation : 0,
        publishedSnapshots ? publishedSnapshots->display.generation : 0,
        publishedSnapshots ? publishedSnapshots->settings.generation : 0);
    CancelSubmission(*reservedFrame);
    return rejectSubmission(PictureSubmissionResult::STALE_COLOR_POLICY);
  }

  if (!executionScanMode)
    return rejectSubmission(PictureSubmissionResult::COLOR_POLICY_REJECTED);

  colorTransport = KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, colorPolicy);
  if (colorTransport == KODI::VIDEO::ColorPolicyTransportStatus::VALID_REJECT)
  {
    CancelSubmission(*reservedFrame);
    return rejectSubmission(PictureSubmissionResult::COLOR_POLICY_REJECTED);
  }

  directColorTransport =
      colorTransport == KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT ||
      colorTransport == KODI::VIDEO::ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT;
  qualifiedColorTransport =
      colorTransport == KODI::VIDEO::ColorPolicyTransportStatus::VALID_QUALIFIED ||
      colorTransport == KODI::VIDEO::ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED;
  if (!directColorTransport && !qualifiedColorTransport)
  {
    CancelSubmission(*reservedFrame);
    return rejectSubmission(PictureSubmissionResult::INCONSISTENT_COLOR_POLICY);
  }

  const auto* enhancementFacts =
      picture.enhancementContributor
          ? &picture.enhancementContributor->GetFacts()
          : nullptr;

  // Freeze the auxiliary-resource requirement from the authorized processing
  // operation. The resource layout remains a fact from the actual contributor;
  // it does not authorize or satisfy a missing mandatory resource.
  const auto qualifiedResources =
      KODI::VIDEO::QualifiedVideoResourceSet::ForAuthorizedProcessing(
          picture.sourceColorState, colorPolicy.processing, colorPolicy.disposition,
          colorPolicy.execution, colorPolicy.safeFallbackExecution,
          enhancementFacts && enhancementFacts->colorState
              ? enhancementFacts->colorState->layout.kind
              : KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN);
  const bool requiresResidualContributor =
      qualifiedResources.auxiliary.requirement ==
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED;

  const auto fieldDeinterlaceIntent =
      KODI::VIDEO::ResolveVideoScanDeinterlaceIntent(deintMethod);
  std::optional<double> exactFramePtsTicks;
  if (picture.pts != DVD_NOPTS_VALUE && std::isfinite(picture.pts))
    exactFramePtsTicks = picture.pts;
  const auto progressiveFieldRequirement = KODI::VIDEO::MakeProgressiveVideoFieldProcessingRequirement(
      picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
      fieldDeinterlaceIntent, picture.identity, exactFramePtsTicks);
  auto fieldRequirement = progressiveFieldRequirement
                              ? *progressiveFieldRequirement
                              : KODI::VIDEO::MakeVideoFieldProcessingRequirement(
                                    picture.sourceScanState, picture.executionScanState,
                                    picture.sourceTemporalState, fieldDeinterlaceIntent,
                                    picture.identity, exactFramePtsTicks);
  if (fieldDeinterlaceIntent == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB &&
      !fieldRequirement.HasCompleteRequiredFieldFacts())
  {
    CancelSubmission(*reservedFrame);
    return rejectSubmission(PictureSubmissionResult::FIELD_EXECUTION_UNQUALIFIED);
  }

  PresentationFrame submittingFrame = PresentationFrame::Create(
      picture.identity, picture.sourcePacketSequence, handle, picture.sourceColorState,
      picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
      picture.sourceDisplayGeometry, picture.stereoMode, picture.pts, FS_NONE,
      PRESENT_METHOD_SINGLE, request, colorPolicy,
      RendererSubmissionDisposition::BACKEND_RETAINED, qualifiedResources,
      {picture.hasDisplayMetadata, picture.displayMetadata, picture.hasLightMetadata,
       picture.lightMetadata},
      picture.sourceCodedFormat);
  submittingFrame.decoderRoute = picture.decoderRoute;
  submittingFrame.fieldRequirement = fieldRequirement;
  m_slots[index].presentation = submittingFrame;

  const auto semanticCandidate = KODI::VIDEO::BuildVideoColorSemanticCandidate(
      submittingFrame.identity, submittingFrame.handle, submittingFrame.sourceColorState,
      *publishedSnapshots, submittingFrame.colorPolicy, m_dvdClock.GetTimelineGeneration());
  const bool logSemanticCandidate =
      semanticCandidate.status ==
          KODI::VIDEO::VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE &&
      (!m_lastColorSemanticCandidate || !KODI::VIDEO::HasSameVideoColorSemanticCandidate(
                                           *m_lastColorSemanticCandidate, semanticCandidate));
  if (logSemanticCandidate)
    m_lastColorSemanticCandidate = semanticCandidate;

  RendererSubmissionDisposition submissionDisposition{
      RendererSubmissionDisposition::BACKEND_RETAINED};

  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = picture.sourceContributorIdentity;
  contributors.association = picture.layeredContribution;
  if (enhancementFacts)
  {
    const auto& enhancement = *enhancementFacts;
    contributors.enhancement = {enhancement.identity, enhancement.decoderEpoch,
                                 enhancement.timestamps.pts, enhancement.timestamps.dts,
                                 enhancement.colorState};
    CLog::Log(LOGDEBUG,
              "ENHANCED-CONTRIBUTOR qualified primarySequence={} enhancementSequence={} "
              "timeline={}",
              contributors.primary.packetSequence,
              contributors.enhancement->identity.packetSequence,
              contributors.enhancement->identity.timelineGeneration);
  }

  if (requiresResidualContributor)
  {
    const bool exactAssociation =
        contributors.enhancement && contributors.enhancement->identity == contributors.primary;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-FEL association readiness stage=render-manager identity={}:{}:{} handle={} "
        "primarySequence={} primaryTimeline={} expectedEnhancementSequence={} "
        "enhancementPresent={} enhancementSequence={} enhancementTimeline={} decoderEpoch={} "
        "residualRequirement={} exactAssociation={} result={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        handle.ToString(), contributors.primary.packetSequence,
        contributors.primary.timelineGeneration, contributors.primary.packetSequence,
        contributors.enhancement.has_value(),
        contributors.enhancement ? contributors.enhancement->identity.packetSequence : 0,
        contributors.enhancement ? contributors.enhancement->identity.timelineGeneration : 0,
        contributors.enhancement ? contributors.enhancement->decoderEpoch : 0,
        KODI::VIDEO::ToString(picture.sourceColorState.dolbyVision->residualRequirement),
        exactAssociation, exactAssociation ? "EXACT_ASSOCIATED" : "PENDING_EXACT_ENHANCEMENT");
  }

  std::optional<KODI::VIDEO::QualifiedVideoExecution> qualifiedExecution;
  if (qualifiedColorTransport)
  {
    qualifiedExecution.emplace(KODI::VIDEO::QualifiedVideoExecution::Process(
        KODI::VIDEO::VideoColorRenderRequest{
        submittingFrame.identity,
        submittingFrame.handle,
        submittingFrame.sourceColorState,
        submittingFrame.colorPolicy.processing,
        submittingFrame.colorPolicy.desiredOutput,
        submittingFrame.colorPolicy.disposition,
        submittingFrame.colorPolicy.execution,
        submittingFrame.colorPolicy.safeFallbackExecution,
        submittingFrame.colorPolicy.reason,
        submittingFrame.colorPolicy.rendererGeneration,
        0,
        submittingFrame.colorPolicy.displayGeneration,
        submittingFrame.colorPolicy.settingsGeneration,
        *executionScanMode,
        {submittingFrame.sourceColorState.layout.cropLeft,
         submittingFrame.sourceColorState.layout.cropTop,
         submittingFrame.sourceColorState.layout.cropRight,
         submittingFrame.sourceColorState.layout.cropBottom},
        {},
        publishedSnapshots->display.peakLuminanceNits,
        submittingFrame.colorPolicy.outputEnvironment,
        submittingFrame.colorPolicy.outputProcessingIntent,
        fieldRequirement},
        contributors, qualifiedResources));
  }
  else if (directColorTransport)
  {
    qualifiedExecution.emplace(KODI::VIDEO::QualifiedVideoExecution::Direct(
        KODI::VIDEO::DirectVideoExecutionAuthorization{
            submittingFrame.identity,
            submittingFrame.handle,
            submittingFrame.sourceColorState,
            submittingFrame.colorPolicy.processing,
            submittingFrame.colorPolicy.desiredOutput,
            submittingFrame.colorPolicy.disposition,
            submittingFrame.colorPolicy.execution,
            submittingFrame.colorPolicy.safeFallbackExecution,
            submittingFrame.colorPolicy.reason,
            submittingFrame.colorPolicy.rendererGeneration,
            0,
            submittingFrame.colorPolicy.displayGeneration,
            submittingFrame.colorPolicy.settingsGeneration,
            *executionScanMode,
            {submittingFrame.sourceColorState.layout.cropLeft,
             submittingFrame.sourceColorState.layout.cropTop,
             submittingFrame.sourceColorState.layout.cropRight,
             submittingFrame.sourceColorState.layout.cropBottom},
            publishedSnapshots->display.peakLuminanceNits,
            submittingFrame.colorPolicy.outputEnvironment,
            fieldRequirement},
        contributors, qualifiedResources));
  }

  m_backendHandles[index] = handle;
  reservationLease.Release();
  recordSubmissionStage(3);
  lock.unlock();

  if (logSemanticCandidate)
    CLog::Log(LOGDEBUG, "{}", KODI::VIDEO::ToString(semanticCandidate));

  bool wantsDoublePass{false};

  {
    recordSubmissionStage(4);
    std::unique_lock lifecycleLock(m_rendererLifecycleMutex);
    recordSubmissionStage(5);

    CBaseRenderer* renderer{nullptr};
    {
      std::unique_lock stateLock(m_statelock);
      renderer = m_pRenderer;
      rendererObserved = true;
      rendererPresent = renderer != nullptr;
    }

    if (renderer)
    {
      wantsDoublePass = renderer->WantsDoublePass();

      const auto resolvedFieldRequirement = progressiveFieldRequirement
          ? progressiveFieldRequirement
          : KODI::VIDEO::MakeResolvedVideoFieldProcessingRequirement(
                picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
                fieldDeinterlaceIntent, wantsDoublePass, picture.identity, exactFramePtsTicks);
      if (!resolvedFieldRequirement || !executionScanMode ||
          !resolvedFieldRequirement->IsStructurallyValidFor(picture.identity,
                                                            *executionScanMode) ||
          (resolvedFieldRequirement->deinterlace ==
               KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB &&
           !resolvedFieldRequirement->HasCompleteRequiredFieldFacts()))
      {
        qualifiedExecutionRejected = true;
        submission = {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
                      RendererSubmissionDisposition::CALLER_RETAINED};
      }
      else
      {
        fieldRequirement = *resolvedFieldRequirement;
        submittingFrame.fieldRequirement = fieldRequirement;
        if (qualifiedExecution)
        {
          if (auto* process = std::get_if<KODI::VIDEO::VideoColorRenderRequest>(
                  &qualifiedExecution->value))
            process->fieldRequirement = fieldRequirement;
          else if (auto* direct = std::get_if<
                       KODI::VIDEO::DirectVideoExecutionAuthorization>(
                       &qualifiedExecution->value))
            direct->fieldRequirement = fieldRequirement;
        }
      }

      if (qualifiedExecution && !qualifiedExecutionRejected)
      {
        if (auto* direct = std::get_if<KODI::VIDEO::DirectVideoExecutionAuthorization>(
                &qualifiedExecution->value))
          direct->rendererExecutionGeneration = renderer->GetRendererExecutionGeneration();
        else if (auto* process = std::get_if<KODI::VIDEO::VideoColorRenderRequest>(
                     &qualifiedExecution->value))
          process->rendererExecutionGeneration = renderer->GetRendererExecutionGeneration();

        const auto* process = qualifiedExecution->ProcessRequest();
        if (!qualifiedExecution->IsGenerationQualified() ||
            (process && !KODI::VIDEO::ValidateVideoColorRenderRequestTransportFieldAware(
                            *process, submittingFrame.handle, submittingFrame.identity)))
        {
          if (const auto* direct = qualifiedExecution->DirectAuthorization())
          {
            CLog::LogF(LOGDEBUG,
                       "COLOR-POLICY direct transport rejected before admission handle={} "
                       "identityValid={} handleValid={} sourceValid={} outputValid={} "
                       "policy={}/{}/{} generations={}/{}/{}/{}",
                       direct->handle.ToString(), direct->identity.IsValid(),
                       direct->handle.HasGeneration(), direct->source.IsStructurallyValid(),
                       KODI::VIDEO::IsVideoColorOutputStateValid(direct->desiredOutput),
                       static_cast<int>(direct->disposition), static_cast<int>(direct->execution),
                       static_cast<int>(direct->safeFallbackExecution), direct->rendererGeneration,
                       direct->rendererExecutionGeneration, direct->displayGeneration,
                       direct->settingsGeneration);
          }
          qualifiedExecutionRejected = true;
          submission = {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
                        RendererSubmissionDisposition::CALLER_RETAINED};
        }
      }

      std::optional<KODI::VIDEO::OutputImageDescriptionContract> outputImageDescription;
      if (submittingFrame.colorPolicy.outputEnvironment &&
          submittingFrame.colorPolicy.outputEnvironment->range)
      {
        outputImageDescription = KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
            submittingFrame.colorPolicy.desiredOutput,
            *submittingFrame.colorPolicy.outputEnvironment->range);
      }

      const auto preparationDomain = KODI::VIDEO::ExpectedVideoGuiDomainContract(
          submittingFrame.colorPolicy.desiredOutput.encoding,
          submittingFrame.colorPolicy.desiredOutput.mode);
      std::optional<KODI::WINDOWING::RuntimeOutputRequest> currentApplicationRequest;
      if (preparationDomain)
      {
        const auto applicationPolicy = CServiceBroker::GetAppComponents().GetComponent<
            CApplicationPresentationPolicy>();
        currentApplicationRequest =
            applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
      }
      const bool nativeSdrVideoRequest = preparationDomain &&
                                         !preparationDomain->imageDescriptionResourceRequired &&
                                         currentApplicationRequest &&
                                         currentApplicationRequest->IsValid() &&
                                         currentApplicationRequest->domain ==
                                             KODI::WINDOWING::RuntimeOutputDomain::SDR &&
                                         currentApplicationRequest->participants ==
                                             KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI;
      const bool pqVideoRequest =
          preparationDomain && preparationDomain->imageDescriptionResourceRequired;
      if (!qualifiedExecutionRejected && qualifiedExecution &&
          (pqVideoRequest || nativeSdrVideoRequest) &&
          qualifiedExecution->Identity() &&
          qualifiedExecution->Identity()->epoch == submittingFrame.identity.epoch &&
          qualifiedExecution->Identity()->sequence == submittingFrame.identity.sequence &&
          qualifiedExecution->Identity()->timelineGeneration ==
              submittingFrame.identity.timelineGeneration)
      {
        const auto* processRequest = qualifiedExecution->ProcessRequest();
        if (processRequest && processRequest->outputProcessingIntent)
        {
          const auto applicationPolicy =
              CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
          currentApplicationRequest = applicationPolicy ? applicationPolicy->CurrentRequest()
                                                        : std::nullopt;
          if (!m_lastVideoOutputPreparationRequest ||
              !m_lastVideoOutputPreparationRequest->outputProcessingIntent ||
              *m_lastVideoOutputPreparationRequest->outputProcessingIntent !=
                  *processRequest->outputProcessingIntent ||
              m_lastVideoOutputPreparationRequest->intentGeneration !=
                  processRequest->outputProcessingIntent->preparationIntentGeneration ||
              !currentApplicationRequest ||
              *currentApplicationRequest !=
                  processRequest->outputProcessingIntent->applicationRequest)
          {
            qualifiedExecutionRejected = true;
            submission = {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
                          RendererSubmissionDisposition::CALLER_RETAINED};
          }
        }
        else
        {
          KODI::VIDEO::VideoOutputPreparationRequest preparation;
          preparation.sourceIdentity = submittingFrame.identity;
          preparation.rendererLifecycleGeneration = submissionLifecycleGeneration;
          preparation.rendererExecutionGeneration = renderer->GetRendererExecutionGeneration();
          preparation.rendererPolicyGeneration = submittingFrame.colorPolicy.rendererGeneration;
          preparation.displayPolicyGeneration = submittingFrame.colorPolicy.displayGeneration;
          preparation.settingsPolicyGeneration = submittingFrame.colorPolicy.settingsGeneration;
          preparation.desiredOutputState = submittingFrame.colorPolicy.desiredOutput;
          preparation.desiredEncoding = submittingFrame.colorPolicy.desiredOutput.encoding;
          preparation.desiredMode = submittingFrame.colorPolicy.desiredOutput.mode;
          preparation.outputImageDescription = outputImageDescription;
          if (currentApplicationRequest && currentApplicationRequest->IsValid())
            preparation.applicationOutputRequest = currentApplicationRequest;

          // A changed or unqualified preparation request is urgent. A source-only
          // successor can be deferred only after the exact mailbox accepts it.
          preparationRequiresImmediateOwner = true;
          bool routinePreparationSuccessor = false;
          if (!m_lastVideoOutputPreparationRequest ||
              !preparation.SameIntent(*m_lastVideoOutputPreparationRequest))
          {
            if (m_videoOutputPreparationIntentGeneration !=
                std::numeric_limits<uint64_t>::max())
            {
              ++m_videoOutputPreparationIntentGeneration;
              if (m_videoOutputPreparationIntentGeneration == 0)
                ++m_videoOutputPreparationIntentGeneration;
              preparation.intentGeneration = m_videoOutputPreparationIntentGeneration;
              m_lastVideoOutputPreparationRequest = preparation;
            }
          }
          else
          {
            preparation.intentGeneration =
                m_lastVideoOutputPreparationRequest->intentGeneration;
            routinePreparationSuccessor = IsRoutineSdrPreparationSuccessor(
                *m_lastVideoOutputPreparationRequest, preparation);
          }

          // SameIntent identifies the reusable output-preparation environment, not the exact
          // source tuple that is eligible to consume it. Keep the authoritative request bound
          // to this picture even when its environment reuses the same preparation generation.
          if (preparation.IsValid())
            m_lastVideoOutputPreparationRequest = preparation;

          auto* const winSystem = CServiceBroker::GetWinSystem();
          if (preparation.IsValid() && winSystem)
          {
            preparationRequestAccepted =
                winSystem->OnVideoOutputPreparationRequested(preparation);
            if (preparationRequestAccepted)
            {
              queuedPreparationRequest = preparation;
              preparationRequiresImmediateOwner = !routinePreparationSuccessor;
            }
          }
        }
      }

      // Direct-compatible PQ sources do not carry an output-processing intent. Supply the
      // current exact application request only for the pending-runtime classifier; it grants no
      // execution authority and the renderer still requires the staged candidate to carry the
      // identical VIDEO_GUI request.
      if (preparationDomain && preparationDomain->imageDescriptionResourceRequired &&
          !currentApplicationRequest)
      {
        const auto applicationPolicy = CServiceBroker::GetAppComponents().GetComponent<
            CApplicationPresentationPolicy>();
        currentApplicationRequest =
            applicationPolicy ? applicationPolicy->CurrentRequest() : std::nullopt;
      }

      if (!qualifiedExecutionRejected)
      {
        signalSubmissionCalled = true;
        signalSubmission = renderer->SubmitColorOutputSignalForRuntimeRequest(
            submittingFrame.colorPolicy.desiredOutput,
            outputImageDescription ? &*outputImageDescription : nullptr,
            currentApplicationRequest ? &*currentApplicationRequest : nullptr);
      }
      const bool signalAccepted =
          signalSubmission == KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED;
      const bool legacyDirectCompatibility =
          directColorTransport &&
          signalSubmission ==
              KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
      if (!qualifiedExecutionRejected && (signalAccepted || legacyDirectCompatibility))
      {
        const bool supportedVideoGuiCandidateOutput =
            KODI::VIDEO::ExpectedVideoGuiDomainContract(
                submittingFrame.colorPolicy.desiredOutput.encoding,
                submittingFrame.colorPolicy.desiredOutput.mode)
                .has_value();
        const auto candidateScopeAtAdmission = supportedVideoGuiCandidateOutput
                                                   ? m_outputPreparationAuthority.CandidateScope()
                                                   : std::nullopt;
        qualifiedExecutionAdmission = renderer->AdmitQualifiedExecution(*qualifiedExecution);
        const auto& admission = *qualifiedExecutionAdmission;
        const auto* executionIdentity = qualifiedExecution->Identity();
        const auto* executionHandle = qualifiedExecution->Handle();
        const bool exactAdmission = admission.IsAccepted() && executionIdentity && executionHandle &&
                                    admission.identity.epoch == executionIdentity->epoch &&
                                    admission.identity.sequence == executionIdentity->sequence &&
                                    admission.identity.timelineGeneration ==
                                        executionIdentity->timelineGeneration &&
                                    admission.handle == *executionHandle &&
                                    admission.rendererGeneration ==
                                        (qualifiedExecution->DirectAuthorization()
                                             ? qualifiedExecution->DirectAuthorization()->rendererGeneration
                                             : qualifiedExecution->ProcessRequest()->rendererGeneration) &&
                                    admission.rendererExecutionGeneration ==
                                        qualifiedExecution->RendererExecutionGeneration();
        if (!exactAdmission)
        {
          static const bool bobAdmissionDiagnosticEnabled = [] {
            const char* const value = std::getenv("KODI_VULKAN_BOB_ADMISSION_DIAGNOSTIC");
            return value && std::string_view{value} == "1";
          }();
          static std::atomic_flag loggedQualifiedAdmissionFailure = ATOMIC_FLAG_INIT;
          if (bobAdmissionDiagnosticEnabled &&
              !loggedQualifiedAdmissionFailure.test_and_set(std::memory_order_relaxed))
          {
            const auto* const direct = qualifiedExecution->DirectAuthorization();
            const auto* const process = qualifiedExecution->ProcessRequest();
            CLog::Log(
                LOGERROR,
                "RENDER-MANAGER-QUALIFIED-ADMISSION result=REJECTED source={}:{}:{} "
                "handle={} admissionAccepted={} admissionDisposition={} admissionRejection={} "
                "identityPresent={} identityMatch={} handlePresent={} handleMatch={} "
                "rendererGeneration={}/{} rendererExecutionGeneration={}/{} "
                "outputBindingPresent={} outputBindingValid={} fieldIntent={} fieldPair={} "
                "fieldSequenceAvailability={} fieldTimestampAvailability={} outputEnvironment={}:{}",
                picture.identity.epoch, picture.identity.sequence,
                picture.identity.timelineGeneration, reservation.handle.ToString(),
                admission.IsAccepted(), static_cast<int>(admission.disposition),
                static_cast<int>(admission.rejection), executionIdentity != nullptr,
                executionIdentity && executionIdentity->epoch == admission.identity.epoch &&
                    executionIdentity->sequence == admission.identity.sequence &&
                    executionIdentity->timelineGeneration ==
                        admission.identity.timelineGeneration,
                executionHandle != nullptr,
                executionHandle && *executionHandle == admission.handle,
                admission.rendererGeneration,
                direct ? direct->rendererGeneration
                       : process ? process->rendererGeneration : 0,
                admission.rendererExecutionGeneration,
                qualifiedExecution->RendererExecutionGeneration(),
                admission.outputBinding.has_value(),
                admission.outputBinding && admission.outputBinding->IsValid(),
                static_cast<int>(fieldRequirement.deinterlace), fieldRequirement.fieldPairRequired,
                static_cast<int>(fieldRequirement.fieldSequenceAvailability),
                static_cast<int>(fieldRequirement.fieldTimestampAvailability),
                direct && direct->outputEnvironment
                    ? direct->outputEnvironment->Identity().displayGeneration
                    : process && process->outputEnvironment
                          ? process->outputEnvironment->Identity().displayGeneration
                          : 0,
                direct && direct->outputEnvironment
                    ? direct->outputEnvironment->Identity().settingsGeneration
                    : process && process->outputEnvironment
                          ? process->outputEnvironment->Identity().settingsGeneration
                          : 0);
          }
          const auto* const direct = qualifiedExecution->DirectAuthorization();
          const auto* const mismatch = admission.outputEnvironmentMismatch
                                           ? &*admission.outputEnvironmentMismatch
                                           : nullptr;
          if (admission.rejection ==
                  KODI::VIDEO::RendererQualifiedExecutionRejection::
                      OUTPUT_ENVIRONMENT_IDENTITY_MISMATCH &&
              direct && mismatch && currentApplicationRequest)
          {
            const auto winSystem = CServiceBroker::GetWinSystem();
            runtimeTransitionPending =
                winSystem && winSystem->IsPendingVideoOutputEnvironmentTransition(
                                 direct->ToRenderRequest(), *mismatch,
                                 *currentApplicationRequest);
          }
          graphOperationBusy =
              admission.rejection ==
              KODI::VIDEO::RendererQualifiedExecutionRejection::GRAPH_OPERATION_BUSY;
          qualifiedExecutionRejected = true;
          if (graphOperationBusy)
          {
            logVd5Admission("defer", "GRAPH_OPERATION_BUSY", signalAccepted ||
                                legacyDirectCompatibility,
                            false);
            submission = {RendererSubmissionStatus::OPERATION_BUSY,
                          RendererSubmissionDisposition::CALLER_RETAINED};
          }
          else if (runtimeTransitionPending)
          {
            logVd5Admission("defer", "EXACT_OUTPUT_ENVIRONMENT_TRANSITION_PENDING",
                            signalAccepted || legacyDirectCompatibility, false);
            submission = {RendererSubmissionStatus::RETRY_LATER,
                          RendererSubmissionDisposition::CALLER_RETAINED};
          }
          else
          {
            logVd5Admission("reject", "QUALIFIED_EXECUTION_ADMISSION_REJECTED",
                            signalAccepted || legacyDirectCompatibility, false);
            submission = {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
                          RendererSubmissionDisposition::CALLER_RETAINED};
          }
        }
        else
        {
          bool workTicketIssued = false;
          const bool ticketRequired = admission.outputBinding.has_value();
          if (ticketRequired && admission.outputBinding->IsValid() && qualifiedExecution)
          {
            std::unique_lock presentationLock(m_presentlock);
            if (m_nextVideoWorkTicketIdentity != std::numeric_limits<uint64_t>::max() &&
                handle.index > 0 && handle.index < m_QueueSize &&
                m_slots[handle.index].state == RenderSlotState::SUBMITTING &&
                m_slots[handle.index].presentation &&
                m_slots[handle.index].presentation->handle == handle &&
                m_slots[handle.index].presentation->identity == submittingFrame.identity &&
                !m_slots[handle.index].presentation->workTicket)
            {
              const auto timelineGeneration = m_dvdClock.GetTimelineGeneration();
              KODI::VIDEO::VideoPresentationWorkTicket ticket;
              ticket.identity = {m_videoWorkTicketAuthorityGeneration,
                                 ++m_nextVideoWorkTicketIdentity};
              ticket.source = submittingFrame.identity;
              ticket.handle = handle;
              ticket.timelineGeneration = timelineGeneration;
              ticket.schedulerLifecycleGeneration = m_schedulerLifecycleGeneration;
              ticket.rendererLifecycleGeneration = submissionLifecycleGeneration;
              ticket.rendererExecutionGeneration = admission.rendererExecutionGeneration;
              ticket.runtimeOwnerIdentity = admission.outputBinding->owner.value;
              ticket.runtimeGeneration = admission.outputBinding->runtimeGeneration;
              ticket.executionContextGeneration =
                  admission.outputBinding->executionContextGeneration;
              ticket.presentationTargetGeneration =
                  admission.outputBinding->presentationGeneration.value;
              ticket.presentationTargetIdentity = admission.outputBinding->presentationIdentity;
              ticket.outputPolicyAuthorityIdentity =
                  admission.outputBinding->outputPolicy.authorityIdentity;
              ticket.outputPolicyGeneration = admission.outputBinding->outputPolicy.generation;
              ticket.rendererPolicyGeneration = submittingFrame.colorPolicy.rendererGeneration;
              ticket.displayPolicyGeneration = submittingFrame.colorPolicy.displayGeneration;
              ticket.settingsPolicyGeneration = submittingFrame.colorPolicy.settingsGeneration;
              if (ticket.IsValid() && ticket.timelineGeneration == timelineGeneration &&
                  ticket.source.timelineGeneration == timelineGeneration)
              {
                submittingFrame.workTicket = ticket;
                m_slots[handle.index].presentation = submittingFrame;
                qualifiedExecution->contributors.presentationWorkTicket = ticket;
                workTicketIssued = true;
              }
            }
          }

          if (ticketRequired && !workTicketIssued)
          {
            qualifiedExecutionRejected = true;
            submission = {RendererSubmissionStatus::STALE_HANDLE,
                          RendererSubmissionDisposition::CALLER_RETAINED};
          }

          if (supportedVideoGuiCandidateOutput && candidateScopeAtAdmission &&
              admission.outputBinding &&
              candidateScopeAtAdmission->sourceIdentity.epoch == submittingFrame.identity.epoch &&
              candidateScopeAtAdmission->sourceIdentity.timelineGeneration ==
                  submittingFrame.identity.timelineGeneration &&
              candidateScopeAtAdmission->sourceIdentity.sequence <=
                  submittingFrame.identity.sequence)
          {
            KODI::VIDEO::CandidateFrameExecutionAuthorization authorization{
                *candidateScopeAtAdmission,
                *admission.outputBinding,
                submittingFrame.identity,
                submittingFrame.handle,
                submissionLifecycleGeneration,
                admission.rendererGeneration,
                admission.rendererExecutionGeneration,
                submittingFrame.colorPolicy.outputProcessingIntent};
            if (authorization.IsValid())
              candidateFrameExecutionAuthorization = std::move(authorization);
          }
          if (!ticketRequired || workTicketIssued)
          {
            logVd5Admission("submit", "none", true, true);
            submitVideoPictureCalled = true;
            PublishSourceLifetimeAuthorityLocked(
                renderer,
                {submittingFrame.identity.epoch, m_dvdClock.GetTimelineGeneration()},
                "FRAME_SUBMIT",
                "DECODED_PICTURE");
            recordSubmissionStage(
                6, submittingFrame.workTicket ?
                       submittingFrame.workTicket->identity.authorityGeneration : 0,
                submittingFrame.workTicket ? submittingFrame.workTicket->identity.value : 0);
            submission = renderer->SubmitVideoPicture(
                picture, handle, *qualifiedExecution, std::move(*qualifiedExecutionAdmission));
            recordSubmissionStage(
                7, submittingFrame.workTicket ?
                       submittingFrame.workTicket->identity.authorityGeneration : 0,
                submittingFrame.workTicket ? submittingFrame.workTicket->identity.value : 0);
            // Submission can overlap a seek. Refresh from the clock after the
            // backend call as well, so a timeline invalidation that occurred
            // while work was being accepted revokes later completion publication
            // even before presentation selection catches up.
            PublishSourceLifetimeAuthorityLocked(
                renderer,
                {submittingFrame.identity.epoch, m_dvdClock.GetTimelineGeneration()},
                "FRAME_SUBMIT",
                "POST_SUBMIT_REFRESH");
          }
        }
      }
      else if (!qualifiedExecutionRejected)
      {
        const auto* const executionIdentity =
            qualifiedExecution ? qualifiedExecution->Identity() : nullptr;
        const bool exactPendingVideoGuiRequest =
            currentApplicationRequest && currentApplicationRequest->IsValid() &&
            ((submittingFrame.colorPolicy.desiredOutput.encoding ==
                  KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
              currentApplicationRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR) ||
             (submittingFrame.colorPolicy.desiredOutput.encoding ==
                  KODI::VIDEO::OutputEncoding::SDR_BT709 &&
              currentApplicationRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR)) &&
            currentApplicationRequest->participants ==
                KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
            KODI::VIDEO::ExpectedVideoGuiDomainContract(
                submittingFrame.colorPolicy.desiredOutput.encoding,
                submittingFrame.colorPolicy.desiredOutput.mode)
                .has_value() &&
            KODI::VIDEO::IsVideoColorOutputStateValid(
                submittingFrame.colorPolicy.desiredOutput);
        const bool exactQueuedPreparation =
            preparationRequestAccepted && queuedPreparationRequest &&
            queuedPreparationRequest->IsValid() &&
            queuedPreparationRequest->sourceIdentity == submittingFrame.identity &&
            queuedPreparationRequest->rendererLifecycleGeneration ==
                submissionLifecycleGeneration &&
            queuedPreparationRequest->rendererExecutionGeneration ==
                renderer->GetRendererExecutionGeneration() &&
            queuedPreparationRequest->rendererPolicyGeneration ==
                submittingFrame.colorPolicy.rendererGeneration &&
            queuedPreparationRequest->displayPolicyGeneration ==
                submittingFrame.colorPolicy.displayGeneration &&
            queuedPreparationRequest->settingsPolicyGeneration ==
                submittingFrame.colorPolicy.settingsGeneration &&
            queuedPreparationRequest->desiredEncoding ==
                submittingFrame.colorPolicy.desiredOutput.encoding &&
            queuedPreparationRequest->desiredMode ==
                submittingFrame.colorPolicy.desiredOutput.mode &&
            queuedPreparationRequest->applicationOutputRequest == currentApplicationRequest &&
            outputImageDescription && queuedPreparationRequest->outputImageDescription &&
            KODI::VIDEO::HasSameOutputImageDescriptionContract(
                *queuedPreparationRequest->outputImageDescription, *outputImageDescription) &&
            m_lastVideoOutputPreparationRequest == queuedPreparationRequest &&
            currentApplicationRequest && currentApplicationRequest->IsValid() &&
            currentApplicationRequest->participants ==
                KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
            ((submittingFrame.colorPolicy.desiredOutput.encoding ==
                  KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
              currentApplicationRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR) ||
             (submittingFrame.colorPolicy.desiredOutput.encoding ==
                  KODI::VIDEO::OutputEncoding::SDR_BT709 &&
              currentApplicationRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::SDR));
        const auto applicationPolicy =
            CServiceBroker::GetAppComponents().GetComponent<CApplicationPresentationPolicy>();
        const bool applicationRequestStillCurrent =
            applicationPolicy && applicationPolicy->CurrentRequest() == currentApplicationRequest;
        runtimeTransitionPending =
            !qualifiedExecutionRejected &&
            signalSubmission ==
                KODI::VIDEO::ColorOutputSignalSubmissionStatus::MATCHING_RUNTIME_PENDING &&
            exactPendingVideoGuiRequest &&
            qualifiedExecution && qualifiedExecution->IsGenerationQualified() &&
            executionIdentity && *executionIdentity == submittingFrame.identity;
        runtimePreparationPending =
            !qualifiedExecutionRejected && signalSubmission ==
                KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED &&
            exactPendingVideoGuiRequest && exactQueuedPreparation && applicationRequestStillCurrent &&
            qualifiedExecution && qualifiedExecution->IsGenerationQualified() &&
            executionIdentity && *executionIdentity == submittingFrame.identity;
        // The application policy can still describe the predecessor content while the window
        // system owner has not consumed this picture's exact source requirement. This occurs
        // during video-output replacement as well as GUI-only startup: for example, an HDR
        // VIDEO_GUI request can remain current while the first SDR picture publishes its
        // requirement. Retain only that exact picture/publication and generation tuple while
        // the sampled request is still current and the policy content has not caught up. This
        // grants no execution or presentation authority; the retry re-enters normal admission
        // after the owner advances the output request.
        // m_lastRuntimeContentRequirementPublication is guarded by m_rendererLifecycleMutex,
        // which this scope holds. Do not query the window-system mailbox here: its owner takes
        // its mailbox mutex before m_rendererLifecycleMutex.
        const auto& contentRequirementPublication = m_lastRuntimeContentRequirementPublication;
        const bool exactContentRequirementPublication =
            contentRequirementPublication && contentRequirementPublication->IsValid() &&
            contentRequirementPublication->sourceEpoch == submittingFrame.identity.epoch &&
            contentRequirementPublication->sourceSequence == submittingFrame.identity.sequence &&
            contentRequirementPublication->timelineGeneration ==
                submittingFrame.identity.timelineGeneration &&
            contentRequirementPublication->rendererLifecycleGeneration ==
                submissionLifecycleGeneration &&
            contentRequirementPublication->rendererExecutionGeneration ==
                renderer->GetRendererExecutionGeneration() &&
            contentRequirementPublication->rendererPolicyGeneration ==
                submittingFrame.colorPolicy.rendererGeneration &&
            contentRequirementPublication->displayPolicyGeneration ==
                submittingFrame.colorPolicy.displayGeneration &&
            contentRequirementPublication->settingsPolicyGeneration ==
                submittingFrame.colorPolicy.settingsGeneration;
        const bool applicationRequestAwaitsContentRequirement =
            currentApplicationRequest && currentApplicationRequest->IsValid() &&
            contentRequirementPublication && applicationRequestStillCurrent &&
            applicationPolicy &&
            applicationPolicy->GetContentRequirement() !=
                contentRequirementPublication->requirement;
        const bool contentRequirementPending =
            !qualifiedExecutionRejected && signalSubmission ==
                KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED &&
            exactContentRequirementPublication && applicationRequestAwaitsContentRequirement &&
            KODI::VIDEO::ExpectedVideoGuiDomainContract(
                submittingFrame.colorPolicy.desiredOutput.encoding,
                submittingFrame.colorPolicy.desiredOutput.mode)
                .has_value() &&
            KODI::VIDEO::IsVideoColorOutputStateValid(
                submittingFrame.colorPolicy.desiredOutput);
        if (contentRequirementPending)
        {
          CLog::LogF(LOGDEBUG,
                     "RUNTIME-PREPARATION-RETAIN reason=CONTENT_REQUIREMENT_UNCONSUMED "
                     "frame={}:{}:{} publication={} applicationRequest={}",
                     submittingFrame.identity.epoch, submittingFrame.identity.sequence,
                     submittingFrame.identity.timelineGeneration,
                     contentRequirementPublication->publicationGeneration,
                     currentApplicationRequest->generation);
          runtimePreparationPending = true;
        }
        if (runtimePreparationPending)
        {
          logVd5Admission("defer",
                          contentRequirementPending ? "CONTENT_REQUIREMENT_UNCONSUMED"
                                                    : "EXACT_OUTPUT_PREPARATION_QUEUED",
                          true, false);
          submission = {RendererSubmissionStatus::RETRY_LATER,
                        RendererSubmissionDisposition::CALLER_RETAINED};
        }
        else if (runtimeTransitionPending)
        {
          logVd5Admission("defer", "MATCHING_OUTPUT_RUNTIME_PENDING", true, false);
          submission = {RendererSubmissionStatus::RETRY_LATER,
                        RendererSubmissionDisposition::CALLER_RETAINED};
        }
        else
        {
          logVd5Admission("reject",
                          qualifiedExecutionRejected ? "QUALIFIED_EXECUTION_REJECTED"
                          : !signalAccepted && !legacyDirectCompatibility
                              ? "OUTPUT_SIGNAL_REJECTED"
                              : "QUALIFIED_EXECUTION_UNAVAILABLE",
                          signalAccepted || legacyDirectCompatibility, false);
          submission = {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
                        RendererSubmissionDisposition::CALLER_RETAINED};
        }
      }
    }
    else
    {
      logVd5Admission("reject", "RENDERER_MISSING", false, false);
    }
  }

  recordSubmissionStage(
      8, submittingFrame.workTicket ?
             submittingFrame.workTicket->identity.authorityGeneration : 0,
      submittingFrame.workTicket ? submittingFrame.workTicket->identity.value : 0);

  CLog::LogF(
      LOGDEBUG,
      "COLOR-POLICY handle={} identity={}:{} timeline={} "
      "transport={} direct={} qualified={} requestConstructed={} "
      "disposition={} execution={} fallbackExecution={} reason={} "
      "processingPath={} outputEncoding={} outputMode={} "
      "generations={}/{}/{} "
      "rendererObserved={} rendererPresent={} signalCalled={} signalResult={} "
      "submitCalled={} backendStatus={} backendDisposition={} qualifiedAdmission={}/{}",
      submittingFrame.handle.ToString(), submittingFrame.identity.epoch,
      submittingFrame.identity.sequence, submittingFrame.identity.timelineGeneration,
      static_cast<int>(colorTransport), directColorTransport, qualifiedColorTransport,
      qualifiedExecution.has_value(), static_cast<int>(submittingFrame.colorPolicy.disposition),
      static_cast<int>(submittingFrame.colorPolicy.execution),
      static_cast<int>(submittingFrame.colorPolicy.safeFallbackExecution),
      static_cast<int>(submittingFrame.colorPolicy.reason),
      static_cast<int>(submittingFrame.colorPolicy.processing.path),
      static_cast<int>(submittingFrame.colorPolicy.desiredOutput.encoding),
      static_cast<int>(submittingFrame.colorPolicy.desiredOutput.mode),
      submittingFrame.colorPolicy.rendererGeneration,
      submittingFrame.colorPolicy.displayGeneration,
      submittingFrame.colorPolicy.settingsGeneration, rendererObserved, rendererPresent,
      signalSubmissionCalled, static_cast<int>(signalSubmission), submitVideoPictureCalled,
      static_cast<int>(submission.status), static_cast<int>(submission.disposition),
      qualifiedExecutionAdmission ? static_cast<int>(qualifiedExecutionAdmission->disposition) : -1,
      qualifiedExecutionAdmission ? static_cast<int>(qualifiedExecutionAdmission->rejection) : -1);

  recordSubmissionStage(
      9, submittingFrame.workTicket ?
             submittingFrame.workTicket->identity.authorityGeneration : 0,
      submittingFrame.workTicket ? submittingFrame.workTicket->identity.value : 0);
  lock.lock();
  recordSubmissionStage(
      10, submittingFrame.workTicket ?
              submittingFrame.workTicket->identity.authorityGeneration : 0,
          submittingFrame.workTicket ? submittingFrame.workTicket->identity.value : 0);

  const auto sameSubmissionLifetime =
      [&submittingFrame](const std::optional<PresentationFrame>& frame)
  {
    return frame.has_value() && frame->handle == submittingFrame.handle &&
           frame->identity.epoch == submittingFrame.identity.epoch &&
           frame->identity.sequence == submittingFrame.identity.sequence &&
           frame->identity.timelineGeneration == submittingFrame.identity.timelineGeneration;
  };

  auto authoritativeFrame = GetSlotPresentation(handle, RenderSlotState::SUBMITTING);
  auto retiringFrame = GetSlotPresentation(handle, RenderSlotState::RETIRING);

  if ((!sameSubmissionLifetime(authoritativeFrame) &&
       !sameSubmissionLifetime(retiringFrame)) ||
      m_backendHandles[index] != handle)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY backend submission result lost exact ownership handle={}",
               handle.ToString());
    m_acceptingPresentations = false;
    SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
    m_presentevent.notifyAll();
    return rejectSubmission(PictureSubmissionResult::OWNERSHIP_TRANSITION_REJECTED);
  }

  // An exact lifetime may already be RETIRING if presentation authorisation
  // was revoked while the renderer call was outside m_presentlock. A late
  // renderer result must reconcile physical ownership only; it must never
  // restore presentation authority.
  if (sameSubmissionLifetime(retiringFrame))
  {
    PresentationFrame reconciled = *retiringFrame;
    reconciled.submissionDisposition = submission.disposition;
    m_slots[index].presentation = reconciled;

    if (submission.disposition == RendererSubmissionDisposition::CALLER_RETAINED &&
        !ReleaseRetiringFrame(reconciled))
    {
      return rejectSubmission(PictureSubmissionResult::OWNERSHIP_TRANSITION_REJECTED);
    }

    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "FRAMEOWNER presentation authorisation already revoked during renderer "
        "submission handle={} disposition={}",
        handle.ToString(),
        submission.disposition == RendererSubmissionDisposition::BACKEND_RETAINED
            ? "backend-retained"
            : "caller-retained");

    return rejectSubmission(PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  }

  if (submission.status != RendererSubmissionStatus::ACCEPTED)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        (submission.status == RendererSubmissionStatus::RETRY_LATER ||
         (submission.status == RendererSubmissionStatus::OPERATION_BUSY &&
          submission.disposition == RendererSubmissionDisposition::CALLER_RETAINED))
            ? LOGDEBUG
            : LOGERROR,
        "FRAMEOWNER renderer submission rejected handle={} status={} disposition={}",
        handle.ToString(), static_cast<int>(submission.status),
        submission.disposition == RendererSubmissionDisposition::BACKEND_RETAINED
            ? "backend-retained"
            : "caller-retained");

    if (submission.disposition == RendererSubmissionDisposition::BACKEND_RETAINED)
    {
      PresentationFrame retainedFrame = PresentationFrame::Create(
          submittingFrame.identity, submittingFrame.sourcePacketSequence, submittingFrame.handle,
          submittingFrame.sourceColorState, submittingFrame.sourceScanState,
          submittingFrame.executionScanState, submittingFrame.sourceTemporalState,
          submittingFrame.sourceDisplayGeometry, submittingFrame.stereoMode, submittingFrame.pts,
          submittingFrame.presentField, submittingFrame.presentMethod, submittingFrame.request,
          submittingFrame.colorPolicy, submission.disposition, submittingFrame.qualifiedResources,
          submittingFrame.captureSourceMetadata, submittingFrame.sourceCodedFormat);

      // Reconstructed retirement records must keep the original picture fact.
      // The rejected submission cannot acquire a newer decoder's identity.
      retainedFrame.decoderRoute = submittingFrame.decoderRoute;
      if (TransitionSlotToRetiring(
              retainedFrame, RenderSlotState::SUBMITTING,
              RenderSlotTransitionReason::SUBMISSION_CANCELLATION,
              RendererRetirementReason::SUBMISSION_REJECTED) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        CLog::LogF(
            LOGERROR,
            "SLOTREGISTRY retained renderer rejection quarantine failed frame={}",
            retainedFrame.ToString());
      }
    }
    else if (!CancelSubmission(submittingFrame))
    {
      CLog::LogF(
          LOGERROR,
          "SLOTREGISTRY renderer submission rejection rollback failed frame={}",
          submittingFrame.ToString());
    }

    return rejectSubmission(runtimePreparationPending
                                ? PictureSubmissionResult::RUNTIME_PREPARATION_PENDING
                            : runtimeTransitionPending
                                ? PictureSubmissionResult::RUNTIME_TRANSITION_PENDING
                            : graphOperationBusy
                                ? PictureSubmissionResult::GRAPH_OPERATION_BUSY
                            : qualifiedExecutionRejected
                                ? PictureSubmissionResult::QUALIFIED_EXECUTION_REJECTED
                                : ClassifySubmissionResult(submission.status));
  }

  const uint64_t currentTimelineGeneration = m_dvdClock.GetTimelineGeneration();
  const auto currentSnapshots = m_colorPolicySnapshotOwner.GetPublished();
  presentationAuthorized =
      m_acceptingPresentations &&
      m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
      m_schedulerLifecycleGeneration == submissionLifecycleGeneration &&
      submittingFrame.identity.timelineGeneration == currentTimelineGeneration &&
      currentSnapshots &&
      submittingFrame.colorPolicy.rendererGeneration == currentSnapshots->renderer.generation &&
      submittingFrame.colorPolicy.displayGeneration == currentSnapshots->display.generation &&
      submittingFrame.colorPolicy.settingsGeneration == currentSnapshots->settings.generation;

  if (!presentationAuthorized)
  {
    PresentationFrame revokedFrame = submittingFrame;
    revokedFrame.submissionDisposition = submission.disposition;

    bool reconciled{false};
    if (submission.disposition == RendererSubmissionDisposition::BACKEND_RETAINED)
    {
      reconciled =
          TransitionSlotToRetiring(
              revokedFrame, RenderSlotState::SUBMITTING,
              RenderSlotTransitionReason::SUBMISSION_CANCELLATION,
              RendererRetirementReason::SUBMISSION_OVERTAKEN) ==
          RenderSlotTransitionResult::SUCCESS;
    }
    else
    {
      reconciled = CancelSubmission(revokedFrame);
    }

    if (!reconciled)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY failed to reconcile revoked presentation authorisation "
                 "handle={}",
                 handle.ToString());
      return rejectSubmission(PictureSubmissionResult::OWNERSHIP_TRANSITION_REJECTED);
    }

    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "FRAMEOWNER presentation authorisation revoked during renderer submission "
        "handle={} admission={} lifecycle={} lifecycleGeneration={}/{} timeline={}/{} "
        "policy={}/{}/{} current={}/{}/{} disposition={}",
        handle.ToString(), m_acceptingPresentations, static_cast<int>(m_schedulerLifecycle),
        submissionLifecycleGeneration, m_schedulerLifecycleGeneration,
        submittingFrame.identity.timelineGeneration, currentTimelineGeneration,
        submittingFrame.colorPolicy.rendererGeneration,
        submittingFrame.colorPolicy.displayGeneration,
        submittingFrame.colorPolicy.settingsGeneration,
        currentSnapshots ? currentSnapshots->renderer.generation : 0,
        currentSnapshots ? currentSnapshots->display.generation : 0,
        currentSnapshots ? currentSnapshots->settings.generation : 0,
        submission.disposition == RendererSubmissionDisposition::BACKEND_RETAINED
            ? "backend-retained"
            : "caller-retained");

    m_presentevent.notifyAll();
    return rejectSubmission(PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  }

  submissionDisposition = submission.disposition;

  // set fieldsync if picture is interlaced
  EFIELDSYNC displayField = FS_NONE;
  if (picture.iFlags & DVP_FLAG_INTERLACED)
  {
    if (deintMethod != EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE)
    {
      if (picture.iFlags & DVP_FLAG_TOP_FIELD_FIRST)
        displayField = FS_TOP;
      else
        displayField = FS_BOT;
    }
  }

  EPRESENTMETHOD presentmethod = PRESENT_METHOD_SINGLE;
  if (deintMethod == VS_INTERLACEMETHOD_NONE)
  {
    presentmethod = PRESENT_METHOD_SINGLE;
    displayField = FS_NONE;
  }
  else
  {
    if (displayField == FS_NONE)
      presentmethod = PRESENT_METHOD_SINGLE;
    else
    {
      if (deintMethod == VS_INTERLACEMETHOD_RENDER_BLEND)
        presentmethod = PRESENT_METHOD_BLEND;
      else if (deintMethod == VS_INTERLACEMETHOD_RENDER_BOB)
        presentmethod = PRESENT_METHOD_BOB;
      else
      {
        if (!wantsDoublePass)
          presentmethod = PRESENT_METHOD_SINGLE;
        else
          presentmethod = PRESENT_METHOD_BOB;
      }
    }
  }

  const auto executionScanForPolicy =
      picture.executionScanState.ToPolicyScanState();

  const auto scanDecision =
      KODI::VIDEO::ResolveVideoScanPresentationPolicy(
          executionScanForPolicy, fieldRequirement.deinterlace, wantsDoublePass);

  const auto authoritativeField =
      scanDecision.IsResolved()
          ? scanDecision.field
          : KODI::VIDEO::VideoScanPresentationField::NONE;

  const auto authoritativeMethod =
      scanDecision.IsResolved()
          ? scanDecision.method
          : KODI::VIDEO::VideoScanPresentationMethod::SINGLE;

  switch (authoritativeField)
  {
    case KODI::VIDEO::VideoScanPresentationField::TOP:
      displayField = FS_TOP;
      break;

    case KODI::VIDEO::VideoScanPresentationField::BOTTOM:
      displayField = FS_BOT;
      break;

    case KODI::VIDEO::VideoScanPresentationField::NONE:
    default:
      displayField = FS_NONE;
      break;
  }

  switch (authoritativeMethod)
  {
    case KODI::VIDEO::VideoScanPresentationMethod::BOB:
      presentmethod = PRESENT_METHOD_BOB;
      break;

    case KODI::VIDEO::VideoScanPresentationMethod::BLEND:
      presentmethod = PRESENT_METHOD_BLEND;
      break;

    case KODI::VIDEO::VideoScanPresentationMethod::SINGLE:
    default:
      presentmethod = PRESENT_METHOD_SINGLE;
      break;
  }

  if (request == PresentationRequestType::RECOVERY)
  {
    const double clock = m_dvdClock.GetClock();
    CLog::Log(LOGDEBUG,
              "VIDEOTIMING queued frame={}:{} timeline={} slot={}:{} pts={:.3f} "
              "clock={:.3f} diffMs={:.3f} queuedBefore={}",
              picture.identity.epoch, picture.identity.sequence,
              picture.identity.timelineGeneration, index, generation, picture.pts, clock,
              static_cast<double>(DVD_TIME_TO_MSEC(picture.pts - clock)), m_queued.size());
  }

  PresentationFrame queuedFrame = PresentationFrame::Create(
      submittingFrame.identity, submittingFrame.sourcePacketSequence, submittingFrame.handle,
      submittingFrame.sourceColorState, submittingFrame.sourceScanState,
      submittingFrame.executionScanState, submittingFrame.sourceTemporalState,
      submittingFrame.sourceDisplayGeometry, submittingFrame.stereoMode, submittingFrame.pts,
      displayField, presentmethod, request, submittingFrame.colorPolicy, submissionDisposition,
      submittingFrame.qualifiedResources, submittingFrame.captureSourceMetadata,
      submittingFrame.sourceCodedFormat);
  queuedFrame.decoderRoute = submittingFrame.decoderRoute;
  queuedFrame.fieldRequirement = submittingFrame.fieldRequirement;
  // The work ticket was minted after renderer admission, while the slot was SUBMITTING.
  // Preserve that exact authority when the accepted submission becomes QUEUED; otherwise the
  // completed Vulkan target carries a ticket that the scheduler-current frame has lost.
  queuedFrame.workTicket = submittingFrame.workTicket;
  if (submission.graphExecution &&
      submission.graphExecution->Matches(submittingFrame.identity, submittingFrame.handle,
                                         qualifiedExecution
                                             ? qualifiedExecution->RendererExecutionGeneration()
                                             : 0))
  {
    queuedFrame.rendererGraphExecution = submission.graphExecution;
  }
  queuedFrame.candidateFrameExecutionAuthorization = candidateFrameExecutionAuthorization;

  if (TransitionSlot(queuedFrame, RenderSlotState::SUBMITTING, RenderSlotState::QUEUED,
                     RenderSlotTransitionReason::SUBMISSION_ACCEPTED) !=
      RenderSlotTransitionResult::SUCCESS)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY renderer submission commit failed frame={}",
               queuedFrame.ToString());

    if (submissionDisposition == RendererSubmissionDisposition::BACKEND_RETAINED)
    {
      if (TransitionSlotToRetiring(
              queuedFrame, RenderSlotState::SUBMITTING,
              RenderSlotTransitionReason::SUBMISSION_CANCELLATION,
              RendererRetirementReason::SUBMISSION_COMMIT_FAILED) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY accepted submission quarantine failed frame={}",
                   queuedFrame.ToString());
      }
    }
    else if (!CancelSubmission(queuedFrame))
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY accepted caller-retained submission rollback failed frame={}",
                 queuedFrame.ToString());
    }

    m_presentevent.notifyAll();
    return rejectSubmission(PictureSubmissionResult::OWNERSHIP_TRANSITION_REJECTED);
  }

  m_playerPort->UpdateRenderBuffers(m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
                                    CountSlots(RenderSlotState::FREE));

  // Only an existing ready queue can be replenished without changing its head.
  const bool previouslyReady = m_presentstep == PRESENT_READY;
  // signal to any waiters to check state
  if (m_presentstep == PRESENT_IDLE)
  {
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RENDER_MANAGER,
      KODI::UTILS::FlightEvent::ADMIT, 1, 0,
      {picture.identity.epoch, picture.identity.sequence,
       picture.identity.timelineGeneration, static_cast<uint64_t>(handle.index), handle.generation,
       static_cast<uint64_t>(request),
       static_cast<uint64_t>(submission.status),
       static_cast<uint64_t>(m_schedulerLifecycleGeneration),
       std::bit_cast<uint64_t>(picture.pts), static_cast<uint64_t>(picture.iDuration),
       std::bit_cast<uint64_t>(m_dvdClock.GetClock()),
       std::bit_cast<uint64_t>(m_dvdClock.GetClockSpeed())});

  // Publish every accepted insertion. Only a qualified append behind an existing
  // successor can use the replenishment reason; all other consumers still wake for it.
  const PictureSubmissionOutcome outcome{PictureSubmissionResult::ACCEPTED,
                                         GetResourceSnapshotLocked()};
  const bool replenishment =
      previouslyReady && !preparationRequiresImmediateOwner &&
      (!queuedPreparationRequest ||
       signalSubmission == KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED) &&
      IsVideoQueueReplenishmentLocked(handle);
  lock.unlock();
  if (const auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(replenishment ? ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT
                                           : ApplicationWakeReason::VIDEO_ADMISSION,
                              picture.identity.sequence);
  return outcome;
}

bool CRenderManager::IsRoutineSdrPreparationSuccessor(
    const KODI::VIDEO::VideoOutputPreparationRequest& previous,
    const KODI::VIDEO::VideoOutputPreparationRequest& next)
{
  using namespace KODI::VIDEO;
  return previous.IsValid() && next.IsValid() &&
         next.desiredEncoding == OutputEncoding::SDR_BT709 &&
         next.desiredMode == VideoOutputMode::SDR &&
         next.intentGeneration == previous.intentGeneration &&
         next.sourceIdentity.sequence > previous.sourceIdentity.sequence &&
         next.SameIntent(previous);
}

bool CRenderManager::IsVideoQueueReplenishmentLocked(const RenderFrameHandle& admitted) const
{
  using namespace KODI::VIDEO;
  if (!m_acceptingPresentations || m_ownershipInvariantFailed ||
      m_admissionClosurePendingRevocation || m_forceNext || !m_showVideo ||
      m_schedulerLifecycle != PresentationLifecycleState::RUNNING ||
      m_presentstep != PRESENT_READY || m_queued.size() != 2 || m_queued.back() != admitted ||
      !m_ownerRetirementHandles.empty())
    return false;

  const auto clock = m_dvdClock.GetTimingSnapshot();
  if (clock.paused || clock.playbackSpeed != 1.0)
    return false;

  const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
  const auto* head = FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED);
  const auto* tail = FindSlotPresentationLocked(admitted, RenderSlotState::QUEUED);
  if (!current || !head || !tail)
    return false;

  const auto ordinary = [&](const PresentationFrame& frame) {
    return frame.request == PresentationRequestType::NORMAL &&
           frame.presentMethod == PRESENT_METHOD_SINGLE && !frame.workTicketRevoked &&
           !frame.candidateFrameExecutionAuthorization && frame.workTicket &&
           frame.workTicket->IsValid() && frame.workTicket->source == frame.identity &&
           frame.workTicket->handle == frame.handle &&
           frame.workTicket->identity.authorityGeneration == m_videoWorkTicketAuthorityGeneration &&
           frame.workTicket->identity.value <= m_nextVideoWorkTicketIdentity &&
           frame.workTicket->schedulerLifecycleGeneration == m_schedulerLifecycleGeneration &&
           frame.identity.timelineGeneration == clock.timelineGeneration &&
           frame.sourceColorState.classification == VideoSourceClassification::SDR &&
           frame.colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
           frame.colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
           std::isfinite(frame.pts) && frame.pts != DVD_NOPTS_VALUE;
  };
  if (!ordinary(*current) || !ordinary(*head) || !ordinary(*tail))
    return false;

  const auto sameLineage = [&](const PresentationFrame& successor) {
    auto ticket = *successor.workTicket;
    // Compare the complete existing authority contract, excluding only the
    // fields which necessarily identify a different accepted picture.
    ticket.identity.value = current->workTicket->identity.value;
    ticket.source = current->identity;
    ticket.handle = current->handle;
    const auto& a = current->sourceDisplayGeometry;
    const auto& b = successor.sourceDisplayGeometry;
    return ticket == *current->workTicket &&
           successor.identity.epoch == current->identity.epoch &&
           HasSameSemanticSourceState(current->sourceColorState, successor.sourceColorState) &&
           HasSameQualifiedPhysicalOutput(current->colorPolicy.desiredOutput,
                                          successor.colorPolicy.desiredOutput) &&
           current->sourceScanState == successor.sourceScanState &&
           current->executionScanState == successor.executionScanState &&
           current->sourceTemporalState == successor.sourceTemporalState &&
           current->stereoMode == successor.stereoMode &&
           a.sampleAspectRatio.numerator == b.sampleAspectRatio.numerator &&
           a.sampleAspectRatio.denominator == b.sampleAspectRatio.denominator &&
           a.sampleAspectRatio.origin == b.sampleAspectRatio.origin &&
           a.streamDisplayAspect == b.streamDisplayAspect &&
           a.streamDisplayAspectOrigin == b.streamDisplayAspectOrigin &&
           a.forcedDisplayAspect == b.forcedDisplayAspect &&
           a.orientationDegrees == b.orientationDegrees && a.orientationOrigin == b.orientationOrigin;
  };
  return current->pts < head->pts && head->pts < tail->pts &&
         current->identity.sequence < head->identity.sequence &&
         head->identity.sequence < tail->identity.sequence && sameLineage(*head) && sameLineage(*tail);
}

void CRenderManager::AddOverlay(std::shared_ptr<CDVDOverlay> o,
                                double pts,
                                const PresentationReservation& reservation)
{
  std::unique_lock presentLock(m_presentlock);
  if (!reservation.IsValid())
    return;

  const std::optional<PresentationFrame> reservedFrame =
      GetSlotPresentation(reservation.handle, RenderSlotState::SUBMITTING);
  if (!reservedFrame.has_value() || reservedFrame->identity.epoch != reservation.identity.epoch ||
      reservedFrame->identity.sequence != reservation.identity.sequence ||
      reservedFrame->identity.timelineGeneration != reservation.identity.timelineGeneration)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY refusing overlay for stale reservation handle={}",
               reservation.handle.ToString());
    return;
  }

  // Keep presentation ownership stable until the overlay is attached to the
  // exact reserved slot. AddVideoPicture uses the same present -> data order.
  std::unique_lock dataLock(m_datalock);
  m_overlays.AddOverlay(std::move(o), pts, reservation.handle.index);
}

bool CRenderManager::Supports(ERENDERFEATURE feature) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(feature);
  else
    return false;
}

bool CRenderManager::Supports(ESCALINGMETHOD method) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(method);
  else
    return false;
}

int CRenderManager::GetActiveRenderMethod() const
{
  return m_activeRenderMethod;
}

void CRenderManager::SetActiveRenderMethod(int method)
{
  if (m_activeRenderMethod != method)
    m_activeRenderMethod = method;
}

void CRenderManager::NotifyWaitForBuffer()
{
  // Synchronize the external capacity transition with WaitForBuffer's
  // predicate check. The waiter evaluates backend capacity while holding
  // m_presentlock, then atomically releases it as it enters the condition
  // wait. A notifier must acquire the same lock after publishing the external
  // transition so it cannot notify in the gap between that predicate check
  // and wait registration.
  std::unique_lock lock(m_presentlock);
  m_presentevent.notifyAll();
}

void CRenderManager::NotifyBackendCapacityChanged()
{
  // Serialize with the wait predicate and its unlock-and-park boundary. The graph
  // owner must have released its operation claim before entering this function.
  std::unique_lock lock(m_presentlock);
  m_presentevent.notifyAll();
}

void CRenderManager::HandleGUIRenderStarvation()
{
  std::unique_lock lock(m_presentlock);
  if (m_bRenderGUI && g_application.GetRenderGUI())
    return;

  // This is presentation policy, not buffer-wait authority. Keep the legacy
  // pacing and discard behavior explicit and outside WaitForBuffer().
  m_bRenderGUI = false;
  const double clock = m_dvdClock.GetClock();
  double presenttime = clock + 0.02;
  if (!m_queued.empty())
  {
    const auto frame = GetSlotPresentation(m_queued.front(), RenderSlotState::QUEUED);
    if (frame.has_value())
      presenttime = frame->pts;
  }

  auto sleeptime = std::chrono::milliseconds(static_cast<int>((presenttime - clock) * 1000));
  sleeptime = std::clamp(sleeptime, 0ms, 20ms);
  m_presentevent.wait(lock, sleeptime);
  DiscardBuffer(RenderDiscardReason::BUFFER_STARVATION);
}

void CRenderManager::ClosePresentationAdmission()
{
  std::unique_lock lock(m_presentlock);

  if (m_acceptingPresentations ||
      m_schedulerLifecycle !=
          KODI::VIDEO::PresentationLifecycleState::SHUTDOWN)
  {
    m_admissionClosurePendingRevocation = true;
  }

  m_acceptingPresentations = false;
  SetSchedulerLifecycleLocked(
      KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  m_presentevent.notifyAll();
}

bool CRenderManager::RequestCanonicalIdleSdrSuccessor()
{
  return PublishCanonicalIdleSdrSuccessor(false);
}

bool CRenderManager::PublishCanonicalIdleSdrSuccessor(bool retainForOwnerService)
{
  using namespace KODI::VIDEO;

  std::optional<CurrentOutputAuthorizationCommand> command;
  {
    std::unique_lock lock(m_presentlock);
    command = BuildCanonicalIdleSdrSuccessorCommandLocked();
    if (!command)
      return false;

    std::unique_lock authorityLock(m_outputAuthorityMutex);
    // CloseFile may be entered again by CVideoPlayer destruction after the
    // application stop path. Preserve the exact in-flight physical command;
    // publishing an equivalent command would advance the mailbox generation
    // and make its eventual completion stale.
    const auto pending = m_outputAuthorizationMailbox.Peek();
    if (pending && pending->type == CurrentOutputMailboxEventType::COMMAND && pending->command &&
        IsSameCanonicalIdleSdrIntent(*pending->command, *command))
      return true;

    // Once this exact intent has crossed to the application/platform completion owner, this
    // player-local mailbox is terminal. Repeated CloseFile must not issue a fresh transaction.
    if (m_transferredCanonicalIdleSdrSuccessor &&
        IsSameCanonicalIdleSdrIntent(*m_transferredCanonicalIdleSdrSuccessor, *command))
      return true;

    // Once the exact system-neutral intent has logically committed, repeated
    // teardown is also a no-op. A changed environment/authority does not match
    // and therefore still produces a causally newer successor.
    const auto& current = m_outputAuthority.CurrentCommand();
    if (current && IsSameCanonicalIdleSdrIntent(*current, *command))
      return true;

    if (m_outputAuthorizationMailbox.Publish(*command) !=
        CurrentOutputMailboxResult::PUBLISHED)
    {
      return false;
    }
    m_outputAuthorizationMailboxServicePending.store(true, std::memory_order_release);
    command = m_outputAuthorizationMailbox.LatestCommand();
  }
  NotifyOwnerOutputAuthorizationMailbox();

  if (!command || !command->IsTransportValid())
    return false;

  auto* winSystem = CServiceBroker::GetWinSystem();
  using DeliveryStatus = CurrentOutputAuthorizationCommandDeliveryStatus;
  DeliveryStatus delivery{DeliveryStatus::UNAVAILABLE};
  bool trackedPlatformDispatch{false};
  if (winSystem && retainForOwnerService &&
      winSystem->SupportsCanonicalIdleSdrRecoveryService())
  {
    // The command is already exact and mailbox-qualified. Retention transfers only the
    // obligation; the later Wayland owner pass repeats all physical/coordinator qualification.
    delivery = winSystem->RetainCanonicalIdleSdrSuccessor(*command)
                   ? DeliveryStatus::PENDING
                   : DeliveryStatus::REJECTED;
  }
  else if (winSystem)
  {
    {
      std::unique_lock lock(m_presentlock);
      m_idleSdrCommandDispatchInFlight = true;
      m_idleSdrSurfaceReplacementObservedDuringDispatch = false;
      m_idleSdrSurfaceReplacementIdentitiesDuringDispatch.clear();
      trackedPlatformDispatch = true;
    }
    delivery = winSystem->DeliverCurrentOutputAuthorizationCommandWithStatus(*command);
  }
  if (delivery != DeliveryStatus::ACCEPTED && delivery != DeliveryStatus::DUPLICATE &&
      delivery != DeliveryStatus::PENDING)
  {
    bool observedDuringDispatch{false};
    std::vector<uint64_t> invalidationIdentities;
    if (trackedPlatformDispatch)
    {
      std::unique_lock lock(m_presentlock);
      m_idleSdrCommandDispatchInFlight = false;
      observedDuringDispatch = m_idleSdrSurfaceReplacementObservedDuringDispatch;
      m_idleSdrSurfaceReplacementObservedDuringDispatch = false;
      invalidationIdentities.swap(m_idleSdrSurfaceReplacementIdentitiesDuringDispatch);
    }
    if (winSystem && winSystem->SupportsCanonicalIdleSdrRecoveryService())
    {
      auto queued = winSystem->GetOutputAuthorityInvalidationIdsForCommand(*command);
      invalidationIdentities.insert(invalidationIdentities.end(), queued.begin(), queued.end());
    }
    std::sort(invalidationIdentities.begin(), invalidationIdentities.end());
    invalidationIdentities.erase(
        std::unique(invalidationIdentities.begin(), invalidationIdentities.end()),
        invalidationIdentities.end());
    for (const uint64_t identity : invalidationIdentities)
    {
      {
        std::unique_lock lock(m_presentlock);
        m_preprocessedSurfaceReplacementIdentities.insert(identity);
      }
      ProcessSurfaceReplacement();
    }
    if (observedDuringDispatch && invalidationIdentities.empty())
      ProcessSurfaceReplacement();

    // The platform never accepted this exact successor. Remove the pending
    // logical transport before an observer can claim canonical SDR.
    {
      std::unique_lock authorityLock(m_outputAuthorityMutex);
      const auto provenance = CurrentOutputInvalidationProvenance::Capture(
          m_outputAuthority.Coordinator());
      static_cast<void>(m_outputAuthorizationMailbox.Invalidate(
          CurrentOutputInvalidationMode::DISCARD_COORDINATOR, provenance));
    }
    DrainOutputAuthorizationMailbox();
    return false;
  }

  // The platform has accepted the exact system-neutral transaction. Transfer this mailbox
  // entry without updating the player-local intent cache: physical/current output truth remains with
  // the platform coordinator and its application-scoped terminal ledger.
  bool supersededDuringDispatch = false;
  {
    std::unique_lock authorityLock(m_outputAuthorityMutex);
    const auto transfer = m_outputAuthorizationMailbox.TransferSystemNeutralToPlatform(*command);
    if (transfer != CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM)
    {
      // The platform call above is reentrant. A synchronous surface
      // replacement can invalidate this exact mailbox command before the
      // transfer is committed. In that case never restore the obsolete
      // command: reconcile the invalidation by constructing a fresh canonical
      // successor after the external call has returned and all RM locks are
      // released.
      const auto latest = m_outputAuthorizationMailbox.LatestCommand();
      supersededDuringDispatch =
          !latest || latest->mailboxGeneration != command->mailboxGeneration ||
          latest->qualificationGeneration != command->qualificationGeneration;
      if (supersededDuringDispatch)
        CLog::Log(LOGDEBUG,
                  "OUTPUT-IDLE-SDR-SUCCESSOR state=RECONCILE_REENTRANT_INVALIDATION "
                  "mailbox={} qualification={}",
                  command->mailboxGeneration, command->qualificationGeneration);
      if (!supersededDuringDispatch)
      {
        CLog::LogF(LOGERROR,
                   "OUTPUT-IDLE-SDR-SUCCESSOR state=FAILED reason=mailbox-transfer status={}",
                   static_cast<int>(transfer));
        return false;
      }
    }
    else
      m_transferredCanonicalIdleSdrSuccessor = *command;
  }
  bool observedDuringDispatch{false};
  std::vector<uint64_t> invalidationIdentities;
  if (trackedPlatformDispatch)
  {
    std::unique_lock lock(m_presentlock);
    m_idleSdrCommandDispatchInFlight = false;
    observedDuringDispatch = m_idleSdrSurfaceReplacementObservedDuringDispatch;
    m_idleSdrSurfaceReplacementObservedDuringDispatch = false;
    invalidationIdentities.swap(m_idleSdrSurfaceReplacementIdentitiesDuringDispatch);
  }
  if (delivery == DeliveryStatus::PENDING && !retainForOwnerService && winSystem &&
      winSystem->SupportsCanonicalIdleSdrRecoveryService())
  {
    auto queued = winSystem->GetOutputAuthorityInvalidationIdsForCommand(*command);
    invalidationIdentities.insert(invalidationIdentities.end(), queued.begin(), queued.end());
  }
  if (supersededDuringDispatch)
  {
    if (winSystem)
      static_cast<void>(winSystem->CancelSystemNeutralOutputAuthorizationCommand(*command));
    // A reentrant surface replacement superseded this exact transfer. Do not
    // dispatch again from the original platform call stack; the platform owner
    // retains the recovery obligation for its later service pass.
    return false;
  }
  CLog::LogF(LOGINFO,
             "OUTPUT-IDLE-SDR-SUCCESSOR state=TRANSFERRED_TO_PLATFORM mailbox={} qualification={} "
             "renderer={} display={} settings={}",
             command->mailboxGeneration, command->qualificationGeneration,
             command->authorization.rendererGeneration, command->authorization.displayGeneration,
             command->authorization.settingsGeneration);

  std::sort(invalidationIdentities.begin(), invalidationIdentities.end());
  invalidationIdentities.erase(
      std::unique(invalidationIdentities.begin(), invalidationIdentities.end()),
      invalidationIdentities.end());
  for (const uint64_t identity : invalidationIdentities)
  {
    {
      std::unique_lock lock(m_presentlock);
      m_preprocessedSurfaceReplacementIdentities.insert(identity);
    }
    CLog::Log(LOGDEBUG,
              "OUTPUT-IDLE-SDR-SUCCESSOR state=PROCESS_QUEUED_REPLACEMENT_AFTER_DISPATCH "
              "mailbox={} qualification={} invalidation={}",
              command->mailboxGeneration, command->qualificationGeneration, identity);
    ProcessSurfaceReplacement();
  }
  if (observedDuringDispatch && invalidationIdentities.empty())
    ProcessSurfaceReplacement();
  return true;
}

bool CRenderManager::SupportsPresentationHistory(const CRenderInfo& info)
{
  return info.max_past_frames <= PRESENTATION_PAST_FRAME_CAPACITY &&
         info.max_future_frames <= PRESENTATION_FUTURE_FRAME_CAPACITY;
}

bool CRenderManager::IsPausedPresentationSatisfied(const VideoPictureIdentity& identity,
                                                   PresentationRequestType request) const
{
  if (!m_dvdClock.IsPlaybackClockPaused() || !identity.IsValid())
  {
    return false;
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];

    const bool presentationPendingOrCurrent = slot.state == RenderSlotState::SUBMITTING ||
                                              slot.state == RenderSlotState::QUEUED ||
                                              slot.state == RenderSlotState::PRESENT_CURRENT;

    if (!presentationPendingOrCurrent || !slot.presentation.has_value())
    {
      continue;
    }

    const VideoPictureIdentity& activeIdentity = slot.presentation->identity;

    const bool sameTimeline = activeIdentity.epoch == identity.epoch &&
                              activeIdentity.timelineGeneration == identity.timelineGeneration;

    if (!sameTimeline)
      continue;

    // Ordinary paused output is satisfied by any presentation from the same
    // epoch and timeline. Recovery is narrower: only a retry of the exact
    // recovery picture is satisfied. A genuinely new seek preview therefore
    // remains eligible even while playback is paused.
    if (request == PresentationRequestType::NORMAL || activeIdentity.sequence == identity.sequence)
    {
      return true;
    }
  }

  return false;
}

CRenderManager::BufferWaitOutcome CRenderManager::WaitForBuffer(
    volatile std::atomic_bool& bStop,
    std::chrono::milliseconds timeout,
    const std::function<bool()>& interrupt,
    const VideoPictureIdentity& identity,
    PresentationRequestType request,
    const VideoPicture* selectionInput,
    const KODI::VIDEO::VideoColorPolicyResult* selectionPolicy,
    bool allowBackendPictureDeadline)
{
  std::unique_lock lock(m_presentlock);
  const auto deadlineClock = allowBackendPictureDeadline
                                 ? std::optional{m_dvdClock.GetTimingSnapshot(false)}
                                 : std::nullopt;

  const bool diagnostics = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t attemptIdentity = diagnostics ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
  const uint64_t waitBeginNs = diagnostics ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
  // Reason 301 is one exact producer admission attempt, including immediate outcomes. The
  // attempt identity is diagnostic only; it does not participate in reservation or scheduling.
  if (diagnostics)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::SPAN_BEGIN,
        0, 301,
        {attemptIdentity, identity.epoch, identity.sequence, identity.timelineGeneration,
         static_cast<uint64_t>(request), static_cast<uint64_t>(timeout.count()),
         KODI::UTILS::CurrentFlightApplicationIteration(),
         static_cast<uint64_t>(CountSlots(RenderSlotState::FREE)),
         static_cast<uint64_t>(m_ownerRetirementHandles.size()),
         static_cast<uint64_t>(m_queued.size()), static_cast<uint64_t>(m_presentstep),
         0x100u | static_cast<uint64_t>(m_acceptingPresentations)});
  }

  // A single exit helper ensures every authoritative result, including immediate admission,
  // pause satisfaction, interruption, stop and closure, has one exact terminal span record.
  // Branch values: 1 immediate reservation, 2 reservation after capacity wait, 3 timeout,
  // 4 interrupted, 5 stopped, 6 admission closed, 7 already satisfied, 8 reservation failed,
  // 9 decoded source interval expired while the bounded backend remained blocked.
  const auto finish = [&](BufferWaitResult result,
                          std::optional<PresentationReservation> reservation,
                          uint64_t branch) -> BufferWaitOutcome
  {
    const PresentationResourceSnapshot resources = GetResourceSnapshotLocked(
        selectionPolicy ? &selectionPolicy->desiredOutput : nullptr);
    if (diagnostics)
    {
      const uint64_t endNs = KODI::UTILS::FlightRecorderMonotonicNowNs();
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::SPAN_END,
          static_cast<uint16_t>(result), 301,
          {attemptIdentity, identity.epoch, identity.sequence, identity.timelineGeneration,
           endNs >= waitBeginNs ? endNs - waitBeginNs : 0,
           reservation ? static_cast<uint64_t>(reservation->handle.index)
                       : std::numeric_limits<uint64_t>::max(),
           reservation ? reservation->handle.generation : 0,
           static_cast<uint64_t>(CountSlots(RenderSlotState::FREE)),
           static_cast<uint64_t>(m_ownerRetirementHandles.size()),
           static_cast<uint64_t>(m_queued.size()), static_cast<uint64_t>(m_presentstep), branch});
    }
    return {result, reservation.value_or(PresentationReservation{}), resources};
  };

  if (!m_acceptingPresentations)
    return finish(BufferWaitResult::ADMISSION_CLOSED, {}, 6);

  XbmcThreads::EndTime<> endtime{timeout};
  while (IsPausedPresentationSatisfied(identity, request))
  {
    if (!m_acceptingPresentations)
      return finish(BufferWaitResult::ADMISSION_CLOSED, {}, 6);
    if (interrupt && interrupt())
      return finish(BufferWaitResult::INTERRUPTED, {}, 4);
    if (bStop)
      return finish(BufferWaitResult::STOPPED, {}, 5);

    // The decoded candidate remains owned by VideoPlayerVideo while the
    // current presentation satisfies paused output. Park on the authoritative
    // presentation event instead of converting the retained candidate into a
    // 1 ms producer retry loop. The timeout keeps the wait bounded and returns
    // the explicit retained-picture outcome without manufacturing a slot.
    if (endtime.IsTimePast())
      return finish(BufferWaitResult::ALREADY_SATISFIED, {}, 7);

    m_presentevent.wait(lock, endtime.GetTimeLeft(),
                        [&]()
                        {
                          return !m_acceptingPresentations ||
                                 !IsPausedPresentationSatisfied(identity, request) || bStop ||
                                 (interrupt && interrupt());
                        });
  }

  const auto backendCapacity = [this, selectionPolicy]
  {
    return !m_pRenderer ? RendererSubmissionCapacity::UNKNOWN
                       : selectionPolicy ? m_pRenderer->GetSubmissionCapacityForOutput(
                                               selectionPolicy->desiredOutput)
                                         : m_pRenderer->GetSubmissionCapacity();
  };
  const auto backendCapacityBlocked = [&]
  { return IsRendererSubmissionCapacityBlocked(backendCapacity()); };
  const auto admissionCapacity = [&]
  {
    const bool hasFreeSlot = FindFreeSlotIndex().has_value();
    const auto observed = hasFreeSlot ? backendCapacity() : RendererSubmissionCapacity::UNKNOWN;
    const bool backendBlocked = IsRendererSubmissionCapacityBlocked(observed);
    return std::array<bool, 4>{hasFreeSlot, backendBlocked, hasFreeSlot && !backendBlocked,
                              observed == RendererSubmissionCapacity::BLOCKED_EVENT_DRIVEN};
  };
  auto capacity = admissionCapacity();
  if (diagnostics)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(capacity[2]), 301,
        {attemptIdentity, static_cast<uint64_t>(CountSlots(RenderSlotState::FREE)),
         static_cast<uint64_t>(m_ownerRetirementHandles.size()),
         static_cast<uint64_t>(m_queued.size()), static_cast<uint64_t>(m_presentstep),
         static_cast<uint64_t>(capacity[0]), static_cast<uint64_t>(capacity[0]),
         static_cast<uint64_t>(capacity[1]), static_cast<uint64_t>(capacity[2]),
         static_cast<uint64_t>(m_acceptingPresentations),
         KODI::UTILS::CurrentFlightApplicationIteration(), 1});
  // The same decoded-picture deadline remains authoritative when bounded output
  // pressure clears. It does not authorise retirement of any accepted GPU work.
  const auto qualifiedPictureRemaining = [&](double& mediaTime) -> std::optional<double>
  {
    if (!deadlineClock || !selectionInput || !(selectionInput->identity == identity) ||
        request != PresentationRequestType::NORMAL || !m_showVideo ||
        m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING ||
        !m_videoNativeSubmissionFrontier || !m_videoNativeSubmissionFrontier->IsValid() ||
        m_videoNativeSubmissionFrontier->schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
        m_videoNativeSubmissionFrontier->source.epoch != identity.epoch ||
        m_videoNativeSubmissionFrontier->source.timelineGeneration != identity.timelineGeneration ||
        m_videoNativeSubmissionFrontier->source.sequence >= identity.sequence)
      return std::nullopt;
    const auto clock = m_dvdClock.GetTimingSnapshot(false);
    if (GetPlaybackModeLocked(clock) != KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD)
      return std::nullopt;
    mediaTime = clock.mediaTime;
    return BackendPictureDeadlineRemainingUs(
        clock, deadlineClock->playbackStateGeneration, identity, selectionInput->pts,
        selectionInput->iDuration, m_displayLatency);
  };
  bool deadlineQualifiedBoundedWait = false;
  const bool waitedForCapacity = !capacity[2];
  while (!capacity[2])
  {
    if (!m_acceptingPresentations)
      return finish(BufferWaitResult::ADMISSION_CLOSED, {}, 6);
    if (interrupt && interrupt())
      return finish(BufferWaitResult::INTERRUPTED, {}, 4);

    if (bStop)
      return finish(BufferWaitResult::STOPPED, {}, 5);

    // Ordinary BLOCKED has always described capacity, not a release-event guarantee.
    // Only the stronger contract permits an unbounded wait, and only if a free
    // logical slot exists: slot retirement remains a separate obligation.
    capacity = admissionCapacity();
    if (capacity[2])
      break;
    const bool eventWait = capacity[3];
    std::optional<double> pictureRemaining;
    // The caller still owns this decoded picture even when all logical slots
    // are occupied. Expiry does not release any slot or accepted GPU work.
    // Preserve the stronger event-qualified wait contract.
    double deadlineMediaTime{};
    if (!eventWait && (!capacity[0] || capacity[1]))
      pictureRemaining = qualifiedPictureRemaining(deadlineMediaTime);
    deadlineQualifiedBoundedWait = pictureRemaining.has_value();
    if (pictureRemaining && *pictureRemaining <= 0.0)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG, "PRODUCER-DEADLINE expired frame={}:{}:{} pts={} clock={} remainingUs={}",
          identity.epoch, identity.sequence, identity.timelineGeneration, selectionInput->pts,
          deadlineMediaTime, *pictureRemaining);
      return finish(BufferWaitResult::BACKEND_PICTURE_EXPIRED, {}, 9);
    }
    if (!eventWait && endtime.IsTimePast())
    {
      CLog::LogF(LOGWARNING,
                 "timed out after {} ms waiting for a render buffer/backend capacity: {} "
                 "backendBlocked={}",
                 timeout.count(), GetRenderBufferState(), backendCapacityBlocked());
      // The timeout is diagnostic only: unresolved backend-retained lifetimes
      // remain RETIRING. Correlate the exact oldest records so the independent
      // Phase-9 observer and a user-visible producer stall have the same
      // generation-qualified evidence.
      const auto liveness = BuildRetirementLivenessSnapshotLocked(
          std::chrono::steady_clock::now(), {});
      for (const RetirementLivenessRecord& record : liveness.retiring)
      {
        CLog::LogF(
            LOGWARNING,
            "ASYNC-LIVENESS wait-for-buffer handle={} identity={}:{}:{} ageMs={} "
            "sinceProgressMs={} polls={} lastReleaseStatus={} physicalPending={}",
            record.handle.ToString(), record.identity.epoch, record.identity.sequence,
            record.identity.timelineGeneration, record.age.count(),
            record.sinceLastProgress.count(), record.releasePollCount,
            static_cast<int>(record.lastReleaseStatus), record.waitingForPhysicalCompletion);
      }

      return finish(BufferWaitResult::TIMEOUT, {}, 3);
    }

    const auto capacityOrCancellationChanged = [&]()
    {
      if (!m_acceptingPresentations || bStop || (interrupt && interrupt()))
        return true;
      const auto observed = admissionCapacity();
      return observed[2] || observed[3]; // Reclassify an explicitly event-qualified backend.
    };
    if (eventWait)
    {
      // A transition back to ordinary BLOCKED (or loss of a free slot) must
      // return to the outer loop and restore its bounded waiting contract.
      m_presentevent.wait(lock, [&]
      {
        return !m_acceptingPresentations || bStop || (interrupt && interrupt()) ||
               !FindFreeSlotIndex().has_value() ||
               backendCapacity() != RendererSubmissionCapacity::BLOCKED_EVENT_DRIVEN;
      });
    }
    else
    {
      auto waitTime = endtime.GetTimeLeft();
      if (pictureRemaining && *pictureRemaining <
                                  std::chrono::duration<double, std::micro>(waitTime).count())
        waitTime = std::chrono::ceil<std::chrono::milliseconds>(
            std::chrono::duration<double, std::micro>(*pictureRemaining));
      m_presentevent.wait(lock, waitTime, capacityOrCancellationChanged);
    }
    capacity = admissionCapacity();
  }

  // Capacity and deadline can become ready in the same wake. Revalidate the
  // existing deadline before reserving a slot, but only after a qualified
  // bounded wait. Immediate available admission retains its existing policy.
  if (deadlineQualifiedBoundedWait)
  {
    if (!m_acceptingPresentations)
      return finish(BufferWaitResult::ADMISSION_CLOSED, {}, 6);
    if (interrupt && interrupt())
      return finish(BufferWaitResult::INTERRUPTED, {}, 4);
    if (bStop)
      return finish(BufferWaitResult::STOPPED, {}, 5);
    double deadlineMediaTime{};
    const auto remaining = qualifiedPictureRemaining(deadlineMediaTime);
    if (remaining && *remaining <= 0.0)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG, "PRODUCER-DEADLINE expired frame={}:{}:{} pts={} clock={} remainingUs={} stage=capacity_reopened",
          identity.epoch, identity.sequence, identity.timelineGeneration, selectionInput->pts,
          deadlineMediaTime, *remaining);
      return finish(BufferWaitResult::BACKEND_PICTURE_EXPIRED, {}, 9);
    }
  }

  const std::optional<PresentationReservation> reservation = ReservePresentationLocked(identity);
  if (!reservation.has_value())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY free slot disappeared before presentation reservation");
    return finish(BufferWaitResult::TIMEOUT, {}, 8);
  }

  // Record timing only for the actual decoded input behind one existing
  // ready queue head. The exact current/head tickets are revalidated by the
  // owner under the normal state/presentation lock order. An unknown input,
  // changed output, recovery or reordered PTS keeps the old exclusion.
  if (selectionInput && selectionPolicy && selectionInput->identity == identity &&
      request == PresentationRequestType::NORMAL && m_presentstep == PRESENT_READY &&
      m_queued.size() == 1 && CountSlots(RenderSlotState::SUBMITTING) == 1)
  {
    const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT);
    const auto* head = FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED);
    if (current && head && current->workTicket && head->workTicket &&
        current->workTicket->IsValid() && head->workTicket->IsValid() &&
        m_videoNativeSubmissionFrontier == current->workTicket &&
        current->request == PresentationRequestType::NORMAL &&
        head->request == PresentationRequestType::NORMAL &&
        IsRoutineSelectionTailInput(*head, *selectionInput, *selectionPolicy))
    {
      m_slots[reservation->handle.index].selectionReservation = SelectionReservationTiming{
          *current->workTicket, *head->workTicket, identity, reservation->handle, selectionInput->pts};
      if (KODI::UTILS::CAUSAL::Enabled())
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
            "VULKAN-FRAME-DISPATCH OWNER_SELECTION_RESERVATION_TIMING source={} head={} current={} generation={}",
            identity.sequence, head->identity.sequence, current->identity.sequence,
            reservation->handle.generation);
    }
  }

  // The reservation makes this overlay index stable through picture submission.
  m_overlays.Release(reservation->handle.index);

  return finish(BufferWaitResult::AVAILABLE, *reservation, waitedForCapacity ? 2 : 1);
}

KODI::VIDEO::PresentationPlaybackMode CRenderManager::GetPlaybackModeLocked(
    const DVDClockTimingSnapshot& clock) const
{
  using KODI::VIDEO::PresentationPlaybackMode;

  PresentationRequestType request = PresentationRequestType::NORMAL;
  if (!m_queued.empty())
  {
    if (const auto* first = FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED))
      request = first->request;
  }

  if (request == PresentationRequestType::RECOVERY)
    return PresentationPlaybackMode::RECOVERY;
  if (request == PresentationRequestType::FRAME_ADVANCE)
    return PresentationPlaybackMode::FRAME_ADVANCE;
  if (m_forceNext)
    return PresentationPlaybackMode::FORCED_PRESENTATION;
  if (clock.paused)
    return PresentationPlaybackMode::PAUSED_HOLD;

  const bool trickPlay = std::abs(clock.playbackSpeed) != 1.0;
  if (clock.playbackSpeed < 0.0)
  {
    return trickPlay ? PresentationPlaybackMode::TRICK_PLAY_REVERSE
                     : PresentationPlaybackMode::REVERSE;
  }
  return trickPlay ? PresentationPlaybackMode::TRICK_PLAY_FORWARD
                   : PresentationPlaybackMode::NORMAL_FORWARD;
}

std::optional<KODI::VIDEO::PresentationSchedulerSnapshot> CRenderManager::
    BuildPresentationSchedulerSnapshot(const DVDClockTimingSnapshot& clock,
                                       double frameDuration,
                                       double displayLatency,
                                       const KODI::VIDEO::ClockCorrectionRequest& correction) const
{
  using namespace KODI::VIDEO;

  // FrameMove already owns this recursive lock. Taking it here makes the
  // snapshot boundary safe for every caller and keeps queue, slot, backend
  // handle, admission, and presentation views in one observation region.
  std::unique_lock presentationLock(m_presentlock);

  PresentationTimingSample timing;
  timing.mediaTime = clock.mediaTime;
  timing.absoluteTime = clock.absoluteTime;
  timing.playbackSpeed = clock.playbackSpeed;
  timing.direction =
      clock.playbackSpeed < 0.0 ? PresentationDirection::REVERSE : PresentationDirection::FORWARD;
  timing.paused = clock.paused;
  timing.timelineGeneration = clock.timelineGeneration;
  timing.playbackStateGeneration = clock.playbackStateGeneration;
  timing.displayLatency = displayLatency;
  timing.vsyncAdjustment = clock.vsyncAdjustment;
  timing.frameDuration = frameDuration;
  timing.lateFrameCount = m_lateframes;
  timing.lateFrameHistory = m_lateframes;
  const PresentationPlaybackMode playbackMode = GetPlaybackModeLocked(clock);
  timing.recovering = playbackMode == PresentationPlaybackMode::RECOVERY;

  auto construction = CreatePresentationTimingSnapshot(timing);
  if (!construction.snapshot.has_value())
    return std::nullopt;

  PresentationSchedulerSnapshot snapshot(*construction.snapshot);
  snapshot.lifecycle = m_schedulerLifecycle;
  snapshot.observedLifecycleGeneration = m_schedulerLifecycleGeneration;
  snapshot.playback.mode = playbackMode;
  snapshot.playback.clockCorrection = correction;
  const PresentationResourceSnapshot resources = GetResourceSnapshotLocked();
  snapshot.resources.logicalFreeSlots = resources.logicalFreeSlots;
  snapshot.resources.reservationSlots = resources.reservationSlots;
  snapshot.resources.retiringLifetimes = resources.retiringLifetimes;
  switch (resources.backendCapacity)
  {
    case RendererSubmissionCapacity::AVAILABLE:
      snapshot.resources.backendCapacity = PresentationResourceFacts::BackendCapacity::AVAILABLE;
      break;
    case RendererSubmissionCapacity::BLOCKED:
    case RendererSubmissionCapacity::BLOCKED_EVENT_DRIVEN:
      snapshot.resources.backendCapacity = PresentationResourceFacts::BackendCapacity::BLOCKED;
      break;
    case RendererSubmissionCapacity::UNKNOWN:
      snapshot.resources.backendCapacity = PresentationResourceFacts::BackendCapacity::UNKNOWN;
      break;
  }
  switch (resources.producerBlock)
  {
    case ProducerBlockReason::LOGICAL_OWNERSHIP:
      snapshot.resources.producerBlock =
          PresentationResourceFacts::ProducerBlock::LOGICAL_OWNERSHIP;
      break;
    case ProducerBlockReason::BACKEND_CAPACITY:
      snapshot.resources.producerBlock = PresentationResourceFacts::ProducerBlock::BACKEND_CAPACITY;
      break;
    case ProducerBlockReason::ADMISSION_CLOSED:
      snapshot.resources.producerBlock = PresentationResourceFacts::ProducerBlock::ADMISSION_CLOSED;
      break;
    case ProducerBlockReason::NONE:
      snapshot.resources.producerBlock = PresentationResourceFacts::ProducerBlock::NONE;
      break;
  }

  const auto adaptField = [](EFIELDSYNC field)
  {
    switch (field)
    {
      case FS_TOP:
        return PresentationField::TOP;
      case FS_BOT:
        return PresentationField::BOTTOM;
      case FS_NONE:
      default:
        return PresentationField::NONE;
    }
  };
  const auto adaptMethod = [](EPRESENTMETHOD method)
  {
    switch (method)
    {
      case PRESENT_METHOD_BLEND:
        return PresentationMethod::BLEND;
      case PRESENT_METHOD_BOB:
        return PresentationMethod::BOB;
      case PRESENT_METHOD_SINGLE:
      default:
        return PresentationMethod::SINGLE;
    }
  };
  const auto adaptFrame = [&](const PresentationFrame& frame)
  {
    PresentationUnit unit;
    unit.identity = frame.identity;
    unit.handle = frame.handle;
    unit.pts = frame.pts;
    unit.duration = frameDuration;
    unit.field = adaptField(frame.presentField);
    unit.method = adaptMethod(frame.presentMethod);
    switch (frame.request)
    {
      case PresentationRequestType::FRAME_ADVANCE:
        unit.oneShotIntent = PresentationOneShotIntent::FRAME_ADVANCE;
        break;
      case PresentationRequestType::RECOVERY:
        unit.oneShotIntent = PresentationOneShotIntent::RECOVERY;
        break;
      case PresentationRequestType::NORMAL:
        unit.oneShotIntent = PresentationOneShotIntent::NONE;
        break;
    }
    const bool slotCurrent = frame.handle.QueueIndexValid(m_QueueSize) &&
                             frame.handle.HasGeneration() &&
                             m_slots[frame.handle.index].presentation.has_value() &&
                             m_slots[frame.handle.index].presentation->handle == frame.handle;
    unit.observedGenerationCurrent = slotCurrent;
    return unit;
  };

  for (const RenderFrameHandle& handle : m_queued)
  {
    const auto* frame = FindSlotPresentationLocked(handle, RenderSlotState::QUEUED);
    if (!frame)
      return std::nullopt;
    snapshot.queue.emplace_back(adaptFrame(*frame));
  }

  // Only scheduler facts leave this locked observation region. Do not copy
  // the full source, policy and renderer-resource records to project them.
  if (const auto* current = FindSlotPresentationLocked(m_current, RenderSlotState::PRESENT_CURRENT))
    snapshot.current = adaptFrame(*current);

  if (const auto* past = FindSlotPresentationLocked(m_past, RenderSlotState::PRESENT_PAST))
    snapshot.past = adaptFrame(*past);

  return snapshot;
}

CRenderManager::SchedulerApplicationResult CRenderManager::ApplyValidatedSchedulerDecision(
    const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
    const KODI::VIDEO::PresentationDecision& decision,
    std::optional<AuthorityRevocationSnapshot>& revocation,
    std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>* publishedOutputCommand,
    OutputAuthorizationPublicationRoute* publicationRoute)
{
  using namespace KODI::VIDEO;

  if (publicationRoute)
    *publicationRoute = OutputAuthorizationPublicationRoute::NONE;

  // Serialize revalidation and every authoritative transition. FrameMove
  // normally owns this recursive lock already; other callers cannot race a
  // reservation, submission, flush, or completion into the apply region.
  std::unique_lock presentationLock(m_presentlock);

  const DVDClockTimingSnapshot clock = m_dvdClock.GetTimingSnapshot();
  PresentationTimingSample currentTiming;
  currentTiming.mediaTime = clock.mediaTime;
  currentTiming.absoluteTime = clock.absoluteTime;
  currentTiming.playbackSpeed = clock.playbackSpeed;
  currentTiming.direction =
      clock.playbackSpeed < 0.0 ? PresentationDirection::REVERSE : PresentationDirection::FORWARD;
  currentTiming.paused = clock.paused;
  currentTiming.timelineGeneration = clock.timelineGeneration;
  currentTiming.playbackStateGeneration = clock.playbackStateGeneration;
  currentTiming.displayLatency = snapshot.timing.DisplayLatency();
  currentTiming.vsyncAdjustment = clock.vsyncAdjustment;
  currentTiming.frameDuration = snapshot.timing.FrameDuration();
  currentTiming.lateFrameCount = m_lateframes;
  currentTiming.lateFrameHistory = m_lateframes;
  const PresentationPlaybackMode currentPlaybackMode = GetPlaybackModeLocked(clock);
  currentTiming.recovering = currentPlaybackMode == PresentationPlaybackMode::RECOVERY;

  if (ValidatePresentationTimingSnapshot(snapshot.timing, currentTiming) !=
      PresentationTimingValidity::CURRENT)
  {
    return SchedulerApplicationResult::STALE_TIMING;
  }

  if (snapshot.playback.mode != currentPlaybackMode)
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

  if (snapshot.queue.size() != m_queued.size())
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

  // An obsolete scheduler decision must never close admission or mutate a newer
  // lifecycle. Establish lifecycle authority before interpreting fail-closed
  // decision payloads.
  if (snapshot.lifecycle != m_schedulerLifecycle ||
      snapshot.observedLifecycleGeneration != m_schedulerLifecycleGeneration)
  {
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
  }

  const auto sameIdentity = [](const VideoPictureIdentity& left, const VideoPictureIdentity& right)
  {
    return left.epoch == right.epoch && left.sequence == right.sequence &&
           left.timelineGeneration == right.timelineGeneration;
  };
  const auto containsHandle =
      [](const std::vector<RenderFrameHandle>& handles, const RenderFrameHandle& candidate)
  { return std::find(handles.begin(), handles.end(), candidate) != handles.end(); };
  const auto requestMatches = [](PresentationRequestType request, PresentationOneShotIntent intent)
  {
    switch (request)
    {
      case PresentationRequestType::FRAME_ADVANCE:
        return intent == PresentationOneShotIntent::FRAME_ADVANCE;
      case PresentationRequestType::RECOVERY:
        return intent == PresentationOneShotIntent::RECOVERY;
      case PresentationRequestType::NORMAL:
        return intent == PresentationOneShotIntent::NONE;
    }
    return false;
  };
  const auto frameMatchesOwnership = [&](const PresentationUnit& unit, RenderSlotState state)
  {
    if (!unit.identity.IsPresentationAdmissible() ||
        !unit.handle.QueueIndexValid(m_QueueSize) || !unit.handle.HasGeneration())
    {
      return false;
    }

    const auto* frame = FindSlotPresentationLocked(unit.handle, state);
    return frame && sameIdentity(frame->identity, unit.identity) &&
           requestMatches(frame->request, unit.oneShotIntent);
  };
  const auto frameObservationIsCurrent = [&](const PresentationUnit& unit)
  {
    if (!unit.observedGenerationCurrent || !unit.handle.QueueIndexValid(m_QueueSize))
      return false;

    const auto* frame = FindSlotPresentationLocked(unit.handle, m_slots[unit.handle.index].state);
    return frame && sameIdentity(frame->identity, unit.identity);
  };
  const auto sameUnit = [&](const PresentationUnit& left, const PresentationUnit& right)
  {
    return left.handle == right.handle && sameIdentity(left.identity, right.identity);
  };
  const auto failMalformedStaleDecision = [&]()
  {
    CLog::LogF(LOGERROR,
               "malformed scheduler stale decision; closing presentation admission decision={} "
               "reason={}",
               static_cast<int>(decision.type), static_cast<int>(decision.reason));
    m_acceptingPresentations = false;
    SetSchedulerLifecycleLocked(PresentationLifecycleState::SHUTDOWN);
    m_presentevent.notifyAll();
    return SchedulerApplicationResult::TRANSITION_REJECTED;
  };

  const PresentationUnit* declaredStaleUnit = nullptr;
  if (decision.type == PresentationDecisionType::REJECT_STALE)
  {
    if (!decision.stale.has_value() || decision.selected.has_value() || !decision.skipped.empty() ||
        decision.stale->role == PresentationOwnershipRole::NONE)
    {
      return failMalformedStaleDecision();
    }

    switch (decision.stale->role)
    {
      case PresentationOwnershipRole::QUEUED:
      {
        const auto stale =
            std::find_if(snapshot.queue.begin(), snapshot.queue.end(),
                         [&](const PresentationUnit& unit)
                         { return sameUnit(unit, decision.stale->unit); });
        if (stale == snapshot.queue.end())
          return failMalformedStaleDecision();
        declaredStaleUnit = &*stale;
        break;
      }

      case PresentationOwnershipRole::CURRENT:
        if (!snapshot.current.has_value() ||
            !sameUnit(*snapshot.current, decision.stale->unit))
        {
          return failMalformedStaleDecision();
        }
        declaredStaleUnit = &*snapshot.current;
        break;

      case PresentationOwnershipRole::NONE:
        return failMalformedStaleDecision();
    }
  }
  else if (decision.stale.has_value())
  {
    return failMalformedStaleDecision();
  }

  const auto isDeclaredStaleUnit = [&](const PresentationUnit& unit)
  {
    return declaredStaleUnit != nullptr && sameUnit(unit, *declaredStaleUnit);
  };

  std::vector<RenderFrameHandle> authoritativeHandles;
  authoritativeHandles.reserve(snapshot.queue.size() + 2);
  for (size_t index = 0; index < snapshot.queue.size(); ++index)
  {
    const PresentationUnit& unit = snapshot.queue[index];
    if (unit.handle != m_queued[index] || containsHandle(authoritativeHandles, unit.handle))
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

    if (!frameMatchesOwnership(unit, RenderSlotState::QUEUED))
      return SchedulerApplicationResult::STALE_HANDLE;
    if (!isDeclaredStaleUnit(unit) && !frameObservationIsCurrent(unit))
      return SchedulerApplicationResult::STALE_HANDLE;
    authoritativeHandles.emplace_back(unit.handle);
  }

  const RenderFrameHandle snapshotCurrent = snapshot.current.has_value()
                                                ? snapshot.current->handle
                                                : RenderFrameHandle::ReservedPresentation();
  const RenderFrameHandle snapshotPast =
      snapshot.past.has_value() ? snapshot.past->handle : RenderFrameHandle{};
  if (snapshotCurrent != m_current || snapshotPast != m_past)
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

  if (snapshot.current.has_value())
  {
    if (containsHandle(authoritativeHandles, snapshot.current->handle) ||
        !frameMatchesOwnership(*snapshot.current, RenderSlotState::PRESENT_CURRENT) ||
        (!isDeclaredStaleUnit(*snapshot.current) &&
         !frameObservationIsCurrent(*snapshot.current)))
    {
      return SchedulerApplicationResult::STALE_HANDLE;
    }
    authoritativeHandles.emplace_back(snapshot.current->handle);
  }

  if (snapshot.past.has_value())
  {
    if (containsHandle(authoritativeHandles, snapshot.past->handle) ||
        !frameMatchesOwnership(*snapshot.past, RenderSlotState::PRESENT_PAST) ||
        !frameObservationIsCurrent(*snapshot.past))
    {
      return SchedulerApplicationResult::STALE_HANDLE;
    }
    authoritativeHandles.emplace_back(snapshot.past->handle);
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (slot.state != RenderSlotState::QUEUED && slot.state != RenderSlotState::PRESENT_CURRENT &&
        slot.state != RenderSlotState::PRESENT_PAST)
    {
      continue;
    }

    if (!slot.presentation.has_value() ||
        !containsHandle(authoritativeHandles, slot.presentation->handle))
    {
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
    }
  }

  if (decision.type == PresentationDecisionType::REJECT_STALE)
  {
    if (declaredStaleUnit == nullptr)
      return failMalformedStaleDecision();

    bool reasonMatches = false;
    switch (decision.reason)
    {
      case PresentationDecisionReason::SUPERSEDED:
        reasonMatches = !declaredStaleUnit->observedGenerationCurrent;
        break;

      case PresentationDecisionReason::STALE_TIMELINE:
        reasonMatches =
            declaredStaleUnit->identity.timelineGeneration != snapshot.timing.TimelineGeneration();
        break;

      case PresentationDecisionReason::RECOVERY_BOUNDARY:
        reasonMatches =
            decision.stale->role == PresentationOwnershipRole::QUEUED &&
            snapshot.playback.mode == PresentationPlaybackMode::RECOVERY &&
            snapshot.playback.recoveryBoundaryPts.has_value() &&
            declaredStaleUnit->pts < *snapshot.playback.recoveryBoundaryPts;
        break;

      default:
        break;
    }

    if (!reasonMatches)
      return failMalformedStaleDecision();
  }

  const bool actionableDecision = decision.type == PresentationDecisionType::PRESENT ||
                                  decision.type == PresentationDecisionType::SKIP;
  if ((decision.type == PresentationDecisionType::PRESENT && !decision.skipped.empty()) ||
      (decision.type == PresentationDecisionType::SKIP && decision.skipped.empty()) ||
      (!actionableDecision && !decision.skipped.empty()))
  {
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
  }
  if (actionableDecision)
  {
    if (!decision.selected.has_value())
      return SchedulerApplicationResult::TRANSITION_REJECTED;

    const auto snapshotSelected =
        std::find_if(snapshot.queue.begin(), snapshot.queue.end(), [&](const PresentationUnit& unit)
                     { return unit.handle == decision.selected->handle; });
    if (snapshotSelected == snapshot.queue.end() ||
        !sameIdentity(snapshotSelected->identity, decision.selected->identity))
    {
      return SchedulerApplicationResult::STALE_HANDLE;
    }
  }
  else if (decision.type == PresentationDecisionType::WAIT)
  {
    if (!decision.selected.has_value() || snapshot.queue.empty() ||
        decision.selected->handle != snapshot.queue.front().handle ||
        !sameIdentity(decision.selected->identity, snapshot.queue.front().identity))
    {
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
    }
  }
  else if (decision.type == PresentationDecisionType::HOLD_CURRENT)
  {
    if (decision.selected.has_value() != snapshot.current.has_value() ||
        (decision.selected.has_value() &&
         (decision.selected->handle != snapshot.current->handle ||
          !sameIdentity(decision.selected->identity, snapshot.current->identity))))
    {
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
    }
  }

  if (decision.skipped.size() > m_queued.size())
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

  for (size_t index = 0; index < decision.skipped.size(); ++index)
  {
    const RenderFrameHandle& skippedHandle = decision.skipped[index];
    if (m_queued[index] != skippedHandle ||
        std::find(decision.skipped.begin(), decision.skipped.begin() + index, skippedHandle) !=
            decision.skipped.begin() + index ||
        (decision.selected.has_value() && decision.selected->handle == skippedHandle))
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
  }

  if (decision.selected.has_value() &&
      (decision.skipped.size() >= m_queued.size() ||
       m_queued[decision.skipped.size()] != decision.selected->handle))
  {
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;
  }

  if (decision.type == PresentationDecisionType::REJECT_STALE)
  {
    const RenderFrameHandle staleHandle = declaredStaleUnit->handle;

    switch (decision.stale->role)
    {
      case PresentationOwnershipRole::QUEUED:
      {
        const auto queued =
            std::find(m_queued.begin(), m_queued.end(), staleHandle);
        if (queued == m_queued.end())
          return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

        const auto stale = GetSlotPresentation(staleHandle, RenderSlotState::QUEUED);
        if (!stale.has_value())
          return SchedulerApplicationResult::STALE_HANDLE;

        if (!sameIdentity(stale->identity, declaredStaleUnit->identity))
          return SchedulerApplicationResult::STALE_HANDLE;

        if (!RetirePresentationFrame(*stale, RendererRetirementReason::SCHEDULER_DROPPED))
          return SchedulerApplicationResult::TRANSITION_REJECTED;

        break;
      }

      case PresentationOwnershipRole::CURRENT:
      {
        if (m_current != staleHandle)
          return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

        const auto stale = GetSlotPresentation(staleHandle, RenderSlotState::PRESENT_CURRENT);
        if (!stale.has_value())
          return SchedulerApplicationResult::STALE_HANDLE;

        if (!sameIdentity(stale->identity, declaredStaleUnit->identity))
          return SchedulerApplicationResult::STALE_HANDLE;

        revocation = BeginAuthorityRevocationLocked(
            {KODI::VIDEO::VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST,
             KODI::VIDEO::VideoAuthorityRevocationScope::PRESENTATION |
                 KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
                 KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
                 KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION});
        if (!revocation ||
            !RetirePresentationFrame(*stale, RendererRetirementReason::SCHEDULER_DROPPED))
          return SchedulerApplicationResult::TRANSITION_REJECTED;
        m_presentstep = PRESENT_IDLE;
        SnapshotRendererRetirementWorkLocked(*revocation,
                                             RendererRetirementReason::SCHEDULER_DROPPED);
        FinalizeAuthorityRevocationLocked(*revocation);
        break;
      }

      case PresentationOwnershipRole::NONE:
        return failMalformedStaleDecision();
    }

    if (!ValidateOwnershipState("scheduler stale disposal", &revocation))
      return SchedulerApplicationResult::TRANSITION_REJECTED;

    if (m_playerPort)
    {
      m_playerPort->UpdateRenderBuffers(
          m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
          CountSlots(RenderSlotState::FREE));
    }

    m_presentevent.notifyAll();
    return SchedulerApplicationResult::APPLIED;
  }

  if (decision.type == PresentationDecisionType::INVALID_INPUT ||
      decision.type == PresentationDecisionType::BLOCKED_RESOURCE)
  {
    return SchedulerApplicationResult::NO_ACTION;
  }

  const auto applyClockCorrection = [&]()
  {
    if (decision.clockCorrection.type == ClockCorrectionType::ADJUST)
      m_dvdClock.SetVsyncAdjust(decision.clockCorrection.targetMediaTime);
    else if (decision.clockCorrection.type == ClockCorrectionType::DISCONTINUITY)
      m_dvdClock.Discontinuity(decision.clockCorrection.targetMediaTime);
  };

  const bool ordinaryDueSelection =
      decision.type == PresentationDecisionType::PRESENT &&
      decision.reason == PresentationDecisionReason::DUE && decision.selected.has_value() &&
      decision.skipped.empty();
  // An ordinary early/empty scheduler observation does not supersede a
  // retained native output. The same exact predecessor can also survive an
  // ordinary near-due selection without creating a second PAST slot.
  const bool ordinaryNonRevokingDecision =
      snapshot.lifecycle == PresentationLifecycleState::RUNNING &&
      snapshot.playback.mode == PresentationPlaybackMode::NORMAL_FORWARD &&
      !snapshot.timing.HasDiscontinuity() && !snapshot.timing.IsRecovering() &&
      ((decision.type == PresentationDecisionType::WAIT &&
        decision.reason == PresentationDecisionReason::EARLY) ||
       (decision.type == PresentationDecisionType::REQUEST_BUFFER &&
        decision.reason == PresentationDecisionReason::STARVATION) ||
       (decision.type == PresentationDecisionType::PRESENT &&
        decision.reason == PresentationDecisionReason::NEAR_DUE &&
        decision.selected.has_value() && decision.skipped.empty()));
  bool hadPast = false;
  bool preservedPastForOutput = false;
  if (m_past.HasGeneration())
  {
    const PresentationFrame past = GetPastPresentation();
    hadPast = true;
    preservedPastForOutput =
        (ordinaryDueSelection ||
         (ordinaryNonRevokingDecision && past.presentMethod == PRESENT_METHOD_SINGLE)) &&
        IsExactUnpresentedOutputPredecessorLocked(past, RenderSlotState::PRESENT_PAST);
    // A native-accepted predecessor already has independent attempt/feedback ownership.
    // On an ordinary due selection, let its scheduler retention slot pass to the exact
    // unpresented CURRENT instead of retiring that source just because feedback for PAST
    // has not arrived yet. This neither completes nor cancels the native attempt.
    if (preservedPastForOutput && ordinaryDueSelection &&
        snapshot.lifecycle == PresentationLifecycleState::RUNNING &&
        snapshot.playback.mode == PresentationPlaybackMode::NORMAL_FORWARD &&
        !snapshot.timing.HasDiscontinuity() && !snapshot.timing.IsRecovering() &&
        past.presentMethod == PRESENT_METHOD_SINGLE &&
        past.request == PresentationRequestType::NORMAL && !past.selectedFieldSample &&
        !past.selectedFieldOutputOperation && !past.candidateFrameExecutionAuthorization &&
        past.presentationPermit && past.workTicket &&
        m_videoNativeSubmissionFrontier == past.workTicket)
    {
      const auto previous = GetCurrentPresentation();
      const auto& permit = *past.presentationPermit;
      const auto record = m_videoPresentationPermits.find(permit.identity.value);
      if (previous.presentMethod == PRESENT_METHOD_SINGLE &&
          previous.request == PresentationRequestType::NORMAL && !previous.selectedFieldSample &&
          !previous.selectedFieldOutputOperation && !previous.candidateFrameExecutionAuthorization &&
          IsExactUnpresentedOutputPredecessorLocked(previous, RenderSlotState::PRESENT_CURRENT) &&
          previous.workTicket &&
          permit.identity.authorityGeneration == m_videoPresentationPermitAuthorityGeneration &&
          permit.workTicket == *past.workTicket && !permit.output.fieldOutputOperation &&
          !permit.outputRetentionLeaseIdentity && record != m_videoPresentationPermits.end() &&
          record->second.permit == permit &&
          record->second.state == KODI::VIDEO::VideoPresentationPermitState::SUBMITTED &&
          record->second.nativeAttempt.IsValid())
      {
        const auto& a = *past.workTicket;
        const auto& b = *previous.workTicket;
        if (IsOrderedPresentationWorkLineage(a, b) && HasSamePresentationWorkPolicy(a, b))
        {
          preservedPastForOutput = false;
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "FRAMEOWNER native-submitted past handoff old={}:{}:{} ticket={} feedback={} "
              "next={}:{}:{} ticket={}",
              a.source.epoch, a.source.sequence, a.source.timelineGeneration, a.identity.value,
              permit.feedbackId, b.source.epoch, b.source.sequence, b.source.timelineGeneration,
              b.identity.value);
        }
      }
    }
    // G2-SW07b: age is necessary, not sufficient. Transfer the existing PAST
    // slot only to the exact CURRENT with a completed, presentable publication.
    // Producer completion alone permits repeated handoffs before native issue.
    // Do not revoke live issue authority or bypass final output checks.
    if (preservedPastForOutput && ordinaryDueSelection &&
        snapshot.lifecycle == PresentationLifecycleState::RUNNING &&
        snapshot.playback.mode == PresentationPlaybackMode::NORMAL_FORWARD &&
        !snapshot.timing.HasDiscontinuity() && !snapshot.timing.IsRecovering() &&
        decision.clockCorrection.type != ClockCorrectionType::DISCONTINUITY &&
        m_acceptingPresentations && !m_admissionClosurePendingRevocation &&
        !m_ownershipInvariantFailed && !m_bTriggerUpdateResolution &&
        !m_processingReexecutionRequested.load() && IsOrdinaryHdr10CadenceFrame(&past) &&
        past.workTicket && m_videoNativeSubmissionFrontier != past.workTicket)
    {
      const auto previous = GetCurrentPresentation();
      const auto* next = FindSlotPresentationLocked(decision.selected->handle, RenderSlotState::QUEUED);
      const auto ordinaryUnissued = [this](const PresentationFrame& frame) {
        if (!IsOrdinaryHdr10CadenceFrame(&frame) || !frame.workTicket || frame.presentationPermit ||
            frame.candidateFrameExecutionAuthorization || frame.successorWorkTicket ||
            frame.selectedFieldSample || frame.selectedFieldOutputOperation ||
            !m_slots[frame.handle.index].candidateInputRetentionLease.expired())
          return false;
        const auto& ticket = *frame.workTicket;
        return std::none_of(m_videoPresentationPermits.begin(), m_videoPresentationPermits.end(),
                            [&ticket](const auto& entry) { return entry.second.permit.workTicket == ticket; }) &&
               std::none_of(m_videoPresentationOutputRetentionLeases.begin(),
                            m_videoPresentationOutputRetentionLeases.end(),
                            [&ticket](const auto& entry) {
                              const auto token = entry.second.lock();
                              return token && token->workTicket == ticket &&
                                     token->state != VideoPresentationOutputRetentionLeaseState::CONSUMED;
                            });
      };
      const auto sameLineage = [](const VideoPresentationWorkTicket& a,
                                  const VideoPresentationWorkTicket& b) {
        return a.identity.authorityGeneration == b.identity.authorityGeneration &&
               a.schedulerLifecycleGeneration == b.schedulerLifecycleGeneration &&
               IsOrderedPresentationWorkLineage(a, b) && HasSamePresentationWorkPolicy(a, b);
      };
      // Use the fresh media clock, not the speculative display/selection lead.
      // Keep the scheduler's normal due bound for the successor. Two periods of
      // the slower display cadence or incoming PTS cadence are a conservative initial
      // media-age policy, not a GPU wait timeout or a new completion authority.
      const double period = snapshot.timing.FrameDuration();
      const double mediaNow = clock.mediaTime +
          DVD_MSEC_TO_TIME(m_latencyTweak - static_cast<double>(m_videoDelay.load()));
      const double selectionTime = snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency();
      if (IsExactUnpresentedOutputPredecessorLocked(previous, RenderSlotState::PRESENT_CURRENT) &&
          ordinaryUnissued(past) && ordinaryUnissued(previous) &&
          IsOrdinaryHdr10CadenceFrame(next) && next->workTicket && !next->workTicketRevoked &&
          !next->candidateFrameExecutionAuthorization && !next->successorWorkTicket &&
          IsVideoPresentationWorkAuthorityCurrentLocked(*next->workTicket) &&
          next->workTicket->source == next->identity && next->workTicket->handle == next->handle &&
          next->workTicket->rendererPolicyGeneration == next->colorPolicy.rendererGeneration &&
          next->workTicket->displayPolicyGeneration == next->colorPolicy.displayGeneration &&
          next->workTicket->settingsPolicyGeneration == next->colorPolicy.settingsGeneration &&
          sameLineage(*past.workTicket, *previous.workTicket) &&
          sameLineage(*previous.workTicket, *next->workTicket) &&
          std::isfinite(period) && period > 0.0 && std::isfinite(mediaNow) &&
          std::isfinite(selectionTime) && std::isfinite(past.pts) && std::isfinite(previous.pts) &&
          std::isfinite(next->pts) && past.pts != DVD_NOPTS_VALUE && previous.pts != DVD_NOPTS_VALUE &&
          next->pts != DVD_NOPTS_VALUE && past.pts < previous.pts && previous.pts < next->pts &&
          std::isfinite(next->pts - previous.pts) &&
          mediaNow - past.pts >= 2.0 * std::max(period, next->pts - previous.pts) &&
          previous.pts <= selectionTime)
      {
        const auto* winSystem = CServiceBroker::GetWinSystem();
        const auto output = winSystem
                                ? winSystem->ObserveExactPresentableVideoOutputForRetentionHandoff(
                                      this, *previous.workTicket)
                                : std::nullopt;
        // Validate the backend observation under the existing scheduler lock;
        // a completed output is still not a native presentation permit.
        const bool presentable = output &&
            GetVideoPresentationOutputDispositionLocked(*previous.workTicket, *output).state ==
                VideoPresentationEligibilityState::ELIGIBLE;
        if (presentable)
          preservedPastForOutput = false;
        if (KODI::UTILS::CAUSAL::Enabled())
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
              "G2-SW07B RETAINED_PAST_HANDOFF result={} past={}:{}:{} pastTicket={} "
              "successor={}:{}:{} successorTicket={} ageMs={:.3f} periodMs={:.3f} "
              "expiryMs={:.3f} outputPublication={}",
              presentable ? "presentable_handoff" : "successor_not_presentable",
              past.identity.epoch, past.identity.sequence, past.identity.timelineGeneration,
              past.workTicket->identity.value, previous.identity.epoch, previous.identity.sequence,
              previous.identity.timelineGeneration, previous.workTicket->identity.value,
              (mediaNow - past.pts) / 1000.0, period / 1000.0,
              2.0 * std::max(period, next->pts - previous.pts) / 1000.0,
              output ? output->publicationGeneration : 0);
      }
    }
    if (!preservedPastForOutput &&
        (!past.handle.HasGeneration() ||
         !RetirePresentationFrame(past, RendererRetirementReason::PRESENTATION_SUPERSEDED)))
      return SchedulerApplicationResult::TRANSITION_REJECTED;
  }

  if (decision.type == PresentationDecisionType::WAIT ||
      decision.type == PresentationDecisionType::REQUEST_BUFFER ||
      decision.type == PresentationDecisionType::HOLD_CURRENT)
  {
    applyClockCorrection();
    return SchedulerApplicationResult::NO_ACTION;
  }

  if (!decision.selected.has_value())
    return SchedulerApplicationResult::TRANSITION_REJECTED;

  for (const RenderFrameHandle& skippedHandle : decision.skipped)
  {
    if (m_queued.empty() || m_queued.front() != skippedHandle)
      return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

    const auto skipped = GetSlotPresentation(skippedHandle, RenderSlotState::QUEUED);
    if (!skipped.has_value())
      return SchedulerApplicationResult::STALE_HANDLE;

    const PresentationFrame previousPast = GetPastPresentation();
    if (!RetainSkippedQueuedFrame(previousPast, *skipped,
                                  RenderSlotTransitionReason::RETAIN_SKIPPED_LATE_FRAME))
    {
      return SchedulerApplicationResult::TRANSITION_REJECTED;
    }

    if (previousPast.handle.HasGeneration())
      ++m_QueueSkip;
  }

  if (m_queued.empty() || m_queued.front() != decision.selected->handle)
    return SchedulerApplicationResult::STALE_PRESENTATION_STATE;

  const auto selected = GetSlotPresentation(decision.selected->handle, RenderSlotState::QUEUED);
  if (!selected.has_value())
    return SchedulerApplicationResult::STALE_HANDLE;

  const PresentationFrame previous = GetCurrentPresentation();
  const bool hasCurrent = previous.handle.HasGeneration();
  bool transitioned = false;
  if (decision.reason == PresentationDecisionReason::NEAR_DUE && !hadPast)
  {
    transitioned =
        hasCurrent ? RetainCurrentAndPresentQueued(
                         previous, *selected, RenderSlotTransitionReason::RETAIN_CURRENT_NEAR_DUE)
                   : ReplaceCurrentWithQueued(previous, *selected,
                                              RenderSlotTransitionReason::SELECT_FIRST_NEAR_DUE);
  }
  else if (ordinaryDueSelection && hasCurrent && !preservedPastForOutput &&
           IsExactUnpresentedOutputPredecessorLocked(previous, RenderSlotState::PRESENT_CURRENT))
  {
    transitioned = RetainCurrentAndPresentQueued(
        previous, *selected, RenderSlotTransitionReason::RETAIN_CURRENT_OUTPUT_PENDING);
  }
  else
  {
    transitioned =
        ReplaceCurrentWithQueued(previous, *selected, RenderSlotTransitionReason::SELECT_DUE_FRAME);
  }

  if (!transitioned)
    return SchedulerApplicationResult::TRANSITION_REJECTED;

  if (decision.reason == PresentationDecisionReason::NEAR_DUE)
  {
    m_lateframes = 0;
    m_presentpts = selected->pts - snapshot.timing.DisplayLatency() -
                   snapshot.timing.FrameDuration() / 2.0;
  }
  else
  {
    const int lateframes = static_cast<int>(
        (snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency() - selected->pts) *
        static_cast<double>(m_fps / DVD_TIME_BASE));
    m_lateframes = lateframes ? m_lateframes + lateframes : 0;
    m_presentpts = selected->pts - snapshot.timing.DisplayLatency();
  }

  m_presentstep = PRESENT_FLIP;
  ++m_presentFlipCount;
  // Clock correction is an owner action and currently has no failure result.
  // Keep the selected frame's one-shot request queued until that action has
  // completed, then consume it by removing exactly this generation.
  applyClockCorrection();

  // Candidate execution and physical output authority are separate.
  // A same-contract native SDR or PQ geometry successor must obtain its correlation
  // through candidate-specific producer preparation, not through the
  // scheduler's ordinary predecessor output command.
  const auto selectedCurrent = GetCurrentPresentation();
  const bool deferOrdinaryGeometryCandidateCommand = [&]()
  {
    const auto& frame = selectedCurrent;
    const auto& authorization = frame.candidateFrameExecutionAuthorization;
    const auto& ticket = frame.workTicket;

    if (frame.handle != selected->handle ||
        frame.identity != selected->identity ||
        !authorization || !authorization->IsValid() ||
        !ticket || !ticket->IsValid() || frame.workTicketRevoked ||
        authorization->frameIdentity != frame.identity ||
        authorization->frameHandle != frame.handle ||
        ticket->source != frame.identity ||
        ticket->handle != frame.handle ||
        ticket->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
        ticket->schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
        ticket->timelineGeneration != currentTiming.timelineGeneration)
      return false;

    const auto& binding = authorization->executionBinding;
    const auto scope = m_outputPreparationAuthority.CandidateScope();

    if (!scope ||
        !HasSameCandidateOutputEnvironment(authorization->candidateScope, *scope) ||
        scope->sourceIdentity.epoch != frame.identity.epoch ||
        scope->sourceIdentity.timelineGeneration != frame.identity.timelineGeneration ||
        authorization->candidateScope.intentGeneration > scope->intentGeneration ||
        !((scope->desiredOutputState.encoding == OutputEncoding::PQ_BT2020 &&
           scope->desiredOutputState.mode == VideoOutputMode::HDR_PQ &&
           frame.colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
           frame.colorPolicy.desiredOutput.mode == VideoOutputMode::HDR_PQ) ||
          (scope->desiredOutputState.encoding == OutputEncoding::SDR_BT709 &&
           scope->desiredOutputState.mode == VideoOutputMode::SDR &&
           frame.colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
           frame.colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
           scope->imageDescriptionResourceGeneration == 0)) ||
        binding.owner.value != ticket->runtimeOwnerIdentity ||
        binding.runtimeGeneration != ticket->runtimeGeneration ||
        binding.executionContextGeneration != ticket->executionContextGeneration ||
        binding.presentationGeneration.value != ticket->presentationTargetGeneration ||
        binding.presentationIdentity != ticket->presentationTargetIdentity ||
        binding.outputPolicy.authorityIdentity != ticket->outputPolicyAuthorityIdentity ||
        binding.outputPolicy.generation != ticket->outputPolicyGeneration)
      return false;

    const auto targets = m_presentationTargetAuthority.Snapshot();

    return targets.active && targets.preparing && !targets.retiring &&
           targets.active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
           targets.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
           targets.preparing->generation == scope->presentationGeneration &&
           targets.preparing->identity == scope->presentationIdentity &&
           targets.active->generation.value < targets.preparing->generation.value &&
           targets.active->identity.surface == targets.preparing->identity.surface &&
           targets.active->identity.drawable != targets.preparing->identity.drawable &&
           targets.active->identity.output == targets.preparing->identity.output &&
           targets.active->identity.formatAlpha == targets.preparing->identity.formatAlpha;
  }();

  if (deferOrdinaryGeometryCandidateCommand)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-OUTPUT-AUTHORITY command=DEFERRED reason={} "
        "source={}:{}:{} owner={} target={}",
        selectedCurrent.colorPolicy.desiredOutput.encoding == OutputEncoding::PQ_BT2020
            ? "EXACT_PQ_GEOMETRY_CANDIDATE"
            : "EXACT_SDR_GEOMETRY_CANDIDATE",
        selectedCurrent.identity.epoch, selectedCurrent.identity.sequence,
        selectedCurrent.identity.timelineGeneration,
        selectedCurrent.workTicket->runtimeOwnerIdentity,
        selectedCurrent.workTicket->presentationTargetGeneration);
  }
  else if (const auto command =
          BuildCurrentOutputAuthorizationCommandLocked(*selected, currentTiming.timelineGeneration))
  {
    const auto stable = GetStableOutputAuthorizationCommandLocked();
    const bool preparationNotReady = stable && stable->preparation && !command->preparation &&
        HasSameQualifiedOutputPolicyContract(stable->policy, command->policy);
    if (preparationNotReady)
    {
      const auto environment = command->policy.outputEnvironment
                                   ? command->policy.outputEnvironment->Identity()
                                   : KODI::VIDEO::OutputEnvironmentIdentity{};
      const std::array<uint64_t, 7> key{
          stable->mailboxGeneration, stable->qualificationGeneration,
          command->policy.rendererGeneration, command->policy.displayGeneration,
          command->policy.settingsGeneration, environment.displayGeneration,
          environment.settingsGeneration};
      if (m_lastTransientOutputPreparationWait != key)
      {
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
            KODI::UTILS::FlightEvent::DEFER, StableOutputDifferenceCode("ADAPTER_PREPARATION_PRESENCE"),
            6,
            {stable->authorization.identity.epoch, stable->authorization.identity.sequence,
             stable->authorization.identity.timelineGeneration,
             command->authorization.identity.epoch, command->authorization.identity.sequence,
             command->authorization.identity.timelineGeneration, stable->mailboxGeneration,
             stable->qualificationGeneration, command->policy.rendererGeneration,
             command->policy.displayGeneration, command->policy.settingsGeneration,
             environment.displayGeneration});
        CLog::Log(LOGDEBUG,
                  "OUTPUT-AUTHORITY-COMPARE result=DEFERRED "
                  "reason=FRAME_PREPARATION_NOT_READY previousSource={}:{}:{} "
                  "candidateSource={}:{}:{} stableMailbox={} stableQualification={} "
                  "rendererGeneration={} displayGeneration={} settingsGeneration={} "
                  "outputEnvironment={}:{}",
                  stable->authorization.identity.epoch, stable->authorization.identity.sequence,
                  stable->authorization.identity.timelineGeneration,
                  command->authorization.identity.epoch, command->authorization.identity.sequence,
                  command->authorization.identity.timelineGeneration, stable->mailboxGeneration,
                  stable->qualificationGeneration, command->policy.rendererGeneration,
                  command->policy.displayGeneration, command->policy.settingsGeneration,
                  environment.displayGeneration, environment.settingsGeneration);
        m_lastTransientOutputPreparationWait = key;
      }
    }
    else
      m_lastTransientOutputPreparationWait.reset();

    // While a source-scoped VIDEO_GUI successor owns the exact PREPARING PTA lease, ordinary
    // frame advancement still describes the physical predecessor. Its per-frame metadata
    // resource generation can differ from the candidate's prepared resource even though the
    // requested output policy and the physical ACTIVE lease have not changed. Do not let that
    // predecessor command revoke the staged candidate before the output authority can classify
    // it as routine progression. The exact PREPARING target remains required below; this does
    // not make either target interchangeable or transfer presentation authority.
    bool routinePredecessorDuringCandidateSuccessor{false};
    if (stable && stable->candidatePreparationScope && stable->authorization.targetUse &&
        command->authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
        !command->candidatePreparationScope &&
        stable->authorization.identity.epoch == command->authorization.identity.epoch &&
        stable->authorization.identity.timelineGeneration ==
            command->authorization.identity.timelineGeneration &&
        command->authorization.identity.sequence > stable->authorization.identity.sequence &&
        HasSameQualifiedOutputPolicyContract(stable->policy, command->policy))
    {
      const auto targetState = m_presentationTargetAuthority.Snapshot();
      const PresentationTargetUseCorrelation candidateTarget{
          stable->candidatePreparationScope->presentationGeneration,
          stable->candidatePreparationScope->presentationIdentity};
      const std::optional<PresentationTargetUseCorrelation> activeTarget =
          targetState.active
              ? std::optional{PresentationTargetUseCorrelation{targetState.active->generation,
                                                               targetState.active->identity}}
              : std::nullopt;
      const std::optional<PresentationTargetUseCorrelation> preparingTarget =
          targetState.preparing
              ? std::optional{PresentationTargetUseCorrelation{targetState.preparing->generation,
                                                               targetState.preparing->identity}}
              : std::nullopt;
      const bool incomingUsesPredecessorTarget =
          !command->authorization.targetUse ||
          (activeTarget && command->authorization.targetUse == activeTarget);
      const bool candidateTargetsMatchPta = candidateTarget.IsValid() && preparingTarget &&
          *preparingTarget == candidateTarget &&
          stable->authorization.targetUse == preparingTarget && activeTarget &&
          *activeTarget != candidateTarget;
      if (incomingUsesPredecessorTarget && candidateTargetsMatchPta)
      {
        std::unique_lock authorityLock(m_outputAuthorityMutex);
        const auto currentCandidate = m_outputAuthority.CurrentCommand();
        const auto activeOutput = m_outputAuthority.Coordinator().GetActive();
        const auto pendingOutput = m_outputAuthority.Coordinator().GetPending();
        const auto currentCandidateCorrelation =
            pendingOutput
                ? m_outputAuthority.Coordinator().Correlate(
                      pendingOutput->transitionGeneration)
                : std::nullopt;
        const bool exactCommittedCandidate = currentCandidate && pendingOutput &&
            currentCandidateCorrelation && currentCandidateCorrelation->IsValid() &&
            currentCandidate->mailboxGeneration == stable->mailboxGeneration &&
            currentCandidate->qualificationGeneration == stable->qualificationGeneration &&
            currentCandidate->authorization.identity == stable->authorization.identity &&
            currentCandidate->authorization.targetUse == stable->authorization.targetUse &&
            currentCandidate->candidatePreparationScope == stable->candidatePreparationScope &&
            pendingOutput->authorization.identity == stable->authorization.identity &&
            pendingOutput->authorization.targetUse == stable->authorization.targetUse &&
            pendingOutput->contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
            pendingOutput->contracts.videoRenderTargetRequired &&
            (pendingOutput->state == PendingOutputState::REQUESTED ||
             pendingOutput->state == PendingOutputState::READY) &&
            activeOutput && activeTarget &&
            activeOutput->authorization.targetUse == activeTarget;
        routinePredecessorDuringCandidateSuccessor = exactCommittedCandidate;
      }
    }

    if (stable && (HasSameStableOutputAuthority(*stable, *command) ||
                   routinePredecessorDuringCandidateSuccessor))
    {
      // The selected frame remains independently current and exact for
      // renderer/RPU execution. It does not require a new physical output
      // lifetime merely because its picture identity advanced. A newer
      // immutable command that enriches the stable adapter/GUI tuple must
      // nevertheless traverse the platform handoff. The platform can adopt
      // it against the current physical surface without replacing that
      // surface.
      if (!routinePredecessorDuringCandidateSuccessor &&
          RequiresStableOutputAuthorityUpdate(*stable, *command))
      {
        auto update = *command;
        update.authorization = stable->authorization;
        if (update.guiPreparation)
        {
          update.guiPreparation =
              BuildGuiCompositePreparationRequest(update.authorization, update.policy);
          if (!update.guiPreparation)
            return SchedulerApplicationResult::TRANSITION_REJECTED;
        }
        if (publishedOutputCommand)
          *publishedOutputCommand = PublishOutputAuthorizationCommandAndCopyLocked(update);
        else
          static_cast<void>(PublishOutputAuthorizationCommandLocked(update));
        if (publicationRoute)
          *publicationRoute = OutputAuthorizationPublicationRoute::PHYSICAL_HANDOFF;
      }
    }
    else
    {
      if (stable)
      {
        const char* difference = FirstStableOutputAuthorityDifference(*stable, *command);
        const auto stableDifferenceCode = StableOutputDifferenceCode(difference);
        const auto previousEnvironment = stable->policy.outputEnvironment
                                             ? stable->policy.outputEnvironment->Identity()
                                             : KODI::VIDEO::OutputEnvironmentIdentity{};
        const auto candidateEnvironment = command->policy.outputEnvironment
                                              ? command->policy.outputEnvironment->Identity()
                                              : KODI::VIDEO::OutputEnvironmentIdentity{};
        const auto previousPreparation = stable->preparation;
        const auto candidatePreparation = command->preparation;
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
            KODI::UTILS::FlightEvent::REVOKE, stableDifferenceCode, 1,
            {stable->authorization.identity.epoch, stable->authorization.identity.sequence,
             stable->authorization.identity.timelineGeneration,
             command->authorization.identity.epoch, command->authorization.identity.sequence,
             command->authorization.identity.timelineGeneration, stable->mailboxGeneration,
             command->mailboxGeneration,
             previousPreparation ? previousPreparation->target.generation : 0,
             candidatePreparation ? candidatePreparation->target.generation : 0,
             stable->qualificationGeneration, command->qualificationGeneration});
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
            KODI::UTILS::FlightEvent::STATE, stableDifferenceCode, 2,
            {stable->policy.rendererGeneration, command->policy.rendererGeneration,
             stable->policy.displayGeneration, command->policy.displayGeneration,
             stable->policy.settingsGeneration, command->policy.settingsGeneration,
             static_cast<uint64_t>(stable->policy.execution),
             static_cast<uint64_t>(command->policy.execution),
             previousEnvironment.displayGeneration, candidateEnvironment.displayGeneration,
             previousEnvironment.settingsGeneration, candidateEnvironment.settingsGeneration});
        if (previousPreparation && candidatePreparation)
        {
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::OUTPUT_ENVIRONMENT,
              KODI::UTILS::FlightEvent::STATE, stableDifferenceCode, 3,
              {previousPreparation->surface.generation, candidatePreparation->surface.generation,
               previousPreparation->metadata.generation, candidatePreparation->metadata.generation,
               previousPreparation->metadata.preparedResourceGeneration,
               candidatePreparation->metadata.preparedResourceGeneration,
               previousPreparation->target.generation, candidatePreparation->target.generation,
               previousPreparation->target.executionContextGeneration,
               candidatePreparation->target.executionContextGeneration,
               stable->preparation ? 1u : 0u, command->preparation ? 1u : 0u});
        }
        CLog::LogF(difference == std::string_view{"ADAPTER_PREPARATION_PRESENCE"} ? LOGDEBUG
                                                                                  : LOGINFO,
                   "OUTPUT-AUTHORITY-COMPARE result=DIFFERENT first={} "
                   "previousSource={}:{}:{} candidateSource={}:{}:{} "
                   "previousMailbox={} candidateMailbox={} previousTargetGeneration={} "
                   "candidateTargetGeneration={} previousHandle={} candidateHandle={} "
                   "schedulerGeneration={} classification={} revokeCaller={} "
                   "previousAdapter={} candidateAdapter={} previousAdapterTarget={} candidateAdapterTarget={} "
                   "previousAdapterContext={} candidateAdapterContext={} previousQualification={} "
                   "candidateQualification={} componentScope={}",
                   difference, stable->authorization.identity.epoch,
                   stable->authorization.identity.sequence,
                   stable->authorization.identity.timelineGeneration,
                   command->authorization.identity.epoch, command->authorization.identity.sequence,
                   command->authorization.identity.timelineGeneration,
                   stable->mailboxGeneration, command->mailboxGeneration,
                   stable->preparation ? stable->preparation->target.generation : 0,
                   command->preparation ? command->preparation->target.generation : 0,
                   stable->authorization.handle.ToString(), command->authorization.handle.ToString(),
                   m_schedulerLifecycleGeneration,
                   difference == std::string_view{"ADAPTER_PREPARATION_PRESENCE"}
                       ? "TRANSIENT_OR_UNAVAILABLE_PREPARATION_EVIDENCE"
                       : "STABLE_OUTPUT_AUTHORITY_DIFFERENCE",
                   "ApplyValidatedSchedulerDecision/NEWER_OUTPUT_AUTHORIZATION",
                   stable->preparation.has_value(), command->preparation.has_value(),
                   stable->preparation ? stable->preparation->target.generation : 0,
                   command->preparation ? command->preparation->target.generation : 0,
                   stable->preparation ? stable->preparation->target.executionContextGeneration : 0,
                   command->preparation ? command->preparation->target.executionContextGeneration : 0,
                   stable->qualificationGeneration, command->qualificationGeneration,
                   difference == std::string_view{"ADAPTER_PREPARATION_PRESENCE"}
                       ? "ADAPTER_PREPARATION_PRESENCE_ALONE_ENTERS_REVOCATION_BRANCH"
                       : "FIRST_STABLE_CONTRACT_DIFFERENCE");
      }
      if (hasCurrent)
      {
        revocation = BeginAuthorityRevocationLocked(
            {KODI::VIDEO::VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
             KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
                 KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
                 KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_TRANSITION});
      }
      if (publishedOutputCommand)
        *publishedOutputCommand = PublishOutputAuthorizationCommandAndCopyLocked(*command);
      else
        static_cast<void>(PublishOutputAuthorizationCommandLocked(*command));
      if (publicationRoute)
        *publicationRoute = OutputAuthorizationPublicationRoute::PHYSICAL_HANDOFF;
    }
  }
  if (snapshot.playback.mode == PresentationPlaybackMode::FORCED_PRESENTATION)
    m_forceNext = false;

  LogFrameTransition("QUEUED", "CURRENT", *selected);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto ticketIdentityFor = [this](const RenderFrameHandle& handle)
        -> std::optional<KODI::VIDEO::VideoPresentationWorkTicketIdentity>
    {
      if (handle.index <= 0 || handle.index >= m_QueueSize)
        return std::nullopt;
      const auto& frame = m_slots[handle.index].presentation;
      return frame && frame->handle == handle && frame->workTicket
                 ? std::optional{frame->workTicket->identity}
                 : std::nullopt;
    };
    const auto oldTicket = snapshot.current
                               ? ticketIdentityFor(snapshot.current->handle)
                               : std::nullopt;
    const auto newTicket = ticketIdentityFor(selected->handle);
    const bool sourceChanged = !snapshot.current ||
                               snapshot.current->identity != selected->identity ||
                               oldTicket != newTicket;
    if (sourceChanged)
    {
      const auto oldSource = snapshot.current
                                 ? snapshot.current->identity
                                 : VideoPictureIdentity{};
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::RENDER_MANAGER,
          KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(decision.type), 269,
          {oldSource.epoch, oldSource.sequence, oldSource.timelineGeneration,
           oldTicket ? oldTicket->authorityGeneration : 0,
           oldTicket ? oldTicket->value : 0,
           selected->identity.epoch, selected->identity.sequence,
           selected->identity.timelineGeneration,
           newTicket ? newTicket->authorityGeneration : 0,
           newTicket ? newTicket->value : 0,
           static_cast<uint64_t>(decision.reason), currentTiming.playbackStateGeneration});
      // Snapshot outstanding permit bindings against the same authoritative disposition query
      // used at issue. This does not revoke or mutate a permit; BeginVideoPresentationIssue
      // remains the owner of that transition. The event makes CURRENT-driven invalidation
      // directly joinable to the exact reservation rather than relying on event timing.
      if (KODI::UTILS::FlightRecorderIsEnabled())
      {
        for (const auto& [permitKey, permitRecord] : m_videoPresentationPermits)
        {
          const auto& permit = permitRecord.permit;
          if (permit.source != oldSource && permit.source != selected->identity)
            continue;
          const auto disposition = GetVideoPresentationOutputDispositionLocked(
              permit.workTicket, permit.output);
          KODI::UTILS::RecordFlightEvent(
              KODI::UTILS::FlightComponent::RENDER_MANAGER,
              KODI::UTILS::FlightEvent::STATE,
              static_cast<uint16_t>(disposition.state), 276,
              {oldSource.epoch, oldSource.sequence, oldSource.timelineGeneration,
               selected->identity.epoch, selected->identity.sequence,
               selected->identity.timelineGeneration, permit.identity.value,
               static_cast<uint64_t>(permitRecord.state),
               static_cast<uint64_t>(disposition.state),
               static_cast<uint64_t>(disposition.reason), permit.output.targetGeneration,
               permit.feedbackId});
        }
      }
    }
  }
  // The scheduler decision is sampled in DVD clock units, while the recorder's
  // monotonic timestamp provides the host-time axis shared with T/output/present events.
  // This is observational only; it does not participate in scheduler revalidation.
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RENDER_MANAGER,
      KODI::UTILS::FlightEvent::SELECT, static_cast<uint16_t>(decision.type), 10,
      {selected->identity.epoch, selected->identity.sequence,
       selected->identity.timelineGeneration,
       static_cast<uint64_t>(selected->handle.index), selected->handle.generation,
       std::bit_cast<uint64_t>(selected->pts), std::bit_cast<uint64_t>(currentTiming.mediaTime),
       std::bit_cast<uint64_t>(currentTiming.playbackSpeed),
       std::bit_cast<uint64_t>(currentTiming.frameDuration),
       static_cast<uint64_t>(currentTiming.paused), currentTiming.playbackStateGeneration,
       static_cast<uint64_t>(decision.reason)});
  const auto* const schedulerAuthorization =
      publishedOutputCommand && *publishedOutputCommand ? &**publishedOutputCommand : nullptr;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "FRAME_PRESENT_SCHEDULER state=SELECTED source={}:{}:{} handle={} timeline={} "
      "policyGeneration={} decisionReason={} lifecycleGeneration={} presentStep={} "
      "show={} outputAuthorization={} mailbox={} qualification={} targetUse={} "
      "outputPreparation={} preparationExecutionGeneration={} targetGeneration={} "
      "result=QUEUED_TO_CURRENT",
      selected->identity.epoch, selected->identity.sequence, selected->identity.timelineGeneration,
      selected->handle.ToString(), currentTiming.timelineGeneration,
      selected->colorPolicy.settingsGeneration, static_cast<int>(decision.reason),
      m_schedulerLifecycleGeneration, static_cast<int>(m_presentstep), m_showVideo,
      schedulerAuthorization != nullptr,
      schedulerAuthorization ? schedulerAuthorization->mailboxGeneration : 0,
      schedulerAuthorization ? schedulerAuthorization->qualificationGeneration : 0,
      schedulerAuthorization && schedulerAuthorization->authorization.targetUse.has_value(),
      schedulerAuthorization && schedulerAuthorization->preparation.has_value(),
      schedulerAuthorization && schedulerAuthorization->preparation
          ? schedulerAuthorization->preparation->target.executionContextGeneration
          : 0,
      schedulerAuthorization && schedulerAuthorization->preparation
          ? schedulerAuthorization->preparation->target.generation
          : 0);

  if (!ValidateOwnershipState("scheduler presentation transition", &revocation))

    return SchedulerApplicationResult::TRANSITION_REJECTED;

  m_presentevent.notifyAll();
  if (m_playerPort)
  {
    m_playerPort->UpdateRenderBuffers(
        m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
        CountSlots(RenderSlotState::FREE));
  }
  return SchedulerApplicationResult::APPLIED;
}

CRenderManager::SchedulerApplicationResult CRenderManager::ApplySchedulerDecision(
    const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
    const KODI::VIDEO::PresentationDecision& decision,
    const CClockSync* proposedClockSync)
{
  using namespace KODI::VIDEO;

  // Keep accepted timing-state publication in the same serialized transaction
  // as scheduler revalidation and authoritative presentation application.
  std::unique_lock presentationLock(m_presentlock);
  std::optional<AuthorityRevocationSnapshot> revocation;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> currentOutputCommand;
  OutputAuthorizationPublicationRoute publicationRoute{
      OutputAuthorizationPublicationRoute::NONE};

  const SchedulerApplicationResult result =
      ApplyValidatedSchedulerDecision(snapshot, decision, revocation, &currentOutputCommand,
                                      &publicationRoute);
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> preparationCommand;
  if (result == SchedulerApplicationResult::APPLIED)
  {
    preparationCommand =
        BuildOutputImageDescriptionPreparationCommandLocked("SCHEDULER_DECISION");
  }
  else
  {
    // A mailbox copy is only a transport candidate until the full presentation transition has
    // passed ownership validation. Never hand it to Wayland after a rejected transition.
    currentOutputCommand.reset();
  }
  const bool acceptedNoAction =
      result == SchedulerApplicationResult::NO_ACTION &&
      (decision.type == PresentationDecisionType::WAIT ||
       decision.type == PresentationDecisionType::REQUEST_BUFFER ||
       decision.type == PresentationDecisionType::HOLD_CURRENT);

  if (proposedClockSync &&
      (result == SchedulerApplicationResult::APPLIED || acceptedNoAction))
  {
    m_clockSync = *proposedClockSync;
  }

  presentationLock.unlock();
  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  if (currentOutputCommand &&
      publicationRoute == OutputAuthorizationPublicationRoute::PHYSICAL_HANDOFF)
  {
    if (auto* winSystem = CServiceBroker::GetWinSystem())
    {
      if (!winSystem->SubmitCurrentOutputAuthorizationCommand(*currentOutputCommand))
      {
        CLog::LogF(LOGWARNING,
                   "RENDER-OUTPUT-COMMAND exact handoff unavailable mailbox={} qualification={}",
                   currentOutputCommand->mailboxGeneration,
                   currentOutputCommand->qualificationGeneration);
      }
    }
  }
  if (preparationCommand)
    DispatchOutputImageDescriptionPreparation(*preparationCommand, "SCHEDULER_DECISION");
  return result;
}

CRenderManager::SchedulerApplicationResult CRenderManager::EvaluateAndApplySchedulerSnapshot(
    const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
    const CClockSync* proposedClockSync,
    std::optional<double> unadjustedRenderPts,
    int64_t targetVblankNs,
    std::optional<std::chrono::steady_clock::time_point> compatibilitySampleTime,
    int64_t preparedHeadMarginNs)
{
  const KODI::VIDEO::PresentationDecision decision = KODI::VIDEO::EvaluatePresentation(snapshot);
  if (!snapshot.queue.empty())
  {
    const auto& front = snapshot.queue.front();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(decision.type), 300,
        {KODI::UTILS::CurrentFlightApplicationIteration(), front.identity.epoch,
         front.identity.sequence, front.identity.timelineGeneration,
         static_cast<uint64_t>(front.handle.index), front.handle.generation,
         std::bit_cast<uint64_t>(front.pts),
         std::bit_cast<uint64_t>(snapshot.timing.MediaTime()),
         std::bit_cast<uint64_t>(snapshot.timing.DisplayLatency()),
         std::bit_cast<uint64_t>(snapshot.timing.PlaybackSpeed()),
         snapshot.timing.PlaybackStateGeneration(), static_cast<uint64_t>(decision.reason)});
    // Keep scheduler lifecycle/discontinuity and the exact observed resource context beside the
    // decision record. This is a read-only companion keyed by the same owner iteration, source,
    // and logical slot; it is not a second scheduler evaluation.
    const uint16_t contextResult =
        static_cast<uint16_t>(snapshot.lifecycle) |
        (static_cast<uint16_t>(snapshot.resources.backendCapacity) << 8);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RENDER_MANAGER, KODI::UTILS::FlightEvent::STATE,
        contextResult, 302,
        {KODI::UTILS::CurrentFlightApplicationIteration(), front.identity.epoch,
         front.identity.sequence, front.identity.timelineGeneration,
         static_cast<uint64_t>(front.handle.index), front.handle.generation,
         snapshot.timing.PlaybackStateGeneration(), snapshot.observedLifecycleGeneration,
         static_cast<uint64_t>(snapshot.queue.size()),
         static_cast<uint64_t>(snapshot.resources.logicalFreeSlots),
         static_cast<uint64_t>(snapshot.resources.reservationSlots),
         static_cast<uint64_t>(snapshot.resources.retiringLifetimes)});
  }
  ++m_schedulerEvaluationCount;
  const SchedulerApplicationResult result =
      ApplySchedulerDecision(snapshot, decision, proposedClockSync);
  // The compatibility lane uses the scheduler's actual EARLY boundary, not
  // frame rate or last-swap age. Do not commit the native selection witness:
  // every subsequent compatibility pass still runs the normal scheduler.
  if (compatibilitySampleTime)
  {
    m_compatibilitySelectionWake.reset();
    if (result == SchedulerApplicationResult::NO_ACTION && proposedClockSync &&
        !proposedClockSync->m_enabled &&
        snapshot.lifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
        snapshot.playback.mode == KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD &&
        !snapshot.timing.HasDiscontinuity() && !snapshot.timing.IsRecovering() &&
        decision.type == KODI::VIDEO::PresentationDecisionType::WAIT &&
        decision.reason == KODI::VIDEO::PresentationDecisionReason::EARLY &&
        decision.nextSelectionAfterPts && decision.selected && snapshot.current &&
        decision.selected->method == KODI::VIDEO::PresentationMethod::SINGLE &&
        snapshot.current->method == KODI::VIDEO::PresentationMethod::SINGLE &&
        !snapshot.resources.RetirementPending())
    {
      const double distanceUs = *decision.nextSelectionAfterPts -
          (snapshot.timing.MediaTime() + snapshot.timing.DisplayLatency());
      // Bound the conversion to a representable, useful media horizon. The
      // application separately bounds the compatibility-service interval.
      if (std::isfinite(distanceUs) && distanceUs >= 0.0 && distanceUs <= 1'000'000.0)
      {
        // The near-due comparison is strict (>), so do not wake exactly at
        // equality. The sample was captured before sampling the DVD clock.
        const auto offset = std::chrono::ceil<std::chrono::microseconds>(
            std::chrono::duration<double, std::micro>{distanceUs}) + std::chrono::microseconds(1);
        m_compatibilitySelectionWake = CompatibilitySelectionWake{
            *snapshot.current, *decision.selected, snapshot.observedLifecycleGeneration,
            snapshot.timing.PlaybackStateGeneration(), snapshot.timing.FrameDuration(),
            *compatibilitySampleTime + offset};
      }
    }
  }
  // A deadline may be derived only from an accepted, ordinary EARLY decision.
  // Use the selection time before cadence hold. The near-due threshold is
  // exactly one display period before the same queued PTS used by cadence hold;
  // a qualified Wayland deadline can therefore use its boundary bound.
  static_assert(KODI::VIDEO::PresentationLatenessPolicy::NEAR_DUE_FRAME_WINDOW == 1.0);
  if (unadjustedRenderPts && proposedClockSync && !proposedClockSync->m_enabled &&
      result == SchedulerApplicationResult::NO_ACTION &&
      snapshot.lifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING &&
      snapshot.playback.mode == KODI::VIDEO::PresentationPlaybackMode::NORMAL_FORWARD &&
      !snapshot.timing.HasDiscontinuity() && !snapshot.timing.IsRecovering() &&
      decision.type == KODI::VIDEO::PresentationDecisionType::WAIT &&
      decision.reason == KODI::VIDEO::PresentationDecisionReason::EARLY &&
      decision.nextSelectionAfterPts && decision.selected && snapshot.current &&
      decision.selected->method == KODI::VIDEO::PresentationMethod::SINGLE &&
      snapshot.current->method == KODI::VIDEO::PresentationMethod::SINGLE &&
      !snapshot.resources.RetirementPending())
  {
    const double period = snapshot.timing.FrameDuration();
    const double gap = *decision.nextSelectionAfterPts - *unadjustedRenderPts;
    if (std::isfinite(gap) && gap > 0.0 && std::isfinite(period) && period > 0.0)
    {
      // Qualify the two format lanes independently using the exact CURRENT and
      // queued head under the selection transaction. No new timing estimate.
      const auto ordinarySdr = [](const PresentationFrame* frame) {
        using namespace KODI::VIDEO;
        return frame && frame->sourceColorState.classification == VideoSourceClassification::SDR &&
               frame->request == PresentationRequestType::NORMAL &&
               frame->presentMethod == PRESENT_METHOD_SINGLE &&
               frame->fieldRequirement.sourceScan.scan == VideoSourceScanType::PROGRESSIVE &&
               frame->fieldRequirement.executionScan.scan == VideoSourceScanType::PROGRESSIVE &&
               frame->fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::NONE &&
               frame->colorPolicy.desiredOutput.mode == VideoOutputMode::SDR &&
               frame->colorPolicy.desiredOutput.encoding == OutputEncoding::SDR_BT709;
      };
      const bool establishedLate = proposedClockSync->m_cadenceHoldEligible &&
                                   proposedClockSync->m_cadenceSide == -1;
      const auto* current = FindSlotPresentationLocked(snapshot.current->handle,
                                                        RenderSlotState::PRESENT_CURRENT);
      const auto* head = FindSlotPresentationLocked(decision.selected->handle,
                                                     RenderSlotState::QUEUED);
      const bool lateCadenceSide = establishedLate && ordinarySdr(current) && ordinarySdr(head);
      const bool lateHdr10CadenceSide = establishedLate && IsOrdinaryHdr10CadenceFrame(current) &&
                                       IsOrdinaryHdr10CadenceFrame(head);
      m_ownerVideoSelectionGeneration = 0;
      m_earlyVideoSelection = EarlyVideoSelectionWindow{
          gap, period, snapshot.current->identity, snapshot.current->handle,
          decision.selected->handle, snapshot.observedLifecycleGeneration,
          snapshot.timing.TimelineGeneration(), snapshot.timing.PlaybackStateGeneration(),
          ++m_earlyVideoSelectionGeneration, lateCadenceSide, lateHdr10CadenceSide,
          targetVblankNs, preparedHeadMarginNs};
    }
  }
  // Keep the normal frame path free of diagnostic formatting. Failures retain
  // a complete, read-only snapshot without becoming timing input.
  if (result != SchedulerApplicationResult::APPLIED &&
      result != SchedulerApplicationResult::NO_ACTION)
  {
    LogSchedulerCycleDiagnostic(BuildSchedulerCycleDiagnostic(snapshot, decision, result));
  }
  return result;
}

CRenderManager::SchedulerCycleDiagnostic CRenderManager::BuildSchedulerCycleDiagnostic(
    const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
    const KODI::VIDEO::PresentationDecision& decision,
    SchedulerApplicationResult result) const
{
  std::unique_lock lock(m_presentlock);
  SchedulerCycleDiagnostic diagnostic;
  diagnostic.observedLifecycle = snapshot.lifecycle;
  diagnostic.currentLifecycle = m_schedulerLifecycle;
  diagnostic.observedLifecycleGeneration = snapshot.observedLifecycleGeneration;
  diagnostic.currentLifecycleGeneration = m_schedulerLifecycleGeneration;
  diagnostic.timelineGeneration = snapshot.timing.TimelineGeneration();
  diagnostic.playbackStateGeneration = snapshot.timing.PlaybackStateGeneration();
  diagnostic.observedResources = snapshot.resources;
  const size_t maximumHandles = m_slots.size();
  const size_t observedCount = std::min(snapshot.queue.size(), maximumHandles);
  diagnostic.observedQueue.reserve(observedCount);
  for (size_t index = 0; index < observedCount; ++index)
    diagnostic.observedQueue.push_back(snapshot.queue[index].handle);
  diagnostic.observedQueueOmitted = snapshot.queue.size() - observedCount;
  const size_t currentCount = std::min(m_queued.size(), maximumHandles);
  diagnostic.currentQueue.assign(m_queued.begin(), std::next(m_queued.begin(), currentCount));
  diagnostic.currentQueueOmitted = m_queued.size() - currentCount;
  diagnostic.current = m_current;
  diagnostic.past = m_past;
  diagnostic.decision = decision.type;
  diagnostic.reason = decision.reason;
  diagnostic.applicationResult = result;
  const size_t skippedCount = std::min(decision.skipped.size(), maximumHandles);
  diagnostic.skipped.assign(decision.skipped.begin(), decision.skipped.begin() + skippedCount);
  diagnostic.skippedOmitted = decision.skipped.size() - skippedCount;
  if (decision.selected.has_value())
    diagnostic.selected = decision.selected->handle;

  for (size_t index = 1; index < m_slots.size(); ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    const RenderFrameHandle backend = m_backendHandles[index];
    if (slot.state == RenderSlotState::UNAVAILABLE && !backend.HasGeneration())
      continue;

    diagnostic.slots.push_back(
        {static_cast<int>(index), static_cast<int>(slot.state),
         slot.presentation.has_value() ? slot.presentation->handle.generation : 0,
         backend.generation});
  }
  return diagnostic;
}

void CRenderManager::LogSchedulerCycleDiagnostic(const SchedulerCycleDiagnostic& diagnostic) const
{
  const auto formatHandles = [](const std::vector<RenderFrameHandle>& handles)
  {
    std::string output;
    for (const RenderFrameHandle& handle : handles)
    {
      if (!output.empty())
        output += ',';
      output += handle.ToString();
    }
    return output;
  };
  const std::string observedQueue = formatHandles(diagnostic.observedQueue);
  const std::string currentQueue = formatHandles(diagnostic.currentQueue);

  std::string slots;
  for (const SchedulerSlotDiagnostic& slot : diagnostic.slots)
  {
    if (!slots.empty())
      slots += ',';
    slots += StringUtils::Format("{}:{}:{}/{}", slot.index, slot.state, slot.logicalGeneration,
                                 slot.backendGeneration);
  }

  CLog::LogF(LOGDEBUG,
             "SCHEDULER lifecycle={}/{} lifecycleGeneration={}/{} timeline={} "
             "playbackState={} observedQueue=[{}]+{} currentQueue=[{}]+{} "
             "current={} past={} slots=[{}] observedResources={}/{}/{}/{} "
             "decision={}/{} selected={} skipped={}+{} apply={}",
             static_cast<int>(diagnostic.observedLifecycle),
             static_cast<int>(diagnostic.currentLifecycle), diagnostic.observedLifecycleGeneration,
             diagnostic.currentLifecycleGeneration, diagnostic.timelineGeneration,
             diagnostic.playbackStateGeneration, observedQueue, diagnostic.observedQueueOmitted,
             currentQueue, diagnostic.currentQueueOmitted, diagnostic.current.ToString(),
             diagnostic.past.ToString(), slots, diagnostic.observedResources.logicalFreeSlots,
             diagnostic.observedResources.reservationSlots,
             diagnostic.observedResources.retiringLifetimes,
             static_cast<int>(diagnostic.observedResources.backendCapacity),
             static_cast<int>(diagnostic.decision), static_cast<int>(diagnostic.reason),
             diagnostic.selected.has_value() ? diagnostic.selected->ToString() : "none",
             diagnostic.skipped.size(), diagnostic.skippedOmitted,
             static_cast<int>(diagnostic.applicationResult));
}

void CRenderManager::PrepareNextRender()
{
  ++m_prepareNextRenderCount;

  if (!m_showVideo && !m_forceNext)
    return;

  if (m_queued.empty())
  {
    CLog::Log(LOGERROR,
              "CRenderManager::PrepareNextRender - asked to prepare with nothing available");
    m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();
    return;
  }

  const auto selectionSampleTime = std::chrono::steady_clock::now();
  const DVDClockTimingSnapshot clock = m_dvdClock.GetTimingSnapshot();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  const double displayLatency = winSystem->GetGfxContext().GetDisplayLatency();
  // Only a sole, ordinary queued HDR10 head can receive a shorter preparation
  // budget. A different scheduler winner must never inherit the prediction.
  // Attribute the first rejecting gate in exactly the same short-circuit order.
  // The diagnostic does not relax eligibility or make a second authority query.
  const char* headBlocker = nullptr;
  if (m_queued.size() != 1)
    headBlocker = "queue_not_sole";
  else if (m_forceNext)
    headBlocker = "force_next";
  else if (clock.paused)
    headBlocker = "paused";
  else if (clock.playbackSpeed != 1.0)
    headBlocker = "playback_speed";
  else if (!m_acceptingPresentations)
    headBlocker = "admission_closed";
  else if (m_ownershipInvariantFailed)
    headBlocker = "ownership_invariant";
  else if (m_admissionClosurePendingRevocation)
    headBlocker = "admission_revocation";
  else if (m_bTriggerUpdateResolution)
    headBlocker = "resolution_update";
  else if (m_processingReexecutionRequested.load())
    headBlocker = "reexecution";
  else if (m_schedulerLifecycle != KODI::VIDEO::PresentationLifecycleState::RUNNING)
    headBlocker = "scheduler_not_running";
  const auto* preparedHead = !headBlocker
                                 ? FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED)
                                 : nullptr;
  if (!headBlocker)
  {
    if (!preparedHead)
      headBlocker = "queued_slot_missing";
    else if (!IsOrdinaryHdr10CadenceFrame(preparedHead))
      headBlocker = "not_ordinary_hdr10";
    else if (!preparedHead->workTicket)
      headBlocker = "ticket_missing";
    else if (preparedHead->workTicketRevoked)
      headBlocker = "ticket_revoked";
    else if (preparedHead->candidateFrameExecutionAuthorization)
      headBlocker = "candidate_authorization";
    else if (preparedHead->workTicket->source != preparedHead->identity)
      headBlocker = "ticket_source_mismatch";
    else if (preparedHead->workTicket->handle != preparedHead->handle)
      headBlocker = "ticket_handle_mismatch";
    else if (!IsVideoPresentationWorkAuthorityCurrentLocked(*preparedHead->workTicket))
      headBlocker = "ticket_authority_not_current";
  }
  const bool exactHead = !headBlocker;
  if (KODI::UTILS::CAUSAL::Enabled())
  {
    // Observe the queued head under the existing presentation lock, even when
    // the queue has multiple pictures. This is not a new admission decision.
    const auto* observedHead = preparedHead ? preparedHead :
        FindSlotPresentationLocked(m_queued.front(), RenderSlotState::QUEUED);
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
        "G2-SW06B-R3 SCHEDULER_HEAD result={} source={}:{}:{} ticket={} queue={} "
        "head={} iteration={}",
        headBlocker ? headBlocker : "backend_requested",
        observedHead ? observedHead->identity.epoch : 0,
        observedHead ? observedHead->identity.sequence : 0,
        observedHead ? observedHead->identity.timelineGeneration : 0,
        observedHead && observedHead->workTicket ? observedHead->workTicket->identity.value : 0,
        m_queued.size(), m_queued.front().ToString(),
        KODI::UTILS::CurrentFlightApplicationIteration());
  }
  const auto selectionTiming = exactHead
      ? winSystem->GetFrameSelectionTimingForHead(this, *preparedHead->workTicket)
      : winSystem->GetFrameSelectionTiming();
  const double frameDuration = selectionTiming.refreshNs > 0
                                   ? static_cast<double>(selectionTiming.refreshNs) / 1000.0
                                   : DVD_TIME_BASE / static_cast<double>(winSystem->GetGfxContext().GetFPS());

  m_displayLatency = DVD_MSEC_TO_TIME(m_latencyTweak + displayLatency - m_videoDelay -
                                    static_cast<double>(selectionTiming.adjustmentMs));

  // A paused framebuffer renderer must not add display latency because
  // it can re-pick the shown frame on every refresh. A hardware-plane
  // renderer cannot take an already released frame back, so retain display
  // latency during an internal pause for that route.
  const bool pauseFreezesPresentationTime =
      clock.paused &&
      !(m_pRenderer && m_pRenderer->VideoBypassesFramebuffer());

  const double effectiveDisplayLatency =
      pauseFreezesPresentationTime ? 0.0 : m_displayLatency;

  double renderPts = clock.mediaTime + effectiveDisplayLatency;
  const double unadjustedRenderPts = renderPts;
  CClockSync proposedClockSync = m_clockSync;
  KODI::VIDEO::ClockCorrectionRequest correction;
  // The event thread can publish a new grid after CheckEnableClockSync(). Never
  // apply phase history or certify an early wait against a different period.
  const bool policyMatches = proposedClockSync.m_policyDisplayPeriod == frameDuration;
  if (!policyMatches)
  {
    proposedClockSync.m_phaseErrors.Reset(frameDuration);
    proposedClockSync.m_syncOffset = 0.0;
    proposedClockSync.m_cadenceSide = 0;
    m_cadenceHoldDiagnostic = {};
  }
  else if (proposedClockSync.m_enabled)
  {
    if (proposedClockSync.m_phaseErrors.Period() != frameDuration)
    {
      proposedClockSync.m_phaseErrors.Reset(frameDuration);
      proposedClockSync.m_syncOffset = 0.0;
    }
    const auto first = GetSlotPresentation(m_queued.front(), RenderSlotState::QUEUED);
    if (!first.has_value())
      return;
    const double nextPts = clock.playbackSpeed < 0.0 ? renderPts : first->pts;
    proposedClockSync.m_phaseErrors.Add(renderPts - nextPts, frameDuration);
    if (proposedClockSync.m_phaseErrors.Samples() > 30)
    {
      if (const auto average = proposedClockSync.m_phaseErrors.Mean())
      {
        proposedClockSync.m_syncOffset = *average;
        correction = {KODI::VIDEO::ClockCorrectionType::ADJUST, -*average};
      }
      proposedClockSync.m_phaseErrors.ClearSamples();
    }
    if (!pauseFreezesPresentationTime)
      renderPts += frameDuration / 2.0 - proposedClockSync.m_syncOffset;
  }
  else
  {
    correction = {KODI::VIDEO::ClockCorrectionType::ADJUST, 0.0};

    // Without exact clock sync the cadence boundary is crossed periodically. Hold the established
    // side across it so media clock jitter cannot alternate the cadence. This needs a selection
    // time anchored to the refresh grid; a pass-timed latency would move the phase by up to a
    // refresh and the hold would act on noise.
    const bool anchored = selectionTiming.anchored;
    std::optional<KODI::VIDEO::CadencePhaseHold> hold;
    if (proposedClockSync.m_cadenceHoldEligible && anchored && !clock.paused &&
        clock.playbackSpeed == 1.0)
    {
      const auto nextFrame = GetSlotPresentation(m_queued.front(), RenderSlotState::QUEUED);
      if (nextFrame.has_value())
        hold = KODI::VIDEO::HoldCadencePhase(
            proposedClockSync.m_cadenceSide, renderPts - nextFrame->pts, frameDuration,
            frameDuration * KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS);
    }

    CadenceHoldDiagnostic& diagnostic = m_cadenceHoldDiagnostic;
    if (hold)
    {
      // A side change near the boundary is a cadence change; one near half a period is only the
      // phase wrapping and changes nothing on screen.
      if (proposedClockSync.m_cadenceSide != 0 && hold->side != proposedClockSync.m_cadenceSide &&
          std::abs(hold->phase) < frameDuration * 0.375)
        ++diagnostic.crossings;
      proposedClockSync.m_cadenceSide = hold->side;
      renderPts += hold->offset;

      if (diagnostic.samples == 0)
        diagnostic.phaseMin = diagnostic.phaseMax = hold->phase;
      diagnostic.phaseMin = std::min(diagnostic.phaseMin, hold->phase);
      diagnostic.phaseMax = std::max(diagnostic.phaseMax, hold->phase);
      ++diagnostic.samples;
      if (hold->offset != 0.0)
      {
        ++diagnostic.heldPasses;
        diagnostic.maxOffset = std::max(diagnostic.maxOffset, std::abs(hold->offset));
      }
    }
    else
    {
      proposedClockSync.m_cadenceSide = 0;
    }

    if (!clock.paused)
    {
      if (diagnostic.windowStart == DVD_NOPTS_VALUE || clock.absoluteTime < diagnostic.windowStart)
      {
        diagnostic = {};
        diagnostic.windowStart = clock.absoluteTime;
      }
      else if (clock.absoluteTime - diagnostic.windowStart >= DVD_TIME_BASE)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
            "CADENCE-HOLD eligible={} anchored={} side={} samples={} phaseMinMs={:.3f} "
            "phaseMaxMs={:.3f} heldPasses={} maxOffsetMs={:.3f} crossings={} "
            "periodMs={:.3f}",
            proposedClockSync.m_cadenceHoldEligible, anchored, proposedClockSync.m_cadenceSide,
            diagnostic.samples, diagnostic.phaseMin / 1000.0, diagnostic.phaseMax / 1000.0,
            diagnostic.heldPasses, diagnostic.maxOffset / 1000.0, diagnostic.crossings,
            frameDuration / 1000.0);
        diagnostic = {};
        diagnostic.windowStart = clock.absoluteTime;
      }
    }
  }

  m_lastRenderPts = renderPts;
  const auto first = GetSlotPresentation(m_queued.front(), RenderSlotState::QUEUED);
  m_lastNextFramePts =
      first.has_value() ? (clock.playbackSpeed < 0.0 ? renderPts : first->pts) : DVD_NOPTS_VALUE;

  // The adjusted media time is a sampled policy fact. The clock itself is not
  // mutated until a generation-checked decision is successfully applied.
  DVDClockTimingSnapshot adjustedClock = clock;
  adjustedClock.mediaTime = renderPts - effectiveDisplayLatency;

  auto snapshot = BuildPresentationSchedulerSnapshot(adjustedClock, frameDuration,
                                                     effectiveDisplayLatency, correction);
  if (!snapshot.has_value())
  {
    CLog::LogF(LOGERROR, "failed to construct qualified presentation scheduler snapshot");
    return;
  }

  const bool captureEarlySelection = selectionTiming.anchored && policyMatches;
  const auto* const renderSystem = CServiceBroker::GetRenderSystem();
  const bool captureCompatibilitySelection =
      policyMatches && !selectionTiming.anchored && selectionTiming.adjustmentMs == 0.0f &&
      !proposedClockSync.m_enabled && !winSystem->UsesNativeOwnerMediaExecution() &&
      renderSystem && renderSystem->GetRenderBackend() == RenderBackend::OPENGL &&
      winSystem->GetName() == "wayland";
  EvaluateAndApplySchedulerSnapshot(
      *snapshot, &proposedClockSync,
      captureEarlySelection ? std::optional<double>{unadjustedRenderPts} : std::nullopt,
      selectionTiming.targetVblankNs,
      captureCompatibilitySelection ? std::optional{selectionSampleTime} : std::nullopt,
      selectionTiming.preparedHeadMarginNs);
}
void CRenderManager::DiscardBuffer(RenderDiscardReason reason)
{
  std::optional<AuthorityRevocationSnapshot> revocation;

  {
    std::unique_lock lock2(m_presentlock);

    RendererRetirementReason retirementReason{RendererRetirementReason::BUFFER_STARVATION};
    switch (reason)
    {
      case RenderDiscardReason::TIMELINE_INVALIDATION:
      {
        retirementReason = RendererRetirementReason::TIMELINE_INVALIDATION;
        revocation = BeginAuthorityRevocationLocked(
            {KODI::VIDEO::VideoAuthorityRevocationEvent::
                 TIMELINE_INVALIDATION,
             KODI::VIDEO::VideoAuthorityRevocationScope::
                 PRESENTATION |
                 KODI::VIDEO::VideoAuthorityRevocationScope::
                     CURRENT_OUTPUT |
                 KODI::VIDEO::VideoAuthorityRevocationScope::
                     OUTPUT_AUTHORITY |
                 KODI::VIDEO::VideoAuthorityRevocationScope::
                     PLATFORM_PREPARATION});

        for (int index = 1; index < m_QueueSize; ++index)
        {
          const RenderSlotRecord& slot = m_slots[index];
          if (slot.state != RenderSlotState::SUBMITTING ||
              !slot.presentation)
          {
            continue;
          }

          const PresentationFrame submitting =
              *slot.presentation;
          if (m_backendHandles[index] == submitting.handle)
            RetirePresentationFrame(submitting, retirementReason);
          else
            CancelSubmission(submitting);
        }
        break;
      }
      case RenderDiscardReason::PRESERVE_FLUSH:
      {
        const KODI::VIDEO::VideoAuthorityRevocationRequest request{
            KODI::VIDEO::VideoAuthorityRevocationEvent::FLUSH_PRESERVE,
            KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
                KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
                KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION |
                KODI::VIDEO::VideoAuthorityRevocationScope::POLICY_QUALIFICATION};
        revocation = BeginAuthorityRevocationLocked(request);
        if (revocation)
        {
          const auto current = m_colorPolicySnapshotOwner.GetPublished();
          RevokePolicyInputSnapshotAuthorityLocked(
              *revocation, request,
              current ? KODI::VIDEO::GetAuthorityTuple(*current)
                      : KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple{});
        }
        break;
      }
      case RenderDiscardReason::BUFFER_STARVATION:
        break;
    }

    while (!m_queued.empty())
    {
      const auto frame =
          GetSlotPresentation(m_queued.front(),
                              RenderSlotState::QUEUED);
      if (!frame.has_value() ||
          !RetirePresentationFrame(*frame, retirementReason))
      {
        break;
      }
    }

    if (reason == RenderDiscardReason::TIMELINE_INVALIDATION)
    {
      if (m_current.QueueIndexValid(m_QueueSize) &&
          m_current.HasGeneration())
      {
        const auto current =
            GetSlotPresentation(
                m_current, RenderSlotState::PRESENT_CURRENT);
        if (current.has_value())
        {
          RetirePresentationFrame(*current, retirementReason);
          LogFrameTransition("CURRENT", "RETIRING", *current);
        }
      }

      if (m_past.QueueIndexValid(m_QueueSize) &&
          m_past.HasGeneration())
      {
        const PresentationFrame past = GetPastPresentation();
        if (past.handle.HasGeneration())
        {
          RetirePresentationFrame(past, retirementReason);
          LogFrameTransition("PAST", "RETIRING", past);
        }
      }
    }

    if (m_presentstep == PRESENT_READY)
      m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();

    if (revocation)
    {
      if (reason == RenderDiscardReason::TIMELINE_INVALIDATION)
      {
        SnapshotRendererRetirementWorkLocked(
            *revocation, retirementReason);
      }
      FinalizeAuthorityRevocationLocked(*revocation);
    }
  }

  if (revocation)
    ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
}

void CRenderManager::ResetPresentation()
{
  ResetPresentationForAuthorityEvent(
      KODI::VIDEO::VideoAuthorityRevocationEvent::PRESENTATION_RESET);
}

void CRenderManager::ResetPresentationForFlush()
{
  ResetPresentationForAuthorityEvent(
      KODI::VIDEO::VideoAuthorityRevocationEvent::FLUSH_INVALIDATE);
}

void CRenderManager::ResetPresentationForAuthorityEvent(
    KODI::VIDEO::VideoAuthorityRevocationEvent event)
{
  std::optional<AuthorityRevocationSnapshot> revocation;
  {
    std::unique_lock presentationLock(m_presentlock);
    revocation = PreparePresentationResetLocked(event);
  }

  if (!revocation)
    return;

  // Revoke exact presentation authority before waiting for renderer lifetime
  // serialization. An admitted submission may be blocked in an external
  // renderer call while holding m_rendererLifecycleMutex; it must observe the
  // RETIRING lifetime when it revalidates after that call.
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  CBaseRenderer* renderer{nullptr};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
  }

  // Renderer replacement may have drained the original notification work
  // before reset acquired lifecycle authority. Re-snapshot only obligations
  // that are still current for the renderer whose lifetime is now protected.
  {
    std::unique_lock presentationLock(m_presentlock);
    revocation->preexistingRetirementHandles.clear();
    revocation->rendererRetirementNotifications.clear();
    SnapshotRendererRetirementWorkLocked(*revocation,
                                         RendererRetirementReason::PRESENTATION_RESET);
  }

  ExecuteAuthorityRevocationFanoutUnlocked(*revocation, renderer);
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::PreparePresentationResetLocked(
    KODI::VIDEO::VideoAuthorityRevocationEvent event)
{
  KODI::VIDEO::VideoAuthorityRevocationScope scopes{
      KODI::VIDEO::VideoAuthorityRevocationScope::PRESENTATION |
      KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
      KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
      KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION};
  if (event == KODI::VIDEO::VideoAuthorityRevocationEvent::FLUSH_INVALIDATE)
  {
    scopes |= KODI::VIDEO::VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
  }

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{event, scopes};
  const auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto outputAuthorityInvalidationMode =
      winSystem && winSystem->UsesPlatformPresentationActivation()
          ? KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT
          : KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR;
  auto revocation = BeginAuthorityRevocationLocked(request, false,
                                                    outputAuthorityInvalidationMode);

  if (revocation &&
      event == KODI::VIDEO::VideoAuthorityRevocationEvent::FLUSH_INVALIDATE)
  {
    const auto current = m_colorPolicySnapshotOwner.GetPublished();
    RevokePolicyInputSnapshotAuthorityLocked(
        *revocation, request,
        current ? KODI::VIDEO::GetAuthorityTuple(*current)
                : KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple{});
  }

  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                             "FRAMEOWNER ResetPresentation queued={} retiring={} free={} "
                             "current={} past={}",
                             m_queued.size(), static_cast<int>(m_ownerRetirementHandles.size()),
                             CountSlots(RenderSlotState::FREE), m_current.ToString(),
                             m_past.ToString());

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (slot.state != RenderSlotState::SUBMITTING ||
        !slot.presentation.has_value())
    {
      continue;
    }

    const PresentationFrame submitting = *slot.presentation;
    if (m_backendHandles[index] == submitting.handle)
    {
      RetirePresentationFrame(
          submitting,
          RendererRetirementReason::PRESENTATION_RESET);
    }
    else
    {
      CancelSubmission(submitting);
    }
  }

  while (!m_queued.empty())
  {
    const auto frame =
        GetSlotPresentation(m_queued.front(),
                            RenderSlotState::QUEUED);
    if (!frame.has_value() ||
        !RetirePresentationFrame(
            *frame,
            RendererRetirementReason::PRESENTATION_RESET))
    {
      break;
    }
  }

  if (m_current.QueueIndexValid(m_QueueSize) &&
      m_current.HasGeneration())
  {
    const auto current =
        GetSlotPresentation(m_current,
                            RenderSlotState::PRESENT_CURRENT);
    if (current.has_value())
    {
      RetirePresentationFrame(
          *current,
          RendererRetirementReason::PRESENTATION_RESET);
    }
  }

  if (m_past.QueueIndexValid(m_QueueSize) &&
      m_past.HasGeneration())
  {
    const PresentationFrame past = GetPastPresentation();
    if (past.handle.HasGeneration())
    {
      RetirePresentationFrame(
          past,
          RendererRetirementReason::PRESENTATION_RESET);
    }
  }

  m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();

  if (revocation)
  {
    SnapshotRendererRetirementWorkLocked(
        *revocation,
        RendererRetirementReason::PRESENTATION_RESET);
    FinalizeAuthorityRevocationLocked(*revocation);
  }

  return revocation;
}

void CRenderManager::SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState state)
{
  if (m_schedulerLifecycle == state)
    return;

  m_schedulerLifecycle = state;
  if (++m_schedulerLifecycleGeneration == 0)
    ++m_schedulerLifecycleGeneration;
}

void CRenderManager::LogFrameTransition(const char* from,
                                        const char* to,
                                        const PresentationFrame& frame) const
{
  CLog::LogF(LOGDEBUG,
             "FRAMESTATE {}->{} frame={} epoch={} sequence={} timeline={} queued={} retiring={} "
             "free={} current={} past={}",
             from, to, frame.handle.ToString(), frame.identity.epoch, frame.identity.sequence,
             frame.identity.timelineGeneration, m_queued.size(),
             m_ownerRetirementHandles.size(), CountSlots(RenderSlotState::FREE),
             m_current.ToString(), m_past.ToString());
}

std::optional<int> CRenderManager::FindFreeSlotIndex() const
{
  if (m_ownershipInvariantFailed)
    return std::nullopt;

  for (int index = 1; index < m_QueueSize; ++index)
  {
    if (m_slots[index].state == RenderSlotState::FREE)
      return index;
  }

  return std::nullopt;
}

CRenderManager::RetirementLivenessSnapshot CRenderManager::GetRetirementLivenessSnapshot(
    std::chrono::steady_clock::time_point now,
    const RetirementLivenessThresholds& thresholds) const
{
  std::unique_lock lock(m_presentlock);
  return BuildRetirementLivenessSnapshotLocked(now, thresholds);
}

KODI::VIDEO::PresentationTargetRealizationParticipantObservation
CRenderManager::GetPresentationTargetRealizationObservation() const
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  CBaseRenderer* renderer{nullptr};
  uint64_t rendererGeneration{0};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
    rendererGeneration = m_rendererExecutionGeneration;
  }

  if (!renderer || rendererGeneration == 0)
    return {};

  // Keep the renderer lifetime stable while making the neutral query, without
  // holding a RenderManager ownership lock across the external call.
  auto observation = renderer->GetPresentationTargetRealizationObservation();

  {
    std::unique_lock stateLock(m_statelock);
    if (m_pRenderer != renderer || m_rendererExecutionGeneration != rendererGeneration)
      return {};
  }

  observation.rendererExecutionGeneration = rendererGeneration;
  observation.current = true;
  return observation;
}

std::optional<KODI::VIDEO::PresentationTargetRetirementEvidence>
CRenderManager::ObservePresentationTargetRetirementEvidence(
    const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    std::string* diagnosticReason) const
{
  using namespace KODI::VIDEO;
  const auto setReason = [diagnosticReason](const char* reason)
  {
    if (diagnosticReason)
      *diagnosticReason = reason;
  };

  if (!targetGeneration.IsValid() || !targetIdentity.IsValid())
  {
    setReason("INVALID_TARGET_IDENTITY");
    return std::nullopt;
  }

  const PresentationTargetUseCorrelation target{targetGeneration, targetIdentity};
  PresentationTargetRetirementEvidence evidence{targetGeneration, targetIdentity};
  {
    std::unique_lock lock(m_presentlock);
    const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
    if (!targetSnapshot.retiring || targetSnapshot.retiring->generation != targetGeneration ||
        targetSnapshot.retiring->identity != targetIdentity)
    {
      setReason("TARGET_NOT_EXACT_RETIRING_INSTANCE");
      return std::nullopt;
    }

    evidence.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
    for (int index = 0; index < m_QueueSize; ++index)
    {
      const auto& slot = m_slots[index];
      if (slot.state == RenderSlotState::FREE || slot.state == RenderSlotState::UNAVAILABLE ||
          !slot.presentation || !slot.presentation->targetUse)
        continue;
      if (*slot.presentation->targetUse == target)
      {
        evidence.frameReferences = PresentationTargetRetirementEvidenceState::OUTSTANDING;
        break;
      }
    }
  }

  enum class ObservedState
  {
    UNKNOWN,
    OUTSTANDING,
    COMPLETE,
  };

  const auto observeGui = [this, &target](ObservedState& state)
  {
    const auto* winSystem = CServiceBroker::GetWinSystem();
    if (!winSystem)
    {
      state = ObservedState::COMPLETE;
      return;
    }
    const auto snapshot = winSystem->GetGuiCompositeParticipantSnapshot();
    if (!snapshot)
    {
      state = ObservedState::COMPLETE;
      return;
    }
    state = ObservedState::COMPLETE;
    if (snapshot->consumerUse && snapshot->consumerUse->target == target)
      state = ObservedState::OUTSTANDING;
  };

  ObservedState guiFirst{ObservedState::UNKNOWN};
  ObservedState guiSecond{ObservedState::UNKNOWN};
  observeGui(guiFirst);
  observeGui(guiSecond);
  if (guiFirst == ObservedState::UNKNOWN || guiFirst != guiSecond)
  {
    setReason("GUI_EVIDENCE_UNKNOWN_OR_CHANGED_DURING_OBSERVATION");
    return std::nullopt;
  }
  evidence.guiReferences = guiFirst == ObservedState::OUTSTANDING
                               ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                               : PresentationTargetRetirementEvidenceState::COMPLETE;

  const auto observeB3 = [this, &target, &setReason](ObservedState& state)
  {
    const auto videoFacts = m_outputTransitionService.ObservePresentationTargetVideoRetirement(
        target.targetGeneration, target.targetIdentity);
    auto provenance = videoFacts.realizations;
    const auto terminalities = videoFacts.terminalities;

    const auto observation = GetPresentationTargetRealizationObservation();

    const auto addProvenance = [&provenance](
                                   const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity& known)
    {
      if (!known.IsStructurallyValid())
        return;
      const auto duplicate = std::find_if(
          provenance.begin(), provenance.end(), [&known](const auto& existing)
          { return existing == known; });
      if (duplicate == provenance.end())
        provenance.push_back(known);
    };

    // A live renderer that currently realizes the retiring target is another
    // retaining participant even if an earlier bind predates the provenance
    // registry. An unrelated successor contributes nothing for this target.
    if (observation.IsParticipating())
    {
      if (!observation.current || observation.rendererExecutionGeneration == 0)
      {
        setReason("REALIZATION_PARTICIPANT_NOT_CURRENT");
        return;
      }
      if (observation.realization && observation.realization->IsStructurallyValid() &&
          observation.realization->binding.targetGeneration == target.targetGeneration &&
          observation.realization->binding.targetIdentity == target.targetIdentity)
      {
        addProvenance({target.targetGeneration, target.targetIdentity,
                       observation.rendererExecutionGeneration});
      }
    }

    if (provenance.empty())
    {
      // No renderer execution lifetime is known to have realized this target.
      state = ObservedState::COMPLETE;
      return;
    }

    for (const auto& known : provenance)
    {
      const auto terminal = std::find_if(
          terminalities.begin(), terminalities.end(), [&known](const auto& terminality)
          {
            return terminality.rendererExecutionGeneration == known.rendererExecutionGeneration &&
                   terminality.targetGeneration == known.targetGeneration &&
                   terminality.targetIdentity == known.targetIdentity;
          });
      if (terminal != terminalities.end())
        continue;

      if (!observation.IsParticipating() || !observation.current ||
          observation.rendererExecutionGeneration != known.rendererExecutionGeneration)
      {
        // We know this execution lifetime retained the target, but have no
        // exact displaced terminal proof and no live observation for it.
        setReason("REALIZATION_PROVENANCE_HAS_NO_EXACT_TERMINALITY");
        return;
      }

      if (!observation.retirement ||
          observation.retirement->targetGeneration != target.targetGeneration ||
          observation.retirement->targetIdentity != target.targetIdentity ||
          observation.retirement->realizations.empty())
      {
        if (observation.realization && observation.realization->IsStructurallyValid() &&
            observation.realization->binding.targetGeneration == target.targetGeneration &&
            observation.realization->binding.targetIdentity == target.targetIdentity &&
            observation.realization->lifecycle != PresentationTargetRealizationLifecycle::TERMINAL)
        {
          state = ObservedState::OUTSTANDING;
        }
        setReason("REALIZATION_RETIREMENT_OBSERVATION_MISSING_OR_EMPTY");
        return;
      }

      for (const auto& realization : observation.retirement->realizations)
      {
        if (!realization.IsStructurallyValid() ||
            realization.binding.targetGeneration != target.targetGeneration ||
            realization.binding.targetIdentity != target.targetIdentity)
        {
          setReason("REALIZATION_RETIREMENT_IDENTITY_MISMATCH");
          return;
        }
        if (realization.lifecycle != PresentationTargetRealizationLifecycle::TERMINAL)
        {
          state = ObservedState::OUTSTANDING;
          setReason("REALIZATION_NOT_TERMINAL");
          return;
        }
      }
    }
    state = ObservedState::COMPLETE;
  };

  ObservedState b3First{ObservedState::UNKNOWN};
  ObservedState b3Second{ObservedState::UNKNOWN};
  observeB3(b3First);
  observeB3(b3Second);
  if (b3First == ObservedState::UNKNOWN || b3First != b3Second)
  {
    if (!diagnosticReason || diagnosticReason->empty())
      setReason("REALIZATION_EVIDENCE_UNKNOWN_OR_CHANGED_DURING_OBSERVATION");
    return std::nullopt;
  }
  evidence.realization = b3First == ObservedState::OUTSTANDING
                             ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                             : PresentationTargetRetirementEvidenceState::COMPLETE;

  PresentationTargetRetirementEvidenceState outputFirst{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
  PresentationTargetRetirementEvidenceState outputSecond{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
  {
    std::unique_lock lock(m_outputAuthorityMutex);
    const auto& coordinator = m_outputAuthority.Coordinator();
    outputFirst = coordinator.ObservePresentationTargetOutputRetirement(target);
    outputSecond = coordinator.ObservePresentationTargetOutputRetirement(target);
  }
  if (outputFirst == PresentationTargetRetirementEvidenceState::UNKNOWN ||
      outputFirst != outputSecond)
  {
    setReason("OUTPUT_EVIDENCE_UNKNOWN_OR_CHANGED_DURING_OBSERVATION");
    return std::nullopt;
  }
  evidence.output = outputFirst;

  {
    std::unique_lock lock(m_presentlock);
    const auto targetSnapshot = m_presentationTargetAuthority.Snapshot();
    if (!targetSnapshot.retiring || targetSnapshot.retiring->generation != targetGeneration ||
        targetSnapshot.retiring->identity != targetIdentity)
    {
      setReason("RETIRING_TARGET_CHANGED_DURING_OBSERVATION");
      return std::nullopt;
    }
  }
  setReason("EVIDENCE_AVAILABLE");
  return evidence;
}

void CRenderManager::RequestPresentationTargetRetirement(
    const KODI::VIDEO::PresentationTargetInstance& target)
{
  if (!target.IsStructurallyValid())
    return;

  const auto result = RequestPresentationTargetRealizationRetirement(
      target.generation, target.identity);
  if (result !=
          KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::REQUESTED &&
      result !=
          KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::ALREADY_REQUESTED &&
      result !=
          KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::NOT_PARTICIPATING)
  {
    CLog::LogF(LOGDEBUG,
               "presentation target realization retirement request not accepted generation={} "
               "result={}",
               target.generation.value, static_cast<int>(result));
  }
}

void CRenderManager::ApplyPresentationTargetRetirementProgress()
{
  using namespace KODI::VIDEO;

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  if (winSystem && winSystem->UsesPlatformPresentationActivation())
    return; // The application-lifetime presentation host conducts native target retirement.

  std::optional<PresentationTargetInstance> retiring;
  {
    std::unique_lock lock(m_presentlock);
    const auto snapshot = m_presentationTargetAuthority.Snapshot();
    if (!snapshot.retiring)
      return;
    retiring = snapshot.retiring;
  }

  if (winSystem && winSystem->PreservesPresentationTargetOnVideoDetach())
  {
    // GUI-only targets need not have a renderer participant. A stale result
    // cannot manufacture evidence: the observation below still checks every
    // exact registered execution lifetime.
    static_cast<void>(RequestPresentationTargetRealizationRetirement(
        retiring->generation, retiring->identity));
  }

  std::string unavailableReason;
  const auto evidence = ObservePresentationTargetRetirementEvidence(
      retiring->generation, retiring->identity, &unavailableReason);

  const auto stateName = [](KODI::VIDEO::PresentationTargetRetirementEvidenceState state)
  {
    using State = KODI::VIDEO::PresentationTargetRetirementEvidenceState;
    switch (state)
    {
      case State::UNKNOWN: return "UNKNOWN";
      case State::OUTSTANDING: return "OUTSTANDING";
      case State::COMPLETE: return "COMPLETE";
    }
    return "INVALID";
  };
  const std::string signature =
      std::to_string(retiring->generation.value) + ":" +
      (evidence ? std::string{"AVAILABLE:"} + stateName(evidence->frameReferences) + ":" +
                      stateName(evidence->guiReferences) + ":" +
                      stateName(evidence->realization) + ":" + stateName(evidence->output)
                : "UNAVAILABLE:" + unavailableReason);
  bool logEvidenceChange{false};
  {
    std::unique_lock lock(m_presentlock);
    if (m_lastPresentationTargetRetirementDiagnostic != signature)
    {
      m_lastPresentationTargetRetirementDiagnostic = signature;
      logEvidenceChange = true;
    }
  }
  if (logEvidenceChange)
  {
    if (evidence)
      CLog::Log(LOGINFO,
                "PRESENTATION-TARGET-RETIREMENT generation={} frameReferences={} "
                "guiReferences={} rendererRealization={} outputResources={} result={}",
                retiring->generation.value, stateName(evidence->frameReferences),
                stateName(evidence->guiReferences), stateName(evidence->realization),
                stateName(evidence->output),
                QualifyPresentationTargetRetirement(
                    m_presentationTargetAuthority.Snapshot(), *evidence) ==
                        PresentationTargetCoordinatorResult::ACCEPTED
                    ? "READY_TO_TERMINALIZE"
                    : "BLOCKED");
    else
      CLog::Log(LOGINFO,
                "PRESENTATION-TARGET-RETIREMENT generation={} result=EVIDENCE_UNAVAILABLE "
                "reason={}",
                retiring->generation.value, unavailableReason);
  }

  if (!evidence)
    return;

  {
    std::unique_lock lock(m_presentlock);
    const auto snapshot = m_presentationTargetAuthority.Snapshot();
    if (!snapshot.retiring || snapshot.retiring->generation != retiring->generation ||
        snapshot.retiring->identity != retiring->identity)
      return;

    if (QualifyPresentationTargetRetirement(snapshot, *evidence) !=
        PresentationTargetCoordinatorResult::ACCEPTED)
      return;

    const auto current = m_presentationTargetAuthority.Snapshot();
    if (!current.retiring || current.retiring->generation != retiring->generation ||
        current.retiring->identity != retiring->identity ||
        current.retiring->useAdmission != PresentationTargetUseAdmission::CLOSED)
      return;

    if (m_presentationTargetAuthority.MarkTerminal(retiring->generation) ==
        PresentationTargetCoordinatorResult::ACCEPTED)
    {
      m_outputTransitionService.ForgetPresentationTargetVideoRetirement(
          retiring->generation, retiring->identity);
    }
  }
}

bool CRenderManager::BindPresentationTargetRealization(
    const KODI::VIDEO::PresentationTargetRealizationBinding& binding)
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  CBaseRenderer* renderer{nullptr};
  uint64_t rendererGeneration{0};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
    rendererGeneration = m_rendererExecutionGeneration;
  }
  if (!renderer || rendererGeneration == 0 || !binding.IsStructurallyValid())
    return false;

  renderer->BindPresentationTargetRealization(binding);

  std::unique_lock stateLock(m_statelock);
  const bool current =
      m_pRenderer == renderer && m_rendererExecutionGeneration == rendererGeneration;
  stateLock.unlock();
  if (!current)
    return false;

  std::unique_lock presentationLock(m_presentlock);
  const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity provenance{
      binding.targetGeneration, binding.targetIdentity, rendererGeneration};
  m_outputTransitionService.RecordPresentationTargetRealization(provenance);
  return true;
}

KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
CRenderManager::RequestPresentationTargetRealizationRetirement(
    const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity)
{
  std::unique_lock lifecycleLock(m_rendererLifecycleMutex);

  CBaseRenderer* renderer{nullptr};
  uint64_t rendererGeneration{0};
  {
    std::unique_lock stateLock(m_statelock);
    renderer = m_pRenderer;
    rendererGeneration = m_rendererExecutionGeneration;
  }
  if (!renderer || rendererGeneration == 0)
  {
    return KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::NOT_PARTICIPATING;
  }

  const auto result = renderer->RequestPresentationTargetRealizationRetirement(
      targetGeneration, targetIdentity);

  std::unique_lock stateLock(m_statelock);
  if (m_pRenderer != renderer || m_rendererExecutionGeneration != rendererGeneration)
  {
    return KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::STALE_TARGET;
  }
  return result;
}

CRenderManager::RetirementLivenessSnapshot
CRenderManager::BuildRetirementLivenessSnapshotLocked(
    std::chrono::steady_clock::time_point now,
    const RetirementLivenessThresholds& thresholds) const
{
  RetirementLivenessSnapshot snapshot;
  snapshot.freeSlotCount = static_cast<size_t>(CountSlots(RenderSlotState::FREE));
  snapshot.reaperHeartbeatSequence = m_retirementReaperHeartbeatSequence;
  snapshot.completionSequence = m_retirementCompletionSequence;
  snapshot.lastExactCompletionStatus = m_lastExactRetirementCompletionStatus;
  snapshot.hasExactCompletion = m_hasExactRetirementCompletion;

  const auto elapsed = [now](std::chrono::steady_clock::time_point then)
  {
    if (then == std::chrono::steady_clock::time_point{} || now < then)
      return std::chrono::milliseconds{};
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - then);
  };
  snapshot.sinceLastReaperHeartbeat = elapsed(m_lastRetirementReaperHeartbeat);
  snapshot.sinceLastExactCompletion = elapsed(m_lastExactRetirementCompletion);

  for (const RenderFrameHandle& handle : m_ownerRetirementHandles)
  {
    if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
      continue;

    const RenderSlotRecord& slot = m_slots[handle.index];
    if (slot.state != RenderSlotState::RETIRING || !slot.presentation ||
        slot.presentation->handle != handle || m_backendHandles[handle.index] != handle)
      continue;

    const PresentationFrame& frame = *slot.presentation;

    RetirementLivenessRecord record;
    record.handle = frame.handle;
    record.identity = frame.identity;
    record.retirementReason = slot.retirementReason;
    record.age = elapsed(slot.retiringSince);
    record.sinceLastProgress = elapsed(slot.lastProgress);
    record.sinceLastReleasePoll = elapsed(slot.lastReleasePoll);
    record.releasePollCount = slot.releasePollCount;
    record.progressSequence = slot.progressSequence;
    record.lastReleaseStatus = slot.lastReleaseStatus;
    record.hasReleaseStatus = slot.hasReleaseStatus;
    record.waitingForPhysicalCompletion =
        frame.submissionDisposition == RendererSubmissionDisposition::BACKEND_RETAINED &&
        slot.physicallyCompletedGeneration != frame.handle.generation;
    record.escalation = ClassifyRetirementLiveness(slot, now, thresholds);
    snapshot.retiring.emplace_back(std::move(record));
  }

  return snapshot;
}

CRenderManager::RetirementLivenessEscalation CRenderManager::ClassifyRetirementLiveness(
    const RenderSlotRecord& slot,
    std::chrono::steady_clock::time_point now,
    const RetirementLivenessThresholds& thresholds)
{
  if (slot.hasReleaseStatus &&
      (slot.lastReleaseStatus == RendererReleaseStatus::STALE_HANDLE ||
       slot.lastReleaseStatus == RendererReleaseStatus::INVALID_HANDLE ||
       slot.lastReleaseStatus == RendererReleaseStatus::SYNC_ERROR ||
       slot.lastReleaseStatus == RendererReleaseStatus::BACKEND_ERROR))
  {
    return RetirementLivenessEscalation::TERMINAL_FAULT;
  }

  if (!thresholds.IsValid() || slot.lastProgress == std::chrono::steady_clock::time_point{} ||
      now < slot.lastProgress)
  {
    return RetirementLivenessEscalation::NORMAL;
  }

  const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - slot.lastProgress);
  if (age >= thresholds.stalled)
    return RetirementLivenessEscalation::STALLED;
  if (age >= thresholds.starvationRisk)
    return RetirementLivenessEscalation::STARVATION_RISK;
  if (age >= thresholds.delayed)
    return RetirementLivenessEscalation::DELAYED;
  return RetirementLivenessEscalation::NORMAL;
}

bool CRenderManager::RecordRetirementReleasePollLocked(
    const PresentationFrame& frame,
    RendererReleaseStatus status,
    std::chrono::steady_clock::time_point now)
{
  const RenderFrameHandle& handle = frame.handle;
  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
    return false;

  RenderSlotRecord& slot = m_slots[handle.index];
  if (slot.state != RenderSlotState::RETIRING || !slot.presentation ||
      slot.presentation->handle != handle || slot.presentation->identity.epoch != frame.identity.epoch ||
      slot.presentation->identity.sequence != frame.identity.sequence ||
      slot.presentation->identity.timelineGeneration != frame.identity.timelineGeneration ||
      m_backendHandles[handle.index] != handle)
  {
    return false;
  }

  // A backend poll is observation, not progress. It updates poll/status
  // evidence but only creation and exact terminal completion advance the
  // liveness progress sequence.
  slot.lastReleasePoll = now;
  ++slot.releasePollCount;
  if (!slot.hasReleaseStatus || slot.lastReleaseStatus != status)
  {
    slot.lastReleaseStatus = status;
    slot.lastStatusChange = now;
    slot.hasReleaseStatus = true;
  }
  return true;
}

CRenderManager::PresentationResourceSnapshot CRenderManager::GetResourceSnapshotLocked(
    const KODI::VIDEO::VideoOutputColorState* output) const
{
  PresentationResourceSnapshot snapshot;
  snapshot.logicalFreeSlots = static_cast<size_t>(CountSlots(RenderSlotState::FREE));
  snapshot.retiringLifetimes = m_ownerRetirementHandles.size();
  snapshot.admissionOpen = m_acceptingPresentations &&
                           m_schedulerLifecycle == KODI::VIDEO::PresentationLifecycleState::RUNNING;
  snapshot.reservationSlots = snapshot.admissionOpen ? snapshot.logicalFreeSlots : 0;
  snapshot.backendCapacity = !m_pRenderer ? RendererSubmissionCapacity::UNKNOWN
      : output ? m_pRenderer->GetSubmissionCapacityForOutput(*output)
               : m_pRenderer->GetSubmissionCapacity();

  snapshot.producerBlock = ClassifyProducerBlock(snapshot.admissionOpen, snapshot.reservationSlots,
                                                 snapshot.backendCapacity);

  return snapshot;
}

CRenderManager::ProducerBlockReason CRenderManager::ClassifyProducerBlock(
    bool admissionOpen, size_t reservationSlots, RendererSubmissionCapacity backendCapacity)
{
  if (!admissionOpen)
    return ProducerBlockReason::ADMISSION_CLOSED;
  if (reservationSlots == 0)
    return ProducerBlockReason::LOGICAL_OWNERSHIP;
  if (IsRendererSubmissionCapacityBlocked(backendCapacity))
    return ProducerBlockReason::BACKEND_CAPACITY;
  return ProducerBlockReason::NONE;
}

CRenderManager::PictureSubmissionResult CRenderManager::ClassifySubmissionResult(
    RendererSubmissionStatus status)
{
  switch (status)
  {
    case RendererSubmissionStatus::RETRY_LATER:
      return PictureSubmissionResult::BACKEND_CAPACITY_BLOCKED;
    case RendererSubmissionStatus::OPERATION_BUSY:
      return PictureSubmissionResult::GRAPH_OPERATION_BUSY;
    case RendererSubmissionStatus::ACCEPTED:
      return PictureSubmissionResult::ACCEPTED;
    case RendererSubmissionStatus::INVALID_HANDLE:
    case RendererSubmissionStatus::UNSUPPORTED_RESOURCE:
    case RendererSubmissionStatus::STALE_HANDLE:
    case RendererSubmissionStatus::BACKEND_ERROR:
      return PictureSubmissionResult::BACKEND_REJECTED;
  }
  return PictureSubmissionResult::BACKEND_REJECTED;
}

const CRenderManager::PresentationFrame* CRenderManager::FindSlotPresentationLocked(
    const RenderFrameHandle& handle, RenderSlotState expected) const
{
  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
    return nullptr;

  const RenderSlotRecord& slot = m_slots[handle.index];
  if (slot.state != expected || !slot.presentation.has_value() ||
      slot.presentation->handle != handle)
    return nullptr;

  return &*slot.presentation;
}

std::optional<CRenderManager::PresentationFrame> CRenderManager::GetSlotPresentation(
    const RenderFrameHandle& handle, RenderSlotState expected) const
{
  if (const auto* frame = FindSlotPresentationLocked(handle, expected))
    return *frame;
  return std::nullopt;
}

int CRenderManager::CountSlots(RenderSlotState state) const
{
  if (state == RenderSlotState::RETIRING)
    return static_cast<int>(m_ownerRetirementHandles.size());

  int count = 0;

  for (int index = 1; index < m_QueueSize; ++index)
  {
    if (m_slots[index].state == state)
      ++count;
  }

  return count;
}

const char* CRenderManager::SlotTransitionReasonName(RenderSlotTransitionReason reason)
{
  switch (reason)
  {
    case RenderSlotTransitionReason::SUBMISSION_RESERVATION:
      return "renderer submission reservation";
    case RenderSlotTransitionReason::SUBMISSION_ACCEPTED:
      return "renderer submission accepted";
    case RenderSlotTransitionReason::SUBMISSION_CANCELLATION:
      return "renderer submission cancellation";
    case RenderSlotTransitionReason::RETAIN_SKIPPED_LATE_FRAME:
      return "retain skipped late frame";
    case RenderSlotTransitionReason::SELECT_DUE_FRAME:
      return "select due frame for presentation";
    case RenderSlotTransitionReason::RETAIN_CURRENT_NEAR_DUE:
      return "retain current for near-due presentation";
    case RenderSlotTransitionReason::SELECT_FIRST_NEAR_DUE:
      return "select first near-due presentation";
    case RenderSlotTransitionReason::PHYSICAL_COMPLETION:
      return "exact physical completion";
    case RenderSlotTransitionReason::RETIRE_QUEUED_PRESENTATION:
      return "retire queued presentation";
    case RenderSlotTransitionReason::RETIRE_CURRENT_PRESENTATION:
      return "retire current presentation";
    case RenderSlotTransitionReason::RETIRE_PAST_PRESENTATION:
      return "retire past presentation";
    case RenderSlotTransitionReason::RETAIN_CURRENT_OUTPUT_PENDING:
      return "retain current while selected output is pending";
  }

  return "unknown";
}

const char* CRenderManager::RetirementReasonName(RendererRetirementReason reason)
{
  switch (reason)
  {
    case RendererRetirementReason::NONE:
      return "none";
    case RendererRetirementReason::SUBMISSION_REJECTED:
      return "submission rejected";
    case RendererRetirementReason::SUBMISSION_COMMIT_FAILED:
      return "submission commit failed";
    case RendererRetirementReason::SUBMISSION_OVERTAKEN:
      return "submission overtaken";
    case RendererRetirementReason::PRESENTATION_SUPERSEDED:
      return "presentation superseded";
    case RendererRetirementReason::FRAME_REALIZATION_FAILED:
      return "frame realization failed";
    case RendererRetirementReason::SCHEDULER_DROPPED:
      return "scheduler dropped";
    case RendererRetirementReason::BUFFER_STARVATION:
      return "buffer starvation";
    case RendererRetirementReason::TIMELINE_INVALIDATION:
      return "timeline invalidation";
    case RendererRetirementReason::PRESENTATION_RESET:
      return "presentation reset";
    case RendererRetirementReason::RENDERER_RECONFIGURE:
      return "renderer reconfigure";
    case RendererRetirementReason::SHUTDOWN:
      return "shutdown";
    case RendererRetirementReason::OWNERSHIP_CONTAINMENT:
      return "ownership containment";
  }

  return "unknown";
}

const char* CRenderManager::RenderSlotStateName(RenderSlotState state)
{
  switch (state)
  {
    case RenderSlotState::UNAVAILABLE:
      return "UNAVAILABLE";
    case RenderSlotState::FREE:
      return "FREE";
    case RenderSlotState::SUBMITTING:
      return "SUBMITTING";
    case RenderSlotState::QUEUED:
      return "QUEUED";
    case RenderSlotState::PRESENT_CURRENT:
      return "PRESENT_CURRENT";
    case RenderSlotState::PRESENT_PAST:
      return "PRESENT_PAST";
    case RenderSlotState::RETIRING:
      return "RETIRING";
  }

  return "UNKNOWN";
}

const char* CRenderManager::RendererReleaseStatusName(
    RendererReleaseStatus status)
{
  switch (status)
  {
    case RendererReleaseStatus::PENDING:
      return "PENDING";
    case RendererReleaseStatus::PENDING_OPERATION:
      return "PENDING_OPERATION";
    case RendererReleaseStatus::RELEASED:
      return "RELEASED";
    case RendererReleaseStatus::STALE_HANDLE:
      return "STALE_HANDLE";
    case RendererReleaseStatus::INVALID_HANDLE:
      return "INVALID_HANDLE";
    case RendererReleaseStatus::SYNC_ERROR:
      return "SYNC_ERROR";
    case RendererReleaseStatus::BACKEND_ERROR:
      return "BACKEND_ERROR";
  }

  return "UNKNOWN";
}

bool CRenderManager::IsSlotTransitionAllowed(RenderSlotState from, RenderSlotState to)
{
  switch (from)
  {
    case RenderSlotState::FREE:
      return to == RenderSlotState::SUBMITTING;

    case RenderSlotState::SUBMITTING:
      return to == RenderSlotState::QUEUED || to == RenderSlotState::RETIRING ||
             to == RenderSlotState::FREE;

    case RenderSlotState::QUEUED:
      return to == RenderSlotState::PRESENT_CURRENT || to == RenderSlotState::PRESENT_PAST ||
             to == RenderSlotState::RETIRING;

    case RenderSlotState::PRESENT_CURRENT:
      return to == RenderSlotState::PRESENT_PAST || to == RenderSlotState::RETIRING;

    case RenderSlotState::PRESENT_PAST:
      return to == RenderSlotState::RETIRING;

    case RenderSlotState::RETIRING:
      return to == RenderSlotState::FREE;

    case RenderSlotState::UNAVAILABLE:
      return false;
  }

  return false;
}

void CRenderManager::InsertQueuedPresentationInTimingOrder(const PresentationFrame& frame)
{
  // m_presentlock protects the queue and the slot registry. A decoded output
  // retains its immutable VideoPictureIdentity and RenderFrameHandle; this
  // boundary orders only presentation timing. In particular, it does not use
  // PTS to associate, replace, or manufacture frame ownership.
  const bool reverse = m_dvdClock.GetTimingSnapshot().playbackSpeed < 0.0;
  auto insertion = m_queued.end();

  for (auto queued = m_queued.begin(); queued != m_queued.end(); ++queued)
  {
    const auto existing = GetSlotPresentation(*queued, RenderSlotState::QUEUED);
    if (!existing)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY queue-order insertion found invalid queued handle={} incoming={} "
                 "identity={}:{}:{}",
                 queued->ToString(), frame.handle.ToString(), frame.identity.epoch,
                 frame.identity.sequence, frame.identity.timelineGeneration);
      // Preserve the existing queue unchanged rather than inferring an owner
      // from a malformed entry. The scheduler will retain its fail-closed
      // INVALID_QUEUE_ORDER protection for this independent invariant breach.
      m_queued.push_back(frame.handle);
      return;
    }

    const bool precedes = reverse ? frame.pts > existing->pts : frame.pts < existing->pts;
    if (precedes)
    {
      insertion = queued;
      CLog::LogF(LOGDEBUG,
                 "SCHEDULER-ORDER queued-reordered handle={} identity={}:{}:{} pts={} "
                 "beforeHandle={} beforeIdentity={}:{}:{} beforePts={} direction={}",
                 frame.handle.ToString(), frame.identity.epoch, frame.identity.sequence,
                 frame.identity.timelineGeneration, frame.pts, existing->handle.ToString(),
                 existing->identity.epoch, existing->identity.sequence,
                 existing->identity.timelineGeneration, existing->pts,
                 reverse ? "REVERSE" : "FORWARD");
      break;
    }
  }

  // Equal presentation timestamps retain decoder-output order. This keeps the
  // queue deterministic without assigning identity from timing information.
  m_queued.insert(insertion, frame.handle);
}

void CRenderManager::CommitSlotTransition(const PresentationFrame& frame,
                                                RenderSlotState next)
{
  RenderSlotRecord& slot = m_slots[frame.handle.index];
  const RenderSlotState previous = slot.state;
  const RenderFrameHandle handle = frame.handle;
  const bool traceTransition = KODI::UTILS::CAUSAL::Enabled();
  std::array<uint64_t, 12> transitionFacts{};
  if (traceTransition)
    transitionFacts = {KODI::UTILS::CurrentFlightApplicationIteration(), frame.identity.epoch,
                       frame.identity.sequence, frame.identity.timelineGeneration,
                       uint64_t(handle.index), handle.generation,
                       static_cast<uint64_t>(previous), static_cast<uint64_t>(next), 0, 0,
                       frame.workTicket ? frame.workTicket->identity.authorityGeneration : 0,
                       frame.workTicket ? frame.workTicket->identity.value : 0};

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RENDER_MANAGER,
      next == RenderSlotState::FREE || next == RenderSlotState::UNAVAILABLE
          ? KODI::UTILS::FlightEvent::RETIRE
          : KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(next), static_cast<uint16_t>(previous),
      {frame.identity.epoch, frame.identity.sequence, frame.identity.timelineGeneration,
       static_cast<uint64_t>(frame.handle.index), frame.handle.generation,
       static_cast<uint64_t>(previous), static_cast<uint64_t>(next), 0});

  const auto eraseQueued = [this, &handle]()
  {
    const auto queued = std::find(m_queued.begin(), m_queued.end(), handle);
    if (queued != m_queued.end())
      m_queued.erase(queued);
  };

  slot.state = next;
  slot.selectionReservation.reset();
  if (next == RenderSlotState::RETIRING)
  {
    if (std::find(m_ownerRetirementHandles.begin(), m_ownerRetirementHandles.end(), handle) ==
        m_ownerRetirementHandles.end())
    {
      const bool firstRetirement = m_ownerRetirementHandles.empty();
      m_ownerRetirementHandles.emplace_back(handle);
      if (firstRetirement)
        m_ownerRetirementPending.store(true, std::memory_order_release);
    }
  }
  else if (next == RenderSlotState::FREE || next == RenderSlotState::UNAVAILABLE)
  {
    const auto retirement =
        std::find(m_ownerRetirementHandles.begin(), m_ownerRetirementHandles.end(), handle);
    if (retirement != m_ownerRetirementHandles.end())
    {
      m_ownerRetirementHandles.erase(retirement);
      if (m_ownerRetirementHandles.empty())
        m_ownerRetirementPending.store(false, std::memory_order_release);
    }
  }

  if (next == RenderSlotState::RETIRING && !slot.retireRequestedLogged)
  {
    CLog::Log(LOGDEBUG,
              "COLOR-RETIRE handle={} identity={}:{}:{} reason={} requested=yes "
              "rendererRelease=pending backendComplete=no "
              "retained=awaiting-terminal-release final=no",
              frame.handle.ToString(), frame.identity.epoch, frame.identity.sequence,
              frame.identity.timelineGeneration, RetirementReasonName(slot.retirementReason));
    slot.retireRequestedLogged = true;
    slot.retirePendingLogged = false;
  }

  if (next == RenderSlotState::FREE || next == RenderSlotState::UNAVAILABLE)
  {
    slot.candidateInputRetentionLease.reset();
    slot.physicallyPresentedTicket.reset();
    slot.presentation.reset();
    slot.retirementReason = RendererRetirementReason::NONE;
    slot.retirementNotificationPending = false;
    slot.physicallyCompletedGeneration = 0;
    slot.retireRequestedLogged = false;
    slot.retirePendingLogged = false;
    slot.retiringSince = {};
    slot.lastReleasePoll = {};
    slot.lastStatusChange = {};
    slot.lastProgress = {};
    slot.releasePollCount = 0;
    slot.progressSequence = 0;
    slot.lastReleaseStatus = RendererReleaseStatus::PENDING;
    slot.hasReleaseStatus = false;
  }
  else
  {
    auto retainedFrame = frame;
    if (next == RenderSlotState::PRESENT_CURRENT && retainedFrame.workTicket)
    {
      retainedFrame.presentationEligibility =
          KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE;
      retainedFrame.presentationEligibilityReason =
          KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_CURRENT;
    }
    if (next == RenderSlotState::RETIRING)
    {
      retainedFrame.workTicketRevoked = true;
      retainedFrame.presentationEligibility =
          KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
      retainedFrame.presentationEligibilityReason =
          KODI::VIDEO::VideoPresentationEligibilityReason::WORK_REVOKED;
      if (retainedFrame.presentationPermit)
      {
        const auto permit = m_videoPresentationPermits.find(
            retainedFrame.presentationPermit->identity.value);
        if (permit != m_videoPresentationPermits.end() &&
            permit->second.state ==
                KODI::VIDEO::VideoPresentationPermitState::RESERVED)
        {
          const auto& retainedLease = permit->second.retentionLease;
          const bool exactTransactionRetention = retainedLease &&
              permit->second.permit.outputRetentionLeaseIdentity ==
                  std::optional{retainedLease->identity} &&
              retainedLease->boundPermit == permit->second.permit.identity &&
              retainedLease->workTicket == permit->second.permit.workTicket &&
              retainedLease->output == permit->second.permit.output &&
              retainedLease->state ==
                  KODI::VIDEO::VideoPresentationOutputRetentionLeaseState::PERMIT_RESERVED;
          if (!exactTransactionRetention)
          {
            permit->second.state = KODI::VIDEO::VideoPresentationPermitState::REVOKED;
            KODI::UTILS::RecordFlightEvent(
                KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
                KODI::UTILS::FlightEvent::REVOKE,
                static_cast<uint16_t>(KODI::VIDEO::VideoPresentationPermitState::REVOKED), 7,
                {permit->second.permit.identity.value,
                 permit->second.permit.workTicketIdentity.value,
                 permit->second.permit.source.epoch, permit->second.permit.source.sequence,
                 permit->second.permit.source.timelineGeneration,
                 permit->second.permit.schedulerLifecycleGeneration,
                 m_schedulerLifecycleGeneration, permit->second.permit.timelineGeneration,
                 permit->second.permit.output.publicationGeneration,
                 permit->second.permit.output.slotGeneration,
                 permit->second.permit.feedbackId, 0});
          }
        }
      }
    }
    slot.presentation = std::move(retainedFrame);
    if (next == RenderSlotState::SUBMITTING)
      slot.physicallyCompletedGeneration = 0;
  }

  switch (next)
  {
    case RenderSlotState::QUEUED:
      eraseQueued();
      InsertQueuedPresentationInTimingOrder(frame);
      if (m_current == handle)
        m_current = RenderFrameHandle::ReservedPresentation();
      if (m_past == handle)
        m_past = {};
      break;

    case RenderSlotState::PRESENT_CURRENT:
      eraseQueued();
      m_current = handle;
      if (m_past == handle)
        m_past = {};
      break;

    case RenderSlotState::PRESENT_PAST:
      eraseQueued();
      if (m_current == handle)
        m_current = RenderFrameHandle::ReservedPresentation();
      m_past = handle;
      break;

    case RenderSlotState::SUBMITTING:
    case RenderSlotState::RETIRING:
    case RenderSlotState::FREE:
    case RenderSlotState::UNAVAILABLE:
      eraseQueued();
      if (m_current == handle)
        m_current = RenderFrameHandle::ReservedPresentation();
      if (m_past == handle)
        m_past = {};
      break;
  }

  if (traceTransition)
  {
    transitionFacts[8] = m_queued.size();
    transitionFacts[9] = m_ownerRetirementHandles.size();
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::SLOT_TRANSITION,
        KODI::UTILS::FlightEvent::COMPLETE, static_cast<uint16_t>(next), transitionFacts);
  }

  CLog::LogF(LOGDEBUG,
             "SLOTTRANSACTION commit slot={} generation={} registry={}->{} queued={} current={} "
             "past={}",
             handle.index, handle.generation, static_cast<int>(previous), static_cast<int>(next),
             m_queued.size(), m_current.ToString(), m_past.ToString());
}

void CRenderManager::CommitSlotRetirement(const PresentationFrame& frame,
                                          RendererRetirementReason reason)
{
  RenderSlotRecord& slot = m_slots[frame.handle.index];

  if (reason == RendererRetirementReason::NONE)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY retirement commit missing reason slot={} generation={} "
               "identity={}:{}:{} state={}",
               frame.handle.index, frame.handle.generation, frame.identity.epoch,
               frame.identity.sequence, frame.identity.timelineGeneration,
               static_cast<int>(slot.state));
    return;
  }

  slot.retirementReason = reason;
  slot.retirementNotificationPending = true;
  slot.physicallyCompletedGeneration = 0;
  const auto now = std::chrono::steady_clock::now();
  slot.retiringSince = now;
  slot.lastReleasePoll = {};
  slot.lastStatusChange = now;
  slot.lastProgress = now;
  slot.releasePollCount = 0;
  ++slot.progressSequence;
  slot.lastReleaseStatus = RendererReleaseStatus::PENDING;
  slot.hasReleaseStatus = false;

  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                             "FRAMEOWNER lifecycle operation=retire handle={} identity={}:{}:{} "
                             "state={}->{} retirementReason={} rendererGeneration={} "
                             "releaseResult=not-requested action=retain",
                             frame.handle.ToString(), frame.identity.epoch, frame.identity.sequence,
                             frame.identity.timelineGeneration, RenderSlotStateName(slot.state),
                             RenderSlotStateName(RenderSlotState::RETIRING),
                             RetirementReasonName(reason), frame.colorPolicy.rendererGeneration);

  CommitSlotTransition(frame, RenderSlotState::RETIRING);
  NotifyOwnerRendererRetirement();
}

CRenderManager::RenderSlotTransitionResult CRenderManager::ValidateSlotTransition(
    const PresentationFrame& frame,
    RenderSlotState expected,
    RenderSlotState next,
    RenderSlotTransitionReason reason) const
{
  const RenderFrameHandle& handle = frame.handle;

  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY transition rejected invalid frame={} reason={}",
               frame.ToString(), SlotTransitionReasonName(reason));
    return RenderSlotTransitionResult::INVALID_FRAME;
  }

  const RenderSlotRecord& slot = m_slots[handle.index];

  if (slot.state != expected)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY transition source mismatch slot={} generation={} expected={} "
               "actual={} next={} reason={}",
               handle.index, handle.generation, static_cast<int>(expected),
               static_cast<int>(slot.state), static_cast<int>(next),
               SlotTransitionReasonName(reason));
    return RenderSlotTransitionResult::SOURCE_MISMATCH;
  }

  if (!IsSlotTransitionAllowed(expected, next))
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY transition rejected illegal edge slot={} generation={} from={} to={} "
               "reason={}",
               handle.index, handle.generation, static_cast<int>(expected), static_cast<int>(next),
               SlotTransitionReasonName(reason));
    return RenderSlotTransitionResult::ILLEGAL_EDGE;
  }

  if (slot.presentation.has_value() && slot.presentation->handle != handle)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY transition stale generation slot={} incoming={} existing={} reason={}",
               handle.index, handle.ToString(), slot.presentation->handle.ToString(),
               SlotTransitionReasonName(reason));
    return RenderSlotTransitionResult::STALE_GENERATION;
  }

  return RenderSlotTransitionResult::SUCCESS;
}

CRenderManager::RenderSlotTransitionResult CRenderManager::TransitionSlot(
    const PresentationFrame& frame,
    RenderSlotState expected,
    RenderSlotState next,
    RenderSlotTransitionReason reason)
{
  const auto validation = ValidateSlotTransition(frame, expected, next, reason);
  if (validation != RenderSlotTransitionResult::SUCCESS)
    return validation;

  CommitSlotTransition(frame, next);

  CLog::LogF(LOGDEBUG, "SLOTREGISTRY transition slot={} generation={} {}->{} reason={}",
             frame.handle.index, frame.handle.generation, static_cast<int>(expected),
             static_cast<int>(next), SlotTransitionReasonName(reason));

  return RenderSlotTransitionResult::SUCCESS;
}

CRenderManager::RenderSlotTransitionResult CRenderManager::TransitionSlotToRetiring(
    const PresentationFrame& frame,
    RenderSlotState expected,
    RenderSlotTransitionReason transitionReason,
    RendererRetirementReason retirementReason)
{
  if (retirementReason == RendererRetirementReason::NONE)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY retirement transition missing reason slot={} generation={} "
               "identity={}:{}:{} from={}",
               frame.handle.index, frame.handle.generation, frame.identity.epoch,
               frame.identity.sequence, frame.identity.timelineGeneration,
               static_cast<int>(expected));
    return RenderSlotTransitionResult::ILLEGAL_EDGE;
  }

  const auto validation =
      ValidateSlotTransition(frame, expected, RenderSlotState::RETIRING, transitionReason);
  if (validation != RenderSlotTransitionResult::SUCCESS)
    return validation;

  CommitSlotRetirement(frame, retirementReason);

  CLog::LogF(LOGDEBUG,
             "SLOTREGISTRY transition slot={} generation={} {}->{} reason={} retirement={}",
             frame.handle.index, frame.handle.generation, static_cast<int>(expected),
             static_cast<int>(RenderSlotState::RETIRING),
             SlotTransitionReasonName(transitionReason),
             RetirementReasonName(retirementReason));

  return RenderSlotTransitionResult::SUCCESS;
}

bool CRenderManager::ReplaceCurrentWithQueued(const PresentationFrame& current,
                                              const PresentationFrame& queued,
                                              RenderSlotTransitionReason reason)
{
  const RenderFrameHandle& queuedHandle = queued.handle;

  if (!queuedHandle.QueueIndexValid(m_QueueSize) || !queuedHandle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY replace rejected invalid queued frame={} reason={}",
               queued.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  RenderSlotRecord& queuedSlot = m_slots[queuedHandle.index];

  if (queuedSlot.state != RenderSlotState::QUEUED || !queuedSlot.presentation.has_value() ||
      queuedSlot.presentation->handle != queuedHandle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY replace queued mismatch frame={} state={} reason={}",
               queued.ToString(), static_cast<int>(queuedSlot.state),
               SlotTransitionReasonName(reason));
    return false;
  }

  const bool hasCurrent =
      current.handle.QueueIndexValid(m_QueueSize) && current.handle.HasGeneration();

  RenderSlotRecord* currentSlot = nullptr;

  if (hasCurrent)
  {
    const RenderFrameHandle& currentHandle = current.handle;
    currentSlot = &m_slots[currentHandle.index];

    if (currentHandle == queuedHandle)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY replace current and queued are identical frame={} reason={}",
                 queued.ToString(), SlotTransitionReasonName(reason));
      return false;
    }

    if (currentSlot->state != RenderSlotState::PRESENT_CURRENT ||
        !currentSlot->presentation.has_value() ||
        currentSlot->presentation->handle != currentHandle)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY replace current mismatch frame={} state={} reason={}",
                 current.ToString(), static_cast<int>(currentSlot->state),
                 SlotTransitionReasonName(reason));
      return false;
    }
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];

    if (slot.state != RenderSlotState::PRESENT_CURRENT)
      continue;

    if (!hasCurrent || index != current.handle.index)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY replace found unexpected current slot={} incoming={} reason={}",
                 index, queued.ToString(), SlotTransitionReasonName(reason));
      return false;
    }
  }

  if (currentSlot)
    CommitSlotRetirement(current, RendererRetirementReason::PRESENTATION_SUPERSEDED);

  CommitSlotTransition(queued, RenderSlotState::PRESENT_CURRENT);

  CLog::LogF(LOGDEBUG, "SLOTREGISTRY replace current={} queued={} reason={}",
             current.handle.ToString(), queued.handle.ToString(), SlotTransitionReasonName(reason));

  return true;
}

bool CRenderManager::RetainCurrentAndPresentQueued(const PresentationFrame& current,
                                                   const PresentationFrame& queued,
                                                   RenderSlotTransitionReason reason)
{
  const RenderFrameHandle& currentHandle = current.handle;
  const RenderFrameHandle& queuedHandle = queued.handle;

  if (!currentHandle.QueueIndexValid(m_QueueSize) || !currentHandle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retain rejected invalid current frame={} reason={}",
               current.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  if (!queuedHandle.QueueIndexValid(m_QueueSize) || !queuedHandle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retain rejected invalid queued frame={} reason={}",
               queued.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  if (currentHandle == queuedHandle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retain current and queued are identical frame={} reason={}",
               queued.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  RenderSlotRecord& currentSlot = m_slots[currentHandle.index];
  RenderSlotRecord& queuedSlot = m_slots[queuedHandle.index];

  if (currentSlot.state != RenderSlotState::PRESENT_CURRENT ||
      !currentSlot.presentation.has_value() || currentSlot.presentation->handle != currentHandle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retain current mismatch frame={} state={} reason={}",
               current.ToString(), static_cast<int>(currentSlot.state),
               SlotTransitionReasonName(reason));
    return false;
  }

  if (reason == RenderSlotTransitionReason::RETAIN_CURRENT_OUTPUT_PENDING &&
      !IsExactUnpresentedOutputPredecessorLocked(current, RenderSlotState::PRESENT_CURRENT))
  {
    CLog::LogF(LOGDEBUG,
               "SLOTREGISTRY retain current rejected ineligible output predecessor frame={} "
               "reason={}",
               current.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  if (queuedSlot.state != RenderSlotState::QUEUED || !queuedSlot.presentation.has_value() ||
      queuedSlot.presentation->handle != queuedHandle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retain queued mismatch frame={} state={} reason={}",
               queued.ToString(), static_cast<int>(queuedSlot.state),
               SlotTransitionReasonName(reason));
    return false;
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];

    if (slot.state == RenderSlotState::PRESENT_CURRENT && index != currentHandle.index)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY retain found unexpected current slot={} incoming={} reason={}",
                 index, queued.ToString(), SlotTransitionReasonName(reason));
      return false;
    }

    if (slot.state == RenderSlotState::PRESENT_PAST)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY retain found occupied past slot={} incoming={} reason={}",
                 index, queued.ToString(), SlotTransitionReasonName(reason));
      return false;
    }
  }

  auto retainedCurrent = current;
  retainedCurrent.presentationEligibility =
      KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE;
  retainedCurrent.presentationEligibilityReason =
      reason == RenderSlotTransitionReason::RETAIN_CURRENT_OUTPUT_PENDING
          ? KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_OUTPUT_PENDING
          : KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE;
  CommitSlotTransition(retainedCurrent, RenderSlotState::PRESENT_PAST);
  CommitSlotTransition(queued, RenderSlotState::PRESENT_CURRENT);

  CLog::LogF(LOGDEBUG, "SLOTREGISTRY retain current={} queued={} reason={}",
             currentHandle.ToString(), queuedHandle.ToString(), SlotTransitionReasonName(reason));

  return true;
}

bool CRenderManager::RetainSkippedQueuedFrame(const PresentationFrame& previousPast,
                                              const PresentationFrame& skipped,
                                              RenderSlotTransitionReason reason)
{
  const RenderFrameHandle& skippedHandle = skipped.handle;

  if (!skippedHandle.QueueIndexValid(m_QueueSize) || !skippedHandle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY skipped retention rejected invalid queued frame={} reason={}",
               skipped.ToString(), SlotTransitionReasonName(reason));
    return false;
  }

  RenderSlotRecord& skippedSlot = m_slots[skippedHandle.index];

  if (skippedSlot.state != RenderSlotState::QUEUED || !skippedSlot.presentation.has_value() ||
      skippedSlot.presentation->handle != skippedHandle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY skipped queued mismatch frame={} state={} reason={}",
               skipped.ToString(), static_cast<int>(skippedSlot.state),
               SlotTransitionReasonName(reason));
    return false;
  }

  const bool hasPreviousPast =
      previousPast.handle.QueueIndexValid(m_QueueSize) && previousPast.handle.HasGeneration();

  RenderSlotRecord* previousPastSlot = nullptr;

  if (hasPreviousPast)
  {
    const RenderFrameHandle& previousPastHandle = previousPast.handle;

    if (previousPastHandle == skippedHandle)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY skipped frame matches previous past frame={} reason={}",
                 skipped.ToString(), SlotTransitionReasonName(reason));
      return false;
    }

    previousPastSlot = &m_slots[previousPastHandle.index];

    if (previousPastSlot->state != RenderSlotState::PRESENT_PAST ||
        !previousPastSlot->presentation.has_value() ||
        previousPastSlot->presentation->handle != previousPastHandle)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY previous past mismatch frame={} state={} reason={}",
                 previousPast.ToString(), static_cast<int>(previousPastSlot->state),
                 SlotTransitionReasonName(reason));
      return false;
    }
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];

    if (slot.state == RenderSlotState::PRESENT_PAST &&
        (!hasPreviousPast || index != previousPast.handle.index))
    {
      CLog::LogF(
          LOGERROR,
          "SLOTREGISTRY skipped retention found unexpected past slot={} incoming={} reason={}",
          index, skipped.ToString(), SlotTransitionReasonName(reason));
      return false;
    }
  }

  if (previousPastSlot)
    CommitSlotRetirement(previousPast, RendererRetirementReason::PRESENTATION_SUPERSEDED);

  PresentationFrame schedulerDropped = skipped;
  schedulerDropped.presentationEligibility =
      KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE;
  schedulerDropped.presentationEligibilityReason =
      KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_DROPPED;
  CommitSlotTransition(schedulerDropped, RenderSlotState::PRESENT_PAST);

  CLog::LogF(LOGDEBUG, "SLOTREGISTRY retain skipped previousPast={} skipped={} reason={}",
             previousPast.handle.ToString(), skippedHandle.ToString(),
             SlotTransitionReasonName(reason));

  return true;
}

CRenderManager::OwnershipValidationResult CRenderManager::ValidateSlotRegistry() const
{
  OwnershipValidationResult result;
  int currentCount = 0;
  int pastCount = 0;

  for (int index = 0; index < NUM_BUFFERS; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];

    const bool retiring = slot.state == RenderSlotState::RETIRING;
    const bool hasRetirementReason =
        slot.retirementReason != RendererRetirementReason::NONE;

    if (retiring != hasRetirementReason)
    {
      CLog::LogF(LOGERROR,
                 "SLOTREGISTRY retirement reason invariant failed slot={} state={} "
                 "retirementReason={}",
                 index, static_cast<int>(slot.state),
                 RetirementReasonName(slot.retirementReason));
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    if (slot.physicallyCompletedGeneration != 0 &&
        (!retiring || !slot.presentation.has_value() ||
         slot.presentation->handle.generation !=
             slot.physicallyCompletedGeneration ||
         slot.presentation->submissionDisposition !=
             RendererSubmissionDisposition::BACKEND_RETAINED))
    {
      CLog::LogF(
          LOGERROR,
          "SLOTREGISTRY physical completion invariant failed slot={} state={} "
          "completedGeneration={} presentation={}",
          index, static_cast<int>(slot.state),
          slot.physicallyCompletedGeneration,
          slot.presentation.has_value() ? slot.presentation->ToString() : "none");
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    const bool active =
        slot.state == RenderSlotState::SUBMITTING || slot.state == RenderSlotState::QUEUED ||
        slot.state == RenderSlotState::PRESENT_CURRENT ||
        slot.state == RenderSlotState::PRESENT_PAST || slot.state == RenderSlotState::RETIRING;

    if (slot.state == RenderSlotState::PRESENT_CURRENT)
      ++currentCount;
    if (slot.state == RenderSlotState::PRESENT_PAST)
      ++pastCount;

    if (active && !slot.presentation.has_value())
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY active slot missing presentation slot={} state={}", index,
                 static_cast<int>(slot.state));
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    if (!active && slot.presentation.has_value())
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY inactive slot owns presentation slot={} state={} frame={}",
                 index, static_cast<int>(slot.state), slot.presentation->ToString());
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    if (index == 0 && slot.state != RenderSlotState::UNAVAILABLE)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY reserved slot zero has state={}",
                 static_cast<int>(slot.state));
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    if (index >= m_QueueSize && slot.state != RenderSlotState::UNAVAILABLE)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY out-of-pool slot={} queueSize={} state={}", index,
                 m_QueueSize, static_cast<int>(slot.state));
      result.Record(OwnershipValidationFailure::REGISTRY);
    }

    if (slot.presentation.has_value())
    {
      const PresentationFrame& frame = *slot.presentation;
      if (frame.handle.index != index)
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY handle index mismatch slot={} frame={}", index,
                   frame.ToString());
        result.Record(OwnershipValidationFailure::REGISTRY);
      }
      if (!frame.handle.HasGeneration())
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY active presentation missing generation slot={} frame={}",
                   index, frame.ToString());
        result.Record(OwnershipValidationFailure::REGISTRY);
      }
    }
  }

  if (currentCount > 1)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY multiple current presentations count={}", currentCount);
    result.Record(OwnershipValidationFailure::REGISTRY);
  }
  if (pastCount > 1)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY multiple past presentations count={}", pastCount);
    result.Record(OwnershipValidationFailure::REGISTRY);
  }

  return result;
}

CRenderManager::OwnershipValidationResult CRenderManager::ValidateCompatibilityViews() const
{
  OwnershipValidationResult result;
  std::array<int, NUM_BUFFERS> queuedReferences{};

  for (const RenderFrameHandle& handle : m_queued)
  {
    if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
    {
      CLog::LogF(LOGERROR, "SLOTVIEW invalid QUEUED reference handle={}", handle.ToString());
      result.Record(OwnershipValidationFailure::COMPATIBILITY_VIEW);
      continue;
    }

    ++queuedReferences[handle.index];
    const RenderSlotRecord& slot = m_slots[handle.index];
    if (slot.state != RenderSlotState::QUEUED || !slot.presentation.has_value() ||
        slot.presentation->handle != handle)
    {
      CLog::LogF(LOGERROR, "SLOTVIEW QUEUED mismatch handle={} registryState={}", handle.ToString(),
                 static_cast<int>(slot.state));
      result.Record(OwnershipValidationFailure::COMPATIBILITY_VIEW);
    }
  }

  const auto validateRole =
      [this, &result](const PresentationFrame& frame, RenderSlotState expected, const char* role)
  {
    const RenderFrameHandle& handle = frame.handle;
    if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
      return;

    const RenderSlotRecord& slot = m_slots[handle.index];
    if (slot.state != expected || !slot.presentation.has_value() ||
        slot.presentation->handle != handle)
    {
      CLog::LogF(LOGERROR, "SLOTVIEW {} mismatch frame={} registryState={}", role, frame.ToString(),
                 static_cast<int>(slot.state));
      result.Record(OwnershipValidationFailure::COMPATIBILITY_VIEW);
    }
  };

  validateRole(GetCurrentPresentation(), RenderSlotState::PRESENT_CURRENT, "CURRENT");
  validateRole(GetPastPresentation(), RenderSlotState::PRESENT_PAST, "PAST");

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (queuedReferences[index] > 1)
    {
      CLog::LogF(LOGERROR, "SLOTVIEW duplicate QUEUED references slot={} count={}", index,
                 queuedReferences[index]);
      result.Record(OwnershipValidationFailure::COMPATIBILITY_VIEW);
    }
    if (slot.state == RenderSlotState::QUEUED && queuedReferences[index] != 1)
    {
      CLog::LogF(LOGERROR,
                 "SLOTVIEW registry QUEUED missing compatibility reference slot={} count={}", index,
                 queuedReferences[index]);
      result.Record(OwnershipValidationFailure::COMPATIBILITY_VIEW);
    }
  }

  return result;
}

bool CRenderManager::ValidateOwnershipState(
    const char* context, std::optional<AuthorityRevocationSnapshot>* revocation)
{
  const OwnershipValidationResult registry = ValidateSlotRegistry();
  const OwnershipValidationResult views = ValidateCompatibilityViews();

  if (registry.IsValid() && views.IsValid())
    return true;

#ifndef NDEBUG
  assert(registry.IsValid() && views.IsValid());
#endif

  auto containment = ContainOwnershipCorruption(context, registry, views);
  if (revocation)
    *revocation = std::move(containment);
  return false;
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::ContainOwnershipCorruption(
    const char* context,
    const OwnershipValidationResult& registry,
    const OwnershipValidationResult& views)
{
  if (m_ownershipInvariantFailed)
    return std::nullopt;

  m_ownershipInvariantFailed = true;

  auto revocation = BeginAuthorityRevocationLocked(
      {KODI::VIDEO::VideoAuthorityRevocationEvent::
           OWNERSHIP_CONTAINMENT,
       KODI::VIDEO::VideoAuthorityRevocationScope::ADMISSION |
           KODI::VIDEO::VideoAuthorityRevocationScope::PRESENTATION |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               CURRENT_OUTPUT |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               OUTPUT_AUTHORITY |
           KODI::VIDEO::VideoAuthorityRevocationScope::
               PLATFORM_PREPARATION});

  m_acceptingPresentations = false;
  SetSchedulerLifecycleLocked(
      KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);

  if (revocation)
  {
    const auto current =
        m_colorPolicySnapshotOwner.GetPublished();
    RevokePolicyInputSnapshotAuthorityLocked(
        *revocation,
        {KODI::VIDEO::VideoAuthorityRevocationEvent::
             OWNERSHIP_CONTAINMENT,
         KODI::VIDEO::VideoAuthorityRevocationScope::ADMISSION |
             KODI::VIDEO::VideoAuthorityRevocationScope::
                 PRESENTATION |
             KODI::VIDEO::VideoAuthorityRevocationScope::
                 CURRENT_OUTPUT |
             KODI::VIDEO::VideoAuthorityRevocationScope::
                 OUTPUT_AUTHORITY},
        current ? KODI::VIDEO::GetAuthorityTuple(*current)
                : KODI::VIDEO::
                      VideoColorPolicySnapshotAuthorityTuple{});
  }

  CLog::LogF(
      LOGFATAL,
      "OWNERSHIP INVARIANT FAILURE context={} registryMask={} "
      "registryViolations={} viewMask={} viewViolations={} state={}",
      context, registry.failures, registry.violationCount,
      views.failures, views.violationCount,
      GetRenderBufferState());

  for (int index = 1; index < m_QueueSize; ++index)
  {
    RenderSlotRecord& slot = m_slots[index];
    if (!slot.presentation.has_value())
      continue;

    const PresentationFrame frame = *slot.presentation;
    if (frame.handle.index != index ||
        !frame.handle.HasGeneration())
    {
      continue;
    }

    switch (slot.state)
    {
      case RenderSlotState::SUBMITTING:
      case RenderSlotState::QUEUED:
      case RenderSlotState::PRESENT_CURRENT:
      case RenderSlotState::PRESENT_PAST:
        static_cast<void>(RetirePresentationFrame(
            frame,
            RendererRetirementReason::OWNERSHIP_CONTAINMENT));
        break;
      default:
        break;
    }
  }

  m_queued.clear();
  m_current = RenderFrameHandle::ReservedPresentation();
  m_past = {};
  m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();

  if (revocation)
  {
    SnapshotRendererRetirementWorkLocked(
        *revocation,
        RendererRetirementReason::OWNERSHIP_CONTAINMENT);
    FinalizeAuthorityRevocationLocked(*revocation);
  }

  return revocation;
}

bool CRenderManager::HasCurrentCandidateInputRetentionLeaseLocked(
    const PresentationFrame& frame) const
{
  const auto& handle = frame.handle;
  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration() || !frame.workTicket)
    return false;
  const auto& slot = m_slots[handle.index];
  const auto lease = slot.candidateInputRetentionLease.lock();
  if (!lease || !lease->identity.IsValid() || lease->workTicket != *frame.workTicket ||
      lease->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      frame.workTicket->identity.authorityGeneration != m_videoWorkTicketAuthorityGeneration ||
      frame.workTicket->schedulerLifecycleGeneration != m_schedulerLifecycleGeneration ||
      frame.workTicket->timelineGeneration != m_dvdClock.GetTimelineGeneration() ||
      !slot.presentation || slot.presentation->handle != handle ||
      slot.presentation->identity != frame.identity || !slot.presentation->workTicket ||
      *slot.presentation->workTicket != *frame.workTicket)
    return false;

  const bool currentOrPast =
      (slot.state == RenderSlotState::PRESENT_CURRENT ||
       slot.state == RenderSlotState::PRESENT_PAST) && !frame.workTicketRevoked;
  const bool ordinarilySuperseded = slot.state == RenderSlotState::RETIRING &&
                                    frame.workTicketRevoked &&
                                    slot.retirementReason ==
                                        RendererRetirementReason::PRESENTATION_SUPERSEDED;
  if ((!currentOrPast && !ordinarilySuperseded) ||
      !frame.candidateFrameExecutionAuthorization ||
      !frame.candidateFrameExecutionAuthorization->IsValid() ||
      frame.candidateFrameExecutionAuthorization->frameIdentity != frame.identity ||
      frame.candidateFrameExecutionAuthorization->frameHandle != handle ||
      frame.candidateFrameExecutionAuthorization->executionBinding.owner.value !=
          frame.workTicket->runtimeOwnerIdentity ||
      frame.candidateFrameExecutionAuthorization->executionBinding.runtimeGeneration !=
          frame.workTicket->runtimeGeneration)
    return false;

  // Retirement preserves only the original candidate transaction, and only while its current
  // preparation authority still names the same physical environment, runtime and target. A
  // seek/flush/reconfiguration revokes the ticket generations above; candidate supersession
  // revokes this scope; neither is treated as ordinary scheduler advancement.
  const auto currentScope = m_outputPreparationAuthority.CandidateScope();
  const auto& authorization = *frame.candidateFrameExecutionAuthorization;
  return currentScope &&
         KODI::VIDEO::HasSameCandidateOutputEnvironment(authorization.candidateScope,
                                                        *currentScope) &&
         authorization.frameIdentity.epoch == currentScope->sourceIdentity.epoch &&
         authorization.frameIdentity.timelineGeneration ==
             currentScope->sourceIdentity.timelineGeneration &&
         authorization.candidateScope.intentGeneration <= currentScope->intentGeneration &&
         authorization.executionBinding.owner == currentScope->runtimeCandidateOwner &&
         authorization.executionBinding.runtimeGeneration == currentScope->runtimeGeneration &&
         authorization.executionBinding.presentationGeneration ==
             currentScope->presentationGeneration &&
         authorization.executionBinding.presentationIdentity == currentScope->presentationIdentity &&
         authorization.executionBinding.outputPolicy == currentScope->outputPolicy &&
         authorization.executionBinding.outputEnvironment == currentScope->outputEnvironment &&
         authorization.executionBinding.executionContextGeneration ==
             currentScope->executionContextGeneration;
}

bool CRenderManager::ReleaseRetiringFrame(const PresentationFrame& frame,
                                          const char* source)
{
  const RenderFrameHandle& handle = frame.handle;

  if (HasCurrentCandidateInputRetentionLeaseLocked(frame))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "FRAMEOWNER candidate-input-retained handle={} source={}:{}:{} ticket={} "
        "action=defer-terminalization",
        handle.ToString(), frame.identity.epoch, frame.identity.sequence,
        frame.identity.timelineGeneration, frame.workTicket->identity.value);
    return false;
  }

  const auto logTerminalizationFailure =
      [&](const char* detail)
      {
        const bool slotIndexValid =
            handle.index >= 0 &&
            static_cast<size_t>(handle.index) < m_slots.size();
        const bool backendIndexValid =
            handle.QueueIndexValid(m_QueueSize);

        const RenderSlotRecord* slot =
            slotIndexValid ? &m_slots[handle.index] : nullptr;
        const bool presentationPresent =
            slot && slot->presentation.has_value();
        const bool presentationMatch =
            presentationPresent && slot->presentation->handle == handle;
        const bool backendMatch =
            backendIndexValid && m_backendHandles[handle.index] == handle;
        const bool queuedMember =
            std::find(m_queued.begin(), m_queued.end(), handle) != m_queued.end();
        const bool currentMatch = m_current == handle;
        const bool pastMatch = m_past == handle;

        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR,
            "FRAMEOWNER rm-terminalization failure source={} detail={} "
            "handle={} slotIndexValid={} state={} presentationPresent={} "
            "presentationMatch={} backendIndex={} backendGeneration={} "
            "backendMatch={} notificationPending={} "
            "physicallyCompletedGeneration={} submissionDisposition={} "
            "queuedMember={} currentMatch={} pastMatch={}",
            source ? source : "unspecified", detail, handle.ToString(), slotIndexValid,
            slot ? RenderSlotStateName(slot->state) : "OUT_OF_RANGE", presentationPresent,
            presentationMatch, backendIndexValid ? m_backendHandles[handle.index].index : -1,
            backendIndexValid ? m_backendHandles[handle.index].generation : 0, backendMatch,
            slot ? slot->retirementNotificationPending : false,
            slot ? slot->physicallyCompletedGeneration : 0,
            presentationPresent ? static_cast<int>(slot->presentation->submissionDisposition) : -1,
            queuedMember, currentMatch, pastMatch);
      };

  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY terminal release rejected invalid frame={}",
               frame.ToString());
    logTerminalizationFailure("invalid-handle");
    return false;
  }

  const auto validation =
      ValidateSlotTransition(frame, RenderSlotState::RETIRING, RenderSlotState::FREE,
                             RenderSlotTransitionReason::PHYSICAL_COMPLETION);
  if (validation != RenderSlotTransitionResult::SUCCESS)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY terminal release refused frame={}", frame.ToString());
    logTerminalizationFailure("transition-validation");
    return false;
  }

  if (m_backendHandles[handle.index] != handle)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY terminal release backend mismatch slot={} incoming={} backend={}",
               handle.index, handle.ToString(),
               m_backendHandles[handle.index].ToString());
    logTerminalizationFailure("backend-handle-mismatch");
    return false;
  }

  if (std::find(m_queued.begin(), m_queued.end(), handle) != m_queued.end() ||
      m_current == handle || m_past == handle)
  {
    CLog::LogF(LOGERROR,
               "SLOTREGISTRY terminal release still has presentation membership frame={}",
               frame.ToString());
    logTerminalizationFailure("presentation-membership");
    return false;
  }

  // Exact physical completion is committed as one authoritative ownership
  // transaction. A slot must never become reusable while compatibility
  // backend identity still names the retiring generation.
  ++m_retirementCompletionSequence;
  m_lastExactRetirementCompletion = std::chrono::steady_clock::now();
  m_lastExactRetirementCompletionStatus = RendererReleaseStatus::RELEASED;
  m_hasExactRetirementCompletion = true;
  m_lastExactRetirementCompletionFrame = frame;
  m_backendHandles[handle.index] = {};
  CommitSlotTransition(frame, RenderSlotState::FREE);

  m_overlays.Release(handle.index);

  LogFrameTransition("RETIRING", "FREE", frame);

  if (!ValidateOwnershipState("terminal release after physical completion"))
  {
    logTerminalizationFailure("post-commit-ownership-validation");
    return false;
  }

  // Wake producers only after the exact terminal transaction has committed.
  m_presentevent.notifyAll();

  return true;
}

bool CRenderManager::RetirePresentationFrame(const PresentationFrame& frame,
                                             RendererRetirementReason reason)
{
  const RenderFrameHandle& handle = frame.handle;

  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGDEBUG, "FRAMEOWNER RETIRE REQUEST slot={} generation={} identity={}:{}:{} reason={}",
      handle.index, handle.generation, frame.identity.epoch, frame.identity.sequence,
      frame.identity.timelineGeneration, RetirementReasonName(reason));

  if (handle.IsReservedPresentation())
    return true;

  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGWARNING, "FRAMEOWNER ignoring invalid retirement frame={}",
                               frame.ToString());
    return false;
  }

  RenderSlotRecord& slot = m_slots[handle.index];

  if (!slot.presentation.has_value() || slot.presentation->handle != handle)
  {
    CLog::LogF(LOGERROR, "SLOTREGISTRY retirement stale or unowned frame={} state={}",
               frame.ToString(), static_cast<int>(slot.state));
    return false;
  }

  switch (slot.state)
  {
    case RenderSlotState::QUEUED:
      if (TransitionSlotToRetiring(
              frame, RenderSlotState::QUEUED,
              RenderSlotTransitionReason::RETIRE_QUEUED_PRESENTATION, reason) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        return false;
      }
      break;

    case RenderSlotState::PRESENT_CURRENT:
      if (TransitionSlotToRetiring(
              frame, RenderSlotState::PRESENT_CURRENT,
              RenderSlotTransitionReason::RETIRE_CURRENT_PRESENTATION, reason) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        return false;
      }
      break;

    case RenderSlotState::PRESENT_PAST:
      if (TransitionSlotToRetiring(
              frame, RenderSlotState::PRESENT_PAST,
              RenderSlotTransitionReason::RETIRE_PAST_PRESENTATION, reason) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        return false;
      }
      break;

    case RenderSlotState::RETIRING:
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGWARNING,
          "FRAMEOWNER duplicate retirement ignored frame={} existingReason={} "
          "requestedReason={} action=preserve-original",
          frame.ToString(), RetirementReasonName(slot.retirementReason),
          RetirementReasonName(reason));
      return true;

    case RenderSlotState::SUBMITTING:
      if (TransitionSlotToRetiring(
              frame, RenderSlotState::SUBMITTING,
              RenderSlotTransitionReason::SUBMISSION_CANCELLATION, reason) !=
          RenderSlotTransitionResult::SUCCESS)
      {
        return false;
      }
      break;

    case RenderSlotState::UNAVAILABLE:
    case RenderSlotState::FREE:
      CLog::LogF(LOGERROR, "SLOTREGISTRY illegal retirement source frame={} state={}",
                 frame.ToString(), static_cast<int>(slot.state));
      return false;
  }

  LogFrameTransition("ACTIVE", "RETIRING", frame);

  return true;
}

void CRenderManager::DrainRendererRetirementNotifications(CBaseRenderer* renderer)
{
  if (!renderer)
    return;

  std::vector<RendererRetirementNotification> notifications;

  {
    std::unique_lock presentLock(m_presentlock);

    for (const RenderFrameHandle& handle : m_ownerRetirementHandles)
    {
      if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY invalid retirement notification handle={}",
                   handle.ToString());
        continue;
      }

      const RenderSlotRecord& slot = m_slots[handle.index];
      if (slot.state != RenderSlotState::RETIRING || !slot.presentation.has_value())
      {
        CLog::LogF(LOGERROR, "SLOTREGISTRY stale retirement notification handle={} state={}",
                   handle.ToString(), static_cast<int>(slot.state));
        continue;
      }
      if (!slot.retirementNotificationPending)
        continue;

      const PresentationFrame& frame = *slot.presentation;
      if (frame.handle != handle || slot.retirementReason == RendererRetirementReason::NONE ||
          m_backendHandles[handle.index] != handle)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR, "FRAMEOWNER invalid pending renderer retirement frame={} reason={}",
            frame.ToString(), RetirementReasonName(slot.retirementReason));
        continue;
      }

      // A live candidate-input lease is the continuation owner for this already-admitted exact
      // source. Defer the renderer retirement callback as well as physical slot release: the
      // callback would retire its completed video target before the PREPARING runtime can consume
      // it. The frame is already non-authorizing in RETIRING state; ordinary advancement cannot
      // use this lease to issue another RenderManager presentation.
      if (HasCurrentCandidateInputRetentionLeaseLocked(frame))
        continue;

      notifications.push_back({frame, slot.retirementReason});
    }
  }

  DeliverRendererRetirementNotifications(renderer, notifications);
}

void CRenderManager::DeliverRendererRetirementNotifications(
    CBaseRenderer* renderer,
    const std::vector<RendererRetirementNotification>& notifications)
{
  if (!renderer)
    return;

  struct RendererRetirementAcknowledgement
  {
    RendererRetirementNotification notification;
    RendererRetirementNotificationStatus status{
        RendererRetirementNotificationStatus::BACKEND_ERROR};
  };

  std::vector<RendererRetirementAcknowledgement> acknowledgements;
  acknowledgements.reserve(notifications.size());

  // External renderer operation. The caller protects renderer lifetime,
  // while no RenderManager state, presentation, or data lock is held.
  for (const RendererRetirementNotification& notification : notifications)
  {
    acknowledgements.push_back(
        {notification,
         renderer->RetireFrame(notification.frame.handle, notification.reason)});
  }

  if (acknowledgements.empty())
    return;

  std::unique_lock presentLock(m_presentlock);

  for (const RendererRetirementAcknowledgement& acknowledgement :
       acknowledgements)
  {
    const RendererRetirementNotification& notification =
        acknowledgement.notification;
    const RenderFrameHandle& handle = notification.frame.handle;
    const auto current =
        GetSlotPresentation(handle, RenderSlotState::RETIRING);

    if (!current.has_value() ||
        current->handle != handle ||
        current->identity.epoch != notification.frame.identity.epoch ||
        current->identity.sequence != notification.frame.identity.sequence ||
        current->identity.timelineGeneration !=
            notification.frame.identity.timelineGeneration ||
        m_backendHandles[handle.index] != handle)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                                 "FRAMEOWNER ignoring stale renderer retirement acknowledgement "
                                 "handle={} acknowledgement={}",
                                 handle.ToString(), static_cast<int>(acknowledgement.status));
      continue;
    }

    RenderSlotRecord& slot = m_slots[handle.index];

    if (!slot.retirementNotificationPending ||
        slot.retirementReason != notification.reason)
    {
      continue;
    }

    const bool acknowledged =
        acknowledgement.status ==
            RendererRetirementNotificationStatus::ACCEPTED ||
        acknowledgement.status ==
            RendererRetirementNotificationStatus::ALREADY_RETIRING;

    if (!acknowledged)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(acknowledgement.status ==
                                         RendererRetirementNotificationStatus::OPERATION_BUSY
                                     ? LOGDEBUG
                                     : LOGWARNING,
                                 "FRAMEOWNER renderer retirement NOT acknowledged "
                                 "handle={} reason={} acknowledgement={} pending=yes",
                                 handle.ToString(), RetirementReasonName(notification.reason),
                                 static_cast<int>(acknowledgement.status));
      continue;
    }

    m_lastRetirementNotificationAcknowledgement = notification;
    m_lastRetirementNotificationStatus = acknowledgement.status;
    ++m_retirementNotificationAcknowledgementSequence;
    slot.retirementNotificationPending = false;

    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGDEBUG,
                               "FRAMEOWNER renderer retirement acknowledged "
                               "handle={} reason={} acknowledgement={} pending=no",
                               handle.ToString(), RetirementReasonName(notification.reason),
                               static_cast<int>(acknowledgement.status));

    if (current->submissionDisposition ==
            RendererSubmissionDisposition::CALLER_RETAINED ||
        slot.physicallyCompletedGeneration == handle.generation)
    {
      const bool terminalized =
          ReleaseRetiringFrame(*current, "retirement-notification-ack");
      CLog::Log(
          terminalized ? LOGDEBUG : LOGERROR,
          "COLOR-RETIRE handle={} identity={}:{}:{} requested=yes "
          "backendReleaseResult=NOT_REQUIRED rmTerminalization={} "
          "retained={} final={}",
          handle.ToString(), current->identity.epoch,
          current->identity.sequence,
          current->identity.timelineGeneration,
          terminalized ? "SUCCESS" : "FAILURE",
          terminalized ? "none" : "render-manager",
          terminalized ? "yes" : "no");
    }
  }
}

bool CRenderManager::IsFlushSlotComplete(const RendererFlushResult& result,
                                         const RenderFrameHandle& handle) const
{
  if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
  {
    return false;
  }

  for (const auto& slot : result.slots)
  {
    if (slot.index == handle.index && slot.generation == handle.generation)
    {
      return slot.releaseStatus == RendererReleaseStatus::RELEASED;
    }
  }

  // Backend-global idle state is not generation-qualified ownership
  // evidence. A backend-retained RETIRING lifetime may complete only when
  // the flush result explicitly reports terminal completion for this exact
  // slot generation.
  return false;
}

void CRenderManager::CompleteRetiringFramesFromFlushResult(
    const RendererFlushResult& result)
{
  // Terminal releases erase their exact entry. Reverse iteration preserves the remaining indices.
  for (size_t retirementIndex = m_ownerRetirementHandles.size(); retirementIndex > 0;
       --retirementIndex)
  {
    const RenderFrameHandle handle = m_ownerRetirementHandles[retirementIndex - 1];
    if (!handle.QueueIndexValid(m_QueueSize) || !handle.HasGeneration())
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY invalid flush retirement handle={}", handle.ToString());
      continue;
    }

    RenderSlotRecord& slot = m_slots[handle.index];
    if (slot.state != RenderSlotState::RETIRING || !slot.presentation.has_value() ||
        slot.presentation->handle != handle)
    {
      CLog::LogF(LOGERROR, "SLOTREGISTRY stale flush retirement handle={} state={}",
                 handle.ToString(), static_cast<int>(slot.state));
      continue;
    }

    const PresentationFrame retiringFrame = *slot.presentation;

    if (retiringFrame.submissionDisposition ==
            RendererSubmissionDisposition::BACKEND_RETAINED &&
        IsFlushSlotComplete(result, handle))
    {
      slot.physicallyCompletedGeneration = handle.generation;
    }

    if (slot.retirementNotificationPending)
    {
      CLog::LogF(
          LOGDEBUG,
          "FLUSHRECONCILE awaiting renderer retirement notification frame={}",
          retiringFrame.ToString());
      continue;
    }

    if (retiringFrame.submissionDisposition ==
            RendererSubmissionDisposition::BACKEND_RETAINED &&
        slot.physicallyCompletedGeneration != handle.generation)
    {
      // Expected: the backend still owns this frame until its completion releases it.
      CLog::LogF(LOGDEBUG, "FLUSHRECONCILE retained incomplete RETIRING frame={}",
                 retiringFrame.ToString());
      continue;
    }

    const bool terminalized =
        ReleaseRetiringFrame(retiringFrame, "flush-reconcile-complete");
    CLog::Log(
        terminalized ? LOGDEBUG : LOGERROR,
        "FLUSHRECONCILE terminal RETIRING frame={} ownership={} "
        "rmTerminalization={}",
        retiringFrame.ToString(),
        retiringFrame.submissionDisposition ==
                RendererSubmissionDisposition::BACKEND_RETAINED
            ? "backend-retained"
            : "caller-retained",
        terminalized ? "SUCCESS" : "FAILURE");
  }
}

std::optional<CRenderManager::AuthorityRevocationSnapshot>
CRenderManager::PrepareRendererFlushLocked(
    const RenderFlushRequest& request)
{
  KODI::VIDEO::VideoAuthorityRevocationEvent event{
      KODI::VIDEO::VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION};
  KODI::VIDEO::VideoAuthorityRevocationScope scopes{
      KODI::VIDEO::VideoAuthorityRevocationScope::PRESENTATION |
      KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
      KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_AUTHORITY |
      KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION};
  RendererRetirementReason retirementReason{
      RendererRetirementReason::TIMELINE_INVALIDATION};

  switch (request.reason)
  {
    case RenderFlushReason::TIMELINE_INVALIDATION:
      retirementReason = RendererRetirementReason::TIMELINE_INVALIDATION;
      break;
    case RenderFlushReason::RECONFIGURE:
      event = KODI::VIDEO::VideoAuthorityRevocationEvent::
          RENDERER_RECONFIGURE;
      scopes |= KODI::VIDEO::VideoAuthorityRevocationScope::
          POLICY_QUALIFICATION;
      retirementReason =
          RendererRetirementReason::RENDERER_RECONFIGURE;
      break;
    case RenderFlushReason::SHUTDOWN:
      event =
          KODI::VIDEO::VideoAuthorityRevocationEvent::SHUTDOWN;
      scopes |=
          KODI::VIDEO::VideoAuthorityRevocationScope::ADMISSION;
      retirementReason = RendererRetirementReason::SHUTDOWN;
      break;
  }

  const auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto outputAuthorityInvalidationMode =
      request.reason == RenderFlushReason::RECONFIGURE && winSystem &&
              winSystem->UsesPlatformPresentationActivation()
          ? KODI::VIDEO::CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT
          : KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR;
  auto revocation = BeginAuthorityRevocationLocked({event, scopes}, false,
                                                   outputAuthorityInvalidationMode);
  if (!revocation)
    return std::nullopt;

  if (request.reason == RenderFlushReason::RECONFIGURE)
  {
    SetSchedulerLifecycleLocked(
        KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
  }
  else if (request.reason == RenderFlushReason::SHUTDOWN)
  {
    m_acceptingPresentations = false;
    SetSchedulerLifecycleLocked(
        KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  }

  // Policy qualification belongs to the renderer participant. Once the
  // renderer has been terminally detached, a later flush must not revoke the
  // application-owned GUI policy that replaced it.
  if (m_pRenderer &&
      (event == KODI::VIDEO::VideoAuthorityRevocationEvent::FLUSH_INVALIDATE ||
       event == KODI::VIDEO::VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE ||
       event == KODI::VIDEO::VideoAuthorityRevocationEvent::SHUTDOWN))
  {
    const auto current =
        m_colorPolicySnapshotOwner.GetPublished();
    RevokePolicyInputSnapshotAuthorityLocked(
        *revocation, {event, scopes},
        current ? KODI::VIDEO::GetAuthorityTuple(*current)
                : KODI::VIDEO::
                      VideoColorPolicySnapshotAuthorityTuple{});
  }

  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (slot.state != RenderSlotState::SUBMITTING ||
        !slot.presentation.has_value())
    {
      continue;
    }

    const PresentationFrame submitting = *slot.presentation;
    if (m_backendHandles[index] == submitting.handle)
      RetirePresentationFrame(submitting, retirementReason);
    else
      CancelSubmission(submitting);
  }

  while (!m_queued.empty())
  {
    const auto frame =
        GetSlotPresentation(m_queued.front(),
                            RenderSlotState::QUEUED);
    if (!frame.has_value() ||
        !RetirePresentationFrame(*frame, retirementReason))
    {
      break;
    }
  }

  m_presentstep = PRESENT_IDLE;

  CLog::LogF(
      LOGDEBUG,
      "FLUSHRECONCILE begin current={} past={} retiring={}",
      GetCurrentPresentation().ToString(),
      GetPastPresentation().ToString(),
      m_ownerRetirementHandles.size());

  auto apply =
      [&](PresentationFrame& frame, const char* state,
          bool restoreReserved)
      {
        const RenderFrameHandle handle = frame.handle;

        if (!handle.QueueIndexValid(m_QueueSize) ||
            !handle.HasGeneration())
        {
          return;
        }

        LogFrameTransition(state, "RETIRING", frame);
        RetirePresentationFrame(frame, retirementReason);

        if (restoreReserved)
          frame = PresentationFrame::ReservedPresentation();
        else
          frame = {};
      };

  PresentationFrame current = GetCurrentPresentation();
  apply(current, "CURRENT", true);
  PresentationFrame past = GetPastPresentation();
  apply(past, "PAST", false);

  SnapshotRendererRetirementWorkLocked(
      *revocation, retirementReason);
  FinalizeAuthorityRevocationLocked(*revocation);
  return revocation;
}

void CRenderManager::ApplyRendererFlushResult(const RendererFlushResult& result)
{
  CompleteRetiringFramesFromFlushResult(result);
}

void CRenderManager::InvalidateBackendHandle(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(m_QueueSize))
    return;

  if (m_backendHandles[handle.index] == handle)
  {
    m_backendHandles[handle.index] = {};
    m_slots[handle.index].physicallyCompletedGeneration = 0;
  }
}

void CRenderManager::InvalidateAllBackendHandles()
{
  for (auto& handle : m_backendHandles)
    handle = {};
  for (auto& slot : m_slots)
    slot.physicallyCompletedGeneration = 0;
}

void CRenderManager::LogPresentationState(const char* reason)
{
  std::unique_lock lock(m_presentlock);

  CLog::LogF(LOGINFO, "PRESENTATIONSTATE reason={} {}", reason, GetRenderBufferState());
}

std::string CRenderManager::GetRenderBufferState() const
{
  std::string free{"["};
  bool firstFree = true;
  for (int index = 1; index < m_QueueSize; ++index)
  {
    if (m_slots[index].state != RenderSlotState::FREE)
      continue;

    if (!firstFree)
      free += ", ";

    free += StringUtils::Format("{}", index);
    firstFree = false;
  }
  free += "]";

  std::string queued{"["};
  for (auto it = m_queued.cbegin(); it != m_queued.cend(); ++it)
  {
    if (it != m_queued.cbegin())
      queued += ", ";

    queued += it->ToString();
  }
  queued += "]";

  std::string retiring{"["};
  bool firstRetiring = true;
  for (int index = 1; index < m_QueueSize; ++index)
  {
    const RenderSlotRecord& slot = m_slots[index];
    if (slot.state != RenderSlotState::RETIRING || !slot.presentation.has_value())
    {
      continue;
    }

    if (!firstRetiring)
      retiring += ", ";

    retiring += slot.presentation->ToString();
    firstRetiring = false;
  }
  retiring += "]";

  const double dvdClock = m_dvdClock.GetClock();
  const double absoluteClock = m_dvdClock.GetAbsoluteClock();
  const double clockSpeed = m_dvdClock.GetClockSpeed();
  const bool playbackClockPaused = m_dvdClock.IsPlaybackClockPaused();
  const double vsyncAdjust = m_dvdClock.GetVsyncAdjust();
  const bool clockSyncEnabled = m_clockSync.m_enabled;

  return StringUtils::Format(
      "free={} queued={} retiring={} present={} past={} step={} gui={} show={} force={} "
      "renderPts={:.3f} nextPts={:.3f} diff={:.3f} "
      "dvdClock={:.3f} absoluteClock={:.3f} clockSpeed={:.6f} clockPaused={} "
      "vsyncAdjust={:.3f} clockSync={} "
      "frameMove={} prepare={} flip={} render={}",
      free, queued, retiring, GetCurrentPresentation().ToString(), GetPastPresentation().ToString(),
      static_cast<int>(m_presentstep), m_bRenderGUI, static_cast<bool>(m_showVideo), m_forceNext,
      m_lastRenderPts, m_lastNextFramePts, m_lastRenderPts - m_lastNextFramePts, dvdClock,
      absoluteClock, clockSpeed, playbackClockPaused, vsyncAdjust, clockSyncEnabled,
      m_frameMoveCount, m_prepareNextRenderCount, m_presentFlipCount, m_renderCount);
}

bool CRenderManager::GetStats(int& lateframes, double& pts, int& queued, int& discard)
{
  std::unique_lock lock(m_presentlock);
  lateframes = m_lateframes / 10;
  pts = m_presentpts;
  queued = m_queued.size();
  discard = static_cast<int>(m_ownerRetirementHandles.size());
  return true;
}

void CRenderManager::CheckEnableClockSync()
{
  // Native presentation observations are authoritative for selection timing. The
  // graphics-context resolution may still describe the desktop mode during playback.
  auto* const winSystem = CServiceBroker::GetWinSystem();
  const auto phase = winSystem ? winSystem->GetPresentationRefreshPhase() : std::nullopt;
  double period = 0.0;
  if (phase && phase->refreshNs > 0)
    period = static_cast<double>(phase->refreshNs) / 1000.0;
  else if (winSystem)
  {
    const double nominalFps = static_cast<double>(winSystem->GetGfxContext().GetFPS());
    if (nominalFps > 0.0)
      period = DVD_TIME_BASE / nominalFps;
  }
  const bool periodChanged = m_clockSync.m_policyDisplayPeriod != period;
  if (periodChanged)
  {
    m_clockSync.m_policyDisplayPeriod = period;
    m_clockSync.m_phaseErrors.Reset(period);
    m_clockSync.m_syncOffset = 0.0;
    m_clockSync.m_cadenceSide = 0;
    m_cadenceHoldDiagnostic = {};
  }

  // refresh rate can be a multiple of video fps
  double diff = 1.0;

  if (m_fps != 0 && period > 0.0)
  {
    double fps = static_cast<double>(m_fps);
    double refreshrate, clockspeed;
    int missedvblanks;
    if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
    {
      fps *= clockspeed;
    }

    diff = DVD_TIME_BASE / period / fps;
    if (diff < 1.0)
      diff = 1.0 / diff;

    // Calculate distance from nearest integer proportion
    diff = std::abs(std::round(diff) - diff);
  }

  const bool shouldEnable = diff < 0.0005;
  // Close to an integer ratio the cadence changes rarely (23.976 on 120 Hz every ~8 s), so a held
  // side gives one clean repeat per crossing. Far from one the cadence is inherently uneven and
  // holding would only add timing error.
  const bool holdEligible = !shouldEnable && diff < 0.05;
  if (m_clockSync.m_enabled != shouldEnable)
  {
    // A display-rate/sync policy transition starts a fresh phase-estimation epoch.
    m_clockSync.m_phaseErrors.ClearSamples();
    m_clockSync.m_syncOffset = 0.0;
    m_clockSync.m_enabled = shouldEnable;
  }
  if (m_clockSync.m_cadenceHoldEligible != holdEligible)
  {
    m_clockSync.m_cadenceHoldEligible = holdEligible;
    m_clockSync.m_cadenceSide = 0;
  }
  if (!shouldEnable || periodChanged)
    m_dvdClock.SetVsyncAdjust(0);

  m_playerPort->UpdateClockSync(m_clockSync.m_enabled);
}
