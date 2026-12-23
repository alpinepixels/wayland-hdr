/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ActivationMailboxAuthorityTarget.h"
#include "ActiveOutputAuthorityTarget.h"
#include "ImageDescriptionPreparationOwner.h"
#include "ImageDescriptionPreparationWayland.h"
#include "QualifiedOutputSurfaceTransition.h"

#include <atomic>
#include <limits>
#include <mutex>
#include <optional>

#include "ColorManagementCapabilities.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "Connection.h"
#include "utils/HDRCapabilities.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string_view>

#include <wayland-client-protocol.hpp>
#include <wayland-extra-protocols.hpp>

struct VideoPicture;

namespace KODI::VIDEO
{
class IVideoAuthorityDeferredTarget;
class IOutputImageDescriptionPreparationPlatform;
}

namespace KODI::WINDOWING::WAYLAND
{

class CRegistry;
class CWaylandImageDescriptionOwnerExecutorAdapter;
class CWaylandImageDescriptionPreparationBackend;
class CWaylandImageDescriptionPreparationFactory;
class CWaylandImageDescriptionPreparationOwner;
class CWaylandImageDescriptionPreparationPlatform;
class IWaylandImageDescriptionProtocolObjectFactory;

// A single exact command retained for later Wayland-owner service. This is a mailbox-like
// transport slot, not output authority; every take is followed by ordinary coordinator and
// physical-surface validation.
class CWaylandIdleSdrRecoveryState
{
public:
  enum class DeliveryState
  {
    READY,
    WAITING_FOR_EXACT_SUCCESSOR,
    WAITING_FOR_OWNER_AVAILABILITY,
  };

  struct Item
  {
    KODI::VIDEO::CurrentOutputAuthorizationCommand command;
    uint64_t qualification{};
    DeliveryState deliveryState{DeliveryState::READY};
  };

  [[nodiscard]] bool Retain(const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
                            uint64_t qualification);
  [[nodiscard]] std::optional<Item> Peek() const;
  [[nodiscard]] std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> Take(
      const Item& expected);
  [[nodiscard]] bool Reconcile(
      const Item& expected,
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus result);
  void OwnerAvailabilityChanged();

private:
  mutable std::mutex m_mutex;
  std::optional<Item> m_pending;
};

[[nodiscard]] std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
ServiceWaylandIdleSdrRecoveryState(
    CWaylandIdleSdrRecoveryState& state,
    const std::function<WaylandPendingOutputSuccessorStatus(
        const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>& validate,
    const std::function<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus(
        const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>& submit);

[[nodiscard]] WaylandColorCapabilityFeature NormalizeCapabilityFeature(
    wayland::color_manager_v1_feature feature);
[[nodiscard]] WaylandColorCapabilityTransfer NormalizeCapabilityTransfer(
    wayland::color_manager_v1_transfer_function transfer);
[[nodiscard]] WaylandColorCapabilityPrimaries NormalizeCapabilityPrimaries(
    wayland::color_manager_v1_primaries primaries);

struct WaylandColorManagerCallbackBundle
{
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_render_intent)>
      supportedIntent;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_feature)>
      supportedFeature;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_transfer_function)>
      supportedTransfer;
  std::function<WaylandColorCapabilityUpdateStatus(wayland::color_manager_v1_primaries)>
      supportedPrimaries;
  std::function<WaylandColorCapabilityUpdateStatus()> done;
};

[[nodiscard]] WaylandColorManagerCallbackBundle CreateColorManagerCallbackBundle(
    std::weak_ptr<CWaylandColorCapabilityCallbackState> callbackState,
    uint64_t bindingGeneration,
    uint32_t perceptualIntentValue = UINT32_MAX);
[[nodiscard]] bool IsWaylandColorCapabilityLoss(
    const WaylandColorCapabilityPublication& previous,
    WaylandColorCapabilityUpdateStatus removalStatus);
[[nodiscard]] DisplayCapabilityQuery MakeWaylandDisplayCapabilityQuery(
    const WaylandColorCapabilityPublication& publication);

