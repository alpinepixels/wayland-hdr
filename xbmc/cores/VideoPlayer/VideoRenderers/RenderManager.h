/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoSettingsPlaybackState.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoRuntimeQualification.h"

#include "DVDClock.h"
#include "DebugRenderer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoAuthorityRevocation.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoColorSemanticCandidate.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoOutputPreparationRequest.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoOutputImageDescriptionPreparation.h"
#include "cores/VideoPlayer/VideoOutputShadow.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationScheduler.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationPhase.h"
#include "cores/VideoPlayer/VideoRenderers/RenderCapture.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlushRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "utils/Geometry.h"
#include "windowing/Resolution.h"
#include "windowing/RuntimeOutputRequest.h"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "PlatformDefs.h"

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{
class CCaptureBlit;
}
} // namespace RENDERING
} // namespace KODI

struct VideoPicture;

class CWinRenderer;
class CLinuxRenderer;
class CLinuxRendererGL;
class CLinuxRendererGLES;
class CRenderManager;

class IRenderMsg
{
  friend CRenderManager;

public:
  virtual ~IRenderMsg() = default;

protected:
  virtual void VideoParamsChange() = 0;
  virtual void GetDebugInfo(std::string& audio, std::string& video, std::string& general) = 0;
  virtual void UpdateClockSync(bool enabled) = 0;
  virtual void UpdateRenderInfo(CRenderInfo& info) = 0;
  virtual void UpdateRenderBuffers(int queued, int discard, int free) = 0;
  virtual void UpdateGuiRender(bool gui) = 0;
  virtual void UpdateVideoRender(bool video) = 0;
  virtual CVideoSettings GetVideoSettings() const = 0;
};

class CRenderManager
{
  friend class CTestRenderManagerFlushAccess;
  friend class CTestRendererExecutionGenerationAccess;
  friend class CTestVulkanNativeTransportAccess;
  friend class CVideoPlayer;

public:
  static constexpr unsigned int PRESENTATION_PAST_FRAME_CAPACITY = 1;
  static constexpr unsigned int PRESENTATION_FUTURE_FRAME_CAPACITY = 0;

  using VulkanOutputActivationDeferralResult =
      KODI::VIDEO::OutputActivationDeferralResult;

  enum class BufferWaitResult
  {
    AVAILABLE,
    ALREADY_SATISFIED,
    TIMEOUT,
    INTERRUPTED,
    STOPPED,
    ADMISSION_CLOSED,
    BACKEND_PICTURE_EXPIRED,
  };

  enum class ProducerBlockReason
  {
    NONE,
    LOGICAL_OWNERSHIP,
    BACKEND_CAPACITY,
    ADMISSION_CLOSED,
  };

  struct PresentationResourceSnapshot
  {
    size_t logicalFreeSlots{0};
    size_t reservationSlots{0};
    size_t retiringLifetimes{0};
    RendererSubmissionCapacity backendCapacity{RendererSubmissionCapacity::UNKNOWN};
    ProducerBlockReason producerBlock{ProducerBlockReason::NONE};
    bool admissionOpen{false};
  };

  // Observation policy only. These thresholds do not authorise a release, a
  // flush, or any other ownership transition. The process/control observer
  // supplies the policy explicitly so the render reaper cannot be its own
  // watchdog.
  struct RetirementLivenessThresholds
  {
    std::chrono::milliseconds delayed{};
    std::chrono::milliseconds starvationRisk{};
    std::chrono::milliseconds stalled{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return delayed.count() > 0 && delayed <= starvationRisk && starvationRisk <= stalled;
    }
  };

  enum class RetirementLivenessEscalation
  {
    NORMAL,
    DELAYED,
    STARVATION_RISK,
    STALLED,
    TERMINAL_FAULT,
  };

  struct RetirementLivenessRecord
  {
    RenderFrameHandle handle;
    VideoPictureIdentity identity;
    ::RendererRetirementReason retirementReason{::RendererRetirementReason::NONE};
    std::chrono::milliseconds age{};
    std::chrono::milliseconds sinceLastProgress{};
    std::chrono::milliseconds sinceLastReleasePoll{};
    uint64_t releasePollCount{0};
    uint64_t progressSequence{0};
    RendererReleaseStatus lastReleaseStatus{RendererReleaseStatus::PENDING};
    bool hasReleaseStatus{false};
    bool waitingForPhysicalCompletion{false};
    RetirementLivenessEscalation escalation{RetirementLivenessEscalation::NORMAL};
  };

  struct RetirementLivenessSnapshot
  {
    std::vector<RetirementLivenessRecord> retiring;
    size_t freeSlotCount{0};
    uint64_t reaperHeartbeatSequence{0};
    std::chrono::milliseconds sinceLastReaperHeartbeat{};
    uint64_t completionSequence{0};
    std::chrono::milliseconds sinceLastExactCompletion{};
    RendererReleaseStatus lastExactCompletionStatus{RendererReleaseStatus::PENDING};
    bool hasExactCompletion{false};
  };

  struct PresentationReservation
  {
    RenderFrameHandle handle;
    VideoPictureIdentity identity;

    bool IsValid() const { return handle.HasGeneration() && identity.IsPresentationAdmissible(); }
  };

  struct BufferWaitOutcome
  {
    BufferWaitResult result{BufferWaitResult::STOPPED};
    PresentationReservation reservation;
    PresentationResourceSnapshot resources;
  };

  enum class PictureSubmissionResult
  {
    ACCEPTED,
    ALREADY_SATISFIED,
    ADMISSION_CLOSED,
    INVALID_IDENTITY,
    INVALID_SOURCE_COLOR_STATE,
    STALE_COLOR_POLICY,
    COLOR_POLICY_REJECTED,
    QUALIFIED_EXECUTION_REJECTED,
    FIELD_EXECUTION_UNQUALIFIED,
    INCONSISTENT_COLOR_POLICY,
    INVALID_COLOR_RENDER_REQUEST,
    STALE_RESERVATION,
    BACKEND_CAPACITY_BLOCKED,
    GRAPH_OPERATION_BUSY,
    RUNTIME_PREPARATION_PENDING,
    RUNTIME_TRANSITION_PENDING,
    BACKEND_REJECTED,
    ONE_SHOT_ORDER_REJECTED,
    PRESENTATION_AUTHORIZATION_REVOKED,
    OWNERSHIP_TRANSITION_REJECTED,
  };

  struct PictureSubmissionOutcome
  {
    PictureSubmissionResult result{PictureSubmissionResult::BACKEND_REJECTED};
    PresentationResourceSnapshot resources;

    bool Accepted() const
    {
      return result == PictureSubmissionResult::ACCEPTED ||
             result == PictureSubmissionResult::ALREADY_SATISFIED;
    }
  };

  // Read-only policy evidence for the latest exact frame that failed before
  // GPU render work was issued.
  //
  // This is a latest-failure event snapshot, not current renderer state and
  // not an event queue. Reading it never consumes it. The serial lets a policy
  // consumer distinguish a newly published failure from an already-observed
  // one without mutating ownership, presentation authority or completion.
  struct FrameRealizationFailureObservation
  {
    uint64_t serial{};
    RendererFrameRealizationFailureReason realizationReason{
        RendererFrameRealizationFailureReason::NONE};
    RendererRouteFailureReason routeFailure{
        RendererRouteFailureReason::NONE};
    RendererRealizationRouteKind routeKind{RendererRealizationRouteKind::NONE};
    RendererRealizationResourceRole resourceRole{
        RendererRealizationResourceRole::NONE};
    RenderFrameHandle handle;
    VideoPictureIdentity identity;

    KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind{
        KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN};

    KODI::VIDEO::QualifiedVideoResourceRequirement
        resourceRequirement{
            KODI::VIDEO::QualifiedVideoResourceRequirement::NONE};

    [[nodiscard]] bool IsValid() const
    {
      return serial != 0 &&
             realizationReason !=
                 RendererFrameRealizationFailureReason::NONE &&
             routeFailure != RendererRouteFailureReason::NONE &&
             resourceRole != RendererRealizationResourceRole::NONE &&
             handle.HasGeneration() &&
             identity.IsPresentationAdmissible();
    }
  };

  [[nodiscard]]
  std::optional<FrameRealizationFailureObservation>
  GetFrameRealizationFailureObservation(
      uint64_t expectedTimelineGeneration,
      uint64_t afterSerial = 0) const;

  enum class PresentationRequestType
  {
    NORMAL,
    RECOVERY,
    FRAME_ADVANCE,
  };

  enum class RenderDiscardReason
  {
    BUFFER_STARVATION,
    PRESERVE_FLUSH,
    TIMELINE_INVALIDATION,
  };

  class ProducersQuiesced
  {
  private:
    ProducersQuiesced() = default;
    friend class CVideoPlayer;
    friend class CTestRenderManagerFlushAccess;
  friend class CTestVulkanNativeTransportAccess;
  };

  CRenderManager(CDVDClock& clock, IRenderMsg* player);
  CRenderManager(CDVDClock& clock,
                 IRenderMsg* player,
                 KODI::VIDEO::PresentationTargetAuthority& presentationTargetAuthority,
                 KODI::VIDEO::VideoColorPolicyAuthority& colorPolicyAuthority,
                 KODI::VIDEO::VideoOutputPreparationAuthority& outputPreparationAuthority);
  CRenderManager(CDVDClock& clock,
                 IRenderMsg* player,
                 KODI::VIDEO::PresentationTargetAuthority& presentationTargetAuthority,
                 KODI::VIDEO::VideoColorPolicyAuthority& colorPolicyAuthority,
                 KODI::VIDEO::VideoOutputPreparationAuthority& outputPreparationAuthority,
                 KODI::VIDEO::VideoOutputTransitionService& outputTransitionService);
  virtual ~CRenderManager();

