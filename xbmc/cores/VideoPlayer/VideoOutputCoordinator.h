/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "PresentationTargetCoordinator.h"
#include "VideoColorPolicy.h"
#include "VideoOutputSemanticTypes.h"
#include "VideoRenderers/RenderFrameHandle.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{

enum class OutputAuthorizationOwner
{
  PRESENTATION,
  RUNTIME_OUTPUT_REQUEST,
  SYSTEM_NEUTRAL,
};

struct OutputPresentationAuthorization
{
  OutputPresentationAuthorization() = default;
  OutputPresentationAuthorization(
      OutputAuthorizationOwner owner,
      VideoPictureIdentity identity,
      RenderFrameHandle handle,
      uint64_t rendererGeneration,
      uint64_t displayGeneration,
      uint64_t settingsGeneration,
      std::optional<PresentationTargetUseCorrelation> targetUse,
      std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest = std::nullopt)
    : owner(owner),
      identity(identity),
      handle(handle),
      rendererGeneration(rendererGeneration),
      displayGeneration(displayGeneration),
      settingsGeneration(settingsGeneration),
      targetUse(std::move(targetUse)),
      runtimeOutputRequest(std::move(runtimeOutputRequest))
  {
  }

  OutputAuthorizationOwner owner{OutputAuthorizationOwner::PRESENTATION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  std::optional<PresentationTargetUseCorrelation> targetUse;
  // Exact application output intent for non-video transitions. This is request
  // provenance, not presentation/currentness authority.
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;

  [[nodiscard]] bool IsValid() const;
};

struct PhysicalOutputSurfaceContract
{
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  uint8_t channelDepth{8};
  OutputColorRange range{OutputColorRange::FULL};
};

// Wayland set_luminances carries reference luminance in whole cd/m². Quantize
// only the wire representation; the exact floating-point GUI policy remains
// authoritative for the transform and the candidate's logical colour witness.
[[nodiscard]] inline std::optional<uint32_t> LinearSdrWireReferenceWhiteNits(
    double referenceWhiteNits) noexcept
{
  if (!std::isfinite(referenceWhiteNits) || referenceWhiteNits <= 0.0)
    return std::nullopt;
  const double rounded = std::round(referenceWhiteNits);
  if (rounded < 1.0 || rounded > static_cast<double>(std::numeric_limits<uint32_t>::max()))
    return std::nullopt;
  return static_cast<uint32_t>(rounded);
}

struct OutputImageDescriptionContract
{
  // Semantic output requirements only. Native image-description objects and their physical
  // lifetime identities are represented by preparation/resource-owner bindings, not here.
  OutputSurfaceEncoding encoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  VideoStaticHdrMetadata staticMetadata;
  // Candidate-scoped linear SDR description only. Linear pixel value 1.0 is
  // reference white. Absence preserves the established nonlinear SDR/PQ/HLG contract.
  std::optional<uint32_t> linearSdrReferenceWhiteNits{};
  // Candidate-only physical representation. The logical HDR/PQ contract
  // continues to own colour policy, metadata and processing decisions.
  bool linearHdrBt2020{false};

  [[nodiscard]] bool IsLinearHdrDescription() const noexcept
  {
    return linearHdrBt2020 && !linearSdrReferenceWhiteNits &&
           encoding == OutputSurfaceEncoding::PQ && primaries == OutputColorPrimaries::BT2020 &&
           transfer == OutputColorTransfer::PQ && range == OutputColorRange::FULL &&
           staticMetadata.IsStructurallyValid();
  }

  [[nodiscard]] bool MatchesLinearSdrReferenceWhite(double referenceWhiteNits) const noexcept
  {
    return IsLinearSdrDescription() &&
           linearSdrReferenceWhiteNits == LinearSdrWireReferenceWhiteNits(referenceWhiteNits);
  }