// The command-admission mutex protects only state validation and callback
// capture. This production helper deliberately invokes the physical callback
// with no ColorManager serialization lock held, then reconciles the exact
// command before allowing coordinator admission.
struct WaylandQualifiedSurfaceTransitionHandoffResult
{
  KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus status{
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::INVALID};
  bool continueCoordinatorAdmission{false};
};

[[nodiscard]] WaylandQualifiedSurfaceTransitionHandoffResult
ExecuteWaylandQualifiedSurfaceTransitionHandoff(
    std::mutex& commandMutex,
    const std::shared_ptr<CWaylandActiveOutputTransactionCoordinator>& coordinator,
    QualifiedOutputSurfaceTransitionHandler& registeredHandler,
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);


enum class WaylandCurrentOutputCapabilityQueryStatus
{
  ABSENT,
  QUERYING,
  READY,
  FAILED,
};

struct WaylandCurrentOutputCapabilityQuerySnapshot
{
  uint32_t outputGlobalName{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t queryGeneration{0};
  WaylandCurrentOutputCapabilityQueryStatus status{
      WaylandCurrentOutputCapabilityQueryStatus::ABSENT};
};

// Diagnostic facts copied from the completed Wayland information stream. No HDR inference.
struct WaylandCurrentOutputImageDescriptionFacts
{
  bool icc{false};
  bool namedTransfer{false};
  uint32_t transfer{0};
  bool namedPrimaries{false};
  uint32_t primaries{0};
  bool hasLuminances{false};
  uint32_t minLuminanceTimes10000{0};
  uint32_t maxLuminance{0};
  uint32_t referenceLuminance{0};
  // Separate Wayland target colour-volume luminance, not primary luminances.
  bool hasTargetLuminance{false};
  uint32_t targetMinimumLuminanceTimes10000{0};
  uint32_t targetMaximumLuminance{0};
  bool powerTransfer{false};
  uint32_t powerTimes10000{0};
};

struct WaylandCurrentOutputImageDescriptionObservation
{
  uint32_t outputGlobalName{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t queryGeneration{0};
  WaylandCurrentOutputImageDescriptionFacts facts;
};

struct WaylandCurrentOutputCapabilityLifetimeResult
{
  uint64_t generation{0};
  bool changed{false};
  // A first output binding establishes the current output lifetime. It is not
  // a replacement of an already-observed output and must not revoke the first
  // output authorization that is waiting to activate on that output.
  bool replacesExistingOutput{false};
};

class CWaylandCurrentOutputCapabilityQueryState
{
public:
  [[nodiscard]] std::optional<WaylandCurrentOutputCapabilityLifetimeResult>
  BeginOutput(uint32_t outputGlobalName);
  [[nodiscard]] std::optional<uint64_t> BeginQuery(uint64_t outputLifetimeGeneration);
  [[nodiscard]] bool MarkReady(uint64_t outputLifetimeGeneration, uint64_t queryGeneration);
  [[nodiscard]] bool MarkFailed(uint64_t outputLifetimeGeneration, uint64_t queryGeneration);
  [[nodiscard]] std::optional<WaylandCurrentOutputImageDescriptionObservation>
  PublishCompletedObservation(uint64_t outputLifetimeGeneration, uint64_t queryGeneration,
                              const WaylandCurrentOutputImageDescriptionFacts& facts);
  [[nodiscard]] std::optional<WaylandCurrentOutputImageDescriptionObservation>
  GetCompletedObservation() const;
  [[nodiscard]] bool ClearOutput(uint32_t outputGlobalName = 0);
  [[nodiscard]] bool IsCurrentOutputLifetime(uint64_t outputLifetimeGeneration) const;
  [[nodiscard]] WaylandCurrentOutputCapabilityQuerySnapshot GetSnapshot() const;

private:
  mutable std::mutex m_mutex;
  uint64_t m_lastOutputLifetimeGeneration{0};
  uint64_t m_lastQueryGeneration{0};
  WaylandCurrentOutputCapabilityQuerySnapshot m_snapshot;
  std::optional<WaylandCurrentOutputImageDescriptionObservation> m_completedObservation;
};

// Observation-only gate for a completed output image-description information reply.
// Query state is weakly held so a late protocol callback cannot retain its owner.
[[nodiscard]] inline std::optional<WaylandCurrentOutputCapabilityQuerySnapshot>
CurrentOutputImageDescriptionInformationReply(
    const std::weak_ptr<CWaylandCurrentOutputCapabilityQueryState>& queryState,
    uint64_t outputLifetimeGeneration, uint64_t queryGeneration)
{
  const auto state = queryState.lock();
  if (!state)
    return std::nullopt;
  const auto current = state->GetSnapshot();
  if (outputLifetimeGeneration == 0 || queryGeneration == 0 ||
      current.outputGlobalName == 0 ||
      current.outputLifetimeGeneration != outputLifetimeGeneration ||
      current.queryGeneration != queryGeneration ||
      current.status != WaylandCurrentOutputCapabilityQueryStatus::READY)
    return std::nullopt;
  return current;
}

enum class WaylandColorOutputSignalAction
{
  REJECT,
  SDR_UNSET,
  POLICY_HDR_ACKNOWLEDGE,
};

[[nodiscard]] WaylandColorOutputSignalAction ClassifyWaylandColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output);

class CWaylandCurrentActivationAuthorizationState
{
public:
  [[nodiscard]] bool Publish(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization);
  void Clear();
  [[nodiscard]] std::optional<KODI::VIDEO::OutputPresentationAuthorization> GetSnapshot() const;

private:
  mutable std::mutex m_mutex;
  std::optional<KODI::VIDEO::OutputPresentationAuthorization> m_current;
};

[[nodiscard]] WaylandActivationReceiverStatus QualifyWaylandImageDescriptionAttachment(
    const WaylandActivationMailboxSnapshot& surfaceMailbox,
    const WaylandActivationMailboxSnapshot& imageDescriptionMailbox,
    const WaylandImageDescriptionPreparationOwnerSnapshot& owner,
    const WaylandCurrentOutputCapabilityQuerySnapshot& output,
    const std::optional<KODI::VIDEO::OutputPresentationAuthorization>& currentAuthorization,
    const WaylandImageDescriptionPreparationSnapshot& preparation);

struct WaylandActivationExecutionProviders
{
  std::function<WaylandActivationMailboxSnapshot()> surfaceMailbox;
  std::function<WaylandActivationMailboxSnapshot()> imageDescriptionMailbox;
  std::function<WaylandImageDescriptionPreparationOwnerSnapshot()> owner;
  std::function<WaylandCurrentOutputCapabilityQuerySnapshot()> output;
  std::function<std::optional<KODI::VIDEO::OutputPresentationAuthorization>()> currentAuthorization;

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailbox && imageDescriptionMailbox && owner && output && currentAuthorization;
  }
};

