/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ColorManager.h"
#include "CurrentOutputObservationConsumer.h"
#include "CurrentOutputColourPublication.h" // W3-B2-C2 diagnostic publication
#include "Connection.h"
#include "DisplayOutputAuthority.h"
#include "GamescopeHdrControlState.h"
#include "KWinManualModeRequest.h"
#include "KWinOutputDeviceObserver.h"
#include "KWinOutputManagementObserver.h"
#include "KWinOutputTransactionLifecycle.h"
#include "KWinPhysicalDisplayAdaptation.h"
#include "KWinPhysicalModeCatalogue.h"
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
#include "MutterPlaybackRouting.h"
#endif
#include "Output.h"
#include "PresentationGeometryPublication.h"
#include "Seat.h"
#include "SeatInputProcessing.h"
#include "ShellSurface.h"
#include "WaylandNativeSurfaceSnapshot.h"
#include "WindowDecorationHandler.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "utils/ActorProtocol.h"
#include "windowing/DisplayOutput.h"
#include "windowing/DisplayPresentationTransition.h"
#include "windowing/PresentationGeometry.h"
#include "windowing/Resolution.h"
#include "windowing/Signals.h"
#include "windowing/WinSystem.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <time.h>
#include <utility>

#include <wayland-client.hpp>
#include <wayland-cursor.hpp>
#include <wayland-extra-protocols.hpp>

class IDispResource;

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

namespace TEST
{
class WaylandVulkanOutputRealizationTestAccess;
}

// A callback is current only for the exact request on the exact Wayland surface lifetime.
// This is a readiness check, not presentation authority.
constexpr bool IsWaylandFrameCallbackCompletionCurrent(uint64_t requestGeneration,
                                                       uint64_t currentGeneration,
                                                       uint64_t requestSurfaceGeneration,
                                                       uint64_t currentSurfaceGeneration)
{
  return requestGeneration != 0 && requestGeneration == currentGeneration &&
         requestSurfaceGeneration != 0 &&
         requestSurfaceGeneration == currentSurfaceGeneration;
}

class CRegistry;
class CGamescopeHdrControl;
class CWaylandGraphicsDeviceFeedback;
class CWindowDecorator;

enum class ShellModeIntent
{
  WINDOWED,
  FULLSCREEN,
};

struct ZeroSizeConfigureResolution
{
  CSizeInt size;
  bool sizeIncludesDecoration{true};
};

class KWinNativeConfigurationOwner;
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
class MutterProductionObservation;
#endif

class CWinSystemWayland : public CWinSystemBase,
                          public IInputHandler,
                          public IWindowDecorationHandler,
                          public IShellSurfaceHandler
{
public:
  CWinSystemWayland();
  ~CWinSystemWayland() noexcept override;

  const std::string GetName() override { return "wayland"; }

  bool InitWindowSystem() override;
  bool DestroyWindowSystem() override;
  [[nodiscard]] bool PrepareRenderFrame() override;
  [[nodiscard]] uint64_t PendingFrameCallbackDiagnosticIdentity() const noexcept override
  {
    return m_frameCallback ? FrameCallbackTraceGeneration() : 0;
  }
  //! True while a frame callback requested in the last 50 ms (the callback wait's own bound) is
  //! outstanding. Its completion wakes the application owner, which cannot draw before then, so
  //! input that only matters to the next frame (pointer motion) need not wake it separately.
  //! Safe from any thread.
  [[nodiscard]] bool IsFrameCallbackWakeImminent() const noexcept;

  bool CreateNewWindow(const std::string& name,
                       bool fullScreen,
                       RESOLUTION_INFO& res) override;

  bool DestroyWindow() override;

  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;
  void FinishModeChange(RESOLUTION res) override;
  void FinishWindowResize(int newWidth, int newHeight) override;

  bool UseLimitedColor() override;

  void UpdateResolutions() override;

  bool CanDoWindowed() override;
  bool Minimize() override;

  bool HasCursor() override;
  void ShowOSMouse(bool show) override;

  std::string GetClipboardText() override;

  bool SetHDR(const VideoPicture* videoPicture) override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SetColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  HDR_STATUS GetOSHDRStatus() override;
  bool IsHDRDisplay() override;
  DisplayCapabilityQuery QueryDisplayCapabilities() const override;

  std::optional<PresentationGeometry> GetPresentationGeometry() const override;
  std::optional<PresentationSurfaceIdentity> GetPresentationSurfaceIdentity() const override;
  [[nodiscard]] std::optional<WaylandNativeSurfaceSnapshot>
  GetVulkanNativeSurfaceSnapshot() const;
  [[nodiscard]] WaylandCandidateImageDescriptionAuthoritySnapshot
  GetCandidateImageDescriptionAuthoritySnapshot() const;
  [[nodiscard]] std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
  PrepareCandidatePqImageDescription(
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
      KODI::VIDEO::OutputImageDescriptionContract parameters,
      PresentationSurfaceIdentity surface,
      PresentationDrawableGeneration drawable);
  [[nodiscard]] bool SetCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  [[nodiscard]] bool ClearCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  [[nodiscard]] bool UnsetRuntimeSurfaceImageDescription(
      PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable);
  [[nodiscard]] static ZeroSizeConfigureResolution ResolveZeroSizeConfigure(
      CSizeInt configuredSize,
      CSizeInt windowedBufferSize,
      double scale,
      ShellModeIntent intent,
      bool compositorFullscreen);
  [[nodiscard]] std::optional<KODI::VIDEO::VideoRealizedOutputObservation>
  GetVideoRealizedOutputObservation() const override;

  //! Live source observation only. Does not grant WSI-owned output authority.
  [[nodiscard]] GamescopeHdrOutputObservation ObserveGamescopeHdrOutput(
      std::optional<PresentationSurfaceIdentity> acceptedPresentedSurface = std::nullopt);
  void InvalidateGamescopeHdrConnection() noexcept;
  [[nodiscard]] std::optional<GamescopeHdrControlReport>
  GetCurrentGamescopeHdrControlReport() const;

  const std::optional<DisplayOutputSnapshot>& GetDisplayOutputSnapshot() const
  {
    return m_displayOutputSnapshot;
  }

  //! Value-only interface for future playback policy callers. Publication is safe from any
  //! thread; native admission and execution remain on the Wayland application-owner pump.
  [[nodiscard]] KWinIntentPublishResult PublishPhysicalDisplayModeIntent(
      PhysicalDisplayModeIntent intent)
  {
    return m_kwinPhysicalDisplayAdaptation.PublishIntent(std::move(intent));
  }
  [[nodiscard]] KODI::WINDOWING::PhysicalDisplayAdaptationBackendStatus
  GetPhysicalDisplayAdaptationBackendStatus() const override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.Status();
    }
