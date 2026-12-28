/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "windowing/RuntimeOutputRequest.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"
#include "cores/VideoPlayer/VideoGuiCompositeParticipant.h"
#include "cores/VideoPlayer/VideoRealizedOutputObservation.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoOutputPreparationRequest.h"

#include "HDRStatus.h"
#include "OSScreenSaver.h"
#include "DisplayAdaptation.h"
#include "Resolution.h"
#include "Signals.h"
#include "PresentationGeometry.h"
#include "PresentationSurfaceIdentity.h"
#include "VideoSync.h"
#include "WinEvents.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationPhase.h"
#include "guilib/DirtyRegion.h"
#include "guilib/DispResource.h"
#include "utils/DisplayInfo.h"
#include "utils/HDRCapabilities.h"

#include <chrono>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO
{
enum class ColorOutputSignalSubmissionStatus;
struct VideoColorRenderRequest;
struct RendererOutputEnvironmentMismatchObservation;
class IVideoAuthorityDeferredTarget;
class IOutputImageDescriptionPreparationPlatform;
struct VideoOutputColorState;
struct OutputCoordinatorResult;
struct OutputPresentationAuthorization;
struct CurrentOutputAuthorizationCommand;
}
inline constexpr const char* OUTPUT_NAME_DEFAULT = "Default";

struct RESOLUTION_WHR
{
  // user-defined ctor required for XCode 15.2 and emplace_back
  RESOLUTION_WHR(int newWidth,
                 int newHeight,
                 int screenWidth,
                 int screenHeight,
                 int newflags,
                 int newIdx,
                 std::string&& newId);
  int width;
  int height;
  int m_screenWidth;
  int m_screenHeight;
  int flags; //< only D3DPRESENTFLAG_MODEMASK flags
  int ResInfo_Index;
  std::string id;
};

struct REFRESHRATE
{
  float RefreshRate;
  int   ResInfo_Index;
};

class CDPMSSupport;
class CGraphicContext;
class CRenderSystemBase;
class IRenderLoop;
class CVideoReferenceClock;
class CRenderManager;

struct VideoPicture;

//! Result of preparing the GUI render target for the current frame.
//!
//! DIRECT retains the legacy default-framebuffer path. COMPOSITED means the
//! GUI was bound to a backend compositor target. BLOCKED is a fail-closed
//! modern-output transition: no semantically compatible active GUI resource
//! exists yet, so the application must not draw GUI into the output surface.
enum class GuiCompositeRenderDisposition
{
  DIRECT,
  COMPOSITED,
  BLOCKED,
};

//! Qualified monotonic deadlines for the current owner pass; neither grants execution authority.
struct OwnerPresentationDeadlines
{
  using Clock = std::chrono::steady_clock;
  std::optional<Clock::time_point> videoSelection;
  std::optional<Clock::time_point> presentationRelease;
};

//! Identity of an already committed selection wait. Observation is not a permit.
struct OwnerVideoSelectionWaitIdentity
{
  const CRenderManager* manager{};
  uint64_t runtimeOwner{};
  uint64_t runtimeGeneration{};
  uint64_t observationGeneration{};
  std::chrono::steady_clock::time_point deadline{};
  bool operator==(const OwnerVideoSelectionWaitIdentity&) const noexcept = default;
};

//! Publication reconciliation is admitted by the existing unsubmitted release
//! scope, or by the identical committed selection witness with no unsubmitted latch.
//! Neither scope grants rendering, selection evaluation or presentation authority.
inline bool CanReconcileOwnerPresentationPublicationScope(
    bool unsubmittedLatch,
    const std::optional<OwnerVideoSelectionWaitIdentity>& selection,
    const std::optional<OwnerVideoSelectionWaitIdentity>& current) noexcept
{
  return selection ? !unsubmittedLatch && current == selection : unsubmittedLatch;
}

//! Wait policy only: neither deferral acknowledges the underlying work.
struct OwnerPresentationWaitDeferrals
{
  bool queueTail{};
  uint64_t frameCallbackIdentity{};
  uint64_t feedbackIdentity{};
  // Independent ordinary feedback carries the exact submitted CURRENT ticket.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> independentFeedbackTicket{};
  // A completed future composition may coexist with the submitted presentation.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> retainedFeedbackPreparation{};
  uint64_t retainedFeedbackCompletion{};
  // An exact accepted later producer may remain owned while retained composition
  // feedback is serviced. It is carried without admission, selection or publication.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> retainedFeedbackProducer{};
};

//! Concrete obligations that still require the compatibility collector. A failed
//! wait projection is not itself a render obligation.
enum class OwnerCompatibilityWork
{
  NONE,
  SCOPED_RENDERING,
  GUI_PUBLICATION,
  RUNTIME_LIFECYCLE,
  TARGET_OR_MODE,
  FRAME_GRAPH,
  OUTPUT_TRANSACTION,
  VIDEO_PRODUCER,
  FIRST_VIDEO_PUBLICATION,
  VIDEO_SCHEDULER,
};

//! Owner continuation of a delivered direct-presentation frame callback.
//! SERVICED: the callback (and its submitted presentation) were settled but no new
//! selection deadline exists, so ordinary dispatch must run. DEADLINE_COMMITTED: the
//! scheduler's own next selection deadline is current and may be waited for directly.
enum class OwnerDirectCallbackSelection
{
  NOT_SERVICED,
  SERVICED,
  DEADLINE_COMMITTED,
};

//! A current native scheduling obligation. The retry classifications are reserved
//! for exact independently owned work whose absolute timing is not yet available.
enum class OwnerVideoRetry
{
  NONE,
  SELECTION,
  RELEASE,
  FEEDBACK,
};

struct OwnerVideoWaitObservation
{
  OwnerPresentationDeadlines deadlines;
  bool producerIdle{false};
  OwnerVideoRetry retry{OwnerVideoRetry::NONE};
  OwnerCompatibilityWork compatibilityWork{OwnerCompatibilityWork::NONE};
};

//! PQ tail deferral shares only an already committed selection deadline. The
//! normal video-wait observer must positively qualify that exact frontier again;
//! a retry, release, replacement witness or compatibility obligation cannot share it.
inline bool CanShareOwnerPqSelectionQueueTail(
    const std::optional<OwnerVideoSelectionWaitIdentity>& expected,
    const std::optional<OwnerVideoSelectionWaitIdentity>& current,
    const OwnerVideoWaitObservation& observed,
    std::optional<std::chrono::steady_clock::time_point> deadline,
    std::chrono::steady_clock::time_point now) noexcept
{
  return expected && current == expected && deadline && expected->deadline == *deadline &&
         *deadline > now && observed.deadlines.videoSelection == deadline &&
         !observed.deadlines.presentationRelease && !observed.producerIdle &&
         observed.retry == OwnerVideoRetry::NONE &&
         observed.compatibilityWork == OwnerCompatibilityWork::NONE;
}

//! Independent observations from one backend pass. They describe scheduling facts, not
//! authorization to admit, publish, present or retire resources. A feedback request ID
//! does not establish physical presentation or even a committed native submission.
struct OwnerPresentationReadiness
{
  bool steadyStateIdle{};
  bool outputRetry{};
  bool releaseHeld{};
  bool sdrExecutionOutstanding{};
  bool videoAdmissionIdle{};
  bool settledGui{};
  bool earlyVideoSelection{};
  bool feedbackRequested{};
  bool ordinaryGuiFeedbackPending{};
  bool postPresentationCallback{};