struct WaylandActivationExecutionHooks
{
  std::function<void()> claimed;
  std::function<void()> mutationBegun;
  // An owning coordinator may reject a ticket that became stale after BeginMutation but before
  // the native Wayland edge. False is terminally reconciled as a non-native mutation failure.
  std::function<bool(const WaylandActivationReceiverQualification&)> nativeEdgeEligible;
};

struct WaylandActivationExecutionResult
{
  uint64_t ticketId{0};
  WaylandActivationReceiverStatus firstQualification{WaylandActivationReceiverStatus::INVALID};
  WaylandActivationReceiverStatus secondQualification{WaylandActivationReceiverStatus::INVALID};
  WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::INVALID};
  bool nativeInvoked{false};
  bool nativeSucceeded{false};
};

[[nodiscard]] WaylandActivationExecutionResult ExecuteWaylandImageDescriptionActivation(
    const WaylandActivationExecutionProviders& providers,
    const WaylandImageDescriptionPreparationSnapshot& preparation,
    CWaylandActivationMutationTicketTracker& ticketTracker,
    bool prerequisiteReady,
    const std::function<bool()>& nativeMutation,
    const WaylandActivationExecutionHooks& hooks = {});

[[nodiscard]] std::string_view WaylandActivationMutationOutcomeName(
    WaylandActivationMutationOutcome outcome);