  // Functions called from render thread
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  float GetAspectRatio() const;
  unsigned int GetOrientation() const;
  void FrameMove();
  // Fast no-op unless a publication or deferred diagnostic has made the mailbox actionable.
  bool ServiceOutputShadowMailbox();
  // Read-only Phase-9 observation API. It never polls a backend, changes
  // authority, or completes a retiring frame.
  [[nodiscard]] RetirementLivenessSnapshot GetRetirementLivenessSnapshot(
      std::chrono::steady_clock::time_point now,
      const RetirementLivenessThresholds& thresholds) const;
  [[nodiscard]] KODI::VIDEO::PresentationTargetRealizationParticipantObservation
  GetPresentationTargetRealizationObservation() const;
  [[nodiscard]] std::optional<KODI::VIDEO::PresentationTargetRetirementEvidence>
  ObservePresentationTargetRetirementEvidence(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
      std::string* diagnosticReason = nullptr) const;
  bool BindPresentationTargetRealization(
      const KODI::VIDEO::PresentationTargetRealizationBinding& binding);
  [[nodiscard]] KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
  RequestPresentationTargetRealizationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity);
  void FrameWait(std::chrono::milliseconds duration);
  void Render(bool clear, DWORD flags = 0, DWORD alpha = 255, bool gui = true);

  RESOLUTION GetResolution();
  void UpdateResolution();
  void TriggerUpdateResolution(float fps, int width, int height, std::string& stereomode);
  void SetViewMode(int iViewMode);
  bool PreInit();
  bool UnInit(ProducersQuiesced prerequisite);
  bool Flush(bool wait, const RenderFlushRequest& request);
  bool PrepareRendererFlushForAsyncExecution(const RenderFlushRequest& request);
  void UpdateSourceLifetimeTimeline(uint64_t timelineGeneration, std::string_view reason);
  void UpdateSourceLifetimeEpoch(uint32_t epoch, std::string_view reason);
  bool IsConfigured() const;
  //! A routine admission can share a release wait only without separate maintenance work.
  [[nodiscard]] bool CanShareOwnerVideoAdmissionWait() const;
  //! True only for an empty, running scheduler with no outstanding slot ownership.
  //! Observation only: grants neither presentation authority nor permission to sleep.
  [[nodiscard]] bool CanWaitForVideoProducer() const;
  void ToggleDebug();
  void ToggleDebugVideo();

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save);

  unsigned int AllocRenderCapture();
  void ReleaseRenderCapture(unsigned int captureId);
  void StartRenderCapture(unsigned int captureId,
                          unsigned int width,
                          unsigned int height,
                          int flags);
  bool RenderCaptureGetPixels(unsigned int captureId,
                              unsigned int millis,
                              uint8_t* buffer,
                              unsigned int size);
  // Functions called from GUI
  bool Supports(ERENDERFEATURE feature) const;
  bool Supports(ESCALINGMETHOD method) const;
  int GetActiveRenderMethod() const;

  // Read-only Video Settings observation. Copies facts from the exact
  // PRESENT_CURRENT frame. It never polls a backend or changes authority.
  [[nodiscard]] KODI::VIDEO::VideoSettingsPlaybackState
  GetVideoSettingsPlaybackState() const;
  [[nodiscard]] KODI::VIDEO::VideoPresentationInfo GetVideoPresentationInfo() const;

  // Exact CURRENT slot facts for owner admission and pacing. This is an
  // observation, not a work-ticket validation or a presentation authorization.
  // Full colour, geometry and output joins remain in GetVideoPresentationInfo.
  struct CurrentPresentationTransport
  {
    bool valid{false};
    VideoPictureIdentity identity;
    RenderFrameHandle handle;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
    KODI::VIDEO::VideoFieldProcessingRequirement fieldRequirement;
    std::optional<KODI::VIDEO::VideoFieldExecutionSample> selectedFieldSample;
    std::optional<KODI::VIDEO::VideoPresentationPermit> presentationPermit;

    [[nodiscard]] bool IsCurrent() const noexcept { return valid; }
  };
  [[nodiscard]] CurrentPresentationTransport ObserveCurrentPresentationTransport() const;
  // Read-only media-time bound for retiming an exact, unissued CURRENT picture.
  struct UnissuedVideoTimingObservation
  {
    uint64_t playbackGeneration;
    double mediaDueInUs;
    bool clockSyncEnabled;
  };
  [[nodiscard]] std::optional<UnissuedVideoTimingObservation> ObserveUnissuedVideoTiming(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket, int64_t refreshNs);
  // Owner-local scheduling witness from an accepted EARLY decision. The native
  // owner observes and commits the exact witness only after runtime qualification;
  // ordinary media servicing preserves a committed witness until it is due or stale.
  using EarlyVideoSelectionWindow = KODI::VIDEO::EarlyVideoSelectionWindow;
  [[nodiscard]] std::optional<EarlyVideoSelectionWindow> ConsumeEarlyVideoSelectionWindow(
      const VideoPictureIdentity& presentedSource);
  [[nodiscard]] std::optional<EarlyVideoSelectionWindow> ObserveEarlyVideoSelectionWindow(
      const VideoPictureIdentity& presentedSource) const;
  [[nodiscard]] bool CommitOwnerVideoSelectionWindow(const EarlyVideoSelectionWindow& observed);
  void CancelOwnerVideoSelectionWindow(const EarlyVideoSelectionWindow& observed) noexcept;
  [[nodiscard]] bool IsEarlyVideoSelectionWindowCurrent(
      const EarlyVideoSelectionWindow& observed) const;
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
  GetCurrentEarlyVideoSelectionDeadline(const KODI::VIDEO::VideoSelectionDeadline& observed);
  // Selection only, on the registered application owner. A successful call
  // means the scheduler evaluated the exact due frontier, not that it selected.
  [[nodiscard]] bool ProgressOwnerVideoSelection(const KODI::VIDEO::VideoSelectionDeadline& observed);
  [[nodiscard]] bool ProgressOwnerVideoSelectionAt(
      const KODI::VIDEO::VideoSelectionDeadline& observed,
      std::chrono::steady_clock::time_point now);
  //! Evaluate a fresh ready queue frontier without entering FrameMove.
  bool ProgressOwnerReadyVideoSelection(
      const KODI::VIDEO::VideoPresentationWorkTicket* expectedSubmitted = nullptr,
      std::optional<RenderFrameHandle> expectedHead = std::nullopt,
      const EarlyVideoSelectionWindow* expectedTiming = nullptr,
      bool requireSubmittedSlotPressure = false);
  //! Reconcile only exact renderer-retirement obligations on the application owner.
  // True only when a pending retirement obligation admits a service attempt.
  // A true result does not imply physical release completed.
  bool ProgressOwnerRendererRetirement();
  //! Restore video GUI admission on an explicit queue-replenishment notification.
  void ProgressOwnerVideoAdmission();
  //! Progress a decoder-published renderer configuration on the application owner.
  void ProgressOwnerVideoConfiguration();
  //! Service explicit resolution, capture, subtitle and processing maintenance notifications.
  void ProgressOwnerMediaMaintenance();
  //! Reconcile processing-only reexecution after a settings or GPU-completion notification.
  void ProgressOwnerProcessingReexecution();
  //! Consume a scheduler-selected PRESENT_FLIP without entering compatibility FrameMove.
  bool ProgressOwnerPresentationFlip();
  //! Consume the single-step CURRENT frame after exact native output submission.
  //! The caller must supply the ticket carried by the accepted output, not a fresh observation.
  //! The exact accepted native-submission frontier must also match that ticket.
  //! Optional pressure result is independent of the return value (a newly advanced step).
  //! It is only a hint; ProgressOwnerReadyVideoSelection must revalidate all authority.
  bool ProgressOwnerSubmittedVideoStep(const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
                                       bool* submittedSlotPressureReady = nullptr);
  enum class OwnerSubmittedVideoStep
  {
    UNQUALIFIED,
    PRODUCER_IDLE,
    SELECTION_READY,
  };
  //! Observe the current single-step scheduler after exact native submission.
  //! A ready queue still requires an exact selection deadline; only an empty idle queue
  //! can wait on the producer alone. A completed preparation candidate may coexist
  //! with selection only while it names an authentic queued successor. Without the
  //! progressive SDR restriction, an explicitly required head must be the supplied
  //! retained candidate itself. A caller that independently certified completed
  //! retained composition may instead request actual-head discovery (no required
  //! head, non-null qualifiedSelectionHead). This does not certify GPU completion.
  [[nodiscard]] OwnerSubmittedVideoStep ObserveOwnerSubmittedVideoStep(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& prepared = std::nullopt,
      bool requireProgressiveSdr = false,
      std::optional<RenderFrameHandle> requiredSelectionHead = std::nullopt,
      RenderFrameHandle* qualifiedSelectionHead = nullptr) const;
  //! A CPU-only deferred joined source may stay queued until normal selection.
  //! The predecessor must already own an exact output or have submitted natively.
  //! This observation grants neither selection nor native presentation authority.
  [[nodiscard]] bool CanDeferQueuedDirectPreparation(
      const KODI::VIDEO::VideoPresentationWorkTicket& current,
      const KODI::VIDEO::VideoPresentationWorkTicket& queued,
      bool currentOutputOwned,
      bool pq = false) const;
  // Read the exact retained PRESENT_PAST frame only while RenderManager still
  // records an eligible presentation opportunity and its source semantics.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationInfo>
  GetRetainedVideoPresentationInfo() const;
  // Lightweight exact PAST observation for an already accepted output. No new
  // selection, deadline, resource lease or native presentation authority.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveUnsubmittedRetainedVideoPredecessor(const VideoPictureIdentity& source) const;
  [[nodiscard]] KODI::VIDEO::VideoPresentationWorkTicketState
  GetVideoPresentationWorkTicketState(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const;
  [[nodiscard]] bool ValidateVideoPresentationWorkTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const;
  // Generation authority is independent of ordinary scheduler retirement.
  // This observation is not a presentation permit or proof of eligibility.
  [[nodiscard]] bool IsVideoPresentationWorkAuthorityCurrent(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const;
  // Reconcile output-preparation facts for one completed candidate output while the exact
  // candidate frame remains current. This publishes preparation only; it does not grant
  // presentation or physical-output authority.
  [[nodiscard]] bool CollectCompletedCandidateOutputPreparation(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& candidateAuthorization,
      const KODI::VIDEO::VideoPresentationOutputIdentity& completedOutput);
  // Candidate-only collection from the runtime's exact retained input and completed PQ output.
  // This does not qualify the scheduler's CURRENT frame or publish ACTIVE target facts.
  [[nodiscard]] bool CollectRetainedCompletedCandidateOutputPreparation(
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention,
      const KODI::VIDEO::VideoPresentationOutputIdentity& completedOutput,
      KODI::VIDEO::VideoRenderTargetPreparationPublication target);
  // Collect preparation evidence from an owner-validated completed candidate.
  // The completed output need not yet have a native presentation publication.
  [[nodiscard]] bool CollectRetainedCandidatePreparation(
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention,
      const KODI::VIDEO::VideoPresentationWorkTicket& completedTicket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& fieldOutputOperation,
      KODI::VIDEO::VideoRenderTargetPreparationPublication target);
  // Read-only source-bound geometry for authentic queued work. Acquisition
  // neither advances scheduler state nor creates output/presentation authority.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationPreparationSnapshot>
  GetVideoPresentationPreparationSnapshot(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      bool requireQueued = false) const;
  [[nodiscard]] bool ValidateVideoPresentationPreparationSnapshot(
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      bool requireQueued = false) const;
  // Continuation only: validate an immutable snapshot already owned by a submitted
  // preparation. Never provide a new preparation snapshot for a PAST source.
  [[nodiscard]] bool ValidateRetainedVideoPresentationPreparationSnapshot(
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) const;
  [[nodiscard]] KODI::VIDEO::VideoPresentationOutputDisposition
  GetVideoPresentationOutputDisposition(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::VideoPresentationOutputIdentity& output) const;
  //! Pin one exact, currently eligible completed output for a VIDEO_GUI first-presentation
  //! transaction. This retains authorization only; the output object continues to own its GPU
  //! target lease.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputRetentionLease>
  RetainVideoPresentationOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::VideoPresentationOutputIdentity& output,
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease*
          candidateInputRetentionLease = nullptr);
  // Retain one exact current VIDEO_GUI candidate source slot while its candidate-owned producer
  // and composition work completes. The lease preserves source lifetime only; it grants no
  // scheduler eligibility, output permit or presentation authority.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationCandidateInputRetentionLease>
  RetainCandidateVideoInput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization);
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationPermit>
  ReserveVideoPresentationPermit(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::VideoPresentationOutputIdentity& output,
      uint64_t feedbackId,
      const KODI::VIDEO::VideoPresentationOutputRetentionLease* retentionLease = nullptr);
  [[nodiscard]] bool BeginVideoPresentationIssue(
      const KODI::VIDEO::VideoPresentationPermit& permit);
  [[nodiscard]] bool ValidateVideoPresentationPermitForIssue(
      const KODI::VIDEO::VideoPresentationPermit& permit) const;
  [[nodiscard]] bool CancelVideoPresentationPermit(
      const KODI::VIDEO::VideoPresentationPermit& permit) noexcept;
  void FinishVideoPresentationIssue(
      const KODI::VIDEO::VideoPresentationPermit& permit,
      KODI::VIDEO::VideoPresentationIssueResult result,
      const KODI::VIDEO::VideoPresentationNativeAttemptIdentity& attempt) noexcept;
  [[nodiscard]] bool ObserveVideoPresentationFeedback(
      uint64_t feedbackId,
      KODI::VIDEO::VideoPresentationFeedbackOutcome outcome) noexcept;
  // Exact successful native feedback, scoped to a still-live whole-frame ticket.
  // Native issue, discarded feedback and terminal permit lookup are not proof.
  [[nodiscard]] bool HasPhysicallyPresentedVideoWorkTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const;
  [[nodiscard]] KODI::VIDEO::VideoPresentationPermitState
  GetVideoPresentationPermitState(
      const KODI::VIDEO::VideoPresentationPermit& permit) const;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationNativeAttemptIdentity>
  GetVideoPresentationPermitNativeAttempt(
      const KODI::VIDEO::VideoPresentationPermit& permit) const;
  void PublishVideoRuntimeQualification(
      const KODI::VIDEO::VideoRuntimeQualificationEvidence& evidence);
  void ObserveQualifiedNativePresentationSubmission(
      const KODI::VIDEO::QualifiedNativePresentationSubmissionObservation& presentation);

  int GetSkippedFrames() { return m_QueueSkip; }

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation, int buffers = 0);
  PictureSubmissionOutcome AddVideoPicture(const VideoPicture& picture,
                                           volatile std::atomic_bool& bStop,
                                           EINTERLACEMETHOD deintMethod,
                                           PresentationRequestType request,
                                           const PresentationReservation& reservation);
  PictureSubmissionOutcome AddVideoPicture(const VideoPicture& picture,
                                           volatile std::atomic_bool& bStop,
                                           EINTERLACEMETHOD deintMethod,
                                           PresentationRequestType request,
                                           const PresentationReservation& reservation,
                                           const KODI::VIDEO::VideoColorPolicyResult& colorPolicy);
  KODI::VIDEO::VideoColorPolicyResult ResolveColorPolicy(
      const VideoPicture& picture,
      KODI::WINDOWING::PlaybackVideoContentEvidence* adaptationEvidence = nullptr);
  bool IsDecodedDisplayAdaptationSourceCurrent(const VideoPictureIdentity& picture);
  //! Publish application-level content participation only for a structurally valid, transportable
  //! source/output policy. The window system receives an immutable generation-qualified value.
  void PublishQualifiedRuntimeContentRequirement(
      const VideoPicture& picture, const KODI::VIDEO::VideoColorPolicyResult& colorPolicy);
  [[nodiscard]] bool IsRuntimeContentRequirementPublicationCurrent(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication) const;
  //! Requalify SDR output participation after a display-only policy advance.
  //! Intrinsic SDR is stable; tone-mapped HDR must resolve against the new policy.
  //! This operation grants no frame, execution or presentation authority.
  [[nodiscard]] std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication>
  RequalifySdrContentRequirementForDisplay();
  //! Build the native HDR preparation from the exact qualified source publication, before
  //! buffer admission. The owner can recover a PQ GUI predecessor after environment revocation.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
  CreateNativeHdrVideoOutputPreparationRequest(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest);
  [[nodiscard]] bool IsVideoOutputPreparationRequestCurrent(
      const KODI::VIDEO::VideoOutputPreparationRequest& request) const;
  //! Stream-scoped variant: the request's preparation intent (VideoOutputPreparationRequest::
  //! SameIntent + intentGeneration) is still the one being submitted, and the latest submitted
  //! picture is the request's picture or a later picture of the same epoch/timeline. Frame-exact
  //! admission remains with the candidate T publication; this never admits a frame.
  [[nodiscard]] bool IsVideoOutputPreparationIntentCurrent(
      const KODI::VIDEO::VideoOutputPreparationRequest& request) const;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
  CreateVideoOutputPreparationRequestForOutput(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication,
      const KODI::WINDOWING::RuntimeOutputRequest& applicationRequest,
      const KODI::VIDEO::OutputEnvironmentSnapshot& outputEnvironment,
      KODI::VIDEO::VideoOutputColorState desiredOutputState,
      KODI::VIDEO::OutputImageDescriptionContract outputImageDescription);
  KODI::VIDEO::VideoAuthorityTargetResult RevokePolicyInputSnapshotAuthority(
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      const KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple& expectedCurrent);
  KODI::VIDEO::VideoAuthorityTargetResult RevokeOutputShadowAuthorization(
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      uint64_t expectedQualificationGeneration);
  [[nodiscard]] uint64_t OutputPreparationCollectorQualificationGeneration() const;
  KODI::VIDEO::VideoAuthorityTargetResult RevokeOutputPreparationCollector(
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      uint64_t expectedQualificationGeneration);

  KODI::VIDEO::OutputPreparationPublicationResult PublishOutputSurfacePreparation(
      const KODI::VIDEO::OutputSurfacePreparationPublication& publication,
      uint64_t expectedCollectorQualificationGeneration);
  KODI::VIDEO::OutputPreparationPublicationResult PublishOutputImageDescriptionPreparation(
      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication,
      uint64_t expectedCollectorQualificationGeneration);
  KODI::VIDEO::OutputPreparationPublicationResult PublishVideoRenderTargetPreparation(
      const KODI::VIDEO::VideoRenderTargetPreparationPublication& publication,
      uint64_t expectedCollectorQualificationGeneration);
  KODI::VIDEO::OutputPreparationPublicationResult PublishGuiCompositePreparation(
      const KODI::VIDEO::GuiCompositePreparationPublication& publication,
      uint64_t expectedCollectorQualificationGeneration);
  //! Revalidate persistent native-SDR producer facts against the current policy publication
  //! and ACTIVE physical target after a qualification reset. This republishes only S/I/G; it
  //! cannot publish a frame target or create presentation authority.
  KODI::VIDEO::OutputPreparationPublicationResult RequalifyPersistentNativeSdrPreparation(
      uint64_t expectedCollectorQualificationGeneration,
      const KODI::VIDEO::OutputEnvironmentSnapshot& currentEnvironment,
      KODI::VIDEO::PresentationTargetGeneration activeTargetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& activeTargetIdentity,
      const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& surface,
      const KODI::VIDEO::GuiCompositePreparationProducerSnapshot& gui);
  [[nodiscard]] bool PromoteVulkanCandidateOutputPreparation(
      const KODI::VIDEO::VideoOutputPreparationCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::VideoOutputAdapterPreparation& preparation);
  [[nodiscard]] KODI::VIDEO::OutputOwnerBindingStatus RegisterVulkanRuntimeOutputOwnersCandidate(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity,
      std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> directGuiOwner = std::nullopt);
  [[nodiscard]] bool StageVulkanExistingOutputBaseline(
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner,
      uint64_t runtimeGeneration,
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable,
      uint64_t presentationGeneration,
      uint64_t swapchainGeneration,
      uint64_t executionContextGeneration,
      const KODI::VIDEO::OutputSurfacePreparationProducerFacts& surfaceFacts);
  //! Returns the exact output-qualification generation only after terminal renderer/output
  //! authority has been drained. This is evidence for a surviving physical-baseline handoff; it
  //! grants no video submission or presentation authority.
  [[nodiscard]] std::optional<uint64_t> TerminalVideoProducerHandoffQualification() const;
  //! Exact outstanding activation of a permanently withdrawing video participant.
  //! This is cancellation evidence only; it grants no output or execution authority.
  [[nodiscard]] bool IsTerminalVideoActivationWithdrawal(
      KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] KODI::VIDEO::OutputOwnerBindingStatus CancelVulkanRuntimeOutputOwnersCandidate(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity);
  // Logical retirement only, after the exact unpresented candidate route is revoked.
  // Renderer notifications and physical buffer release remain with the normal reaper.
  unsigned int RetireRevokedCandidateFrames(
      KODI::VIDEO::OutputOwnerInstanceIdentity owner,
      uint64_t runtimeGeneration,
      uint64_t targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity);
  [[nodiscard]] bool CancelUnsubmittedVideoGuiCandidate(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      KODI::VIDEO::OutputOwnerInstanceIdentity ownerIdentity,
      KODI::VIDEO::OutputSurfaceEncoding expectedEncoding =
          KODI::VIDEO::OutputSurfaceEncoding::PQ) noexcept;
  [[nodiscard]] std::vector<KODI::VIDEO::OutputOwnerResourceBinding>
  GetVulkanOutputOwnerBindings(KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] std::vector<KODI::VIDEO::OutputOwnerResourceBinding>
  GetVulkanOutputOwnerBindings(KODI::VIDEO::OutputActiveOwnerIdentity ownerIdentity) const;
  [[nodiscard]] KODI::VIDEO::OutputOwnerRetirementResult
  CompleteVulkanOutputOwnerResourceRetirement(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      KODI::VIDEO::OutputResourceKind kind,
      KODI::VIDEO::OutputResourceToken token,
      KODI::VIDEO::OutputResourceCompletion completion);
  [[nodiscard]] KODI::VIDEO::OutputOwnerRetirementResult
  CompleteVulkanOutputOwnerResourceRetirement(
      KODI::VIDEO::OutputActiveOwnerIdentity ownerIdentity,
      KODI::VIDEO::OutputResourceKind kind,
      KODI::VIDEO::OutputResourceToken token,
      KODI::VIDEO::OutputResourceCompletion completion);
  [[nodiscard]] VulkanOutputActivationDeferralResult BeginVulkanOutputActivationDeferral(
      KODI::VIDEO::OutputTransitionCorrelation correlation);
  [[nodiscard]] bool EndVulkanOutputActivationDeferral(
      KODI::VIDEO::OutputTransitionCorrelation correlation);

  // Re-prepare and recollect the exact currently-presented renderer target
  // after a Vulkan runtime successor becomes authoritative. This does not
  // grant presentation admission; the existing exact-target qualification
  // remains authoritative.
  void RequalifyCurrentOutputTargetAfterVulkanActivation();

  [[nodiscard]] KODI::VIDEO::OutputOwnerBindingStatus PrepareVulkanOutputActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      std::optional<KODI::VIDEO::OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      KODI::VIDEO::OutputCoordinatorActivationReservation& reservation);
  [[nodiscard]] KODI::VIDEO::OutputCoordinatorResult PrepareVulkanPhysicalActivationPlan(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      KODI::VIDEO::PhysicalActivationPlan& plan,
      KODI::VIDEO::PhysicalActivationPlanContext context = {});
  [[nodiscard]] KODI::VIDEO::OutputOwnerBindingStatus PrepareVulkanOutputActivation(
      const KODI::VIDEO::PhysicalActivationPlan& plan,
      std::optional<KODI::VIDEO::OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      KODI::VIDEO::OutputCoordinatorActivationReservation& reservation);
  [[nodiscard]] KODI::VIDEO::OutputCoordinatorResult BeginVulkanDestructiveActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation);
  [[nodiscard]] KODI::VIDEO::OutputCoordinatorResult BeginVulkanDestructiveActivation(
      const KODI::VIDEO::PhysicalActivationPlan& plan);
  [[nodiscard]] bool AbortVulkanDestructiveActivationBeforeDisposition(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      uint64_t activationAttemptGeneration) noexcept;
  [[nodiscard]] bool RequiresVulkanDestructiveActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] std::optional<uint64_t> VulkanDestructiveActivationAttempt(
      KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] bool VulkanPreviousSurfaceDestroyed(
      KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] KODI::VIDEO::OutputCoordinatorResult RecordVulkanPreviousSurfaceDisposition(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      uint64_t activationAttemptGeneration,
      KODI::VIDEO::PreviousSurfaceDisposition disposition);
  [[nodiscard]] KODI::VIDEO::OutputCoordinatorResult RecordVulkanPreviousSurfaceDisposition(
      const KODI::VIDEO::PhysicalActivationPlan& plan,
      uint64_t activationAttemptGeneration,
      KODI::VIDEO::PreviousSurfaceDisposition disposition);
  [[nodiscard]] std::optional<KODI::VIDEO::OutputResourceToken>
  PreparedVulkanSurfaceOwnerToken(KODI::VIDEO::OutputTransitionCorrelation correlation) const;
  [[nodiscard]] bool IsVulkanOutputActivationCurrent(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) const;
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult CommitVulkanOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept;
  //! Publish the candidate execution runtime while retaining the exact coordinator/owner
  //! reservation for the later physical-presentation proof. This deliberately does not promote
  //! either output authority.
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult PublishVulkanOutputExecution(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      KODI::VIDEO::OutputActivationCommitFunction publishExecution,
      void* publishContext) noexcept;
  //! Apply the exact held reservation only after its separate physical-presentation proof.
  [[nodiscard]] KODI::VIDEO::OutputActivationCommitGateResult PromoteVulkanOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept;
  void CancelVulkanOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept;
  void CancelVulkanOutputActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept;
  void CancelVulkanOutputActivationReservation(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept;
  void SetOutputImageDescriptionPreparationPlatform(
      std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform> platform);
  // Read-only Phase-9 preparation health view. The platform remains owner of
  // its authority and physical lifetime; RenderManager only forwards the
  // bounded observation snapshot to its control-plane consumer.
  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot
  GetOutputImageDescriptionPreparationLivenessSnapshot(
      std::chrono::steady_clock::time_point now,
      const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds& thresholds) const;
  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationCommitResult
  CommitOutputImageDescriptionPreparation(
      const KODI::VIDEO::OutputImageDescriptionPreparationEvent& event,
      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication);
  // CORRECTED-PHASE-5-SLICE-5F-CENTRAL-FANOUT
  KODI::VIDEO::VideoAuthorityDeferredRegistrationResult RegisterDeferredAuthorityTarget(
      KODI::VIDEO::VideoAuthorityRevocationTarget target,
      std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget> owner);
  KODI::VIDEO::VideoAuthorityDeferredUnregistrationResult UnregisterDeferredAuthorityTarget(
      const KODI::VIDEO::VideoAuthorityDeferredRegistrationToken& registration);
  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingSnapshot
  DeferredAuthorityTargetBinding(KODI::VIDEO::VideoAuthorityRevocationTarget target) const;

  void NotifyPlatformCapabilityLoss();
  void NotifySurfaceReplacement(uint64_t invalidationIdentity = 0);
  void NotifyOutputAdapterChange();
  void AddOverlay(std::shared_ptr<CDVDOverlay> o,
                  double pts,
                  const PresentationReservation& reservation);
  std::optional<PresentationReservation> ReservePresentation(const VideoPictureIdentity& identity);
  bool CancelPresentation(const PresentationReservation& reservation);
  void ShowVideo(bool enable);
  void LogPresentationState(const char* reason);
  void NotifyWaitForBuffer();
  //! Owner-side capacity publication after the graph operation claim has been released.
  void NotifyBackendCapacityChanged();
  void HandleGUIRenderStarvation();
  //! Final defensive boundary for producer output during player shutdown.
  void ClosePresentationAdmission();
  // Publish canonical idle SDR after video admission has closed. This uses the
  // established system-neutral authorization and never fabricates a frame.
  [[nodiscard]] bool RequestCanonicalIdleSdrSuccessor();
  // The platform reports the exact terminal physical outcome for a previously
  // accepted system-neutral successor. Only physical success may make its
  // output-shadow command current.

  /*!
   * \brief True if any subtitle/overlay is visible on the current presented
   *  frame. Per-frame accurate. See OVERLAY::CRenderer::HasVisibleOverlay
   *  for the libass vs PGS/DVB/SPU details.
   *
   *  Must be called after CRenderManager::FrameMove has run this frame
   *  (which calls PrepareOverlays). Reads cached state; cheap.
   */
  bool HasVisibleOverlay() const;

  //! Render-owner observation after FrameMove. Does not authorize GUI
  //! resource reuse, consume invalidation, or progress presentation.
  [[nodiscard]] bool CanSkipPlayerGuiPassForRetainedVideo(bool* subtitleWork = nullptr) const;

  /**
   * If player uses buffering it has to wait for a buffer before it calls
   * AddVideoPicture and AddOverlay. The result explicitly describes whether
   * a buffer became available, the wait timed out, priority work interrupted
   * the wait, or output was aborted.
   */
  BufferWaitOutcome WaitForBuffer(volatile std::atomic_bool& bStop,
                                  std::chrono::milliseconds timeout,
                                  const std::function<bool()>& interrupt,
                                  const VideoPictureIdentity& identity,
                                  PresentationRequestType request,
                                  const VideoPicture* selectionInput = nullptr,
                                  const KODI::VIDEO::VideoColorPolicyResult* selectionPolicy = nullptr,
                                  bool allowBackendPictureDeadline = false);

  /**
   * Can be called by player for lateness detection. This is done best by
   * looking at the end of the queue.
   */
  bool GetStats(int& lateframes, double& pts, int& queued, int& discard);

  /**
   * Video player call this on flush in order to discard any queued frames
   */
  void DiscardBuffer(RenderDiscardReason reason);

  /**
   * Reset presentation ownership after a decoder generation change.
   * Invalidates queued, retiring, and presented frame ownership.
   */
  void ResetPresentation();

  /**
   * Reset presentation ownership for an invalidating video flush.
   * Unlike a generic presentation reset, the flush also closes stale
   * policy/output/preparation authority before callbacks can mutate output.
   */
  void ResetPresentationForFlush();

  void SetDelay(int delay) { m_videoDelay = delay; }
  int GetDelay() { return m_videoDelay; }

  void SetVideoSettings(const CVideoSettings& settings);

  // Borrowed renderer-construction dependencies. The manager stores only the
  // value context; it does not own any native runtime referenced by it.
  void SetRendererCreationContext(VIDEOPLAYER::RendererCreationContext context) noexcept
  {
    m_rendererCreationContext = context;
  }

protected:
  struct PresentationFrame;

  enum class SchedulerApplicationResult
  {
    APPLIED,
    NO_ACTION,
    STALE_TIMING,
    STALE_PRESENTATION_STATE,
    STALE_HANDLE,
    TRANSITION_REJECTED,
  };

  // Private observation boundary for stable diagnostics. It is a value-only
  // post-application view and is never consulted by scheduler or ownership code.
  struct SchedulerSlotDiagnostic
  {
    int index{-1};
    int state{0};
    uint64_t logicalGeneration{0};
    uint64_t backendGeneration{0};
  };

  struct SchedulerCycleDiagnostic
  {
    KODI::VIDEO::PresentationLifecycleState observedLifecycle;
    KODI::VIDEO::PresentationLifecycleState currentLifecycle;
    uint64_t observedLifecycleGeneration{0};
    uint64_t currentLifecycleGeneration{0};
    uint64_t timelineGeneration{0};
    uint64_t playbackStateGeneration{0};
    KODI::VIDEO::PresentationResourceFacts observedResources;
    std::vector<RenderFrameHandle> observedQueue;
    size_t observedQueueOmitted{0};
    std::vector<RenderFrameHandle> currentQueue;
    size_t currentQueueOmitted{0};
    RenderFrameHandle current;
    RenderFrameHandle past;
    std::vector<SchedulerSlotDiagnostic> slots;
    KODI::VIDEO::PresentationDecisionType decision;
    KODI::VIDEO::PresentationDecisionReason reason;
    std::optional<RenderFrameHandle> selected;
    std::vector<RenderFrameHandle> skipped;
    size_t skippedOmitted{0};
    SchedulerApplicationResult applicationResult;
  };

  struct PresentationSnapshot;
  class PresentationAuthorizationValidator;
  struct AuthorityRevocationSnapshot;

  enum class OutputAuthorizationPublicationRoute
  {
    NONE,
    PHYSICAL_HANDOFF,
  };

  struct CClockSync
  {
    void Reset();
    KODI::VIDEO::CircularPhaseAccumulator m_phaseErrors;
    double m_syncOffset{0.0};
    bool m_enabled{false};
    //! Near-integer refresh/frame-rate ratio without exact clock sync: hold the cadence side.
    bool m_cadenceHoldEligible{false};
    //! Established cadence side for HoldCadencePhase(), 0 when none.
    int m_cadenceSide{0};
    //! Display period in DVD clock units used to qualify this clock policy.
    double m_policyDisplayPeriod{0.0};
  };

  struct CadenceHoldDiagnostic
  {
    double windowStart{DVD_NOPTS_VALUE};
    int samples{0};
    int heldPasses{0};
    int crossings{0};
    double phaseMin{0.0};
    double phaseMax{0.0};
    double maxOffset{0.0};
  };

  void PresentSingle(const PresentationSnapshot& snapshot, bool clear, DWORD flags, DWORD alpha);
  void PresentFields(const PresentationSnapshot& snapshot, bool clear, DWORD flags, DWORD alpha);
  void PresentBlend(const PresentationSnapshot& snapshot, bool clear, DWORD flags, DWORD alpha);
  [[nodiscard]] KODI::VIDEO::PresentationTargetUseQualification
  AuthorizePresentationTargetUse(const PresentationFrame& frame);
  [[nodiscard]] KODI::VIDEO::PresentationTargetUseQualification
  AuthorizePresentationTargetUseWithBootstrap(const PresentationFrame& frame);
  [[nodiscard]] bool ValidatePresentationTargetUse(
      const RendererPresentationAuthorization& authorization) const;

  // Called with both state and presentation locks held. This only observes a
  // current wait boundary; it cannot consume a selection or release a resource.
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
  ObserveCompatibilitySelectionDeadlineLocked(const PresentationFrame& current) const;
  [[nodiscard]] bool IsEarlyVideoSelectionWindowCurrentLocked(
      const EarlyVideoSelectionWindow& observed, const char** blocker = nullptr) const;
  [[nodiscard]] bool HasIndependentSelectionReservationLocked(
      const EarlyVideoSelectionWindow& observed, const char** blocker = nullptr) const;
  [[nodiscard]] OwnerSubmittedVideoStep ObserveOwnerSubmittedVideoStepLocked(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& prepared,
      bool requireProgressiveSdr,
      std::optional<RenderFrameHandle> requiredSelectionHead,
      RenderFrameHandle* qualifiedSelectionHead) const;
  //! Requires m_statelock; deferred display work is not a media selection barrier.
  [[nodiscard]] bool HasActionableResolutionUpdate() const;
  [[nodiscard]] bool ProtectsCurrentPresentationReleaseLocked(
      const std::optional<KODI::VIDEO::VideoPresentationReleaseHold>& hold) const;
  void ServiceFrameMoveSelectionLocked(
      const std::optional<KODI::VIDEO::VideoPresentationReleaseHold>& hold = std::nullopt);
  void InvalidateEarlyVideoSelectionForFrameMove();
  void PrepareNextRender();
  std::optional<KODI::VIDEO::PresentationSchedulerSnapshot> BuildPresentationSchedulerSnapshot(
      const DVDClockTimingSnapshot& clock,
      double frameDuration,
      double displayLatency,
      const KODI::VIDEO::ClockCorrectionRequest& correction) const;
  SchedulerApplicationResult ApplySchedulerDecision(
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision,
      const CClockSync* proposedClockSync = nullptr);
  SchedulerApplicationResult ApplyValidatedSchedulerDecision(
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision,
      std::optional<AuthorityRevocationSnapshot>& revocation,
      std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>* publishedOutputCommand = nullptr,
      OutputAuthorizationPublicationRoute* publicationRoute = nullptr);
  SchedulerApplicationResult EvaluateAndApplySchedulerSnapshot(
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const CClockSync* proposedClockSync = nullptr,
      std::optional<double> unadjustedRenderPts = std::nullopt,
      int64_t targetVblankNs = 0,
      std::optional<std::chrono::steady_clock::time_point> compatibilitySampleTime = std::nullopt,
      int64_t preparedHeadMarginNs = 0);
  SchedulerCycleDiagnostic BuildSchedulerCycleDiagnostic(
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision,
      SchedulerApplicationResult result) const;
  void LogSchedulerCycleDiagnostic(const SchedulerCycleDiagnostic& diagnostic) const;
  bool IsPresenting();
  bool IsGuiLayer();

  bool Configure();
  //! Prepare overlay pixels for the exact current presentation outside legacy FrameMove.
  bool PrepareSubtitleContent(bool allowIndependentGui);
  //! Update ProcessInfo's GUI-render observation after owner-side content changes.
  void UpdateOwnerGuiRenderState();
  CBaseRenderer* CreateRenderer(CVideoBuffer* buffer,
                                std::string* selectedRendererId = nullptr);
  bool DeleteRenderer();
  static bool IsPreparedRendererExecutionCurrent(uint64_t preparedGeneration,
                                                 uint64_t currentGeneration)
  {
    return preparedGeneration != 0 && preparedGeneration == currentGeneration;
  }
  void PollRetiringRendererResourcesOnce(
      CBaseRenderer* renderer, const char* terminalizationSource);
  void NotifyOwnerRendererRetirement() noexcept;
  bool ReconcileRendererForReplacement(const RendererFlushResult& result);
  bool ReconcileRendererShutdown(
      size_t maxAttempts,
      const std::function<RendererFlushResult(CBaseRenderer*)>& flush,
      const std::function<bool()>& waitForRetry);
  struct PhysicalOwnershipCensus;
  enum class TerminalOwnershipDisposition;

  bool HasUnresolvedPhysicalOwnership() const;
  bool IsPlaybackStartAllowed() const;
  bool CanRetryTerminalOutputDetach() const;
  bool FinishTerminalOutputDetach();
  static TerminalOwnershipDisposition ClassifyTerminalOwnership(
      bool hasRenderer, const PhysicalOwnershipCensus& census);
  static void EnforceTerminalDestructorPolicy(TerminalOwnershipDisposition disposition);
  static bool RequiresTerminalDestructorFailure(TerminalOwnershipDisposition disposition);
  static bool RequiresTerminalOwnershipTransfer(TerminalOwnershipDisposition disposition);
  static bool IsTerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus status);
  void SetConfigurationResult(bool configured);
  void SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState state);
  void ManageCaptures();
  void SetActiveRenderMethod(int method);
  //! Video-only tap: serve VIDEO capture requests from the just-presented frame.
  void ServiceVideoCaptures(const PresentationFrame& frame);

  void UpdateLatencyTweak();
  void CheckEnableClockSync();

  // Renderer lifetime is owned by Kodi's process/render thread. A short
  // m_statelock acquisition protects pointer publication, but does not extend
  // the lifetime of a raw pointer borrowed after that lock is released.
  static bool RendererLifecycleMutationAllowed(bool isProcessThread);
  bool ValidateRendererLifecycleThread() const;
  bool DeleteRendererWithLifecycleAuthority(bool isProcessThread);
  bool SetRendererForLifecycleTest(CBaseRenderer* renderer, bool isProcessThread);
  RendererExecutionBindResult PublishRendererExecutionLifetimeLocked(CBaseRenderer& renderer);
  [[nodiscard]] bool IsConfigurationStillCurrentLocked() const;
  void ObserveSemanticGeometryFacts(
      const std::optional<KODI::VIDEO::VideoSemanticGeometryFacts>& facts) noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot>
  GetAuthoritativeSemanticGeometry() const noexcept;

  CBaseRenderer* m_pRenderer = nullptr;
  VIDEOPLAYER::RendererCreationContext m_rendererCreationContext{};
  // Owned only under m_rendererLifecycleMutex. Unlike the policy capability
  // generation, this identifies the active renderer instance lifetime.
  uint64_t m_rendererExecutionGeneration{0};
  // Last state-change signature for bounded presentation-retirement diagnostics only.
  std::string m_lastPresentationTargetRetirementDiagnostic;
  // Last rejection category for bounded current-output authorization diagnostics; protected by
  // m_presentlock like BuildCurrentOutputAuthorizationCommandLocked().
  mutable std::string m_lastCurrentOutputAuthorizationFailureReason;
  std::atomic_int m_activeRenderMethod = RENDER_METHOD_AUTO;
  // Published only after a configured renderer has accepted its execution
  // generation. Virtual capability calls that build it occur while the
  // lifecycle mutex is held and with all RenderManager locks released.
  std::optional<KODI::VIDEO::RendererPresentationCapabilities>
      m_publishedRendererCapabilities; // m_statelock
  //! Owns the video tap's private FBO; render-thread only, reset in UnInit
  std::unique_ptr<KODI::RENDERING::CAPTURE::CCaptureBlit> m_captureBlit;
  OVERLAY::CRenderer m_overlays;
  CDebugRenderer m_debugRenderer;
  // Synchronization authorities:
  // - renderer creation, replacement, rendering and deletion are confined to
  //   Kodi's process/render thread;
  // - m_statelock protects renderer configuration state and publication or
  //   short observations of m_pRenderer, but does not extend a borrowed raw
  //   pointer's lifetime;
  // - m_presentlock protects presentation lifecycle, admission, GUI presentation
  //   state, presentation steps, and generation-qualified ownership.
  // When both are required, acquire m_statelock before m_presentlock.
  mutable CCriticalSection m_statelock;
  mutable CCriticalSection m_presentlock;
  CCriticalSection m_datalock;
  mutable std::mutex m_rendererLifecycleMutex;
  // Semantic geometry identity outlives individual renderer instances. The renderer reports
  // facts when its final semantic geometry becomes authoritative; this manager-owned authority
  // assigns transition identities and preserves the current identity across reconstruction.
  mutable std::mutex m_semanticGeometryMutex;
  KODI::VIDEO::VideoSemanticGeometryAuthority m_semanticGeometryAuthority;
  // Canonical decoded-source lifetime; protected by m_rendererLifecycleMutex
  // and synchronously transported to the active backend before source
  // timeline/decoder-generation owners advance.
  VideoSourceLifetimeIdentity m_sourceLifetimeAuthority;
  uint64_t m_sourceLifetimeAuthorityGeneration{0};
  bool m_terminalShutdownPending{false}; // m_statelock
  bool m_terminalRendererRetired{false}; // m_statelock
  bool m_terminalOutputInvalidationQueued{false}; // m_outputShadowMutex
  bool m_bTriggerUpdateResolution = false; // m_statelock
  bool m_bRenderGUI = true; // m_presentlock
  bool m_renderedDebugOverlay = false;
  bool m_renderDebug = false;
  bool m_renderDebugVideo = false;
  XbmcThreads::EndTime<> m_debugTimer;
  std::atomic_bool m_showVideo = {false};

  enum EPRESENTSTEP
  {
    PRESENT_IDLE = 0,
    PRESENT_FLIP,
    PRESENT_FRAME,
    PRESENT_FRAME2,
    PRESENT_READY
  };

  enum EPRESENTMETHOD
  {
    PRESENT_METHOD_SINGLE = 0,
    PRESENT_METHOD_BLEND,
    PRESENT_METHOD_BOB,
  };

  enum ERENDERSTATE
  {
    STATE_UNCONFIGURED = 0,
    STATE_CONFIGURING,
    STATE_CONFIGURED,
  };

  ERENDERSTATE m_renderState = STATE_UNCONFIGURED; // m_statelock
  bool m_acceptingPresentations{true}; // m_presentlock
  bool m_ownershipInvariantFailed{false}; // m_presentlock
  KODI::VIDEO::PresentationLifecycleState m_schedulerLifecycle{
      KODI::VIDEO::PresentationLifecycleState::SHUTDOWN}; // m_presentlock
  uint64_t m_schedulerLifecycleGeneration{1}; // m_presentlock
  uint64_t m_videoWorkTicketAuthorityGeneration{1}; // m_presentlock
  uint64_t m_nextVideoWorkTicketIdentity{}; // m_presentlock

  // Successor work tickets: re-execution of the PRESENT_CURRENT picture under unchanged
  // generations. All require m_presentlock to be NOT held by the caller.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  IssueSuccessorVideoPresentationWorkTicket(
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorPolicyResult* successorColorPolicy = nullptr);
  // Owner-thread (FrameMove) progression of a paused processing-preference repaint.
  void ProgressProcessingReexecution();
  void NotifyOwnerMediaMaintenance();
  // A processing-preference change was published; FrameMove decides whether it repaints.
  std::atomic_bool m_processingReexecutionRequested{false};
  [[nodiscard]] bool PromoteSuccessorVideoPresentationWorkTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& successor);
  [[nodiscard]] bool AbandonSuccessorVideoPresentationWorkTicket(
      const KODI::VIDEO::VideoPresentationWorkTicket& successor);
  uint64_t m_videoPresentationPermitAuthorityGeneration{1}; // m_presentlock
  uint64_t m_nextVideoPresentationPermitIdentity{}; // m_presentlock
  uint64_t m_nextVideoPermitDiagnosticRequest{}; // m_presentlock; trace correlation only
  uint64_t m_nextVideoPresentationOutputRetentionLeaseIdentity{}; // m_presentlock
  uint64_t m_nextCandidateVideoInputRetentionLeaseIdentity{}; // m_presentlock
  std::unordered_map<
      uint64_t,
      std::weak_ptr<KODI::VIDEO::VideoPresentationOutputRetentionLeaseToken>>
      m_videoPresentationOutputRetentionLeases; // m_presentlock; output owns token lifetime
  struct VideoPresentationPermitRecord
  {
    KODI::VIDEO::VideoPresentationPermit permit;
    KODI::VIDEO::VideoPresentationPermitState state{
        KODI::VIDEO::VideoPresentationPermitState::RESERVED};
    KODI::VIDEO::VideoPresentationNativeAttemptIdentity nativeAttempt;
    std::shared_ptr<KODI::VIDEO::VideoPresentationOutputRetentionLeaseToken> retentionLease;
  };
  std::unordered_map<uint64_t, VideoPresentationPermitRecord> m_videoPresentationPermits;
  // Last exact work ticket whose native issue crossed the accepted boundary. This is distinct
  // from scheduler-current and from the asynchronous Wayland feedback lifetime.
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_videoNativeSubmissionFrontier;
  uint64_t m_videoOutputPreparationIntentGeneration{}; // m_rendererLifecycleMutex
  uint64_t m_runtimeContentRequirementPublicationGeneration{}; // m_rendererLifecycleMutex
  std::optional<KODI::WINDOWING::RuntimeContentRequirementPublication>
      m_lastRuntimeContentRequirementPublication; // m_rendererLifecycleMutex
  struct SdrContentRecoveryEvidence
  {
    KODI::WINDOWING::RuntimeContentRequirementPublication publication;
    // Absent for intrinsic SDR; a tone-mapped source requires fresh policy evaluation.
    std::optional<KODI::VIDEO::VideoSourceColorState> toneMappedSource;
    KODI::VIDEO::SourceScanMode scanMode{KODI::VIDEO::SourceScanMode::PROGRESSIVE};
  };
  std::optional<SdrContentRecoveryEvidence> m_sdrContentRecoveryEvidence; // m_rendererLifecycleMutex
  // Bound to m_lastRuntimeContentRequirementPublication by the same lifecycle lock.
  // This is output preparation evidence, not a decoded resource or execution authority.
  std::optional<KODI::VIDEO::VideoOutputColorState> m_nativeHdrContentOutputState;
  std::optional<KODI::VIDEO::VideoOutputPreparationRequest>
      m_lastVideoOutputPreparationRequest; // m_rendererLifecycleMutex
  CEvent m_stateEvent;

  /// Display latency tweak value from AdvancedSettings for the current refresh rate
  /// in milliseconds
  double m_latencyTweak = 0.0;
  /// Display latency updated in PrepareNextRender in DVD clock units, includes m_latencyTweak
  double m_displayLatency = 0.0;
  std::atomic_int m_videoDelay = {};

  int m_QueueSize = 2;
  int m_QueueSkip = 0;

  struct PresentationFrame
  {
    struct PresentationCaptureSourceMetadata
    {
      bool hasDisplayMetadata{false};
      AVMasteringDisplayMetadata displayMetadata{};
      bool hasLightMetadata{false};
      AVContentLightMetadata lightMetadata{};
    };

    VideoPictureIdentity identity;
    uint64_t sourcePacketSequence{0};
    KODI::VIDEO::VideoDecoderRoute decoderRoute{KODI::VIDEO::VideoDecoderRoute::UNKNOWN};
    RenderFrameHandle handle;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
    // A PRESENT_CURRENT slot may hold one issued successor ticket for re-executing the same
    // picture with new processing preferences (same generations, new identity). It is ISSUED
    // while pending; workTicket stays the presentable ticket until the successor is promoted,
    // at which point the predecessor becomes TERMINAL by derivation.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> successorWorkTicket;
    // The colour policy the successor executes; becomes colorPolicy on promotion.
    std::optional<KODI::VIDEO::VideoColorPolicyResult> successorColorPolicy;
    // Captured after rendering this exact slot. Retaining it with the slot lets
    // asynchronous producer completion consume the original source semantics
    // after scheduler-current advances, without reconstructing them from the
    // newer frame.
    mutable std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot> semanticGeometry;
    bool workTicketRevoked{false};
    KODI::VIDEO::VideoPresentationEligibilityState presentationEligibility{
        KODI::VIDEO::VideoPresentationEligibilityState::PENDING_SCHEDULER_DECISION};
    KODI::VIDEO::VideoPresentationEligibilityReason presentationEligibilityReason{
        KODI::VIDEO::VideoPresentationEligibilityReason::AWAITING_SELECTION};
    std::optional<KODI::VIDEO::VideoPresentationPermit> presentationPermit;
    KODI::VIDEO::VideoSourceColorState sourceColorState;
    KODI::VIDEO::VideoSourceCodedFormat sourceCodedFormat;
    KODI::VIDEO::VideoSourceScanState sourceScanState;
    KODI::VIDEO::VideoExecutionScanState executionScanState;
    KODI::VIDEO::VideoSourceTemporalState sourceTemporalState;
    KODI::VIDEO::VideoFieldProcessingRequirement fieldRequirement;
    // Snapshot the exact Bob field selected by PresentFields for this source.
    // The global present step advances after RenderUpdate, while the matching
    // output may still be awaiting the existing presenter.
    std::optional<KODI::VIDEO::VideoFieldExecutionSample> selectedFieldSample;
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>
        selectedFieldOutputOperation;
    KODI::VIDEO::VideoSourceDisplayGeometryState sourceDisplayGeometry;
    std::string stereoMode;
    KODI::VIDEO::VideoColorPolicyResult colorPolicy;
    KODI::VIDEO::QualifiedVideoResourceSet qualifiedResources;
    std::optional<KODI::VIDEO::VideoImportedRepresentationObservation> importedRepresentation;
    std::optional<RendererGraphExecutionObservation> rendererGraphExecution;
    std::optional<RendererFrameRealizationResult> rendererExecution;
    std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> targetUse;
    std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization>
        candidateFrameExecutionAuthorization;
    PresentationCaptureSourceMetadata captureSourceMetadata;
    RendererSubmissionDisposition submissionDisposition{
        RendererSubmissionDisposition::BACKEND_RETAINED};
    double pts{DVD_NOPTS_VALUE};
    EFIELDSYNC presentField{FS_NONE};
    EPRESENTMETHOD presentMethod{PRESENT_METHOD_SINGLE};
    PresentationRequestType request{PresentationRequestType::NORMAL};

    static PresentationFrame Create(
        const VideoPictureIdentity& identity,
        uint64_t sourcePacketSequence,
        const RenderFrameHandle& handle,
        const KODI::VIDEO::VideoSourceColorState& sourceColorState,
        const KODI::VIDEO::VideoSourceScanState& sourceScanState,
        const KODI::VIDEO::VideoExecutionScanState& executionScanState,
        const KODI::VIDEO::VideoSourceTemporalState& sourceTemporalState,
        const KODI::VIDEO::VideoSourceDisplayGeometryState& sourceDisplayGeometry,
        const std::string& stereoMode,
        double pts,
        EFIELDSYNC presentField,
        EPRESENTMETHOD presentMethod,
        PresentationRequestType request,
        const KODI::VIDEO::VideoColorPolicyResult& colorPolicy,
        RendererSubmissionDisposition submissionDisposition,
        const KODI::VIDEO::QualifiedVideoResourceSet& qualifiedResources,
        const PresentationCaptureSourceMetadata& captureSourceMetadata,
        const KODI::VIDEO::VideoSourceCodedFormat& sourceCodedFormat = {})
    {
      PresentationFrame frame;
      frame.identity = identity;
      frame.sourcePacketSequence = sourcePacketSequence;
      frame.handle = handle;
      frame.sourceColorState = sourceColorState;
      frame.sourceCodedFormat = sourceCodedFormat;
      frame.sourceScanState = sourceScanState;
      frame.executionScanState = executionScanState;
      frame.sourceTemporalState = sourceTemporalState;
      frame.sourceDisplayGeometry = sourceDisplayGeometry;
      frame.stereoMode = stereoMode;
      frame.colorPolicy = colorPolicy;
      frame.qualifiedResources = qualifiedResources;
      frame.captureSourceMetadata = captureSourceMetadata;
      frame.submissionDisposition = submissionDisposition;
      frame.pts = pts;
      frame.presentField = presentField;
      frame.presentMethod = presentMethod;
      frame.request = request;
      return frame;
    }

    static PresentationFrame Create(
        const VideoPictureIdentity& identity,
        uint64_t sourcePacketSequence,
        const RenderFrameHandle& handle,
        const KODI::VIDEO::VideoSourceColorState& sourceColorState,
        const KODI::VIDEO::VideoSourceScanState& sourceScanState,
        const KODI::VIDEO::VideoExecutionScanState& executionScanState,
        const KODI::VIDEO::VideoSourceTemporalState& sourceTemporalState,
        const KODI::VIDEO::VideoSourceDisplayGeometryState& sourceDisplayGeometry,
        const std::string& stereoMode,
        double pts,
        EFIELDSYNC presentField,
        EPRESENTMETHOD presentMethod,
        PresentationRequestType request = PresentationRequestType::NORMAL,
        const KODI::VIDEO::VideoColorPolicyResult& colorPolicy = {},
        RendererSubmissionDisposition submissionDisposition =
            RendererSubmissionDisposition::BACKEND_RETAINED,
        const KODI::VIDEO::QualifiedVideoResourceSet& qualifiedResources = {},
        const KODI::VIDEO::VideoSourceCodedFormat& sourceCodedFormat = {})
    {
      return Create(identity, sourcePacketSequence, handle, sourceColorState, sourceScanState,
                    executionScanState, sourceTemporalState, sourceDisplayGeometry, stereoMode,
                    pts, presentField, presentMethod, request, colorPolicy, submissionDisposition,
                    qualifiedResources, PresentationCaptureSourceMetadata{}, sourceCodedFormat);
    }

    static PresentationFrame ReservedPresentation()
    {
      PresentationFrame frame;
      frame.handle = RenderFrameHandle::ReservedPresentation();
      return frame;
    }

    std::string ToString() const;
  };

  KODI::VIDEO::VideoColorPolicySnapshots BuildColorPolicySnapshotCandidate();

  // Compatibility alias for existing RenderManager callers and tests. The
  // renderer-facing contract owns the canonical retirement-reason type.
  using RendererRetirementReason = ::RendererRetirementReason;

  struct RendererRetirementNotification
  {
    PresentationFrame frame;
    RendererRetirementReason reason{RendererRetirementReason::NONE};
  };

  struct AuthorityRevocationSnapshot
  {
    KODI::VIDEO::VideoAuthorityRevocationEvent event{
        KODI::VIDEO::VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION};
    KODI::VIDEO::VideoAuthorityRevocationScope scopes{
        KODI::VIDEO::VideoAuthorityRevocationScope::NONE};

    bool admissionCaptureValid{true};
    bool admissionScopeRequested{false};
    bool admissionOpenBefore{false};
    bool admissionClosurePendingBefore{false};
    std::vector<RenderFrameHandle> submittingHandlesBefore;
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> admissionSubmissionResult;

    bool currentPresentationCaptureValid{true};
    std::optional<RenderFrameHandle> currentPresentationBefore;
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> currentPresentationResult;

    bool drainOutputShadowMailbox{false};
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> outputShadowResult;
    uint64_t requestedOutputShadowQualificationGeneration{0};
    uint64_t observedOutputShadowQualificationGeneration{0};
    uint64_t resultingOutputShadowQualificationGeneration{0};
    size_t outputShadowMailboxPendingBefore{0};
    size_t outputShadowMailboxPendingAfterMutation{0};
    bool outputShadowInvalidationPendingBefore{false};
    bool outputShadowInvalidationPendingAfterMutation{false};
    bool outputShadowAuthorizationBefore{false};
    bool outputShadowAuthorizationRetainedForDrain{false};

    std::optional<KODI::VIDEO::VideoAuthorityTargetResult>
        outputPreparationCollectorResult;
    uint64_t requestedOutputPreparationCollectorQualificationGeneration{0};
    uint64_t observedOutputPreparationCollectorQualificationGeneration{0};
    uint64_t resultingOutputPreparationCollectorQualificationGeneration{0};
    size_t outputPreparationCollectorComponentsBefore{0};
    size_t outputPreparationCollectorComponentsAfter{0};
    bool outputPreparationAcceptedBefore{false};
    bool outputPreparationAcceptedAfter{false};

    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> policyInputSnapshotResult;
    std::optional<KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple>
        requestedPolicyInputSnapshot;
    std::optional<KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple>
        observedPolicyInputSnapshot;
    KODI::VIDEO::VideoColorPolicySnapshotAuthorityState policyInputStateBefore{
        KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED};
    KODI::VIDEO::VideoColorPolicySnapshotAuthorityState policyInputStateAfter{
        KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED};

    RendererRetirementReason retirementReason{RendererRetirementReason::NONE};
    std::vector<RenderFrameHandle> preexistingRetirementHandles;
    std::vector<RendererRetirementNotification> rendererRetirementNotifications;
  };

  struct PreparedRendererFlush
  {
    RenderFlushRequest request;
    std::optional<AuthorityRevocationSnapshot> revocation;
    uint64_t rendererExecutionGeneration{0};
  };

  struct AuthorityRevocationExecutionResult
  {
    KODI::VIDEO::VideoAuthorityRevocationTransactionResult transaction;
    KODI::VIDEO::VideoAuthorityRevocationAggregateSummary summary;
  };

  // Requires m_presentlock. This function may take m_outputShadowMutex in the
  // established order but performs no fan-out, observer preparation, or diagnostics.
  [[nodiscard]] std::optional<AuthorityRevocationSnapshot> BeginAuthorityRevocationLocked(
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      bool preserveOutputPreparationCollector = false,
      KODI::VIDEO::CurrentOutputInvalidationMode outputShadowInvalidationMode =
          KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR);
  void FinalizeAuthorityRevocationLocked(AuthorityRevocationSnapshot& snapshot);
  // Requires all manager ownership locks to be released on entry.
  AuthorityRevocationExecutionResult ExecuteAuthorityRevocationFanoutUnlocked(
      const AuthorityRevocationSnapshot& snapshot, CBaseRenderer* renderer = nullptr);
  void PublishSourceLifetimeAuthorityLocked(CBaseRenderer* renderer,
                                            const VideoSourceLifetimeIdentity& lifetime,
                                            std::string_view event,
                                            std::string_view reason);
  void SnapshotRendererRetirementWorkLocked(AuthorityRevocationSnapshot& snapshot,
                                            RendererRetirementReason reason);
  void RevokeOutputShadowAuthorizationLocked(
      AuthorityRevocationSnapshot& snapshot,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      std::optional<uint64_t> expectedQualificationGeneration,
      KODI::VIDEO::CurrentOutputInvalidationMode outputShadowInvalidationMode =
          KODI::VIDEO::CurrentOutputInvalidationMode::DISCARD_COORDINATOR);
  void LogOutputShadowAuthorizationRevocation(
      const AuthorityRevocationSnapshot& snapshot) const;
  void RevokeOutputPreparationCollectorLocked(
      AuthorityRevocationSnapshot& snapshot,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      std::optional<uint64_t> expectedQualificationGeneration);
  void LogOutputPreparationCollectorRevocation(
      const AuthorityRevocationSnapshot& snapshot) const;
  void RevokePolicyInputSnapshotAuthorityLocked(
      AuthorityRevocationSnapshot& snapshot,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      const KODI::VIDEO::VideoColorPolicySnapshotAuthorityTuple& expectedCurrent);
  void LogPolicyInputSnapshotRevocation(const AuthorityRevocationSnapshot& snapshot) const;
  KODI::VIDEO::VideoColorPolicySnapshots PublishColorPolicySnapshotsLocked(
      KODI::VIDEO::VideoColorPolicySnapshots candidate,
      std::optional<AuthorityRevocationSnapshot>& revocation);
  [[nodiscard]] std::optional<AuthorityRevocationSnapshot>
  PublishOutputAdapterPreparationLocked(
      const KODI::VIDEO::VideoOutputAdapterPreparation& preparation,
      const char* origin = "TEST_OR_EXTERNAL_CALLER");
  [[nodiscard]]
  std::optional<KODI::VIDEO::OutputPreparationPublicationResult>
  ValidateOutputPreparationCollectorPublicationLocked(
      uint64_t expectedCollectorQualificationGeneration) const;
  [[nodiscard]] std::optional<AuthorityRevocationSnapshot>
  TryPromoteOutputAdapterPreparationLocked(const char* origin);
  void LogOutputPreparationTransitionLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& current,
      KODI::VIDEO::VideoOutputPreparationStatus status,
      bool imageDescriptionRequested);
  // Phase 6: copy independently-owned S/T/G producer snapshots only after
  // renderer presentation work has returned. The overload taking snapshots is
  // the deterministic test seam; neither method transfers producer ownership.
  bool CollectCandidateFramePreparation(
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease* retention,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field,
      KODI::VIDEO::VideoRenderTargetPreparationPublication target);
  void CollectOutputPreparationProducerSnapshotsAfterRender(
      const PresentationFrame& renderedFrame);
  // Prepare only the exact renderer target, then collect it without granting
  // physical video presentation admission.
  void PrepareQualifiedOutputTargetBeforePresentationAdmission(
      const PresentationFrame& renderedFrame);
  void PublishOutputPreparationProducerSnapshotsAfterRender(
      const PresentationFrame& renderedFrame,
      const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& surfaceSnapshot,
      const KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot& targetSnapshot,
      const KODI::VIDEO::GuiCompositePreparationProducerSnapshot& guiSnapshot);
  void ReconcileLivePresentationTargetAfterRender(const PresentationFrame& renderedFrame);
  void ApplyPresentationTargetRetirementProgress();
  void RequestPresentationTargetRetirement(
      const KODI::VIDEO::PresentationTargetInstance& target);

  [[nodiscard]] std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>
  BuildOutputImageDescriptionPreparationCommandLocked(const char* origin);
  void DispatchOutputImageDescriptionPreparation(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
      const char* origin);

  KODI::VIDEO::VideoAuthorityDeferredTargetRegistry m_authorityDeferredTargets;
  bool m_admissionClosurePendingRevocation{false}; // m_presentlock
  std::optional<KODI::VIDEO::VideoColorSemanticCandidate> m_lastColorSemanticCandidate;
  std::optional<KODI::VIDEO::VideoOutputAdapterPreparation> m_outputAdapterPreparation;
  struct OutputPreparationProducerCollectionState
  {
    uint64_t collectorQualificationGeneration{0};
    uint64_t producerPublicationGeneration{0};
  };

  struct OutputPreparationTargetCollectionState
  {
    uint64_t collectorQualificationGeneration{0};
    uint64_t producerPublicationGeneration{0};
    VideoPictureIdentity identity;
    RenderFrameHandle handle;
    uint64_t rendererGeneration{0};
  };

  // Render-thread-owned orchestration state. Surface/GUI retain producer-owned
  // ordering. Target needs a separate logical collector ordering because exact
  // frame qualification may change without a new physical target lifetime.
  OutputPreparationProducerCollectionState m_outputPreparationSurfaceCollection;
  OutputPreparationProducerCollectionState m_outputPreparationMetadataCollection;
  OutputPreparationProducerCollectionState m_outputPreparationGuiCollection;
  OutputPreparationTargetCollectionState m_outputPreparationTargetCollection;
  uint64_t m_outputPreparationNativeSdrMetadataLogicalPublicationGeneration{0};
  uint64_t m_outputPreparationTargetLogicalPublicationGeneration{0};

  struct OutputPreparationDiagnosticState
  {
    uint64_t stableMailboxGeneration{0};
    uint64_t stableQualificationGeneration{0};
    KODI::VIDEO::OutputPreparationComponentMask components{
        KODI::VIDEO::OutputPreparationComponentMask::NONE};
    KODI::VIDEO::VideoOutputPreparationStatus status{
        KODI::VIDEO::VideoOutputPreparationStatus::INCOHERENT_FACTS};
    bool imageDescriptionRequested{false};
  };
  std::optional<OutputPreparationDiagnosticState> m_outputPreparationDiagnosticState;
  std::optional<std::array<uint64_t, 7>> m_lastTransientOutputPreparationWait;
  std::string m_lastCandidateOutputJoinDiagnostic;

  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>
      m_lastOutputImageDescriptionPreparationCommand; // m_presentlock
  uint64_t m_outputImageDescriptionPreparationRequestGeneration{0}; // m_presentlock
  mutable std::mutex m_outputImageDescriptionPreparationPlatformMutex;
  std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
      m_outputImageDescriptionPreparationPlatform;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
      m_transferredCanonicalIdleSdrSuccessor;
  // Protected by m_presentlock. A physical PENDING handoff queues one surface-replacement event.
  // If the event is consumed while dispatch is still on the stack, defer its RenderManager
  // reconciliation until dispatch returns; otherwise process it once and consume the later
  // queued duplicate.
  bool m_idleSdrCommandDispatchInFlight{false};
  bool m_idleSdrSurfaceReplacementObservedDuringDispatch{false};
  std::vector<uint64_t> m_idleSdrSurfaceReplacementIdentitiesDuringDispatch;
  std::set<uint64_t> m_preprocessedSurfaceReplacementIdentities;
  mutable KODI::VIDEO::VideoRuntimeQualificationProbe m_runtimeQualificationProbe;
  mutable std::string m_lastDolbyVisionSourceDiagnostic;
  mutable std::string m_lastDolbyVisionBaseDiagnostic;
  mutable std::string m_lastDolbyVisionReshapeDiagnostic;
  mutable std::string m_lastDolbyVisionExecutionDiagnostic;
  mutable std::string m_lastDolbyVisionEnhancementDiagnostic;
  // Lock order is m_presentlock -> m_outputShadowMutex. The shadow drain takes only
  // m_outputShadowMutex and must never acquire m_presentlock.
  uint8_t m_outputShadowDeferredDiagnostics{0};

  struct PresentationSnapshot
  {
    PresentationFrame current{PresentationFrame::ReservedPresentation()};
    RenderFrameHandle past;
    EPRESENTSTEP step{PRESENT_IDLE};
  };

  enum class RenderSlotState
  {
    UNAVAILABLE,
    FREE,
    SUBMITTING,
    QUEUED,
    PRESENT_CURRENT,
    PRESENT_PAST,
    RETIRING,
  };

  enum class RenderSlotTransitionReason
  {
    SUBMISSION_RESERVATION,
    SUBMISSION_ACCEPTED,
    SUBMISSION_CANCELLATION,
    RETAIN_SKIPPED_LATE_FRAME,
    SELECT_DUE_FRAME,
    RETAIN_CURRENT_NEAR_DUE,
    SELECT_FIRST_NEAR_DUE,
    PHYSICAL_COMPLETION,
    RETIRE_QUEUED_PRESENTATION,
    RETIRE_CURRENT_PRESENTATION,
    RETIRE_PAST_PRESENTATION,
    RETAIN_CURRENT_OUTPUT_PENDING,
  };

  enum class RenderSlotTransitionResult
  {
    SUCCESS,
    INVALID_FRAME,
    SOURCE_MISMATCH,
    ILLEGAL_EDGE,
    STALE_GENERATION,
  };

  // Timing-only observation of a decoded input at reservation. It grants no
  // backend, queue, renderer or presentation ownership. Reset on every slot
  // transition; AddVideoPicture still performs the complete admission.
  struct SelectionReservationTiming
  {
    KODI::VIDEO::VideoPresentationWorkTicket current;
    KODI::VIDEO::VideoPresentationWorkTicket head;
    VideoPictureIdentity source;
    RenderFrameHandle handle;
    double pts;
  };

  struct RenderSlotRecord
  {
    RenderSlotState state{RenderSlotState::UNAVAILABLE};
    std::optional<PresentationFrame> presentation;
    std::optional<SelectionReservationTiming> selectionReservation;
    // Terminal PRESENTED evidence survives permit consumption and CURRENT -> PAST.
    // It belongs to this exact slot/ticket, not the runtime's source publication.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> physicallyPresentedTicket;
    RendererRetirementReason retirementReason{RendererRetirementReason::NONE};
    bool retirementNotificationPending{false};
    uint64_t physicallyCompletedGeneration{0};
    bool retireRequestedLogged{false};
    bool retirePendingLogged{false};
    std::chrono::steady_clock::time_point retiringSince{};
    std::chrono::steady_clock::time_point lastReleasePoll{};
    std::chrono::steady_clock::time_point lastStatusChange{};
    std::chrono::steady_clock::time_point lastProgress{};
    uint64_t releasePollCount{0};
    uint64_t progressSequence{0};
    RendererReleaseStatus lastReleaseStatus{RendererReleaseStatus::PENDING};
    bool hasReleaseStatus{false};
    std::weak_ptr<KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseToken>
        candidateInputRetentionLease;
  };

  struct RenderManagerPhysicalSlotDiagnostic
  {
    size_t index{0};
    RenderSlotState state{RenderSlotState::UNAVAILABLE};
    std::optional<PresentationFrame> presentation;
    RenderFrameHandle backendHandle;
    bool insideConfiguredQueue{false};
    bool backendMatchesPresentation{false};
    RendererRetirementReason retirementReason{RendererRetirementReason::NONE};
    bool retirementNotificationPending{false};
    uint64_t physicallyCompletedGeneration{0};
    RendererReleaseStatus lastReleaseStatus{RendererReleaseStatus::PENDING};
    bool hasReleaseStatus{false};
    bool queuedMember{false};
    bool currentMember{false};
    bool pastMember{false};
  };

  struct PhysicalOwnershipCensus
  {
    std::vector<RenderManagerPhysicalSlotDiagnostic> managerSlots;
    RendererPhysicalOwnershipCensus renderer;
    size_t managerUnresolvedCount{0};
    bool managerUnresolved{false};
    bool rendererUnresolved{false};
  };

  enum class TerminalOwnershipDisposition
  {
    QUIESCENT,
    CONTAINED_UNRESOLVED,
    PROCESS_FATAL,
  };

  // Shutdown reconciliation must inspect the same fixed physical storage
  // domain as unresolved-ownership detection. Current configured queue
  // membership remains a separate presentation/admission authority boundary.
  struct ShutdownPhysicalOwnershipScan
  {
    std::vector<PresentationFrame> backendReleaseCandidates;
    size_t unresolvedCount{0};
    size_t actionableCount{0};
    size_t deferredCount{0};
    size_t outOfConfiguredPoolCount{0};
    size_t orphanBackendHandleCount{0};
    size_t invalidRetiringRecordCount{0};
  };

  // Slot 0 is a long-standing RenderManager reservation. Allocatable renderer
  // slots begin at 1, so m_QueueSize includes one permanently unavailable slot.
  std::array<RenderSlotRecord, NUM_BUFFERS> m_slots{};
  RenderFrameHandle m_backendHandles[NUM_BUFFERS]{};

  // Next 64-bit frame-ownership incarnation. Zero is reserved and skipped
  // after wrap. This counter survives seek, flush, reconfigure, and renderer
  // recreation for the lifetime of this RenderManager.
  uint64_t m_nextPictureGeneration{1};

  std::deque<RenderFrameHandle> m_queued;

  std::unique_ptr<VideoPicture> m_pConfigPicture;

  VideoPicture m_picture{};

  float m_fps = 0.0;
  VideoSourceLifetimeIdentity m_configuredCadenceSourceLifetime;
  unsigned int m_orientation = 0;
  int m_NumberBuffers = 0;
  int m_lateframes = -1;
  double m_presentpts = 0.0;
  double m_lastRenderPts{DVD_NOPTS_VALUE};
  double m_lastNextFramePts{DVD_NOPTS_VALUE};
  CadenceHoldDiagnostic m_cadenceHoldDiagnostic;
  EPRESENTSTEP m_presentstep = PRESENT_IDLE; // m_presentlock
  // Owner-local selection witness. Once the native owner commits the exact
  // observation, ordinary media servicing must not invalidate or resample it.
  uint64_t m_earlyVideoSelectionGeneration{};
  uint64_t m_ownerVideoSelectionGeneration{};
  std::optional<EarlyVideoSelectionWindow> m_earlyVideoSelection;
  // Read-only projection of the last accepted compatibility WAIT. Invalidated
  // at the next media selection pass and checked against the live frontier.
  struct CompatibilitySelectionWake
  {
    KODI::VIDEO::PresentationUnit current;
    KODI::VIDEO::PresentationUnit next;
    uint64_t lifecycleGeneration{};
    uint64_t playbackGeneration{};
    double displayPeriodUs{};
    std::chrono::steady_clock::time_point deadline;
  };
  std::optional<CompatibilitySelectionWake> m_compatibilitySelectionWake; // m_presentlock
  uint64_t m_frameMoveCount{0};
  uint64_t m_prepareNextRenderCount{0};
  uint64_t m_schedulerEvaluationCount{0};
  uint64_t m_presentFlipCount{0};
  uint64_t m_renderCount{0};
  uint64_t m_retirementReaperHeartbeatSequence{0};
  std::chrono::steady_clock::time_point m_lastRetirementReaperHeartbeat{};
  // Exact generation-qualified retirement obligations; protected by m_presentlock.
  std::vector<RenderFrameHandle> m_ownerRetirementHandles;
  // Lock-free admission projection of the exact set. Publish only membership
  // edges (or pool reset), under m_presentlock; each new obligation still notifies.
  std::atomic<bool> m_ownerRetirementPending{false};
  std::atomic<bool> m_ownerConfigurationWaitingForRetirement{false};
  uint64_t m_retirementCompletionSequence{0};
  std::chrono::steady_clock::time_point m_lastExactRetirementCompletion{};
  RendererReleaseStatus m_lastExactRetirementCompletionStatus{RendererReleaseStatus::PENDING};
  bool m_hasExactRetirementCompletion{false};
  std::optional<PresentationFrame> m_lastExactRetirementCompletionFrame;
  std::optional<RendererRetirementNotification> m_lastRetirementNotificationAcknowledgement;
  RendererRetirementNotificationStatus m_lastRetirementNotificationStatus{
      RendererRetirementNotificationStatus::BACKEND_ERROR};
  uint64_t m_retirementNotificationAcknowledgementSequence{0};
  XbmcThreads::EndTime<> m_presentTimer;
  bool m_forceNext = false;
  RenderFrameHandle m_current{RenderFrameHandle::ReservedPresentation()};
  RenderFrameHandle m_past;
  std::optional<KODI::VIDEO::QualifiedNativePresentationSubmissionObservation>
      m_lastQualifiedNativePresentation;
  [[nodiscard]] PhysicalOwnershipCensus BuildPhysicalOwnershipCensusLocked(
      const RendererPhysicalOwnershipCensus& rendererCensus) const;
  void LogPhysicalOwnershipCensus(const char* reason,
                                  const PhysicalOwnershipCensus& census) const;
  [[nodiscard]] ShutdownPhysicalOwnershipScan ScanShutdownPhysicalOwnershipLocked() const;

  [[nodiscard]] static bool IsRoutineSdrPreparationSuccessor(
      const KODI::VIDEO::VideoOutputPreparationRequest& previous,
      const KODI::VIDEO::VideoOutputPreparationRequest& next);
  [[nodiscard]] bool IsVideoQueueReplenishmentLocked(const RenderFrameHandle& admitted) const;
  [[nodiscard]] bool IsVideoPresentationWorkAuthorityCurrentLocked(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const;
  PresentationFrame GetCurrentPresentation() const;
  [[nodiscard]] KODI::VIDEO::VideoPresentationOutputDisposition
  GetVideoPresentationOutputDispositionLocked(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::VideoPresentationOutputIdentity& output) const;
  PresentationFrame GetPastPresentation() const;
  PresentationSnapshot GetPresentationSnapshot() const;
  bool IsFlushSlotComplete(const RendererFlushResult& result,
                           const RenderFrameHandle& handle) const;
  void DrainRendererRetirementNotifications(CBaseRenderer* renderer);
  void DeliverRendererRetirementNotifications(
      CBaseRenderer* renderer,
      const std::vector<RendererRetirementNotification>& notifications);
  void CompleteRetiringFramesFromFlushResult(const RendererFlushResult& result);
  std::optional<AuthorityRevocationSnapshot> PreparePresentationResetLocked(
      KODI::VIDEO::VideoAuthorityRevocationEvent event =
          KODI::VIDEO::VideoAuthorityRevocationEvent::PRESENTATION_RESET);
  void ResetPresentationForAuthorityEvent(
      KODI::VIDEO::VideoAuthorityRevocationEvent event);
  std::optional<AuthorityRevocationSnapshot> PrepareRendererFlushLocked(
      const RenderFlushRequest& request);

  void ApplyRendererFlushResult(const RendererFlushResult& result);
  void LogFrameTransition(const char* from, const char* to, const PresentationFrame& frame) const;
  std::optional<int> FindFreeSlotIndex() const;
  PresentationResourceSnapshot GetResourceSnapshotLocked(
      const KODI::VIDEO::VideoOutputColorState* output = nullptr) const;
  [[nodiscard]] RetirementLivenessSnapshot BuildRetirementLivenessSnapshotLocked(
      std::chrono::steady_clock::time_point now,
      const RetirementLivenessThresholds& thresholds) const;
  static RetirementLivenessEscalation ClassifyRetirementLiveness(
      const RenderSlotRecord& slot,
      std::chrono::steady_clock::time_point now,
      const RetirementLivenessThresholds& thresholds);
  [[nodiscard]] bool RecordRetirementReleasePollLocked(
      const PresentationFrame& frame,
      RendererReleaseStatus status,
      std::chrono::steady_clock::time_point now);
  KODI::VIDEO::PresentationPlaybackMode GetPlaybackModeLocked(
      const DVDClockTimingSnapshot& clock) const;
  static ProducerBlockReason ClassifyProducerBlock(bool admissionOpen,
                                                   size_t reservationSlots,
                                                   RendererSubmissionCapacity backendCapacity);
  static PictureSubmissionResult ClassifySubmissionResult(RendererSubmissionStatus status);
  static bool IsOrdinaryHdr10CadenceFrame(const PresentationFrame* frame);
  // Borrow only within the existing presentation observation/lock scope.
  // Never retain across slot mutation, unlock, or a backend/owner call.
  const PresentationFrame* FindSlotPresentationLocked(const RenderFrameHandle& handle,
                                                      RenderSlotState expected) const;
  std::optional<PresentationFrame> GetSlotPresentation(const RenderFrameHandle& handle,
                                                       RenderSlotState expected) const;
  int CountSlots(RenderSlotState state) const;
  static bool SupportsPresentationHistory(const CRenderInfo& info);
  bool IsPausedPresentationSatisfied(const VideoPictureIdentity& identity,
                                     PresentationRequestType request) const;

  static const char* SlotTransitionReasonName(RenderSlotTransitionReason reason);
  static const char* RetirementReasonName(RendererRetirementReason reason);
  static const char* RenderSlotStateName(RenderSlotState state);
  static const char* RendererReleaseStatusName(RendererReleaseStatus status);
  static bool IsSlotTransitionAllowed(RenderSlotState from, RenderSlotState to);
  RenderSlotTransitionResult ValidateSlotTransition(
      const PresentationFrame& frame,
      RenderSlotState expected,
      RenderSlotState next,
      RenderSlotTransitionReason reason) const;
  // The scheduler consumes queued presentations in media-time order. Decoder
  // output identity remains immutable; this orders only their presentation
  // timing when a hardware decoder releases reordered outputs.
  void InsertQueuedPresentationInTimingOrder(const PresentationFrame& frame);
  void CommitSlotTransition(const PresentationFrame& frame, RenderSlotState next);
  void CommitSlotRetirement(const PresentationFrame& frame, RendererRetirementReason reason);
  RenderSlotTransitionResult TransitionSlot(const PresentationFrame& frame,
                                            RenderSlotState expected,
                                            RenderSlotState next,
                                            RenderSlotTransitionReason reason);
  RenderSlotTransitionResult TransitionSlotToRetiring(
      const PresentationFrame& frame,
      RenderSlotState expected,
      RenderSlotTransitionReason transitionReason,
      RendererRetirementReason retirementReason);
  bool ReplaceCurrentWithQueued(const PresentationFrame& current,
                                const PresentationFrame& queued,
                                RenderSlotTransitionReason reason);
  bool RetainCurrentAndPresentQueued(const PresentationFrame& current,
                                     const PresentationFrame& queued,
                                     RenderSlotTransitionReason reason);
  bool IsExactUnpresentedOutputPredecessorLocked(const PresentationFrame& frame,
                                                 RenderSlotState expected) const;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  ObserveUnsubmittedRetainedVideoPredecessorLocked(const VideoPictureIdentity& source) const;
  std::optional<KODI::VIDEO::VideoPresentationPreparationSnapshot>
  GetVideoPresentationPreparationSnapshotImpl(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      bool requireQueued, bool retainedOnly) const;
  bool ValidateVideoPresentationPreparationSnapshotImpl(
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      bool requireQueued, bool retainedOnly) const;
  bool RetainSkippedQueuedFrame(const PresentationFrame& previousPast,
                                const PresentationFrame& skipped,
                                RenderSlotTransitionReason reason);

  enum class OwnershipValidationFailure : uint32_t
  {
    NONE = 0,
    REGISTRY = 1U << 0,
    COMPATIBILITY_VIEW = 1U << 1,
  };

  struct OwnershipValidationResult
  {
    uint32_t failures{0};
    size_t violationCount{0};

    bool IsValid() const { return failures == 0; }

    void Record(OwnershipValidationFailure failure)
    {
      failures |= static_cast<uint32_t>(failure);
      ++violationCount;
    }
  };

  OwnershipValidationResult ValidateSlotRegistry() const;
  OwnershipValidationResult ValidateCompatibilityViews() const;
  bool ValidateOwnershipState(
      const char* context,
      std::optional<AuthorityRevocationSnapshot>* revocation = nullptr);
  std::optional<AuthorityRevocationSnapshot> ContainOwnershipCorruption(
      const char* context,
      const OwnershipValidationResult& registry,
      const OwnershipValidationResult& views);
  bool ReleaseRetiringFrame(const PresentationFrame& frame,
                            const char* source = "unspecified");
  [[nodiscard]] bool HasCurrentCandidateInputRetentionLeaseLocked(
      const PresentationFrame& frame) const;
  bool RetirePresentationFrame(const PresentationFrame& frame,
                               RendererRetirementReason reason);
  // Requires m_presentlock. Does not release the slot or consume native feedback.
  void RetireStarvedSupersededPastAfterNativeIssueLocked(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket);

  // Protected by m_presentlock. This is an observation snapshot only.
  uint64_t m_frameRealizationFailureObservationSerial{};
  std::optional<FrameRealizationFailureObservation>
      m_lastFrameRealizationFailureObservation;

  bool HandleRendererFrameRealizationResult(
      const RendererFrameRealizationResult& result);
  void StageQualifiedVideoDraw(const RendererFrameRealizationResult& result,
                               const PresentationFrame& frame);
  void RetirePastAfterCompatibilityPassLocked();
  void RetirePastAfterExactCurrentPresentationDrawLocked(
      const PresentationFrame& current,
      const RendererPresentationDrawObservation& draw);
  bool CancelSubmission(const PresentationFrame& frame);
  std::optional<PresentationReservation> ReservePresentationLocked(
      const VideoPictureIdentity& identity);
  void InvalidateBackendHandle(const RenderFrameHandle& handle);
  void InvalidateAllBackendHandles();
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  BuildCurrentOutputAuthorizationCommandLocked(
      const PresentationFrame& frame,
      uint64_t timelineGeneration,
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease* retainedInput = nullptr)
      const;
  [[nodiscard]] const PresentationFrame* GetRetainedCandidateFrameLocked(
      const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease& inputRetention) const;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  BuildCanonicalIdleSdrSuccessorCommandLocked() const;
  void ProcessSurfaceReplacement();
  [[nodiscard]] bool PublishCanonicalIdleSdrSuccessor(bool retainForOwnerService);
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  GetStableOutputAuthorizationCommandLocked() const;
  KODI::VIDEO::CurrentOutputMailboxResult PublishOutputShadowCommandLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  PublishOutputShadowCommandAndCopyLocked(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);
  void DrainOutputShadowMailbox(const std::function<void()>& afterPreparation = {},
                                const std::function<void()>& beforeDiagnostic = {});
  void NotifyOwnerOutputShadowMailbox();
  std::string GetRenderBufferState() const;
  void ObserveVideoRuntimeQualification(
      const KODI::VIDEO::VideoPresentationInfo& presentation,
      KODI::VIDEO::VideoRuntimeQualificationEvidence evidence,
      const RendererFrameRealizationResult* realization = nullptr) const;
  void RenderCapture(CRenderCapture* capture);
  void RemoveCaptures();
  CCriticalSection m_captCritSect;
  std::map<unsigned int, CRenderCapture*> m_captures;
  static unsigned int m_nextCaptureId;
  unsigned int m_captureWaitCounter{0};
  std::atomic_bool m_hasCaptures{false};
  XbmcThreads::ConditionVariable m_presentevent;
  std::atomic_uint64_t m_nextFlushRequestId{1};
  CEvent m_initEvent;
  CDVDClock& m_dvdClock;
  IRenderMsg* m_playerPort;
  KODI::VIDEO::PresentationTargetAuthority& m_presentationTargetAuthority;
  std::unique_ptr<KODI::VIDEO::VideoColorPolicyAuthority> m_ownedColorPolicySnapshotOwner;
  KODI::VIDEO::VideoColorPolicyAuthority& m_colorPolicySnapshotOwner;
  std::unique_ptr<KODI::VIDEO::VideoOutputPreparationAuthority>
      m_ownedOutputPreparationAuthority;
  KODI::VIDEO::VideoOutputPreparationAuthority& m_outputPreparationAuthority;
  std::unique_ptr<KODI::VIDEO::VideoOutputTransitionService>
      m_ownedOutputTransitionService;
  KODI::VIDEO::VideoOutputTransitionService& m_outputTransitionService;
  KODI::VIDEO::CurrentOutputAuthorizationMailbox& m_outputAuthorizationMailbox;
  KODI::VIDEO::VideoOutputShadowObserver& m_outputShadowObserver;
  std::mutex& m_outputShadowMutex;
  // Fast summaries refreshed at publication/drain boundaries; idle owner passes avoid mailbox locks.
  std::atomic<bool> m_outputShadowMailboxServicePending{false};
  // An activation-deferred FIFO head is retried only when its deferral is explicitly settled.
  std::atomic<bool> m_outputShadowMailboxActivationDeferred{false};
  const uint64_t m_runtimeQualificationSessionId;

  CClockSync m_clockSync;
};