  [[nodiscard]] constexpr bool QualifiedReleaseHold() const noexcept
  {
    return steadyStateIdle && !outputRetry && releaseHeld;
  }
};

//! Whether a pass reports a presentation-feedback wait: exactly when native presentation
//! feedback is outstanding, since only its arrival can end such a wait. A feedback ID reserved
//! for the pass's own attempt (so that it can be bound before the commit) requests nothing from
//! the compositor, so it neither creates a feedback wait nor is needed for one.
[[nodiscard]] constexpr bool ReportsPresentationFeedbackWait(
    uint64_t outstandingNativeFeedback) noexcept
{
  return outstandingNativeFeedback != 0;
}

//! Independent GUI presentation either leaves the gate untouched, returns its
//! observed permission to compatibility rendering, or consumes it in Flip.
enum class OwnerGuiPresentationResult
{
  NOT_APPLICABLE,
  CALLBACK_REFUSED,
  RENDER_ADMITTED,
  PRESENTED,
};

//! Outcome of CWinSystemBase::WaitForIdlePresentProgress().
enum class IdlePresentProgressWait
{
  //! The backend cannot observe its GPU progress; the caller must use its own bounded wait.
  UNAVAILABLE,
  //! GPU work accepted by the backend completed during the wait.
  PROGRESSED,
  //! The bound expired with no GPU progress.
  TIMED_OUT,
  //! Unrelated owner work interrupted the exact completion wait.
  INTERRUPTED,
};

//! Exact runtime/timeline witness for an existing idle GPU progress wait.
struct IdlePresentProgressObservation
{
  uint64_t runtimeOwner{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t queueFamily{};
  uint64_t queueIndex{};
  uint64_t completionCounterAtEntry{};
  uint64_t awaitedCompletionCounter{};
  uint64_t backendWaitDurationNs{};
  bool completionCounterObserved{};
  bool waitIssued{};
  // This particular wait completed its exact accepted marker, not generic timeline progress.
  bool exactCompletion{};
};

class CWinSystemBase
{
public:
  enum class OutputAuthorityInvalidation
  {
    PLATFORM_CAPABILITY_LOSS,
    SURFACE_REPLACEMENT,
    OUTPUT_ADAPTER_CHANGE,
  };

  struct OutputAuthorityInvalidationEvent
  {
    OutputAuthorityInvalidation type;
    uint64_t identity{};
  };

  using OutputAuthorityInvalidationHandler =
      std::function<void(const OutputAuthorityInvalidationEvent&)>;

  CWinSystemBase();
  virtual ~CWinSystemBase();

  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Access render system interface
  virtual CRenderSystemBase *GetRenderSystem() { return nullptr; }

  //! Exact physical modes and observation for policy consumers. Legacy backends without a
  //! qualified native inventory return no snapshot and continue using their existing paths.
  // Readers pin an immutable publication; only the backend can replace its current witness.
  [[nodiscard]] virtual std::shared_ptr<const KODI::WINDOWING::QualifiedPhysicalDisplaySnapshot>
  GetQualifiedPhysicalDisplaySnapshot() const
  {
    return nullptr;
  }

  //! Compositor-reported HDR state of the output Kodi is on (KWin output observation or
  //! Mutter monitor observation). nullopt means no witness, which is not evidence of SDR.
  [[nodiscard]] virtual std::optional<bool> GetObservedOutputHdrEnabled() const
  {
    return std::nullopt;
  }

  //! Legacy backends report unsupported and retain their existing synchronous resolution path.
  //! A supported-but-unavailable backend must not be mistaken for an unsupported one.
  [[nodiscard]] virtual KODI::WINDOWING::PhysicalDisplayAdaptationBackendStatus
  GetPhysicalDisplayAdaptationBackendStatus() const
  {
    return {};
  }

  [[nodiscard]] virtual KODI::WINDOWING::PhysicalDisplayIntentPublicationResult
  PublishPlaybackDisplayModeIntent(KODI::WINDOWING::PhysicalDisplayModeIntent intent)
  {
    static_cast<void>(intent);
    return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::UNSUPPORTED;
  }

  [[nodiscard]] virtual KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult
  WithdrawPlaybackDisplayModeIntent(
      const KODI::WINDOWING::DisplayModeRequestIdentity& identity)
  {
    static_cast<void>(identity);
    return KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult::UNSUPPORTED;
  }

  //! Worker-published playback context revokes only unsubmitted playback intents. This copies
  //! immutable identity facts into the backend owner; it does not perform platform operations.
  virtual void PublishPlaybackDisplayModeAuthorization(
      KODI::WINDOWING::PlaybackDisplayModeAuthorization authorization)
  {
    static_cast<void>(authorization);
  }

  [[nodiscard]] virtual std::optional<KODI::WINDOWING::PhysicalDisplayTransactionOutcome>
  GetPlaybackDisplayModeOutcome(
      const KODI::WINDOWING::DisplayModeRequestIdentity& identity) const
  {
    static_cast<void>(identity);
    return std::nullopt;
  }

  [[nodiscard]] virtual std::optional<KODI::WINDOWING::PhysicalDisplayTransactionOutcome>
  ConsumePlaybackDisplayModeOutcome(
      const KODI::WINDOWING::DisplayModeRequestIdentity& identity)
  {
    static_cast<void>(identity);
    return std::nullopt;
  }

  //! Explicit end of a playback display session with no remaining restoration obligation.
  virtual void ReleasePlaybackDisplaySession(KODI::WINDOWING::PlaybackSessionIdentity session)
  {
    static_cast<void>(session);
  }

  //! Only a backend with owner-polled native work needs a bounded application wait.
  [[nodiscard]] virtual bool RequiresDisplayAdaptationPoll() const { return false; }

  //! Called on the application owner thread after asynchronous output preparation becomes READY.
  //! Backends without owner-thread output progression intentionally do nothing.
  virtual void OnOutputPreparationReady() noexcept {}

  //! Nonblocking owner-loop gate before GUI/video rendering. Backends may defer rendering while
  //! still allowing the application to process input and FrameMove; native presentation remains
  //! subject to its independent output and ownership authorities.
  [[nodiscard]] virtual bool PrepareRenderFrame() { return true; }

  //! Dispatch outstanding native lifecycle work before ordinary rendering admission.
  //! Empty: no independent lifecycle opportunity. False: callback gate remains closed.
  //! True: the existing render gate is granted for immediate compatibility rendering only.
  //! The result is owner-local and must not survive another presentation or dispatch.
  [[nodiscard]] virtual std::optional<bool> DispatchOwnerRuntimeLifecycle() { return std::nullopt; }

  //! Independent scheduling observations for the most recent backend pass. Reading consumes
  //! the report. PrepareRenderFrame remains the rendering permission gate.
  [[nodiscard]] virtual OwnerPresentationReadiness ConsumeOwnerPresentationReadiness() noexcept
  {
    return {};
  }

  //! Settle routine source/output publications before observing the native presentation frontier.
  //! This does not grant rendering permission or consume a presentation deadline.
  //! A supplied selection witness restricts reconciliation to that exact committed wait.
  virtual void ReconcileOwnerPresentationPublications(
      const std::optional<OwnerVideoSelectionWaitIdentity>& = std::nullopt) noexcept {}