  [[nodiscard]] bool IsLinearSdrDescription() const noexcept
  {
    return !linearHdrBt2020 && linearSdrReferenceWhiteNits && *linearSdrReferenceWhiteNits > 0 &&
           encoding == OutputSurfaceEncoding::SDR && primaries == OutputColorPrimaries::BT709 &&
           transfer == OutputColorTransfer::SDR && range == OutputColorRange::FULL &&
           !staticMetadata.masteringDisplay && !staticMetadata.contentLight;
  }
};

enum class VideoRenderTargetFormat
{
  RGBA8,
  RGBA16_FLOAT,
  // The standalone libplacebo provider requests a floating RGBA format with
  // at least 16 bits per component. Preserve that backend-neutral precision
  // class instead of narrowing a dynamically selected format to RGBA16F.
  RGBA16_FLOAT_OR_BETTER,
};

struct VideoRenderTargetContract
{
  OutputEncoding encoding{OutputEncoding::INVALID};
  OutputColorPrimaries primaries{OutputColorPrimaries::BT709};
  OutputColorTransfer transfer{OutputColorTransfer::SDR};
  OutputColorRange range{OutputColorRange::FULL};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  HdrOutputLuminanceSource luminanceSource{HdrOutputLuminanceSource::NONE};
  uint32_t width{0};
  uint32_t height{0};
  VideoRenderTargetFormat format{VideoRenderTargetFormat::RGBA16_FLOAT};
  uint64_t executionContextGeneration{0};
};

enum class GuiCompositeEncoding
{
  SDR_DIRECT,
  SDR_IN_PQ,
  SDR_IN_HLG,
};

struct GuiCompositeContract
{
  GuiCompositeEncoding encoding{GuiCompositeEncoding::SDR_DIRECT};
  float sdrReferenceWhiteNits{0.0F};
  OutputColorRange range{OutputColorRange::FULL};
};

enum class OutputParticipantComposition
{
  VIDEO_GUI,
  GUI_ONLY,
};

struct VideoOutputContracts
{
  PhysicalOutputSurfaceContract surface;
  OutputImageDescriptionContract metadata;
  // T-specific facts. They are meaningful only when videoRenderTargetRequired is true.
  VideoRenderTargetContract target;
  GuiCompositeContract gui;
  OutputParticipantComposition participants{OutputParticipantComposition::VIDEO_GUI};
  bool videoRenderTargetRequired{true};
  // Generic output geometry/execution identity is owned by the candidate output
  // resource (G for GUI-only, T for VIDEO_GUI), never by an absent T.
  uint32_t outputWidth{0};
  uint32_t outputHeight{0};
  uint64_t executionContextGeneration{0};
};

enum class OutputContractAction
{
  NONE,
  UPDATE_IMAGE_DESCRIPTION,
  UPDATE_GUI_COMPOSITE,
  REBUILD_RENDER_TARGET,
  TRANSITION_SURFACE,
};

struct VideoOutputContractChangePlan
{
  OutputContractAction surface{OutputContractAction::NONE};
  OutputContractAction metadata{OutputContractAction::NONE};
  OutputContractAction target{OutputContractAction::NONE};
  OutputContractAction gui{OutputContractAction::NONE};
};

[[nodiscard]] bool HasSamePhysicalOutputSurfaceContract(const PhysicalOutputSurfaceContract& left,
                                                        const PhysicalOutputSurfaceContract& right);
//! A candidate's physical description may carry a linear storage representation of the same
//! logical contract (linear HDR); the logical contract never does. Compare only the logical part.
[[nodiscard]] inline OutputImageDescriptionContract LogicalOutputImageDescriptionContract(
    OutputImageDescriptionContract physical) noexcept
{
  physical.linearHdrBt2020 = false;
  return physical;
}

[[nodiscard]] bool HasSameOutputImageDescriptionContract(
    const OutputImageDescriptionContract& left, const OutputImageDescriptionContract& right);
[[nodiscard]] bool HasSameVideoRenderTargetContract(const VideoRenderTargetContract& left,
                                                    const VideoRenderTargetContract& right);
[[nodiscard]] bool HasSameGuiCompositeContract(const GuiCompositeContract& left,
                                               const GuiCompositeContract& right);
[[nodiscard]] bool HasSameVideoOutputContracts(const VideoOutputContracts& left,
                                               const VideoOutputContracts& right);
[[nodiscard]] VideoOutputContractChangePlan ClassifyVideoOutputContractChange(
    const VideoOutputContracts& active, const VideoOutputContracts& requested);
[[nodiscard]] std::optional<uint64_t> NextOutputCoordinatorGeneration(uint64_t current);

struct OutputResourceToken
{
  uint64_t generation{0};

  [[nodiscard]] bool IsValid() const { return generation != 0; }
  friend bool operator==(const OutputResourceToken&, const OutputResourceToken&) = default;
};

enum class OutputResourceRequirementState
{
  REQUIRED_NOT_READY,
  READY,
  NOT_REQUIRED,
};

// Describes one changed non-surface component during a transition. A missing token is not
// itself evidence that no resource is required: that case must be stated explicitly.
struct OutputResourceRequirement
{
  OutputResourceRequirementState state{OutputResourceRequirementState::REQUIRED_NOT_READY};
  std::optional<OutputResourceToken> token;