#endif
    const auto availability = m_kwinPhysicalDisplayAdaptation.Availability();
    const auto snapshot = m_kwinPhysicalDisplayAdaptation.Snapshot();
    const bool supported = HasNativePhysicalDisplayAdaptationCapability(
        m_kwinOutputObserver && m_kwinOutputObserver->HasCompatibleProtocol(),
        m_kwinManagementObserver && m_kwinManagementObserver->HasCompatibleProtocol());
    return {supported,
            availability.physicalOutputAvailable,
            snapshot && snapshot->HasQualifiedCurrentMode(),
            availability.capabilities.CanRequestAndVerifyModes(),
            availability.internalRequestPermitted,
            availability.nativeTransactionOutstanding,
            availability.internalColourRequestPermitted};
  }
  [[nodiscard]] KODI::WINDOWING::PhysicalDisplayIntentPublicationResult
  PublishPlaybackDisplayModeIntent(PhysicalDisplayModeIntent intent) override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.Publish(std::move(intent), std::chrono::steady_clock::now());
    }
#endif
    const auto status = m_kwinPhysicalDisplayAdaptation.Availability();
    if (!status.physicalOutputAvailable || !status.currentModeExecutable ||
        !status.capabilities.CanRequestAndVerifyModes())
      return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::TEMPORARILY_UNAVAILABLE;
    if (!status.internalRequestPermitted)
      return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::DISABLED;
    const auto result = m_kwinPhysicalDisplayAdaptation.PublishIntent(std::move(intent));
    switch (result)
    {
      case KWinIntentPublishResult::ACCEPTED:
        return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::ACCEPTED;
      case KWinIntentPublishResult::SUPERSEDED_PENDING:
        return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::ACCEPTED_AND_SUPERSEDED_PENDING;
      case KWinIntentPublishResult::DISABLED:
        return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::DISABLED;
      case KWinIntentPublishResult::INVALID:
      case KWinIntentPublishResult::RESULT_CAPACITY:
      case KWinIntentPublishResult::DUPLICATE_IDENTITY:
      case KWinIntentPublishResult::IDENTITY_ORIGIN_COLLISION:
      case KWinIntentPublishResult::NON_MONOTONIC_IDENTITY:
      case KWinIntentPublishResult::ISSUER_CAPACITY:
      case KWinIntentPublishResult::LOWER_PRIORITY:
        return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::REJECTED;
    }
    return KODI::WINDOWING::PhysicalDisplayIntentPublicationResult::REJECTED;
  }
  [[nodiscard]] KODI::WINDOWING::PhysicalDisplayIntentWithdrawalResult
  WithdrawPlaybackDisplayModeIntent(
      const DisplayModeRequestIdentity& identity) override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.Withdraw(identity);
    }
#endif
    return m_kwinPhysicalDisplayAdaptation.WithdrawIntent(identity);
  }
  void PublishPlaybackDisplayModeAuthorization(
      KODI::WINDOWING::PlaybackDisplayModeAuthorization authorization) override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      m_mutterRouting.Authorize(authorization);
      if (m_mutterRouting.selected)
        return;
    }
#endif
    m_kwinPhysicalDisplayAdaptation.PublishPlaybackAuthorization(std::move(authorization));
  }
  [[nodiscard]] std::optional<bool> GetObservedOutputHdrEnabled() const override;
  [[nodiscard]] std::optional<QualifiedPhysicalDisplaySnapshot>
  GetQualifiedPhysicalDisplaySnapshot() const override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.snapshot;
    }
#endif
    return m_kwinPhysicalDisplayAdaptation.Snapshot();
  }
  [[nodiscard]] KWinDisplayAdaptationAvailability GetPhysicalDisplayAdaptationAvailability() const
  {
    return m_kwinPhysicalDisplayAdaptation.Availability();
  }
  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome>
  GetPhysicalDisplayTransactionOutcome(const DisplayModeRequestIdentity& identity) const
  {
    return m_kwinPhysicalDisplayAdaptation.Outcome(identity);
  }
  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome>
  GetPlaybackDisplayModeOutcome(const DisplayModeRequestIdentity& identity) const override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.Outcome(identity);
    }