  //! Owner-thread snapshot of independently qualified deadlines from the current render pass.
  //! Empty means no qualified deadline, not an expired deadline. Grants no rendering permission.
  [[nodiscard]] virtual OwnerPresentationDeadlines GetOwnerPresentationDeadlines() const noexcept
  {
    return {};
  }
  //! Identity of an already armed pending-output release wait, not a new permit.
  //! Unsupported backends and unresolved lifecycle work return zero.
  [[nodiscard]] virtual uint64_t ObserveOwnerPendingReleaseWaitIdentity(const char** blocker = nullptr)
  {
    if (blocker)
      *blocker = "unsupported_backend";
    return 0;
  }
  //! Existing PQ selection witness; unsupported backends return no identity.
  [[nodiscard]] virtual std::optional<OwnerVideoSelectionWaitIdentity>
  ObserveOwnerPqSelectionWaitIdentity() const noexcept
  {
    return std::nullopt;
  }
  //! Owner-only observation of an exact, bounded native presentation hold.
  [[nodiscard]] virtual std::optional<KODI::VIDEO::VideoPresentationReleaseHold>
  GetOwnerVideoSelectionHold(const CRenderManager* /*manager*/) const noexcept
  {
    return std::nullopt;
  }
  [[nodiscard]] virtual bool CanDeferVideoQueueReplenishmentForRelease() const noexcept
  {
    return false;
  }

  //! Qualify routine tail and a prospective exact callback continuation at an existing
  //! bounded wait. This does not certify GPU completion or defer callback execution.
  [[nodiscard]] virtual OwnerPresentationWaitDeferrals ObserveOwnerPresentationWaitDeferrals(
      uint64_t /*callbackIdentity*/, bool /*feedbackWait*/)
  {
    return {};
  }

  //! Certify a queue-tail notification for an existing selection wait only.
  [[nodiscard]] virtual bool CanDeferVideoQueueReplenishmentForSelection(
      std::optional<std::chrono::steady_clock::time_point> /*deadline*/)
  {
    return false;
  }

  //! Revalidate the same prospective continuation after its exact callback has
  //! notified the owner. Only positive GPU completion permits sharing feedback.
  [[nodiscard]] virtual bool CanContinueOwnerPresentationWaitAfterCallback(
      const OwnerPresentationWaitDeferrals& /*deferrals*/)
  {
    return false;
  }

  //! Only exact, ordinary presented feedback may share a qualified owner wait.
  //! These checks neither grant presentation permission nor settle another target.
  [[nodiscard]] virtual bool CanSettleOwnerPresentationWaitFeedback(
      const OwnerPresentationWaitDeferrals& /*deferrals*/)
  {
    return false;
  }
  [[nodiscard]] virtual bool ReconcileOwnerPresentationWaitAfterFeedback(
      const OwnerPresentationWaitDeferrals& /*deferrals*/)
  {
    return false;
  }

  //! Fresh owner observation of independently serviced video work. A deadline or
  //! exact producer-idle certificate may replace ordinary compatibility rendering.
  //! This is not a rendering, resource-use or presentation permit.
  [[nodiscard]] virtual OwnerVideoWaitObservation ObserveOwnerVideoWait(
      bool* freshSelectionEvaluated = nullptr, bool /*staleTargetRecoveryOnly*/ = false)
  {
    if (freshSelectionEvaluated)
      *freshSelectionEvaluated = false;
    return {{}, false, OwnerVideoRetry::NONE, OwnerCompatibilityWork::TARGET_OR_MODE};
  }

  //! Reobserve a submitted PQ output after compatibility rendering accepted it.
  //! A returned deadline is a scheduling witness, never a completion or resource permit.
  [[nodiscard]] virtual std::optional<std::chrono::steady_clock::time_point>
  ObserveOwnerPendingPqReleaseAfterRender()
  {
    return std::nullopt;
  }

  //! Fresh owner-local certificate of physically settled ordinary GUI content.
  //! False requires compatibility progression; no resource or presentation permit is granted.
  [[nodiscard]] virtual bool ObserveOwnerSettledGui() { return false; }

  //! Attempt presentation of an exact completed GUI-only output on the owner.
  //! PRESENTED means the native presenter was entered, not physical settlement.
  [[nodiscard]] virtual OwnerGuiPresentationResult ProgressOwnerGuiPresentation()
  {
    return OwnerGuiPresentationResult::NOT_APPLICABLE;
  }

  //! Observe an outstanding exact native video callback without consuming its permission.
  //! Zero retains ordinary admission, including lifecycle and unsupported backend paths.
  [[nodiscard]] virtual uint64_t ObserveOwnerVideoCallbackWait() { return 0; }

  //! True only for a current accepted frame execution with a registered completion
  //! notification and an independently callable owner continuation.
  // The post-dispatch wait may observe an earlier dependency without skipping
  // this pass's ordinary rendering/producer admission opportunities.
  [[nodiscard]] virtual bool ObserveOwnerFrameExecutionBlocked(bool /*afterDispatch*/ = false)
  {
    return false;
  }

  //! True only while the current runtime's earliest pending GPU dependency has an armed,
  //! not yet completed completion notification: an output wait then ends on GPU_COMPLETION.
  //! Grants no execution, continuation or presentation authority.
  [[nodiscard]] virtual bool ObserveOwnerOutputCompletionObserved() { return false; }

  //! Progress one exact queued preparation while ordinary physical feedback is live.
  //! True certifies the existing output wait, not selection or presentation permission.
  [[nodiscard]] virtual bool ProgressOwnerQueuedPreparationForFeedbackWait() { return false; }

  //! Settle one exact delivered PQ callback and admit an independent queued
  //! preparation. Return only the accepted GPU marker; zero retains ordinary dispatch.
  [[nodiscard]] virtual uint64_t ProgressOwnerPqCallbackQueuedPreparation(uint64_t)
  {
    return 0;
  }

  //! Direct-presentation counterpart of the PQ callback continuation: settle one exact
  //! delivered callback and its submitted presentation, then reobserve the scheduler.
  [[nodiscard]] virtual OwnerDirectCallbackSelection ProgressOwnerDirectCallbackSelection(uint64_t)
  {
    return OwnerDirectCallbackSelection::NOT_SERVICED;
  }

  //! Owner-local queued preparation completion probe. A live ordinary feedback
  //! identity is returned only for the exact accepted (or just settled) marker.
  [[nodiscard]] virtual uint64_t ObserveOwnerQueuedPreparationFeedback(uint64_t, bool)
  {
    return 0;
  }

  //! Register accepted GPU execution for asynchronous notification independently of the
  //! last presentation wait classification. No admission or presentation authority is granted.
  //! The top-level native owner may share an already submitted copy's settlement
  //! with a qualified callback. Nested/compatibility waits retain the exact observer.
  virtual void ArmOwnerExecutionCompletion(
      bool = false, std::optional<std::chrono::steady_clock::time_point> = std::nullopt) noexcept {}