  [[nodiscard]] static OutputResourceRequirement RequiredNotReady() { return {}; }
  [[nodiscard]] static OutputResourceRequirement Ready(OutputResourceToken token)
  {
    return {OutputResourceRequirementState::READY, token};
  }
  [[nodiscard]] static OutputResourceRequirement NotRequired()
  {
    return {OutputResourceRequirementState::NOT_REQUIRED, std::nullopt};
  }
  [[nodiscard]] bool HasToken() const
  {
    return state == OutputResourceRequirementState::READY && token && token->IsValid();
  }
  [[nodiscard]] bool IsWellFormed() const
  {
    switch (state)
    {
      case OutputResourceRequirementState::REQUIRED_NOT_READY: return !token;
      case OutputResourceRequirementState::READY: return token && token->IsValid();
      case OutputResourceRequirementState::NOT_REQUIRED: return !token;
    }
    return false;
  }

  // Assignment from a token explicitly means READY. Assignment from nullopt/reset preserves
  // the fail-closed REQUIRED_NOT_READY default; callers must use NotRequired() deliberately.
  OutputResourceRequirement& operator=(OutputResourceToken readyToken)
  {
    *this = Ready(readyToken);
    return *this;
  }
  OutputResourceRequirement& operator=(std::nullopt_t)
  {
    *this = RequiredNotReady();
    return *this;
  }
  void reset() { *this = RequiredNotReady(); }
  [[nodiscard]] explicit operator bool() const { return HasToken(); }
  [[nodiscard]] const OutputResourceToken* operator->() const
  {
    return token ? &*token : nullptr;
  }
  bool operator==(const OutputResourceRequirement&) const = default;
};

struct OutputResourceTokens
{
  std::optional<OutputResourceToken> surface;
  OutputResourceRequirement metadata;
  OutputResourceRequirement target;
  OutputResourceRequirement gui;
  // Physical lifetime of a runtime-generation-local output graph/pool. This is independent of
  // semantic target-contract equality: a successor runtime may require a new owner while the
  // target contract itself remains unchanged. Absence means this transition does not replace
  // that physical owner; NOT_REQUIRED explicitly means the successor has no such owner.
  std::optional<OutputResourceRequirement> runtimeOutputTarget;
  bool operator==(const OutputResourceTokens&) const = default;
};

struct ActiveOutputRecord
{
  enum class PhysicalAvailability
  {
    DRAWABLE,
    PREVIOUS_SURFACE_DESTROYED,
  };

  uint64_t outputGeneration{0};
  uint64_t transitionGeneration{0};
  // Physical presentation identity is also present for an adopted startup baseline, which has
  // no transition authorization or historical request.
  std::optional<PresentationTargetUseCorrelation> targetUse;
  OutputPresentationAuthorization authorization;
  VideoOutputContracts contracts;
  OutputResourceTokens resources;
  PhysicalAvailability physicalAvailability{PhysicalAvailability::DRAWABLE};
  // Active resource-set ownership is independent of the transition that created it. Adopted
  // startup output has a valid owner identity and no transition generation/provenance.
  OutputActiveOwnerIdentity ownerIdentity;
  std::optional<OutputTransitionCorrelation> transitionProvenance;

  [[nodiscard]] bool IsDrawable() const
  {
    return physicalAvailability == PhysicalAvailability::DRAWABLE;
  }
};

enum class PendingOutputState
{
  REQUESTED,
  READY,
  ACTIVATING,
  PREVIOUS_SURFACE_DESTROYED,
  ACTIVATION_FAILED_PRESERVED,
};

enum class PreviousSurfaceDisposition
{
  NOT_PRESENT,
  PRESERVED,
  DESTROYED,
};

struct DestructiveActivationAttempt
{
  uint64_t generation{0};
  std::optional<PreviousSurfaceDisposition> previousSurface;
  std::optional<OutputResourceToken> terminalPreviousSurfaceToken;
  // Non-zero only when this irreversible attempt was admitted by an exact pre-edge plan.
  uint64_t physicalActivationPlanGeneration{0};
};

enum class OutputTransitionFailure
{
  NONE,
  UNSUPPORTED,
  STALE_PRESENTATION,
  STALE_GENERATION,
  PREREQUISITE_FAILED,
  DESTRUCTIVE_ACTIVATION_FAILED,
  RESTORATION_FAILED,
  TIMEOUT,
  CANCELLED,
  DISPLAY_LOST,
};

struct PendingOutputRecord
{
  uint64_t transitionGeneration{0};
  PendingOutputState state{PendingOutputState::REQUESTED};
  OutputPresentationAuthorization authorization;
  VideoOutputContracts contracts;
  OutputResourceTokens preparedResources;
  std::optional<DestructiveActivationAttempt> destructiveActivation;
  uint64_t deadline{0};
};

enum class OutputResourceKind
{
  SURFACE,
  METADATA,
  RENDER_TARGET,
  RUNTIME_OUTPUT_TARGET,
  GUI_COMPOSITE,
};

enum class OutputResourceCompletion
{
  TERMINAL_SUCCESS,
  TERMINAL_FAILURE,
};

enum class OutputResourceRetirementState
{
  NOT_REQUIRED,
  PENDING,
  COMPLETE,
  FAILED,
};

struct RetiringOutputResource
{
  std::optional<OutputResourceToken> token;
  OutputResourceRetirementState state{OutputResourceRetirementState::NOT_REQUIRED};
  bool operator==(const RetiringOutputResource&) const = default;
};

enum class RetiringOutputState
{
  PENDING,
  FAILED,
};

struct RetiringOutputRecord
{
  // Kept only for unpublished candidate rollback. Active-resource retirement is keyed by
  // ownerIdentity and exact resource token instead.
  uint64_t retirementGeneration{0};
  std::optional<uint64_t> outputGeneration;
  std::optional<PresentationTargetUseCorrelation> targetUse;
  RetiringOutputState state{RetiringOutputState::PENDING};
  RetiringOutputResource surface;
  RetiringOutputResource metadata;
  RetiringOutputResource target;
  RetiringOutputResource runtimeOutputTarget;
  RetiringOutputResource gui;
  OutputActiveOwnerIdentity ownerIdentity;