[[nodiscard]] std::string FormatWaylandActivationTicketDiagnostic(
    const WaylandActivationExecutionResult& execution,
    const std::optional<WaylandActivationMutationTicketSnapshot>& ticket,
    std::optional<WaylandActivationMutationOutcome> observedOutcome = std::nullopt);

void RevokeWaylandActivationExecution(
    CWaylandCurrentActivationAuthorizationState& authorizationState,
    CWaylandActivationMutationTicketTracker& ticketTracker);

[[nodiscard]] bool IsWaylandActivationAuthoritativeSuccess(
    const WaylandActivationExecutionResult& execution);

struct WaylandCurrentOutputCapabilityProtocolActions
{
  std::function<bool(const WaylandCurrentOutputCapabilityLifetimeResult& outputLifetime)>
      bindCurrentOutput;
  std::function<bool(uint64_t outputLifetimeGeneration)> queryCurrentOutput;
};

[[nodiscard]] bool RouteWaylandCurrentOutputCapabilityQuery(
    CWaylandCurrentOutputCapabilityQueryState& state,
    uint32_t outputGlobalName,
    const WaylandCurrentOutputCapabilityProtocolActions& actions);


void InstallWaylandImageDescriptionActivationRouter(
    const std::shared_ptr<CWaylandImageDescriptionPreparationPlatform>& platform,
    const std::shared_ptr<CWaylandImageDescriptionPreparationOwner>& owner,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& surfaceMailbox,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& imageDescriptionMailbox,
    const std::shared_ptr<CWaylandCurrentActivationAuthorizationState>& authorizationState,
    std::function<WaylandCurrentOutputCapabilityQuerySnapshot()> outputSnapshotProvider,
    std::shared_ptr<CWaylandActiveOutputTransactionCoordinator> coordinator = {});


[[nodiscard]] WaylandActivationMailboxSubmissionStatus SubmitWaylandSurfaceActivationMailbox(
    const std::shared_ptr<CWaylandImageDescriptionPreparationOwner>& owner,
    const std::shared_ptr<CWaylandActivationMailboxAuthorityTarget>& mailbox,
    const WaylandCurrentOutputCapabilityQuerySnapshot& output,
    const KODI::VIDEO::OutputPresentationAuthorization& authorization);

class CColorManager
{
public:
  using IdleSdrRecoverySubmitter =
      std::function<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus(
          const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>;
  using CapabilityLossHandler = std::function<void()>;
  using OutputChangeHandler = std::function<void()>;
  using ActiveOutputCommitHandler =
      std::function<void(const KODI::VIDEO::OutputPresentationAuthorization&)>;

  explicit CColorManager(CConnection& connection,
                         CapabilityLossHandler capabilityLossHandler = {},
                         OutputChangeHandler outputChangeHandler = {});
  ~CColorManager();

  void SetSurface(const wayland::surface_t& surface,
                  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity = {},
                  KODI::WINDOWING::PresentationDrawableGeneration drawable = {});
  void UpdateSurfacePresentationTarget(
      KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity,
      KODI::WINDOWING::PresentationDrawableGeneration drawable);
  [[nodiscard]] bool SetCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  [[nodiscard]] bool ReplaceCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& previous,
      const WaylandCandidateImageDescriptionIdentity& successor);
  [[nodiscard]] bool ClearCandidatePqAttachmentAuthority(
      const WaylandCandidateImageDescriptionIdentity& identity);
  void UnsetSurface();
  //! Marshals unset_image_description() on the current color-managed surface for an SDR runtime
  //! successor. Rejected while a candidate PQ attachment owns the next commit. Does not commit.
  [[nodiscard]] bool UnsetRuntimeSurfaceImageDescription(
      PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable);
  void SetVulkanRuntimeOwnsSurfaceTransaction(bool ownsSurface);
  [[nodiscard]] bool IssueVulkanOwnedSdrUnset(
      const WaylandSdrPresentationBinding& binding);
  //! Settles the reserved Vulkan-owned SDR authority transition with an exact SDR presentation
  //! whose commit carries the runtime's own attached linear SDR image description (FP16 linear
  //! storage). The candidate attachment already marshalled for that commit is the physical
  //! mutation; this never marshals unset_image_description(), which would discard it.
  [[nodiscard]] bool BindVulkanOwnedSdrDescriptionPresentation(
      const WaylandSdrPresentationBinding& binding);
  //! Diagnostic only: reason the last Vulkan-owned SDR settlement was refused, or nullptr.
  [[nodiscard]] const char* LastVulkanSdrSettlementRejection() const noexcept
  {
    return m_lastVulkanSdrSettlementRejection.load();
  }
  [[nodiscard]] bool ReconcileVulkanOwnedSdrPresentation(
      const WaylandSdrPresentationBinding& binding, bool presented);
  [[nodiscard]] bool FailVulkanOwnedSdrReservation(PresentationSurfaceIdentity surface);
  [[nodiscard]] bool HasOpenVulkanSdrReservation(
      PresentationSurfaceIdentity surface) const;
  [[nodiscard]] bool HasPendingVulkanOwnedSdrPresentation(
      PresentationSurfaceIdentity surface) const;
  [[nodiscard]] std::optional<std::pair<PresentationSurfaceIdentity,
                                        KODI::WINDOWING::PresentationDrawableGeneration>>
  GetSurfacePresentationTarget() const;