  //! Owner-side, nonblocking reconciliation of accepted execution after a notification.
  //! May be dispatched before a new render attempt, independently of the wait class.
  //! True only when the backend proves and arms a distinct downstream dependency;
  //! false does not mean no work occurred. The compatibility wait may use true to
  //! continue its existing bounded wait. Ordinary selection, publication, presentation
  //! and lifecycle remain independently authoritative.
  //! selectedPublished reports an independent exact selected-source publication, never a
  //! downstream wait or native presentation permission.
  [[nodiscard]] virtual bool ProgressOwnerExecutionCompletion(
      bool* selectedPublished = nullptr) noexcept
  {
    if (selectedPublished)
      *selectedPublished = false;
    return false;
  }

  //! Reconcile queued compositor feedback on the owner, outside rendering.
  //! No callback permit, native issue or physical promotion is granted here.
  virtual bool ProgressOwnerPresentationFeedback() noexcept { return false; }

  //! Observe already accepted WSI acquire/release fences on an owner work hint.
  //! The hint is not a fence signal or a rendering permit; no native issue is allowed.
  virtual void ObserveOwnerWsiFenceReadiness() noexcept {}

  //! Service steady-state queued preparation, without selected publication or native issue.
  //! True denotes a qualified servicing attempt, not completion or permission to omit other work.
  virtual bool ProgressOwnerVideoPreparation() noexcept { return false; }

  //! Publish a newly selected exact completed source without granting rendering or native issue.
  //! False retains compatibility progression, including first-frame and replacement recovery.
  virtual bool ProgressOwnerSelectedVideoPublication() noexcept { return false; }

  //! Admit only fresh current native video composition, without WSI or legacy rendering.
  //! The selected continuation is restricted to the exact selected source.
  virtual bool ProgressOwnerVideoComposition(bool = false) noexcept { return false; }

  //! Register a future release for the exact selected, completed output only.
  //! Never issue native presentation, take a permit, or reconcile pending GPU work.
  [[nodiscard]] virtual bool ProgressOwnerSelectedVideoReleaseHold() { return false; }

  //! Evaluate a due, still-current media selection using its existing scheduler.
  //! No flip, rendering, retirement or native presentation permission is granted.
  [[nodiscard]] virtual bool ProgressOwnerVideoSelection() { return false; }
  //! Consume the exact presentation flip committed by owner video selection.
  [[nodiscard]] virtual bool ProgressOwnerPresentationFlip() { return false; }

  //! Service an exact due native release, without a fresh rendering traversal.
  //! True means the attempt was serviced, not that a frame was physically presented.
  //! The optional result reports only exact logical single-step advancement.
  [[nodiscard]] virtual bool ProgressOwnerPresentationRelease(bool* submittedStepAdvanced = nullptr)
  {
    if (submittedStepAdvanced)
      *submittedStepAdvanced = false;
    return false;
  }

  //! Continue only an already accepted native video acquisition, never select fresh output.
  [[nodiscard]] virtual bool ProgressOwnerAcceptedVideoAcquire(bool* submittedStepAdvanced = nullptr)
  {
    if (submittedStepAdvanced)
      *submittedStepAdvanced = false;
    return false;
  }

  //! True when the backend has an independent native media owner and does not require the
  //! compatibility render-loop traversal for ordinary steady-state media servicing.
  [[nodiscard]] virtual bool UsesNativeOwnerMediaExecution() const noexcept { return false; }

  //! Blocks the application owner until GPU work accepted by the backend makes progress, or the
  //! bound expires. Use only after a pass qualified an output wait: every step that
  //! publishes the next output ends in GPU completion, which no thread reports to the
  //! application port. This grants no rendering permission.
  [[nodiscard]] virtual IdlePresentProgressWait WaitForIdlePresentProgress(
      uint64_t /*boundNanoseconds*/,
      IdlePresentProgressObservation* /*observation*/ = nullptr,
      uint64_t /*observedWorkGeneration*/ = 0) noexcept
  {
    return IdlePresentProgressWait::UNAVAILABLE;
  }

  //! Position within the display refresh: nanoseconds since the most recent vblank on the
  //! presented grid, and the refresh interval. Empty when the backend does not observe
  //! presentation timing. The GUI frame clock aligns its steps to this grid; it grants no pacing
  //! or rendering authority.
  struct PresentationRefreshPhase
  {
    int64_t sinceVblankNs{0};
    int64_t refreshNs{0};
  };
  [[nodiscard]] virtual std::optional<PresentationRefreshPhase> GetPresentationRefreshPhase()
      const noexcept
  {
    return std::nullopt;
  }

  //! Nanoseconds until frame selection can next change, when the backend anchors selection to the
  //! display (see GetFrameLatencyAdjustment()): the anchored display time is constant between
  //! these steps, so a pass that found no new frame to show finds none before the next step
  //! unless other work completes. Empty when selection is not anchored. Grants no rendering
  //! permission.
  [[nodiscard]] virtual std::optional<uint64_t> NextSelectionStepDelayNs() const noexcept
  {
    return std::nullopt;
  }

  //! Diagnostic-only identity for the exact frame callback that made PrepareRenderFrame defer.
  //! Zero means the backend has no callback identity to expose; this grants no pacing authority.
  [[nodiscard]] virtual uint64_t PendingFrameCallbackDiagnosticIdentity() const noexcept
  {
    return 0;
  }

  //! Shared logical presentation-target authority for the application lifetime.
  KODI::VIDEO::PresentationTargetAuthority& GetPresentationTargetAuthority() noexcept
  {
    return *m_presentationTargetAuthority;
  }
  const KODI::VIDEO::PresentationTargetAuthority& GetPresentationTargetAuthority() const noexcept
  {
    return *m_presentationTargetAuthority;
  }

  //! Shared immutable video color-policy history for the application lifetime.
  KODI::VIDEO::VideoColorPolicyAuthority& GetVideoColorPolicyAuthority() noexcept
  {
    return *m_videoColorPolicyAuthority;
  }
  const KODI::VIDEO::VideoColorPolicyAuthority& GetVideoColorPolicyAuthority() const noexcept
  {
    return *m_videoColorPolicyAuthority;
  }

  //! Shared output-preparation history for the application lifetime.
  KODI::VIDEO::VideoOutputPreparationAuthority& GetVideoOutputPreparationAuthority() noexcept
  {
    return *m_videoOutputPreparationAuthority;
  }
  const KODI::VIDEO::VideoOutputPreparationAuthority& GetVideoOutputPreparationAuthority() const noexcept
  {
    return *m_videoOutputPreparationAuthority;
  }

  //! The single application-presentation output coordinator/authority service. Video render
  //! managers participate in this service but do not own its lifetime.
  KODI::VIDEO::VideoOutputTransitionService& GetVideoOutputTransitionService() noexcept
  {
    return m_videoOutputTransitionService;
  }
  const KODI::VIDEO::VideoOutputTransitionService& GetVideoOutputTransitionService() const noexcept
  {
    return m_videoOutputTransitionService;
  }

  //! Backend validation that a pre-correlation preparation candidate still owns its exact
  //! preparing resources. Backends without such a candidate lifecycle fail closed by default.
  [[nodiscard]] virtual bool IsOutputPreparationCandidateCurrent(
      const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope) const
  {
    return false;
  }