  [[nodiscard]] bool IsTerminallyComplete() const;
};

enum class OutputCoordinatorResultCode
{
  REQUESTED,
  REBOUND_ACTIVE,
  ADOPTED_BASELINE,
  READY,
  DESTRUCTIVE_ACTIVATION_STARTED,
  PREVIOUS_SURFACE_PRESERVED,
  PREVIOUS_SURFACE_DESTROYED,
  ACTIVATED,
  RESTORED_ACTIVE,
  ACTIVATION_FAILED_INACTIVE,
  CANCELLED_OLDER_PENDING,
  ACTIVATION_PREPARED,
  ACTIVATION_RESERVED,
  ACTIVATION_PLAN_PREPARED,
  FAILED_PRESERVED_ACTIVE,
  RESTORATION_FAILED_INACTIVE,
  RETIREMENT_UPDATED,
  RETIREMENT_COMPLETE,
  INVALID_AUTHORIZATION,
  INVALID_CONTRACT,
  INVALID_PREREQUISITES,
  NO_PENDING_TRANSITION,
  STALE_TRANSITION,
  STALE_RESOURCE_COMPLETION,
  DUPLICATE_RESOURCE_OWNERSHIP,
  GENERATION_EXHAUSTED,
  TRANSITION_IN_PROGRESS,
  ADOPTED_GUI_SDR_REPLACEMENT,
};

enum class PhysicalActivationPlanRejection
{
  NONE,
  COORDINATOR_STATE,
  RUNTIME_LINEAGE_MISMATCH,
  INVALID_RUNTIME_CONTEXT,
};

struct OutputCoordinatorGenerationState
{
  uint64_t transitionGeneration{0};
  uint64_t outputGeneration{0};
  uint64_t activationAttemptGeneration{0};
  // Opaque coordinator-owned resource identities. This sequence is separate from every native
  // resource and semantic-generation domain carried by output preparation.
  uint64_t resourceTokenGeneration{0};
  // Preserved when an observer reconstructs the logical coordinator while native owners may
  // still be reporting terminal events. A new coordinator lifetime receives a new identity.
  OutputCoordinatorLifetimeIdentity coordinatorLifetimeIdentity;
  uint64_t activeOwnerGeneration{0};
};

struct OutputCoordinatorResult
{
  constexpr OutputCoordinatorResult(
      OutputCoordinatorResultCode resultCode = OutputCoordinatorResultCode::INVALID_CONTRACT,
      uint64_t resultTransitionGeneration = 0,
      std::optional<uint64_t> resultOutputGeneration = std::nullopt,
      std::optional<uint64_t> resultCancelledTransitionGeneration = std::nullopt,
      OutputTransitionFailure resultFailure = OutputTransitionFailure::NONE,
      std::optional<uint64_t> resultActivationAttemptGeneration = std::nullopt,
      PhysicalActivationPlanRejection planRejection = PhysicalActivationPlanRejection::NONE)
    : code(resultCode),
      transitionGeneration(resultTransitionGeneration),
      outputGeneration(resultOutputGeneration),
      cancelledTransitionGeneration(resultCancelledTransitionGeneration),
      failure(resultFailure),
      activationAttemptGeneration(resultActivationAttemptGeneration),
      physicalActivationPlanRejection(planRejection)
  {
  }