#endif
    return m_kwinPhysicalDisplayAdaptation.Outcome(identity);
  }
  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome>
  ConsumePhysicalDisplayTransactionOutcome(const DisplayModeRequestIdentity& identity)
  {
    return m_kwinPhysicalDisplayAdaptation.ConsumeTerminalOutcome(identity);
  }
  [[nodiscard]] std::optional<PhysicalDisplayTransactionOutcome>
  ConsumePlaybackDisplayModeOutcome(const DisplayModeRequestIdentity& identity) override
  {
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
    if (m_mutterRouting.requested.load(std::memory_order_acquire))
    {
      std::lock_guard lock{m_mutterRouting.mutex};
      if (m_mutterRouting.selected)
        return m_mutterRouting.Consume(identity);
    }
#endif
    return m_kwinPhysicalDisplayAdaptation.ConsumeTerminalOutcome(identity);
  }

#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  void ReleasePlaybackDisplaySession(PlaybackSessionIdentity session) override
  {
    if (!m_mutterRouting.requested.load(std::memory_order_acquire))
      return;
    std::lock_guard lock{m_mutterRouting.mutex};
    if (m_mutterRouting.selected && session.IsValid() && !m_mutterRouting.Outstanding())
      m_mutterRouting.releaseSession = session;
  }
  [[nodiscard]] bool RequiresDisplayAdaptationPoll() const override
  {
    if (!m_mutterRouting.observing.load(std::memory_order_acquire))
      return false;
    std::lock_guard lock{m_mutterRouting.mutex};
    return m_mutterRouting.PollNeeded();
  }