  //! Backend validation for a frame that was admitted on an output candidate before the latest
  //! frame intent advanced. The exact admission value must remain attached to its frame owner.
  [[nodiscard]] virtual bool IsOutputPreparationCandidateFrameCurrent(
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const
  {
    return false;
  }

  //! Independent producer/consumer handshake for candidate T. The renderer's frame proof
  //! is insufficient until the candidate compositor has actually admitted the SAME source.
  //! Only Vulkan VIDEO_GUI/VIDEO_ONLY candidates implement this; fail closed elsewhere.
  [[nodiscard]] virtual bool IsOutputPreparationCandidateFrameCompositionAdmitted(
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization) const
  {
    return false;
  }

  //! Backend validation for an exact non-video application output candidate.
  //! The common transition service owns correlation; this hook only proves
  //! that the candidate resources still match their canonical backend owners.
  [[nodiscard]] virtual bool IsRuntimeOutputCandidateCurrent(
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope)
  {
    return false;
  }

  //! Publish the conservative GUI-only policy available before VideoPlayer exists.
  KODI::VIDEO::VideoColorPolicySnapshots PublishInitialVideoColorPolicySnapshot();

  //! Resolve only display/output-environment facts, independently of video source state.
  [[nodiscard]] virtual KODI::VIDEO::VideoColorPolicySnapshots
  ResolveVideoColorPolicyEnvironment();

  //! Refresh the published environment while preserving the last video-policy facts.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoColorPolicySnapshots>
  RefreshVideoColorPolicyEnvironment();

  //! Publish the startup output-preparation facts that exist before a renderer is created.
  void PublishInitialVideoOutputPreparation(
      const KODI::VIDEO::VideoColorPolicySnapshots& colorPolicy);

  //! Publishes the current platform-neutral GUI presentation target facts.
  virtual KODI::VIDEO::PresentationTargetCoordinatorResult PublishGuiPresentationTarget(
      const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
      const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable);

  //! True when a platform/runtime transaction, rather than RenderManager post-render, commits
  //! physical presentation-target role changes. This is backend-neutral: it carries no WSI data.
  [[nodiscard]] virtual bool UsesPlatformPresentationActivation() const noexcept { return false; }
  // A compatibility platform may preserve a valid GUI drawable across video
  // detach without owning native Vulkan-style presentation activation.
  [[nodiscard]] virtual bool PreservesPresentationTargetOnVideoDetach() const noexcept
  {
    return false;
  }
  //! Application-owner progress for GUI-only or fully detached retiring targets.
  //! Never terminalizes a registered live renderer without exact transferred proof.
  void ProgressDetachedPresentationTargetRetirement();

  virtual const std::string GetName() { return "platform default"; }

  // windowing interfaces
  virtual bool InitWindowSystem();
  // Terminal teardown hook invoked while the native graphics execution
  // authority is still available. Backends that own context-affine physical
  // resources may retire them here before DestroyWindow unbinds/destroys the
  // drawable. The default implementation has no extra work.
  virtual bool PrepareWindowSystemDestruction() { return true; }
  virtual bool DestroyWindowSystem();
  virtual bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) = 0;
  virtual bool DestroyWindow(){ return false; }
  virtual bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) = 0;
  virtual bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) = 0;
  virtual void SetDirtyRegions(const CDirtyRegionList& dirtyRegionsList) {}
  //! Return the platform's current presentation geometry, if published.
  virtual std::optional<KODI::WINDOWING::PresentationGeometry> GetPresentationGeometry() const
  {
    return std::nullopt;
  }
  //! Return the current platform presentation-surface instance, if published.
  virtual std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>
  GetPresentationSurfaceIdentity() const
  {
    return std::nullopt;
  }
  //! Return the copied GUI consumer-use observation, if this windowing owner
  //! participates in the modern GUI compositor lifetime.
  virtual std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GetGuiCompositeParticipantSnapshot() const
  {
    return std::nullopt;
  }
  //! Read-only platform-owned realized-output observation.
  virtual std::optional<KODI::VIDEO::VideoRealizedOutputObservation>
  GetVideoRealizedOutputObservation() const
  {
    return std::nullopt;
  }
  //! Notification for the exact accepted video-output transition. desiredOutput is the immutable
  //! output intent from that command when one exists; the correlation remains the coordinator's
  //! exact transition identity and is not an output-policy generation.
  virtual void OnVideoOutputTransitionRequested(
      const KODI::VIDEO::OutputCoordinatorResult& request,
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      const KODI::VIDEO::VideoOutputColorState* desiredOutput,
      CRenderManager& renderManager)
  {
    static_cast<void>(request);
    static_cast<void>(authorization);
    static_cast<void>(desiredOutput);
    static_cast<void>(renderManager);
  }
  //! Queue a backend-neutral, non-blocking request to prepare an execution route for a
  //! qualified incoming picture. It grants no frame or presentation authority.
  virtual bool OnVideoOutputPreparationRequested(
      const KODI::VIDEO::VideoOutputPreparationRequest& request)
  {
    static_cast<void>(request);
    return false;
  }
  //! Confirms that an exact renderer environment mismatch is covered by a controller-accepted
  //! environment successor. A true result permits retaining/retrying the caller's picture only.
  virtual bool IsPendingVideoOutputEnvironmentTransition(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      const KODI::VIDEO::RendererOutputEnvironmentMismatchObservation& activeRuntime,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest) const
  {
    static_cast<void>(request);
    static_cast<void>(activeRuntime);
    static_cast<void>(applicationRequest);
    return false;
  }
  //! Prepare the platform-native video renderer contract before renderer
  //! creation. Implementations must publish no partial context on failure.
  virtual bool PrepareVideoRenderer(CRenderManager& renderManager)
  {
    if (PreservesPresentationTargetOnVideoDetach())
    {
      if (m_compatibilityVideoParticipant && m_compatibilityVideoParticipant != &renderManager)
        return false;
      m_compatibilityVideoParticipant = &renderManager;
    }
    return true;
  }
  enum class InitialVideoPlaybackReadiness
  {
    READY,
    WAITING_FOR_PHYSICAL_PRESENTATION,
    UNAVAILABLE
  };
  //! Startup media may be held in the existing playlist until its exact physical output owner
  //! is ACTIVE. Backends without a deferred physical activation contract are ready by default.
  virtual InitialVideoPlaybackReadiness GetInitialVideoPlaybackReadiness() const
  {
    return InitialVideoPlaybackReadiness::READY;
  }
  virtual int GetBufferAge() { return 2; }
  //! \brief Bits per color channel of the presented output.
  virtual int GetOutputBitDepth() const { return 8; }
  virtual bool MoveWindow(int topLeft, int topRight){return false;}
  virtual void FinishModeChange(RESOLUTION res){}
  virtual void FinishWindowResize(int newWidth, int newHeight) {ResizeWindow(newWidth, newHeight, -1, -1);}
  virtual bool CenterWindow(){return false;}
  virtual bool IsCreated(){ return m_bWindowCreated; }
  virtual void NotifyAppFocusChange(bool bGaining) {}
  virtual void NotifyAppActiveChange(bool bActivated) {}
  virtual void ShowOSMouse(bool show) {}
  virtual bool HasCursor(){ return true; }
  //some platforms have api for gesture inertial scrolling - default to false and use the InertialScrollingHandler
  virtual bool HasInertialGestures(){ return false; }
  //does the output expect limited color range (ie 16-235)
  virtual bool UseLimitedColor();
  //the number of presentation buffers
  virtual int NoOfBuffers();

  /*!
   * \brief Forces the window to fullscreen provided the window resolution
   * \param resInfo - the resolution info
   */
  virtual void ForceFullScreen(const RESOLUTION_INFO& resInfo) {}

  /*!
   * \brief Get average display latency
   *
   * The latency should be measured as the time between finishing the rendering
   * of a frame, i.e. calling PresentRender, and the rendered content becoming
   * visible on the screen.
   *
   * \return average display latency in seconds, or negative value if unknown
   */
  virtual float GetDisplayLatency() { return -1.0f; }

  /*!
   * \brief Get time that should be subtracted from the display latency for this frame
   * in milliseconds
   *
   * Contrary to \ref GetDisplayLatency, this value is calculated ad-hoc
   * for the frame currently being rendered and not a value that is calculated/
   * averaged from past frames and their presentation times
   */
  virtual float GetFrameLatencyAdjustment() { return 0.0; }

  /*!
   * \brief Whether the last GetFrameLatencyAdjustment() anchored the selection time to the
   * presented refresh grid, so that it does not depend on when within a refresh it was called
   */
  virtual bool IsFrameLatencyAdjustmentRefreshAnchored() const { return false; }

  //! Selection latency and refresh period from the same backend observation.
  //! A zero period means the backend has no qualified observed grid; retain nominal timing.
  struct FrameSelectionTiming
  {
    float adjustmentMs{0.0f};
    int64_t refreshNs{0};
    bool anchored{false};
    int64_t targetVblankNs{0}; // Exact backend target used for this adjustment.
    int64_t preparedHeadMarginNs{0}; // Nonzero only for a qualified sole queued head.
  };
  [[nodiscard]] virtual FrameSelectionTiming GetFrameSelectionTiming()
  {
    const float adjustment = GetFrameLatencyAdjustment();
    const bool anchored = IsFrameLatencyAdjustmentRefreshAnchored();
    const auto phase = anchored ? GetPresentationRefreshPhase() : std::nullopt;
    return {adjustment, phase ? phase->refreshNs : 0, anchored};
  }

  // Called with the scheduler presentation lock held. Implementations must not reenter
  // the render manager or acquire its state lock. This is a timing prediction only.
  [[nodiscard]] virtual FrameSelectionTiming GetFrameSelectionTimingForHead(
      const CRenderManager*, const KODI::VIDEO::VideoPresentationWorkTicket&)
  {
    return GetFrameSelectionTiming();
  }

  // Scheduler-lock-safe, nonblocking observation only. No RenderManager reentry,
  // producer progression, resource borrowing, or presentation authority is permitted.
  [[nodiscard]] virtual std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ObserveExactPresentableVideoOutputForRetentionHandoff(
      const CRenderManager*, const KODI::VIDEO::VideoPresentationWorkTicket&) const noexcept
  {
    return std::nullopt;
  }

  virtual bool Minimize() { return false; }
  virtual bool Restore() { return false; }
  virtual bool Hide() { return false; }
  virtual bool Show(bool raise = true) { return false; }

  // videosync
  virtual std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) { return nullptr; }

  // notifications
  virtual void OnMove(int x, int y) {}

  /*!
   * \brief Get the screen ID provided the screen name
   *
   * \param screen the name of the screen as presented on the application display settings
   * \return the screen index as known by the windowing system implementation (or the default screen by default)
   */
  virtual unsigned int GetScreenId(const std::string& screen) { return 0; }

  /*!
   * \brief Window was requested to move to the given screen
   *
   * \param screenIdx the screen index as known by the windowing system implementation
   */
  virtual void MoveToScreen(unsigned int screenIdx) {}

  /*!
   * \brief Used to signal the windowing system about the change of the current screen
   *
   * \param screenIdx the screen index as known by the windowing system implementation
   */
  virtual void OnChangeScreen(unsigned int screenIdx) {}

  // OS System screensaver
  /*!
   * \brief Get OS screen saver inhibit implementation if available
   *
   * \return OS screen saver implementation that can be used with this windowing system
   *         or nullptr if unsupported.
   *         Lifetime of the returned object will usually end with \ref DestroyWindowSystem, so
   *         do not use any more after calling that.
   */
  KODI::WINDOWING::COSScreenSaverManager* GetOSScreenSaver();

  // resolution interfaces
  unsigned int GetWidth() { return m_nWidth; }
  unsigned int GetHeight() { return m_nHeight; }
  virtual bool CanDoWindowed() { return true; }
  bool IsFullScreen() { return m_bFullScreen; }

  /*!
   * \brief Check if the windowing system supports moving windows across screens
   *
   * \return true if the windowing system supports moving windows across screens, false otherwise
   */
  virtual bool SupportsScreenMove() { return true; }

  virtual void UpdateResolutions();
  void SetWindowResolution(int width, int height);
  std::vector<RESOLUTION_WHR> ScreenResolutions(float refreshrate);
  std::vector<REFRESHRATE> RefreshRates(int width, int height, uint32_t dwFlags);
  REFRESHRATE DefaultRefreshRate(const std::vector<REFRESHRATE>& rates);
  virtual bool HasCalibration(const RESOLUTION_INFO& resInfo) { return true; }

  // text input interface
  virtual std::string GetClipboardText(void);

  // Display event callback
  virtual void Register(IDispResource *resource) = 0;
  virtual void Unregister(IDispResource *resource) = 0;
  virtual KODI::CSignalRegistration RegisterOnOutputAuthorityInvalidation(
      const OutputAuthorityInvalidationHandler& handler);
  virtual std::vector<uint64_t> GetOutputAuthorityInvalidationIdsForCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const
  {
    return {};
  }
  virtual std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetPreparingResourceAuthorityTarget()
  {
    return {};
  }
  virtual std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetSurfaceActivationMailboxAuthorityTarget()
  {
    return {};
  }
  virtual void SubmitSurfaceActivationAuthorization(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization)
  {
  }
  // Modern Wayland output transitions receive one immutable command rather
  // than independently ordered authorization and policy updates.
  [[nodiscard]] virtual KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::UNAVAILABLE;
  }
  // A platform that owns a surviving, non-presentation owner loop may retain an already
  // qualified idle-SDR successor for later service. This stores transport work only; ordinary
  // command submission remains the sole physical-output authority.
  [[nodiscard]] virtual bool SupportsCanonicalIdleSdrRecoveryService() const noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool RetainCanonicalIdleSdrSuccessor(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    return false;
  }
  // The application-owned ledger is only a lifetime bridge for exact terminal results. It does
  // not represent current output state; the platform coordinator remains authoritative.
  virtual void SetSystemNeutralOutputCompletionLedger(
      std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> ledger)
  {
    m_systemNeutralOutputCompletionLedger = std::move(ledger);
  }
  [[nodiscard]] KODI::VIDEO::SystemNeutralOutputCompletionLedgerResult
  CancelSystemNeutralOutputAuthorizationCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    auto ledger = m_systemNeutralOutputCompletionLedger;
    return ledger ? ledger->Cancel(command)
                  : KODI::VIDEO::SystemNeutralOutputCompletionLedgerResult::STALE;
  }
  [[nodiscard]] KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  DeliverCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    using Delivery = KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus;
    using LedgerResult = KODI::VIDEO::SystemNeutralOutputCompletionLedgerResult;
    auto ledger = m_systemNeutralOutputCompletionLedger;
    const bool systemNeutral =
        command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL;
    bool preparedByThisCall{false};
    if (systemNeutral && ledger)
    {
      const auto prepared = ledger->Prepare(command);
      if (prepared != LedgerResult::PREPARED && prepared != LedgerResult::DUPLICATE)
        return Delivery::REJECTED;
      preparedByThisCall = prepared == LedgerResult::PREPARED;
    }
    const auto status = SubmitCurrentOutputAuthorizationCommandWithStatus(command);
    const bool accepted = status == Delivery::ACCEPTED || status == Delivery::DUPLICATE ||
                         status == Delivery::PENDING;
    if (systemNeutral && ledger && preparedByThisCall)
    {
      if (accepted)
      {
        if (ledger->Accept(command) != LedgerResult::ACCEPTED)
          return Delivery::INVALID;
      }
      else
      {
        static_cast<void>(ledger->RejectAdmission(command));
      }
    }
    return status;
  }
  [[nodiscard]] virtual bool SubmitCurrentOutputAuthorizationCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    const auto status = DeliverCurrentOutputAuthorizationCommandWithStatus(command);
    return status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED ||
           status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::DUPLICATE ||
           status == KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING;
  }
  virtual std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetImageDescriptionActivationMailboxAuthorityTarget()
  {
    return {};
  }
  virtual std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetActiveOutputResourceAuthorityTarget()
  {
    return {};
  }
  virtual std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetCleanupObligationReporterTarget()
  {
    return {};
  }

  virtual std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
  GetOutputImageDescriptionPreparationPlatform()
  {
    return {};
  }

  // render loop
  void RegisterRenderLoop(IRenderLoop *client);
  void UnregisterRenderLoop(IRenderLoop *client);
  void DriveRenderLoop();

  // winsystem events
  virtual bool MessagePump() { return false; }

  // Access render system interface
  virtual CGraphicContext& GetGfxContext() const;

  /*!
   * \brief Get OS specific hardware context
   *
   * \return OS specific context or nullptr if OS not have
   *
   * \note This function is currently only related to Windows with DirectX,
   * all other OS where use GL returns nullptr.
   * Returned Windows class pointer is ID3D11DeviceContext1.
   */
  virtual void* GetHWContext() { return nullptr; }

  std::shared_ptr<CDPMSSupport> GetDPMSManager();

  /*!
   * \brief Signal the role of the output surface: video playback or idle GUI.
   *
   * Called by video renderers at Configure (with videoPicture) and at UnInit
   * (nullptr). On platforms with a flip-flop plane-role model (single-plane
   * GBM), implementations adopt the output plane as the video plane while
   * a video is playing and revert it to the gui plane on disable. Returns
   * true if the role transition was applied.
   */
  virtual bool SetVideoOutput(const VideoPicture* videoPicture) { return false; }

  //! Owner-thread handoff readiness. A platform activation can retain physical
  //! retirement authority after logical video authorization has been drained.
  //! This query must not progress rendering or grant execution authority.
  [[nodiscard]] virtual bool IsTerminalVideoOutputDetachReady(const CRenderManager&) noexcept
  {
    return true;
  }

  //! Revoke an exact non-owning RenderManager publication at its terminal
  //! ownership boundary. Window systems that do not retain RenderManager
  //! state need no special handling.
  virtual void DetachVideoRenderManager(CRenderManager& renderManager)
  {
    if (m_compatibilityVideoParticipant == &renderManager)
      m_compatibilityVideoParticipant = nullptr;
  }

  // A backend may retain an application-control presentation surface while a
  // qualified video-output transaction is terminally rejected. This query
  // gates only video drawing; it must not be used to suppress normal GUI
  // event/control presentation on the recovered surface.
  virtual bool IsVideoOutputPresentationBlocked() const { return false; }

  /*!
   * \brief Set colorimetry (BT.709, BT.2020, etc). Passing nullptr as the
   * parameter resets to "Default" (display then decides based on rez)
   *
   */
  virtual void SetColorimetry(const VideoPicture* videoPicture) {}

  /*!
   * \brief Set the HDR metadata. Passing nullptr as the parameter should
   * disable HDR.
   *
   */
  virtual bool SetHDR(const VideoPicture* videoPicture) { return false; }
  virtual KODI::VIDEO::ColorOutputSignalSubmissionStatus SetColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output);
  virtual bool IsHDRDisplay() { return false; }
  //! Modern compositor-managed surface output is qualified independently of permission
  //! to change the physical display HDR mode. Legacy backends retain their own switch.
  [[nodiscard]] virtual bool UsesCompositorManagedHdrOutput() const noexcept { return false; }
  //! True only when this selected backend has a qualified HDR/PQ GUI output route.
  [[nodiscard]] virtual bool SupportsHDRGuiOutput() { return false; }
  //! Tri-state form used during startup: missing authoritative facts are not unsupported.
  [[nodiscard]] virtual KODI::WINDOWING::HDRGuiOutputCapability
  GetHDRGuiOutputCapability()
  {
    return KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED;
  }
  //! Receive immutable application output intent. Backends may queue it for owner-thread handling.
  virtual void OnRuntimeOutputRequestChanged(const KODI::WINDOWING::RuntimeOutputRequest& request)
  {
    static_cast<void>(request);
  }
  //! Receive a qualified video-content requirement for owner-thread application-policy
  //! publication. Backends may queue it; it conveys no output/runtime/presentation authority.
  virtual void OnRuntimeContentRequirementChanged(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication)
  {
    static_cast<void>(publication);
  }
  virtual HDR_STATUS ToggleHDR() { return HDR_STATUS::HDR_UNSUPPORTED; }
  virtual HDR_STATUS GetOSHDRStatus() { return HDR_STATUS::HDR_UNSUPPORTED; }
  // Every concrete window system must explicitly state whether it can provide
  // authoritative current display capability facts.
  virtual DisplayCapabilityQuery QueryDisplayCapabilities() const = 0;
  // Bounded copied producer snapshots. Compatibility window systems report no active facts.
  virtual KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
  GetOutputPreparationSurfaceSnapshot() const
  {
    return {};
  }
  virtual KODI::VIDEO::GuiCompositePreparationProducerSnapshot
  GetOutputPreparationGuiSnapshot() const
  {
    return {};
  }
  [[nodiscard]] virtual KODI::VIDEO::QualifiedOutputPresentationReadiness
  ObserveQualifiedOutputPresentationReadiness(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& /*command*/) const
  {
    return KODI::VIDEO::QualifiedOutputPresentationReadiness::UNKNOWN;
  }
  using QualifiedNativePresentationSubmissionHandler =
      std::function<void(const KODI::VIDEO::QualifiedNativePresentationSubmissionObservation&)>;
  virtual KODI::CSignalRegistration RegisterOnQualifiedNativePresentationSubmission(
      const QualifiedNativePresentationSubmissionHandler& /*handler*/)
  {
    return {};
  }

  virtual bool StageQualifiedVideoDrawForNextPresent(
      const KODI::VIDEO::QualifiedVideoDrawToken& /*token*/)
  {
    return false;
  }
  virtual CHDRCapabilities GetDisplayHDRCapabilities() const
  {
    const DisplayCapabilityQuery query = QueryDisplayCapabilities();
    if (query.status != DisplayCapabilityQueryStatus::AVAILABLE)
      return {};
    return query.capabilities;
  }
  virtual KODI::UTILS::Eotf GetEotf() const { return KODI::UTILS::Eotf::TRADITIONAL_SDR; }
  virtual KODI::UTILS::Colorimetry GetColorimetry() const
  {
    return KODI::UTILS::Colorimetry::DEFAULT;
  }
  static const char* SETTING_WINSYSTEM_IS_HDR_DISPLAY;
  virtual float GetGuiSdrPeakLuminance() const { return .0f; }
  virtual bool HasSystemSdrPeakLuminance() { return false; }

  /*!
   * \brief System supports Video Super Resolution HW upscaler i.e.:
   * "NVIDIA RTX Video Super Resolution" or "Intel Video Super Resolution"
   *
   */
  virtual bool SupportsVideoSuperResolution() { return false; }

  // GUI compositing for HDR: render GUI to FBO, composite with tone mapping
  // colorTransfer: AVCOL_TRC_SMPTE2084 (PQ) or AVCOL_TRC_ARIB_STD_B67 (HLG), 0 to disable
  virtual bool SetGuiCompositing(int colorTransfer) { return false; }
  // guiWillRender: hint that GUI rendering is about to fire this frame.
  // When false, implementations should skip FBO bind/clear since no GUI
  // draws will land in the FBO this frame.
  virtual GuiCompositeRenderDisposition BeginGuiComposite(bool guiWillRender)
  {
    return GuiCompositeRenderDisposition::DIRECT;
  }
  // Optional exact-resource retained GUI path. False leaves the caller to
  // execute the ordinary GUI producer pass. Never infer reuse from a skipped draw.
  virtual bool CanRetainGuiForVideo() const { return false; }
  virtual bool TryBeginRetainedGuiComposite() { return false; }
  virtual bool TryBeginRetainedGuiOnlyComposite() { return false; }
  // Open an offscreen GUI producer scope without granting native presentation permission.
  virtual bool BeginOwnerGuiPublication(bool /*videoExpected*/) { return false; }
  virtual void EndGuiComposite() {}
  virtual void CompositeGui() {}
  // Observational GUI frame fact. Implementations must not use it to alter
  // existing rendering policy during semantic-model migration.
  virtual void ObserveGuiRenderExecution(bool /*executed*/) {}

  // True when GUI is rendered to an FBO that is then color-transformed
  // (sRGB -> PQ/HLG) and composited against HDR video in that non-linear
  // space. Alpha blending assumes linear light; blending non-linear values
  // yields wrong transparency. When true, GUI draws select a compensated
  // alpha blend (see CGUIFontTTFGLES::FirstBegin).
  virtual bool IsHdrComposite() const { return false; }

  /*!
   * \brief Gets debug info from video renderer for use in "Debug Info OSD" (Alt + O)
   *
   */
  virtual DEBUG_INFO_RENDER GetDebugInfo() { return {}; }

  virtual std::vector<std::string> GetConnectedOutputs() { return {}; }

  /*!
    * \brief Returns the number of physical monitors/outputs.
    *
    * Every backend's GetConnectedOutputs() includes OUTPUT_NAME_DEFAULT as
    * the first entry; this is a placeholder (not a physical display) that
    * means "let the system choose". This method excludes that placeholder
    * from the count.
    *
    * \return Number of physical monitors/outputs.
    */
  virtual size_t GetPhysicalOutputCount()
  {
    const auto outputs = GetConnectedOutputs();
    return (!outputs.empty() && outputs[0] == OUTPUT_NAME_DEFAULT) ? outputs.size() - 1
                                                                   : outputs.size();
  }

  /*!
   * \brief Return the automatic HDR switching preference (legacy display switch on
   * compatibility backends). This is not presentation authority on compositor-managed backends.
   *
   */
  bool IsHDRDisplaySettingEnabled();

  /*!
   * \brief Return true when "Video Super Resolution" is supported and enabled in settings
   *
   */
  bool IsVideoSuperResolutionSettingEnabled();

  /*!
   * \brief Return true when setting "High Precision Processing" is enabled
   *
   */
  bool IsHighPrecisionProcessingSettingEnabled();

  /*!
   * \brief Get dither settings
   *
   * \return std::pair containing dither enabled (bool) and dither depth (int)
   */
  std::pair<bool, int> GetDitherSettings();

  /*!
   * \brief Binds a shared context to the current thread, in order to upload textures asynchronously.
   * \return Return true if a texture upload context exists and the binding succeeds.
   */
  virtual bool BindTextureUploadContext() { return false; }

  /*!
   * \brief Unbinds the shared context.
   * \return Return true if the texture upload context has been unbound.
   */
  virtual bool UnbindTextureUploadContext() { return false; }

  /*!
   * \brief Checks if a graphics context is already bound to the current thread.
   * \return Return true if so.
   */
  virtual bool HasContext() { return false; }