  OutputCoordinatorResultCode code{OutputCoordinatorResultCode::INVALID_CONTRACT};
  uint64_t transitionGeneration{0};
  std::optional<uint64_t> outputGeneration;
  std::optional<uint64_t> cancelledTransitionGeneration;
  OutputTransitionFailure failure{OutputTransitionFailure::NONE};
  std::optional<uint64_t> activationAttemptGeneration;
  std::optional<OutputTransitionCorrelation> correlation;
  PhysicalActivationPlanRejection physicalActivationPlanRejection{
      PhysicalActivationPlanRejection::NONE};
};

struct OutputCoordinatorActivationTicket
{
  uint64_t value{};
  uint64_t transitionGeneration{};
  uint64_t outputGeneration{};
  std::optional<uint64_t> activationAttemptGeneration;
  std::optional<OutputResourceToken> surfaceToken;
  OutputActiveOwnerIdentity successorOwnerIdentity;
  // Exact pre-irreversible lineage. Zero is retained for legacy/non-physical coordinator
  // activations which do not cross the platform destructive-activation boundary.
  uint64_t physicalActivationPlanGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return value != 0 && transitionGeneration != 0 && outputGeneration != 0 &&
           successorOwnerIdentity.IsValid();
  }
  friend bool operator==(const OutputCoordinatorActivationTicket&,
                         const OutputCoordinatorActivationTicket&) = default;
};

//! Exact prepared coordinator state consumed when a post-execution physical activation is
//! abandoned. It preserves the recorded previous-surface disposition for replacement recovery.
struct OutputCoordinatorActivationAbandonmentTicket
{
  OutputTransitionCorrelation correlation;
  OutputCoordinatorActivationTicket activation;
  DestructiveActivationAttempt destructive;
  OutputResourceTokens preparedResources;
  // Same-surface execution successors have no destructive attempt. Seal the
  // still-physical predecessor instead of inventing a destroyed-surface fact.
  OutputActiveOwnerIdentity preservedOwner;
  std::optional<OutputResourceToken> preservedSurface;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return correlation.IsValid() && activation.IsValid() &&
           activation.transitionGeneration == correlation.transitionGeneration &&
           ((destructive.generation != 0 && !preservedOwner.IsValid() && !preservedSurface) ||
            (destructive.generation == 0 && !activation.activationAttemptGeneration &&
             !activation.surfaceToken && preservedOwner.IsValid() && preservedSurface &&
             preservedSurface->IsValid() && activation.physicalActivationPlanGeneration != 0));
  }
};

//! Runtime identities supplied by the runtime owner when the coordinator captures a physical
//! activation plan. These are provenance only; they do not grant execution or presentation
//! authority.
struct PhysicalActivationRuntimeIdentity
{
  OutputOwnerInstanceIdentity owner;
  uint64_t runtimeGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return owner.IsValid() && runtimeGeneration != 0;
  }
  friend bool operator==(const PhysicalActivationRuntimeIdentity&,
                         const PhysicalActivationRuntimeIdentity&) = default;
};

struct PhysicalActivationPlanContext
{
  std::optional<PhysicalActivationRuntimeIdentity> predecessorRuntime;
  std::optional<PhysicalActivationRuntimeIdentity> candidateRuntime;
};