  bool SetOutput(uint32_t outputGlobalName, const wayland::output_t& output);
  bool UnsetOutput(uint32_t outputGlobalName = 0);
  [[nodiscard]] WaylandCurrentOutputCapabilityQuerySnapshot
  GetCurrentOutputCapabilityQuerySnapshot() const;
  [[nodiscard]] std::optional<WaylandCurrentOutputImageDescriptionObservation>
  GetCurrentOutputImageDescriptionObservation() const;

  bool SetHDR(const VideoPicture* videoPicture);
  bool SetColorOutputSignal(const KODI::VIDEO::VideoOutputColorState& output);
  bool IsHDRDisplay() const;
  DisplayCapabilityQuery QueryDisplayCapabilities() const;
  WaylandColorCapabilityPublication GetColorCapabilityPublication() const;
  [[nodiscard]] WaylandCandidateImageDescriptionAuthoritySnapshot
  GetCandidateImageDescriptionAuthoritySnapshot() const;
  [[nodiscard]] std::shared_ptr<CWaylandCandidateImageDescriptionOwner>
  PrepareCandidateImageDescription(
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeCandidate,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputPolicyGenerationIdentity outputPolicy,
      KODI::VIDEO::OutputImageDescriptionContract parameters,
      KODI::WINDOWING::PresentationSurfaceIdentity surface,
      KODI::WINDOWING::PresentationDrawableGeneration drawable);
  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot>
  GetActiveOutputSnapshot() const
  {
    return m_activeOutputTransactionCoordinator
               ? m_activeOutputTransactionCoordinator->GetSnapshot()
               : std::nullopt;
  }
  [[nodiscard]] bool IsImageDescriptionResourceTerminal(uint64_t preparedResourceGeneration) const
  {
    return m_activeOutputTransactionCoordinator &&
           m_activeOutputTransactionCoordinator->IsPreparedResourceTerminal(
               preparedResourceGeneration);
  }
  [[nodiscard]] bool IsGuiCompositeResourceTerminal(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource) const
  {
    return m_activeOutputTransactionCoordinator &&
           m_activeOutputTransactionCoordinator->IsGuiResourceTerminal(resource);
  }
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetPreparingResourceAuthorityTarget() const;
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetSurfaceActivationMailboxAuthorityTarget() const;
  [[nodiscard]] WaylandActivationMailboxSubmissionStatus SubmitSurfaceActivationMailbox(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization);
  [[nodiscard]] KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      bool requireGuiParticipant = false);
  [[nodiscard]] bool RetainIdleSdrRecovery(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
      uint64_t replacementQualification);
  [[nodiscard]] std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  PeekIdleSdrRecovery(uint64_t& qualification);
  [[nodiscard]] std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  TakeIdleSdrRecovery(uint64_t currentQualification);
  [[nodiscard]] std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  TakeIdleSdrRecovery(const KODI::VIDEO::CurrentOutputAuthorizationCommand& expected,
                      uint64_t currentQualification);
  [[nodiscard]] WaylandPendingOutputSuccessorStatus ValidateIdleSdrRecovery(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);
  [[nodiscard]] std::optional<
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
  ServiceIdleSdrRecovery(const IdleSdrRecoverySubmitter& submitter);
  void NotifyIdleSdrRecoveryOwnerAvailable() { m_idleSdrRecovery.OwnerAvailabilityChanged(); }
  void SetQualifiedOutputSurfaceTransitionHandler(
      QualifiedOutputSurfaceTransitionHandler handler);
  void SetActiveOutputCommitHandler(ActiveOutputCommitHandler handler);
  void SetCanonicalIdleSdrSuccessorCompletionHandler(
      std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)> handler);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus SubmitGuiCompositePreparationRequest(
      const KODI::VIDEO::GuiCompositePreparationRequest& request);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus ReportGuiCompositePreparation(
      const KODI::VIDEO::GuiCompositePreparationRequest& request,
      KODI::VIDEO::GuiCompositeBackendPreparationResult result,
      std::optional<KODI::VIDEO::GuiCompositeResourceIdentity> resource = std::nullopt);
  [[nodiscard]] std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>
  GetGuiCompositeParticipantSnapshot() const;
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  AdoptPresentedNativeGuiReplacement(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& successor,
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      bool publish)
  {
    return m_activeOutputTransactionCoordinator
               ? m_activeOutputTransactionCoordinator
                     ->AdoptPresentedNativeGuiReplacement(
                         successor, predecessor, predecessorTarget, publish)
               : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus
  WithdrawPresentedNativeGuiPredecessor(
      const KODI::VIDEO::GuiCompositeResourceIdentity& predecessor,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget,
      const KODI::VIDEO::PresentationTargetUseCorrelation& successorTarget,
      bool publish)
  {
    return m_activeOutputTransactionCoordinator
               ? m_activeOutputTransactionCoordinator
                     ->WithdrawPresentedNativeGuiPredecessor(
                         predecessor, predecessorTarget, successorTarget, publish)
               : KODI::VIDEO::GuiCompositeParticipantStatus::CLOSED;
  }

  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus BeginGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus EndGuiConsumerUse(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus CompleteGuiCompositeRetirement(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource,
      KODI::VIDEO::GuiCompositeRetirementCompletion completion);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus MarkActiveGuiCompositePhysicalUnavailable(
      const KODI::VIDEO::GuiCompositeResourceIdentity& resource);
  [[nodiscard]] KODI::VIDEO::GuiCompositeParticipantStatus RevokeGuiCompositeCandidate(
      const KODI::VIDEO::GuiCompositeParticipantCandidate& candidate);
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetImageDescriptionActivationMailboxAuthorityTarget() const;
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetActiveOutputResourceAuthorityTarget() const;
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>
  GetCleanupObligationReporterTarget() const;
  [[nodiscard]] std::shared_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationPlatform>
  GetOutputImageDescriptionPreparationPlatform() const;
  size_t ProcessOutputImageDescriptionPreparationEvents(size_t maximumEvents);
  void BeginOwnerAdmissionClose();
  [[nodiscard]] bool WaitForOwnerAdmissionQuiescence();
  [[nodiscard]] bool PrepareForOwnerAdmissionClose();

private:
#ifdef HAS_WAYLAND_COLOR_MANAGEMENT
  friend class CColorManagerTestAccess;

  struct TestHarnessTag
  {
  };
  CColorManager(CConnection& connection, TestHarnessTag);

  void UnsetSurfaceForIdentity(PresentationSurfaceIdentity surface);
  //! Terminate only a reservation owned by the exact surface lifetime being removed.
  //! This releases its mutation ticket/lease without publishing an SDR transition.
  void TerminateVulkanOwnedSdrReservationForSurface(PresentationSurfaceIdentity surface);
  //! The current output's lifetime ended (the compositor removed it from the surface or
  //! withdrew its global). A reservation qualified against that exact output lifetime can never
  //! settle; retire it exactly as a surface lifetime boundary does.
  void TerminateVulkanOwnedSdrReservationForOutput(uint64_t outputLifetimeGeneration);
  //! Shared lifetime-boundary retirement of the exact Vulkan-owned SDR reservation.
  void TerminateVulkanOwnedSdrReservation(
      const std::function<bool(const WaylandSdrUnsetOutputQualification&)>& boundaryOwns,
      const char* boundary, uint64_t boundaryGeneration);
#endif

  // Phase-12 uses Phase-9 liveness only to describe an exact unresolved
  // preparation when its ownership barrier fails. It is not an authority,
  // retry, or completion path.
  void LogPreparationQuiescenceLiveness(std::string_view stage,
                                        std::chrono::milliseconds timeout) const;
  bool QueryCurrentOutputImageDescription(uint64_t outputLifetimeGeneration);

  std::shared_ptr<CWaylandCurrentOutputCapabilityQueryState> m_currentOutputCapabilityQueryState{
      std::make_shared<CWaylandCurrentOutputCapabilityQueryState>()};
  std::shared_ptr<CWaylandCurrentActivationAuthorizationState> m_currentActivationAuthorizationState{
      std::make_shared<CWaylandCurrentActivationAuthorizationState>()};
  // Restoration owner tasks retain the same existing ticket tracker by shared lifetime; this
  // does not create a second ticket domain.
  std::shared_ptr<CWaylandActivationMutationTicketTracker> m_activationMutationTicketTracker{
      std::make_shared<CWaylandActivationMutationTicketTracker>()};
  std::shared_ptr<CWaylandActiveOutputTransactionCoordinator>
      m_activeOutputTransactionCoordinator{
          std::make_shared<CWaylandActiveOutputTransactionCoordinator>()};
  // Serializes command admission. SDR surface authority is installed only after this eligibility
  // check; HDR authority remains unarmed until the committed READY router installs its pair.
  std::mutex m_currentOutputCommandMutex;
  mutable std::mutex m_vulkanSdrTransitionMutex;
  bool m_vulkanRuntimeOwnsSurfaceTransaction{false};
  struct VulkanOwnedSdrTransition
  {
    WaylandSdrTransitionLease lease;
    std::function<WaylandSdrTransitionQualification()> currentQualification;
    uint64_t ticketId{0};
    // "unset" names the historical mutation. Since linear SDR, these record the reserved
    // transition's one physical settlement mutation: an unset, or the exact commit carrying an
    // already-marshalled linear SDR description (binding.surfaceRepresentation says which).
    bool unsetInProgress{false};
    bool unsetIssued{false};
    std::optional<WaylandSdrPresentationBinding> binding;
    // Representation most recently placed on the surface by this transition's mutation.
    WaylandSdrSurfaceRepresentation issuedRepresentation{WaylandSdrSurfaceRepresentation::UNSET};
  };
  [[nodiscard]] bool IssueVulkanOwnedSdrSettlement(const WaylandSdrPresentationBinding& binding,
                                                   bool marshalUnset);
  // Diagnostic only: why the last Vulkan-owned SDR settlement was refused. No authority.
  std::atomic<const char*> m_lastVulkanSdrSettlementRejection{nullptr};
  std::optional<VulkanOwnedSdrTransition> m_vulkanOwnedSdrTransition;
  // Exact system-neutral successor and replacement qualification retained for
  // later platform-owner service; this is scheduling state, not output authority.
  CWaylandIdleSdrRecoveryState m_idleSdrRecovery;
  QualifiedOutputSurfaceTransitionHandler m_qualifiedOutputSurfaceTransitionHandler;
  std::mutex m_activeOutputCommitMutex;
  ActiveOutputCommitHandler m_activeOutputCommitHandler;
  std::shared_ptr<CWaylandActiveOutputAuthorityTarget> m_activeOutputResourceAuthorityTarget{
      std::make_shared<CWaylandActiveOutputAuthorityTarget>(m_activeOutputTransactionCoordinator)};
  std::shared_ptr<CWaylandActiveOutputCleanupObligationReporter> m_cleanupObligationReporterTarget{
      std::make_shared<CWaylandActiveOutputCleanupObligationReporter>(m_activeOutputTransactionCoordinator)};
  // Future restoration tasks retain this shared barrier rather than CColorManager. Teardown
  // closes the coordinator first, then drains this barrier before surface destruction.
  std::shared_ptr<CWaylandActiveOutputPreNativeRestorationTaskBarrier> m_restorationTaskBarrier{
      std::make_shared<CWaylandActiveOutputPreNativeRestorationTaskBarrier>()};
  std::shared_ptr<CWaylandColorCapabilityCallbackState> m_callbackState{
      std::make_shared<CWaylandColorCapabilityCallbackState>()};
  CapabilityLossHandler m_capabilityLossHandler;
  OutputChangeHandler m_outputChangeHandler;
  std::mutex m_idleSdrCompletionMutex;
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)>
      m_idleSdrCompletionHandler;

#ifdef HAS_WAYLAND_COLOR_MANAGEMENT
  class CWaylandColorManagementSurfaceRestorationTarget;
  [[nodiscard]] bool AttachCurrentImageDescriptionOnOwnerThread(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      WaylandImageDescriptionNativeAttachment nativeAttachment);
  void ScheduleQualifiedLkgRestoration(
      const WaylandAuthoritativeActiveOutputIdentity& rejectedCandidate);
  void ScheduleQualifiedSdrTransition(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command);
  void OnColorManagerAdded(uint32_t name, wayland::proxy_t&& proxy);
  void OnColorManagerRemoved(uint32_t name);

  void SetDisplayMetadata(wayland::image_description_creator_params_v1_t& descriptionCreator,
                          const VideoPicture* videoPicture);
  void SetLightMetadata(wayland::image_description_creator_params_v1_t& descriptionCreator,
                        const VideoPicture* videoPicture);

  CConnection& m_connection;

  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>

      m_surfaceActivationMailboxAuthorityTarget{std::make_shared<

          CWaylandActivationMailboxAuthorityTarget>(

              KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX)};

  std::shared_ptr<KODI::VIDEO::IVideoAuthorityDeferredTarget>

      m_imageDescriptionActivationMailboxAuthorityTarget{std::make_shared<

          CWaylandActivationMailboxAuthorityTarget>(

              KODI::VIDEO::VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)};

  std::shared_ptr<CWaylandImageDescriptionPreparationOwner> m_preparationOwner;
  std::shared_ptr<CWaylandImageDescriptionPreparationPlatform> m_preparationPlatform;
  std::shared_ptr<CWaylandImageDescriptionOwnerExecutorAdapter> m_preparationOwnerExecutor;
  std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory> m_preparationProtocolFactory;
  std::unique_ptr<CWaylandImageDescriptionPreparationBackend> m_preparationBackend;
  std::unique_ptr<CWaylandImageDescriptionPreparationFactory> m_preparationFactory;

  std::unique_ptr<CRegistry> m_registry;
  uint32_t m_colorManagerGlobalName{0};
  uint64_t m_colorManagerBindingGeneration{0};
  wayland::color_manager_v1_t m_colorManager;
  wayland::color_management_surface_v1_t m_colorManagementSurface;
  std::shared_ptr<CWaylandColorManagementSurfaceRestorationTarget> m_restorationSurfaceTarget;
  wayland::color_management_output_v1_t m_output;
  wayland::image_description_v1_t m_outputImageDescription;
  // Expires before observer proxies are torn down; callbacks are owner-thread dispatched.
  std::shared_ptr<int> m_outputObservationLifetime{std::make_shared<int>(0)};
  // Observation-only info request; never feeds VideoColorPolicy or output authority.
  wayland::image_description_info_v1_t m_outputImageDescriptionInfo;
#endif
};

} // namespace KODI::WINDOWING::WAYLAND