protected:
  // Process-thread admission/detachment token, never dereferenced.
  CRenderManager* m_compatibilityVideoParticipant{};
  std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger>
      m_systemNeutralOutputCompletionLedger;

  void UpdateDesktopResolution(RESOLUTION_INFO& newRes, const std::string &output, int width, int height, float refreshRate, uint32_t dwFlags);
  void UpdateDesktopResolution(RESOLUTION_INFO& newRes,
                               const std::string& output,
                               int width,
                               int height,
                               int screenWidth,
                               int screenHeight,
                               float refreshRate,
                               uint32_t dwFlags);
  virtual std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> GetOSScreenSaverImpl() { return nullptr; }

  int m_nWidth = 0;
  int m_nHeight = 0;
  int m_nTop = 0;
  int m_nLeft = 0;
  bool m_bWindowCreated = false;
  bool m_bFullScreen = false;
  bool m_bBlankOtherDisplay = false;
  float m_fRefreshRate = 0.0f;
  std::unique_ptr<KODI::WINDOWING::COSScreenSaverManager> m_screenSaverManager;
  // Keep the registered player's lifetime protected by the existing registry
  // lock. The manager pointer is an identity, not a borrowed execution target.
  bool ProgressRegisteredVideoSelection(const CRenderManager* manager,
                                        const KODI::VIDEO::VideoSelectionDeadline& observation,
                                        std::chrono::steady_clock::time_point now);
  CCriticalSection m_renderLoopSection;
  std::vector<IRenderLoop*> m_renderLoopClients;

  std::unique_ptr<IWinEvents> m_winEvents;
  std::unique_ptr<CGraphicContext> m_gfxContext;
  std::unique_ptr<KODI::VIDEO::PresentationTargetAuthority> m_presentationTargetAuthority;
  std::unique_ptr<KODI::VIDEO::VideoColorPolicyAuthority> m_videoColorPolicyAuthority;
  std::unique_ptr<KODI::VIDEO::VideoOutputPreparationAuthority>
      m_videoOutputPreparationAuthority;
  KODI::VIDEO::VideoOutputTransitionService m_videoOutputTransitionService;
  std::shared_ptr<CDPMSSupport> m_dpms;
};