//! Exact, revocable coordinator intent prepared before a physical output transition can destroy
//! its predecessor. This is not a reservation and makes no physical/currentness claim.
struct PhysicalActivationPlan
{
  uint64_t generation{};
  OutputTransitionCorrelation correlation;
  uint64_t requestGeneration{};
  uint64_t predecessorOutputGeneration{};
  OutputActiveOwnerIdentity predecessorOwnerIdentity;
  std::optional<OutputResourceToken> predecessorSurfaceToken;
  std::optional<PresentationTargetUseCorrelation> predecessorTargetUse;
  std::optional<PresentationTargetUseCorrelation> candidateTargetUse;
  uint64_t predecessorRuntimeGeneration{};
  uint64_t candidateRuntimeGeneration{};
  std::optional<PhysicalActivationRuntimeIdentity> predecessorRuntimeIdentity;
  std::optional<PhysicalActivationRuntimeIdentity> candidateRuntimeIdentity;
  std::optional<OutputResourceRequirement> candidateRuntimeOutputTarget;
  VideoOutputContracts predecessorContracts;
  VideoOutputContracts candidateContracts;
  bool destructiveActivationRequired{};
  PreviousSurfaceDisposition expectedDisposition{PreviousSurfaceDisposition::NOT_PRESENT};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return generation != 0 && correlation.IsValid();
  }

  friend bool operator==(const PhysicalActivationPlan& left,
                         const PhysicalActivationPlan& right)
  {
    const auto sameRequirement = [](const auto& a, const auto& b)
    {
      if (a.has_value() != b.has_value())
        return false;
      return !a || (a->state == b->state && a->token == b->token);
    };
    return left.generation == right.generation && left.correlation == right.correlation &&
           left.requestGeneration == right.requestGeneration &&
           left.predecessorOutputGeneration == right.predecessorOutputGeneration &&
           left.predecessorOwnerIdentity == right.predecessorOwnerIdentity &&
           left.predecessorSurfaceToken == right.predecessorSurfaceToken &&
           left.predecessorTargetUse == right.predecessorTargetUse &&
           left.candidateTargetUse == right.candidateTargetUse &&
           left.predecessorRuntimeGeneration == right.predecessorRuntimeGeneration &&
           left.candidateRuntimeGeneration == right.candidateRuntimeGeneration &&
           left.predecessorRuntimeIdentity == right.predecessorRuntimeIdentity &&
           left.candidateRuntimeIdentity == right.candidateRuntimeIdentity &&
           sameRequirement(left.candidateRuntimeOutputTarget,
                           right.candidateRuntimeOutputTarget) &&
           HasSameVideoOutputContracts(left.predecessorContracts, right.predecessorContracts) &&
           HasSameVideoOutputContracts(left.candidateContracts, right.candidateContracts) &&
           left.destructiveActivationRequired == right.destructiveActivationRequired &&
           left.expectedDisposition == right.expectedDisposition;
  }
};

class VideoOutputCoordinator
{
public:
  explicit VideoOutputCoordinator(OutputCoordinatorGenerationState generations = {});

  [[nodiscard]] const std::optional<ActiveOutputRecord>& GetActive() const { return m_active; }
  [[nodiscard]] const std::optional<PhysicalActivationPlan>& GetPhysicalActivationPlan() const
  {
    return m_physicalActivationPlan;
  }
  // Raw coordinator inspection. Live video, GUI, and output consumers must use
  // GetDrawableActive() so destroyed physical surfaces cannot be selected.
  [[nodiscard]] const ActiveOutputRecord* GetDrawableActive() const
  {
    return m_active && m_active->IsDrawable() && m_active->resources.surface &&
                   m_active->resources.surface->IsValid()
               ? &*m_active
               : nullptr;
  }
  [[nodiscard]] const std::optional<PendingOutputRecord>& GetPending() const { return m_pending; }
  [[nodiscard]] const std::vector<RetiringOutputRecord>& GetRetiring() const { return m_retiring; }
  [[nodiscard]] std::optional<OutputResourceToken> AllocateResourceToken();
  [[nodiscard]] std::optional<OutputActiveOwnerIdentity> AllocateActiveOwnerIdentity();
  [[nodiscard]] OutputCoordinatorGenerationState GenerationState() const
  {
    return {m_transitionGeneration, m_outputGeneration, m_activationAttemptGeneration,
            m_resourceTokenGeneration, m_coordinatorLifetimeIdentity, m_activeOwnerGeneration};
  }
  [[nodiscard]] OutputCoordinatorLifetimeIdentity LifetimeIdentity() const
  {
    return m_coordinatorLifetimeIdentity;
  }
  [[nodiscard]] std::optional<OutputTransitionCorrelation> Correlate(
      uint64_t transitionGeneration) const;
  [[nodiscard]] bool HasPreparedActivation() const noexcept
  {
    return m_preparedActivation.has_value();
  }
  [[nodiscard]] PresentationTargetRetirementEvidenceState
  ObservePresentationTargetOutputRetirement(
      const PresentationTargetUseCorrelation& target) const;