#endif

  //! Exact wl_output global selected by the current main-surface output authority, or zero when
  //! no unique entered output is authoritative. Global names are connection-local diagnostics.
  [[nodiscard]] uint32_t GetSelectedSurfaceOutputGlobalName() const;

  float GetSyncOutputRefreshRate();
  float GetDisplayLatency() override;
  float GetFrameLatencyAdjustment() override;
  [[nodiscard]] std::optional<int64_t> MapPresentationTimestampToHostCounter(
      const timespec& timestamp) const;
  std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) override;

  void Register(IDispResource* resource) override;
  void Unregister(IDispResource* resource) override;

  using PresentationFeedbackHandler = std::function<void(timespec /* tv */, std::uint32_t /* refresh */, std::uint32_t /* sync output id */, float /* sync output fps */, std::uint64_t /* msc */)>;
  CSignalRegistration RegisterOnPresentationFeedback(const PresentationFeedbackHandler& handler);
  struct NativePresentationFeedback
  {
    enum class Result
    {
      PRESENTED,
      DISCARDED,
    };
    uint64_t feedbackId{};
    uint64_t authorityIdentity{};
    Result result{Result::DISCARDED};
    timespec timestamp{};
    uint32_t refreshInterval{};
    uint64_t compositorSequence{};
    uint32_t presentationFlags{};
    uint32_t presentationClockId{};
    bool presentationClockKnown{};
    uint64_t callbackArrivalMonotonicNs{};
    uint64_t diagnosticOpportunityIdentity{};
    // Captured with the protocol feedback request at submission time. The surface can be
    // replaced before the compositor sends this callback.
    PresentationSurfaceIdentity surfaceIdentityAtSubmission;
    std::optional<WaylandSdrPresentationBinding> sdrPresentationBinding;
    //! Presentation-clock time at which this presentation was prepared for its surface commit.
    //! Zero when unknown.
    timespec submissionTime{};
    //! Older feedback was unresolved at request time; a delayed presentation may be queued.
    bool earlierFeedbackPending{false};

    NativePresentationFeedback() = default;
    NativePresentationFeedback(uint64_t feedbackId_,
                               uint64_t authorityIdentity_,
                               Result result_,
                               timespec timestamp_,
                               uint32_t refreshInterval_,
                               uint64_t compositorSequence_,
                               uint32_t presentationFlags_ = 0,
                               uint32_t presentationClockId_ = 0,
                               bool presentationClockKnown_ = false,
                               uint64_t callbackArrivalMonotonicNs_ = 0,
                               uint64_t diagnosticOpportunityIdentity_ = 0,
                               PresentationSurfaceIdentity surfaceIdentityAtSubmission_ = {},
                               std::optional<WaylandSdrPresentationBinding>
                                   sdrPresentationBinding_ = std::nullopt)
      : feedbackId{feedbackId_},
        authorityIdentity{authorityIdentity_},
        result{result_},
        timestamp{timestamp_},
        refreshInterval{refreshInterval_},
        compositorSequence{compositorSequence_},
        presentationFlags{presentationFlags_},
        presentationClockId{presentationClockId_},
        presentationClockKnown{presentationClockKnown_},
        callbackArrivalMonotonicNs{callbackArrivalMonotonicNs_},
        diagnosticOpportunityIdentity{diagnosticOpportunityIdentity_},
        surfaceIdentityAtSubmission{surfaceIdentityAtSubmission_},
        sdrPresentationBinding{std::move(sdrPresentationBinding_)}
    {
    }
  };
  using NativePresentationFeedbackHandler =
      std::function<void(const NativePresentationFeedback&)>;
  CSignalRegistration RegisterOnNativePresentationFeedback(
      const NativePresentationFeedbackHandler& handler);
  CSignalRegistration RegisterOnOutputAuthorityInvalidation(
      const OutputAuthorityInvalidationHandler& handler) override;
  std::vector<uint64_t> GetOutputAuthorityInvalidationIdsForCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const override;
  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetPreparingResourceAuthorityTarget() override;
  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetSurfaceActivationMailboxAuthorityTarget() override;
  void SubmitSurfaceActivationAuthorization(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization) override;
  [[nodiscard]] KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override;
  // Retains a fully formed canonical SDR successor for a later Wayland owner pass. This is
  // scheduling state only; physical qualification is repeated by the normal ColorManager path.
  [[nodiscard]] bool RetainCanonicalIdleSdrSuccessor(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override;
  [[nodiscard]] bool SupportsCanonicalIdleSdrRecoveryService() const noexcept override
  {
    return true;
  }
  // Services one retained successor after Wayland message dispatch has unwound. A null result
  // means there was no serviceable item on this owner pass.
  [[nodiscard]] std::optional<
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
  virtual ServiceCanonicalIdleSdrSuccessor();
  void SetSystemNeutralOutputCompletionLedger(
      std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> ledger) override;
  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetImageDescriptionActivationMailboxAuthorityTarget() override;
  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetActiveOutputResourceAuthorityTarget() override;
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetCleanupObligationReporterTarget() override;
  std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
  GetOutputImageDescriptionPreparationPlatform() override;

  std::vector<std::string> GetConnectedOutputs() override;

  // winevents override
  bool MessagePump() override;

protected:
  //! Application-owner sequence only: native preparation and runtime activation
  //! are mutually exclusive, but already admitted native work must keep pumping.
  [[nodiscard]] virtual bool RuntimePresentationTransitionInFlight() const noexcept
  {
    return false;
  }
  [[nodiscard]] bool MutterNativeMutationInProgress() const;
  //! Called on Wayland output/surface events that may change output-environment facts.
  virtual void OnOutputEnvironmentMayHaveChanged();
  void NotifyIfObservedOutputHdrChanged();
  std::optional<bool> m_lastObservedOutputHdr;
  //! Isolated test seam for the shared nonblocking application render gate.
  virtual bool QueryFrameCallbackForRender(uint64_t& completedCallbackGeneration)
  {
    return PrepareFrameCallbackNonBlocking(&completedCallbackGeneration);
  }

  uint64_t QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation event);
  std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> GetOSScreenSaverImpl() override;
  CSizeInt GetBufferSize() const
  {
    return m_bufferSize;
  }
  CSizeInt GetSurfaceSize() const
  {
    return m_surfaceSize;
  }
  // EGL surface recreation keeps this wl_surface alive, but explicitly
  // reassert its logical opaque region before the first replacement buffer is
  // committed. Wayland regions use surface-local logical coordinates, never
  // scaled attached-buffer pixels.
  void ReassertMainSurfaceOpaqueRegion();
  // A Wayland frame callback is a hint for the *next commit*, not permission to
  // progress runtime ownership. Never arm it from the application render gate.
  void ArmFrameCallbackForNativePresentation() { RequestFrameCallback(); }
  // The owner thread cancels a hint it armed earlier in the same presentation pass. It is not
  // waiting at that point, and the gate reports ready on its next query, so this must not
  // publish application work: doing so would wake the owner out of the wait that follows an
  // idle pass and turn that wait into a spin.
  void CancelUncommittedNativeFrameCallback() { InvalidateFrameCallback(4, false); }
  void CancelSupersededDrawableFrameCallback() { InvalidateFrameCallback(5); }
  void SetVulkanRuntimeOwnsSurfaceTransaction(bool ownsSurface);
  [[nodiscard]] bool IssueVulkanOwnedSdrUnset(
      const WaylandSdrPresentationBinding& binding);
  [[nodiscard]] bool ReconcileVulkanOwnedSdrPresentation(
      const WaylandSdrPresentationBinding& binding, bool presented);
  [[nodiscard]] bool FailVulkanOwnedSdrReservation(PresentationSurfaceIdentity surface);
  [[nodiscard]] bool HasOpenVulkanSdrReservation(PresentationSurfaceIdentity surface) const;
  [[nodiscard]] bool HasPendingVulkanOwnedSdrPresentation(
      PresentationSurfaceIdentity surface) const;
  std::unique_ptr<CConnection> const& GetConnection()
  {
    return m_connection;
  }
  wayland::surface_t GetMainSurface()
  {
    return m_surface;
  }
  IShellSurface* GetShellSurface() { return m_shellSurface.get(); }

  //! Allocate an ID without marshalling a request for the next surface commit.
  [[nodiscard]] uint64_t ReserveFramePresentationFeedbackIdentity() noexcept;
  uint64_t PrepareFramePresentation(bool requestPresentationFeedback = true,
                                   bool waitForFrameCallback = true,
                                   uint64_t reservedFeedbackId = 0);
  //! Consume/rearm the exact frame callback without blocking the application owner.
  //! A false result means rendering/input may continue, but no native presentation is permitted.
  [[nodiscard]] bool PrepareFrameCallbackNonBlocking(uint64_t* completedCallbackGeneration =
                                                         nullptr);
  //! Reconcile an already-completed pacing hint on the application owner. Does not
  //! record a render gate, arm another callback, or grant native presentation authority.
  [[nodiscard]] bool ReconcileCompletedOwnerFrameCallback();
  //! Consume readiness observed before this exact application render pass. This is a pacing gate,
  //! not native presentation authority.
  [[nodiscard]] bool ConsumeRenderFrameCallbackPermission(bool& ready,
                                                          uint64_t& callbackGeneration) noexcept;
  [[nodiscard]] bool RecordRenderFrameCallbackPermission(bool ready,
                                                         uint64_t callbackGeneration) noexcept;
  //! Diagnostic-only callback correlation; never participates in pacing or eligibility.
  [[nodiscard]] uint64_t FrameCallbackTraceGeneration() const noexcept
  {
    return m_frameCallbackGeneration.load(std::memory_order_relaxed);
  }
  [[nodiscard]] bool HasFrameCallbackTraceRequest() const noexcept
  {
    return static_cast<bool>(m_frameCallback);
  }
  [[nodiscard]] uint64_t NextSurfaceCommitTraceIdentity() noexcept
  {
    return ++m_surfaceCommitTraceIdentity;
  }
  //! Bind the prepared wp_presentation_feedback request to a native presentation attempt.
  //! Bind before native submission; authority zero denotes ordinary presentation.
  [[nodiscard]] bool AssociateNativePresentationFeedback(uint64_t feedbackId);
  //! Read-only count of outstanding wp_presentation_feedback objects for diagnostics.
  [[nodiscard]] uint64_t OutstandingNativePresentationFeedbackCount() const noexcept;
  //! Exactly one live, bound ordinary feedback request for this surface and issue.
  [[nodiscard]] bool HasOnlyOutstandingOrdinaryPresentationFeedback(
      uint64_t feedbackId, PresentationSurfaceIdentity surface) const noexcept;
  [[nodiscard]] bool AssociateNativePresentationFeedback(uint64_t feedbackId,
                                                         uint64_t authorityIdentity);
  [[nodiscard]] bool AssociateNativePresentationFeedback(uint64_t feedbackId,
                                                         uint64_t authorityIdentity,
                                                         uint64_t diagnosticOpportunityIdentity);
  [[nodiscard]] bool AssociateVulkanSdrPresentationFeedback(
      uint64_t feedbackId, const WaylandSdrPresentationBinding& binding);
  [[nodiscard]] bool CancelVulkanSdrPresentationFeedback(
      uint64_t feedbackId, const WaylandSdrPresentationBinding& binding) noexcept;
  //! Cancel the exact pre-associated authority after definite non-enqueue.
  [[nodiscard]] bool CancelNativePresentationFeedback(uint64_t feedbackId,
                                                      uint64_t authorityIdentity) noexcept;
  //! Destroy the exact feedback request prepared for the current native attempt when no image
  //! was acquired. Caller must invoke this before the next wl_surface.commit.
  [[nodiscard]] bool CancelUncommittedPresentationFeedback(uint64_t feedbackId) noexcept;
  void FinishFramePresentation();
  //! Consume Wayland runtime-state messages at a native backend render boundary.
  void ProcessRuntimeWaylandState();
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  SubmitGuiCompositePreparationRequest(
      const KODI::VIDEO::GuiCompositePreparationRequest& request);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus ReportGuiCompositePreparation(
      const KODI::VIDEO::GuiCompositePreparationRequest& request,
      KODI::VIDEO::GuiCompositeBackendPreparationResult result,
      std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> resource = std::nullopt);
  [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GetGuiCompositeParticipantSnapshot() const override;
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  AdoptPresentedNativeGuiReplacement(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& successor,
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      bool publish);

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  WithdrawPresentedNativeGuiPredecessor(
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      const KODI::VIDEO::PresentationTargetUseCorrelation& successorTarget,
      bool publish);

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus BeginGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus EndGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target);
  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot>
  GetActiveOutputSnapshot() const;
  [[nodiscard]] bool IsImageDescriptionResourceTerminal(
      uint64_t preparedResourceGeneration) const;
  [[nodiscard]] bool IsGuiCompositeResourceTerminal(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource) const;
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus CompleteGuiCompositeRetirement(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      KODI::VIDEO::GuiCompositeRetirementCompletion completion);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus MarkActiveGuiCompositePhysicalUnavailable(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus RevokeGuiCompositeCandidate(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate);
  [[nodiscard]] KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithGuiParticipant(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      bool requireGuiParticipant);
  void SetQualifiedOutputSurfaceTransitionHandler(
      QualifiedOutputSurfaceTransitionHandler handler);
  void SetActiveOutputCommitHandler(CColorManager::ActiveOutputCommitHandler handler);
  [[nodiscard]] bool PrepareWaylandWindowDestruction();
  void CompleteWaylandWindowDestruction();
  // A derived renderer retires exact current-context GUI bundles only after
  // ColorManager has revoked their authority and before Wayland admission
  // closes. The base has no backend-owned GUI bundle.
  virtual bool RetireGuiCompositeResourcesForWindowDestruction() { return true; }
  virtual void SetContextSize(CSizeInt size) = 0;
  virtual IShellSurface* CreateShellSurface(const std::string& name);

  // IShellSurfaceHandler
  void OnConfigure(std::uint32_t serial, CSizeInt size, IShellSurface::StateBitset state) override;
  void OnClose() override;

  virtual std::unique_ptr<CSeat> CreateSeat(std::uint32_t name, wayland::seat_t& seat);

private:
  struct KWinModeResolutionRecord
  {
    std::uint64_t deviceLifetime{};
    std::uint64_t nativeModeIdentity{};
    std::int32_t refreshMilliHz{};
    bool current{};
    RESOLUTION_INFO resolution;
  };

  friend class TEST::WaylandVulkanOutputRealizationTestAccess;

  void RequestFrameCallback();
  void InvalidateFrameCallback(uint64_t reason, bool wakeApplicationOwner = true);
  void ProgressKWinNativeModeTransactions(const KWinSelectedOutputObservation& observation);

  // IInputHandler
  void OnEnter(InputType type) override;
  void OnLeave(InputType type) override;
  void OnEvent(InputType type, XBMC_Event& event) override;
  void OnSetCursor(std::uint32_t seatGlobalName, std::uint32_t serial) override;

  // IWindowDecorationHandler
  void OnWindowMove(const wayland::seat_t& seat, std::uint32_t serial) override;
  void OnWindowResize(const wayland::seat_t& seat, std::uint32_t serial, wayland::shell_surface_resize edge) override;
  void OnWindowShowContextMenu(const wayland::seat_t& seat, std::uint32_t serial, CPointInt position) override;
  void OnWindowClose() override;
  void OnWindowMaximize() override;
  void OnWindowMinimize() override;

  // Registry handlers
  void OnSeatAdded(std::uint32_t name, wayland::proxy_t&& seat);
  void OnSeatRemoved(std::uint32_t name);
  void OnOutputAdded(std::uint32_t name, wayland::proxy_t&& output);
  void OnOutputRemoved(std::uint32_t name);

  void LoadDefaultCursor();
  void SendFocusChange(bool focus);
  bool SetResolutionExternal(bool fullScreen, RESOLUTION_INFO const& res);
  void SetResolutionInternal(CSizeInt size,
                             double scale,
                             IShellSurface::StateBitset state,
                             bool sizeIncludesDecoration,
                             bool mustAck = false,
                             std::uint32_t configureSerial = 0u);
  struct Sizes
  {
    CSizeInt surfaceSize;
    CSizeInt bufferSize;
    CSizeInt configuredSize;
  };
  Sizes CalculateSizes(CSizeInt size,
                       double scale,
                       IShellSurface::StateBitset state,
                       bool sizeIncludesDecoration);
  //! Native pixel extent of the output a fullscreen surface covers, if known.
  std::optional<CSizeInt> FullscreenOutputExtent();
  struct SizeUpdateInformation
  {
    bool surfaceSizeChanged : 1;
    bool bufferSizeChanged : 1;
    bool configuredSizeChanged : 1;
    bool bufferScaleChanged : 1;
  };
  SizeUpdateInformation UpdateSizeVariables(CSizeInt size,
                                            double scale,
                                            IShellSurface::StateBitset state,
                                            bool sizeIncludesDecoration);
  void ApplySizeUpdate(SizeUpdateInformation update);
  void ApplyNextState();

  std::string UserFriendlyOutputName(std::shared_ptr<COutput> const& output,
                                     bool legacyName = false);
  std::shared_ptr<COutput> FindOutputByUserFriendlyName(std::string const& name);
  std::shared_ptr<COutput> FindOutputByWaylandOutput(wayland::output_t const& output);

  // Called when wl_output::done is received for an output, i.e. associated
  // information like modes is available
  void OnOutputDone(std::uint32_t name, bool labelChanged);
  void UpdateDisplayOutputAuthority();
  void UpdateBufferScale();
  void ApplyBufferScale();
  void ApplyViewportSizes();
  void ApplyOpaqueRegion();
  void ApplyWindowGeometry();
  void UpdateTouchDpi();
  void ApplyShellSurfaceState(IShellSurface::StateBitset state);

  void ProcessMessages();
  void AckConfigure(std::uint32_t serial);

  timespec GetPresentationClockTime();

  // Globals
  // -------
  std::unique_ptr<CConnection> m_connection;
#if defined(TARGET_LINUX) && defined(HAS_DBUS)
  // Value-only synchronized playback ingress outlives the D-Bus owner.
  MUTTER::MutterPlaybackRouting m_mutterRouting;
  std::unique_ptr<MutterProductionObservation> m_mutterObservation;
#endif
  std::unique_ptr<CRegistry> m_registry;
  std::unique_ptr<CGamescopeHdrControl> m_gamescopeHdrControl;
  std::unique_ptr<CWaylandGraphicsDeviceFeedback> m_graphicsDeviceFeedback;
  /**
   * Registry used exclusively for wayland::seat_t
   *
   * Use extra registry because seats can only be registered after the surface
   * has been created
   */
  std::unique_ptr<CRegistry> m_seatRegistry;
  wayland::compositor_t m_compositor;
  wayland::shm_t m_shm;
  wayland::viewporter_t m_viewporter;
  wayland::fractional_scale_manager_v1_t m_fractionalScaleManager;
  wayland::fractional_scale_v1_t m_fractionalScale;
  wayland::presentation_t m_presentation;

  std::unique_ptr<IShellSurface> m_shellSurface;

  // Frame callback handling
  // -----------------------
  wayland::callback_t m_frameCallback;
  CEvent m_frameCallbackEvent;
  // Identifies and fences the one outstanding frame-callback lifecycle. A stale callback from
  // an earlier request cannot signal readiness for a later request; the generation itself does
  // not grant presentation permission.
  std::atomic<uint64_t> m_frameCallbackGeneration{};
  //! Steady-clock time the outstanding frame callback was requested; 0 when none is outstanding.
  std::atomic<int64_t> m_frameCallbackOutstandingSinceNs{};
  bool m_renderFrameCallbackGateEvaluated{};
  bool m_renderFrameCallbackPermission{};
  uint64_t m_renderFrameCallbackGeneration{};
  // Local Kodi-side commit correlation only; Wayland/Vulkan WSI does not expose a protocol
  // commit serial. It is never consulted by rendering or presentation code.
  uint64_t m_surfaceCommitTraceIdentity{};

  // Seat handling
  // -------------
  std::map<std::uint32_t, std::unique_ptr<CSeat>> m_seats;
  CCriticalSection m_seatsMutex;
  std::unique_ptr<CSeatInputProcessing> m_seatInputProcessing;
  std::map<std::uint32_t, std::shared_ptr<COutput>> m_outputs;
  /// outputs that did not receive their done event yet
  std::map<std::uint32_t, std::shared_ptr<COutput>> m_outputsInPreparation;
  CCriticalSection m_outputsMutex;

  // Windowed mode
  // -------------
  std::unique_ptr<CWindowDecorator> m_windowDecorator;

  // Cursor
  // ------
  bool m_osCursorVisible{true};
  wayland::cursor_theme_t m_cursorTheme;
  wayland::buffer_t m_cursorBuffer;
  wayland::cursor_image_t m_cursorImage;
  wayland::surface_t m_cursorSurface;

  // Presentation feedback
  // ---------------------
  clockid_t m_presentationClock{};
  bool m_presentationClockKnown{};
  struct SurfaceSubmission
  {
    uint64_t feedbackId{};
    PresentationSurfaceIdentity surfaceIdentityAtSubmission;
    std::optional<WaylandSdrPresentationBinding> sdrPresentationBinding;
    bool nativePresentationAuthorityBound{};
    uint64_t nativePresentationAuthorityIdentity{};
    uint64_t diagnosticOpportunityIdentity{};
    bool nativePresentationFeedbackTerminal{};
    bool earlierFeedbackPending{false};
    timespec submissionTime;
    float latency;
    wayland::presentation_feedback_t feedback;
    SurfaceSubmission(uint64_t feedbackId,
                      timespec const& submissionTime,
                      wayland::presentation_feedback_t const& feedback,
                      PresentationSurfaceIdentity surfaceIdentityAtSubmission);
  };
  std::list<SurfaceSubmission> m_surfaceSubmissions;
  mutable CCriticalSection m_surfaceSubmissionsMutex;
  uint64_t m_nextPresentationFeedbackId{1};
  /// Protocol object ID of the sync output returned by wp_presentation
  std::uint32_t m_syncOutputID;
  /// Refresh rate of sync output returned by wp_presentation
  std::atomic<float> m_syncOutputRefreshRate{0.0f};
  static constexpr int LATENCY_MOVING_AVERAGE_SIZE{30};
  std::atomic<float> m_latencyMovingAverage;
  CSignalHandlerList<PresentationFeedbackHandler> m_presentationFeedbackHandlers;
  CSignalHandlerList<NativePresentationFeedbackHandler> m_nativePresentationFeedbackHandlers;
  CSignalHandlerList<OutputAuthorityInvalidationHandler> m_outputAuthorityInvalidationHandlers;
  mutable std::mutex m_outputInvalidationCorrelationMutex;
  std::optional<std::pair<uint64_t, uint64_t>> m_dispatchingOutputCommandIdentity;
  std::thread::id m_dispatchingOutputCommandThread;
  mutable std::map<std::pair<uint64_t, uint64_t>, std::vector<uint64_t>>
      m_outputInvalidationIdsByCommand;
  std::atomic<uint64_t> m_nextOutputAuthorityInvalidationId{1};

  std::chrono::steady_clock::time_point m_frameStartTime{};

  // IDispResource
  // -------------
  std::set<IDispResource*> m_dispResources;
  CCriticalSection m_dispResourcesMutex;

  // Surface state
  // -------------
  wayland::surface_t m_surface;
  std::optional<PresentationSurfaceIdentity> m_presentationSurfaceIdentity;
  std::uint64_t m_nextPresentationSurfaceGeneration{0};
  wayland::viewport_t m_viewport;
  wayland::output_t m_lastSetOutput;
  /// Set of outputs that show some part of our main surface as indicated by
  /// compositor
  std::set<std::shared_ptr<COutput>> m_surfaceOutputs;
  CCriticalSection m_surfaceOutputsMutex;
  DisplayOutputAuthorityState m_displayOutputAuthorityState{
      DisplayOutputAuthorityState::UNAVAILABLE};
  std::optional<DisplayOutputSnapshot> m_displayOutputSnapshot;
  // W3-C2C-2D: opt-in, read-only KDE physical-output observation.
  std::unique_ptr<CKWinOutputDeviceObserver> m_kwinOutputObserver;
  std::unique_ptr<CKWinOutputManagementObserver> m_kwinManagementObserver;
  std::unique_ptr<KODI::WINDOWING::WAYLAND::KWinNativeConfigurationOwner> m_kwinNativeConfigurationOwner;
  std::uint64_t m_kwinLastManualRequestSequence{};
  CKWinPhysicalDisplayAdaptation m_kwinPhysicalDisplayAdaptation;
  std::uint64_t m_kwinDisplayAdapterLifetime{};
  std::uint64_t m_kwinNativeOwnerLifetime{};
  std::uint64_t m_kwinNextNativeTransactionSequence{};
  std::optional<KODI::WINDOWING::WAYLAND::KWinTransactionOutput>
      m_kwinTransactionBaseline;
  std::optional<KODI::WINDOWING::WAYLAND::KWinTransactionIntent>
      m_kwinTransactionIntent;
  std::optional<PhysicalDisplayModeIntent> m_kwinTransactionSharedIntent;
  std::uint64_t m_kwinTransactionToken{};
  DisplayModeRequestIdentity m_kwinTransactionRequestIdentity;
  std::optional<PhysicalDisplayTransactionIdentity> m_kwinSharedTransactionIdentity;
  std::optional<PhysicalDisplayModeObservation> m_kwinTransactionVerifiedObservation;
  std::optional<PhysicalDisplayResolutionEvidence> m_kwinTransactionResolutionEvidence;
  std::optional<PhysicalDisplayTransactionOutcomeKind> m_kwinTransactionLastPublishedOutcome;
  NativeConfigurationReleaseState m_kwinTransactionLastPublishedReleaseState{
      NativeConfigurationReleaseState::NOT_CREATED};
  PhysicalDisplayTransactionOutcomeKind m_kwinPreSubmissionOutcome{
      PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION};
  bool m_kwinTransactionWasSubmitted{};
  bool m_kwinTransactionWasManual{};
  std::uint64_t m_kwinTransactionLastDeviceGeneration{};
  std::chrono::steady_clock::time_point m_kwinTransactionStarted{};
  std::chrono::steady_clock::time_point m_kwinNextRequestPoll{};
  std::string m_kwinLastRequestDiagnostic;
  KODI::WINDOWING::WAYLAND::KWinTransactionPhase
      m_kwinTransactionLastReportedPhase{
          KODI::WINDOWING::WAYLAND::KWinTransactionPhase::IDLE};
  std::string m_lastKWinManagementDiagnostic;
  CKWinOutputObservationResolver m_kwinObservationResolver;
  CKWinPhysicalModeCataloguePublisher m_kwinPhysicalModeCataloguePublisher;
  std::vector<KWinModeResolutionRecord> m_kwinModeResolutionCatalogue;
  std::string m_lastKWinModeCatalogueDiagnostic;
  std::uint64_t m_lastKWinObservationLoggedGeneration{};
  bool m_kwinInitialSelectionDiagnosticLogged{false};
  std::string m_lastKWinBoundaryDiagnostic;
  std::uint64_t m_nextDisplayOutputGeneration{0};
  // Publication mirror for the optional Gamescope control observer. The display
  // authority snapshot itself is owned by the normal Wayland output path.
  mutable std::mutex m_gamescopeOutputMirrorMutex;
  uint32_t m_gamescopeSelectedGlobal{};
  uint64_t m_gamescopeSelectedOutputGeneration{};
  // Separate from the canonical wl_surface.enter authority. Registry changes
  // revoke an observation even if a compositor later reuses a global name.
  std::set<uint32_t> m_gamescopeLiveOutputGlobals;
  uint64_t m_gamescopeRegistryGeneration{};
  bool m_gamescopeRegistryGenerationExhausted{};
  std::atomic<bool> m_gamescopeSurfaceExplicitLeave{false};
  GamescopeVirtualOutputAssociation m_gamescopeVirtualOutputAssociation;
  uint64_t m_gamescopeLastLoggedAssociationGeneration{};
  std::optional<PhysicalDisplayMode> m_appliedPhysicalDisplayMode;
  std::optional<PhysicalDisplayMode> m_nextPhysicalDisplayMode;
  /// Size of our surface in "surface coordinates" (i.e. without scaling applied)
  /// and without window decorations
  CSizeInt m_surfaceSize;
  /// Size of the buffer that should back the surface (i.e. with scaling applied)
  CSizeInt m_bufferSize;
  /// Size of the whole window including window decorations as given by configure
  CSizeInt m_configuredSize;
  /// Scale in use for main surface buffer
  double m_scale{1.0};
  PresentationGeometry m_presentationGeometry;
  std::uint64_t m_nextPresentationGeneration{0};
  std::uint64_t m_nextPresentationDrawableGeneration{0};
  /// Shell surface state last acked
  IShellSurface::StateBitset m_shellSurfaceState;
  /// The last shell mode requested by Kodi, independent of compositor observation.
  ShellModeIntent m_shellModeIntent{ShellModeIntent::WINDOWED};
  /// Whether the shell surface is waiting for initial configure
  bool m_shellSurfaceInitializing{false};
  struct
  {
    bool mustBeAcked{false};
    std::uint32_t configureSerial{};
    CSizeInt configuredSize;
    double scale{1.0};
    IShellSurface::StateBitset shellSurfaceState;
  } m_next;
  bool m_waitingForApply{false};

  // Internal communication
  // ----------------------
  /// Protocol for communicating events to the main thread
  Actor::Protocol m_protocol;

  // Configure state
  // ---------------
  bool m_firstSerialAcked{false};
  std::uint32_t m_lastAckedSerial{0u};
  /// Whether this is the first call to SetFullScreen
  bool m_isInitialSetFullScreen{true};

  std::unique_ptr<CColorManager> m_colorManager;
  // Diagnostic-only shared Wayland observation consumer.
  CCurrentOutputObservationConsumer m_outputObservationConsumer;
  // W3-B2-C2: owner-thread-only, diagnostic snapshot; no HDR/output policy authority.
  CCurrentOutputColourPublication m_outputColourPublication;
  std::atomic_bool m_servicingCanonicalIdleSdrSuccessor{false};
  // Overrides only the external display query in deterministic integration tests. Production
  // leaves this empty and continues to query the initialized CColorManager.
  std::optional<DisplayCapabilityQuery> m_displayCapabilityQueryForTesting;
  bool m_hdrActive{false};
};


}
}
}