  [[nodiscard]] OutputCoordinatorResult Request(
      const OutputPresentationAuthorization& authorization,
      const VideoOutputContracts& contracts,
      uint64_t deadline,
      bool forceSuccessor = false);
  //! Installs an already-authoritative physical output as the initial active record. This is
  //! adoption only: it allocates no transition and performs no platform activation.
  [[nodiscard]] OutputCoordinatorResult AdoptExistingOutputBaseline(
      PresentationTargetUseCorrelation targetUse,
      const VideoOutputContracts& contracts,
      const OutputResourceTokens& resources);
  // Semantic mirror of an already-PRESENTED GUI-only SDR PTA replacement. The exact
  // predecessor may be an SDR GUI baseline or a PQ VIDEO_GUI output; all predecessor
  // resource bindings are retained in normal retirement. Unlike startup adoption this
  // preserves the old active output in normal retirement.
  [[nodiscard]] OutputCoordinatorResult ReplacePresentedGuiSdrBaseline(
      PresentationTargetUseCorrelation predecessor,
      PresentationTargetUseCorrelation successor,
      const VideoOutputContracts& contracts,
      const OutputResourceTokens& resources);
  //! Geometry-only sibling of the same GUI SDR baseline handoff. The predecessor and successor
  //! target identities must match except for a different drawable generation.
  [[nodiscard]] OutputCoordinatorResult ReplacePresentedGuiGeometryBaseline(
      PresentationTargetUseCorrelation predecessor,
      PresentationTargetUseCorrelation successor,
      const VideoOutputContracts& contracts,
      const OutputResourceTokens& resources);
  //! Consumes only the discarded GUI-only SDR request already fulfilled by an exact
  //! physically presented C4 baseline. Never revokes an activatable or different request.
  [[nodiscard]] bool CompleteSupersededGuiSdrPending(
      OutputTransitionCorrelation correlation,
      PresentationTargetUseCorrelation presentedTarget) noexcept;
  //! Cancel only unpublished transition state while retaining the exact drawable active tuple and
  //! existing retiring resources. Used for logical requalification, not physical invalidation.
  [[nodiscard]] bool RequalifyActive() noexcept;
  //! Final-window-shutdown only: withdraw this exact current physical output into normal
  //! resource retirement without inventing a successor or rewriting resource tokens.
  [[nodiscard]] OutputCoordinatorResult BeginFinalShutdownRetirement(
      OutputActiveOwnerIdentity ownerIdentity);
  [[nodiscard]] OutputCoordinatorResult MarkReady(uint64_t transitionGeneration,
                                                  const OutputResourceTokens& prerequisites);
  [[nodiscard]] OutputCoordinatorResult BindRuntimeOutputTarget(
      uint64_t transitionGeneration, OutputResourceRequirement requirement);
  //! Rebind a cancelled candidate after this exact destructive surface attempt. The pending
  //! transition remains non-drawable; this only replaces its unpublished resource prerequisites.
  [[nodiscard]] OutputCoordinatorResult ReplaceCancelledRuntimeCandidate(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      const OutputResourceTokens& prerequisites);
  //! Withdraw READY resources of an unpublished runtime candidate. Opaque token values remain
  //! consumed; the pending transition returns to REQUESTED so a different staged owner can bind.
  [[nodiscard]] bool DiscardPreparedRuntimeCandidate(
      uint64_t transitionGeneration,
      std::optional<OutputResourceToken> runtimeOutputTargetToken) noexcept;
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivation(uint64_t transitionGeneration);
  [[nodiscard]] OutputCoordinatorResult PreparePhysicalActivationPlan(
      OutputTransitionCorrelation correlation,
      PhysicalActivationPlan& plan,
      PhysicalActivationPlanContext context = {});
  [[nodiscard]] bool IsPhysicalActivationPlanCurrent(
      const PhysicalActivationPlan& plan) const noexcept;
  // Diagnostic mirror of IsPhysicalActivationPlanCurrent(): first failing predicate, or "CURRENT".
  [[nodiscard]] const char* PhysicalActivationPlanStaleReason(
      const PhysicalActivationPlan& plan) const noexcept;
  [[nodiscard]] bool RevokePhysicalActivationPlan(
      const PhysicalActivationPlan& plan) noexcept;
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivation(
      const PhysicalActivationPlan& plan);
  //! Abort only an activation attempt whose predecessor-surface disposition has not been recorded.
  [[nodiscard]] bool AbortDestructiveActivationBeforeDisposition(
      uint64_t transitionGeneration, uint64_t activationAttemptGeneration) noexcept;
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      const PhysicalActivationPlan& plan,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] OutputCoordinatorResult Activate(
      uint64_t transitionGeneration,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration = std::nullopt);
  [[nodiscard]] OutputCoordinatorResult PrepareActivation(
      uint64_t transitionGeneration,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      OutputCoordinatorActivationTicket& ticket);
  [[nodiscard]] OutputCoordinatorResult PrepareActivation(
      const PhysicalActivationPlan& plan,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      OutputCoordinatorActivationTicket& ticket);
  [[nodiscard]] bool IsActivationTicketCurrent(
      OutputCoordinatorActivationTicket ticket) const noexcept;
  void CommitActivation(OutputCoordinatorActivationTicket ticket) noexcept;
  void CancelActivation(OutputCoordinatorActivationTicket ticket) noexcept;
  [[nodiscard]] std::optional<OutputCoordinatorActivationAbandonmentTicket>
  PrepareActivationAbandonment(OutputCoordinatorActivationTicket activation,
                               OutputTransitionCorrelation correlation) const noexcept;
  [[nodiscard]] bool IsActivationAbandonmentCurrent(
      const OutputCoordinatorActivationAbandonmentTicket& ticket) const noexcept;
  //! No-fail half of the prepared abandonment transaction. Keeps the pending transition and
  //! DESTROYED predecessor disposition, but withdraws all candidate resources and its activation.
  void CommitActivationAbandonmentAfterValidation(
      const OutputCoordinatorActivationAbandonmentTicket& ticket) noexcept;
  [[nodiscard]] OutputCoordinatorResult FailPending(uint64_t transitionGeneration,
                                                    OutputTransitionFailure failure);
  [[nodiscard]] OutputCoordinatorResult FailDestructiveActivation(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      OutputTransitionFailure failure);
  [[nodiscard]] OutputCoordinatorResult RestoreActive(uint64_t transitionGeneration,
                                                      uint64_t activationAttemptGeneration,
                                                      OutputResourceToken restoredSurfaceToken);
  [[nodiscard]] OutputCoordinatorResult FailRestoration(uint64_t transitionGeneration,
                                                        uint64_t activationAttemptGeneration);
  [[nodiscard]] OutputCoordinatorResult CompleteRetiringResource(
      uint64_t retirementGeneration,
      OutputResourceKind kind,
      uint64_t resourceGeneration,
      OutputResourceCompletion completion);
  [[nodiscard]] OutputCoordinatorResult CompleteRetiringResource(
      OutputActiveOwnerIdentity ownerIdentity,
      OutputResourceKind kind,
      uint64_t resourceGeneration,
      OutputResourceCompletion completion);
  [[nodiscard]] bool HasDuplicateResourceOwnership() const;

private:
  friend class VideoOutputAuthority;
  friend class VideoOutputAuthorityTestAccess;

  [[nodiscard]] OutputCoordinatorResult ReplacePresentedGuiBaseline(
      PresentationTargetUseCorrelation predecessor,
      PresentationTargetUseCorrelation successor,
      const VideoOutputContracts& contracts,
      const OutputResourceTokens& resources,
      bool geometryOnly);

  // Called only after the transition-service commit gate has validated the prepared ticket and
  // excluded coordinator mutation. The retiring vector capacity is reserved during preparation.
  void CommitActivationAfterValidation() noexcept;

  [[nodiscard]] std::optional<uint64_t> AllocateTransitionGeneration();
  [[nodiscard]] std::optional<uint64_t> AllocateOutputGeneration();
  [[nodiscard]] std::optional<uint64_t> AllocateActivationAttemptGeneration();
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivationInternal(
      uint64_t transitionGeneration, uint64_t physicalActivationPlanGeneration);
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDispositionInternal(
      uint64_t transitionGeneration,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition,
      uint64_t physicalActivationPlanGeneration);
  [[nodiscard]] OutputCoordinatorResult PrepareActivationInternal(
      uint64_t transitionGeneration,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      uint64_t physicalActivationPlanGeneration,
      OutputCoordinatorActivationTicket& ticket);
  void RetireResources(uint64_t retirementGeneration,
                       const OutputResourceTokens& resources,
                       std::optional<uint64_t> outputGeneration,
                       std::optional<PresentationTargetUseCorrelation> targetUse = std::nullopt,
                       OutputActiveOwnerIdentity ownerIdentity = {});
  void CancelPendingForReplacement();

  struct PreparedActivation
  {
    OutputCoordinatorActivationTicket ticket;
    ActiveOutputRecord active;
    std::optional<RetiringOutputRecord> retiring;
  };

  std::optional<ActiveOutputRecord> m_active;
  std::optional<PendingOutputRecord> m_pending;
  std::vector<RetiringOutputRecord> m_retiring;
  std::optional<PreparedActivation> m_preparedActivation;
  std::optional<PhysicalActivationPlan> m_physicalActivationPlan;
  uint64_t m_transitionGeneration{0};
  uint64_t m_outputGeneration{0};
  uint64_t m_activationAttemptGeneration{0};
  uint64_t m_resourceTokenGeneration{0};
  uint64_t m_activeOwnerGeneration{0};
  uint64_t m_activationTicketGeneration{0};
  uint64_t m_physicalActivationPlanGeneration{0};
  OutputCoordinatorLifetimeIdentity m_coordinatorLifetimeIdentity;
};

} // namespace KODI::VIDEO
