#pragma once

#include "VulkanNativeRuntimeBuilder.h"
#include "VulkanRuntimeExecutionAuthority.h"
#include "VulkanRuntimeGenerationState.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanRuntimeGenerationControllerTestAccess;
}

//! Target-role proof for a fresh replacement of a terminalized same-drawable candidate.
//! The caller must also prove ownership of the quiescent physical predecessor.
[[nodiscard]] inline bool HasExactClosedSameDrawableRecoveryTargets(
    const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& targets) noexcept
{
  using namespace KODI::VIDEO;
  return targets.active && targets.preparing && targets.terminal && !targets.retiring &&
         targets.active->IsStructurallyValid() && targets.preparing->IsStructurallyValid() &&
         targets.terminal->IsStructurallyValid() &&
         targets.active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
         targets.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
         targets.terminal->lifecycle == PresentationTargetLifecycle::TERMINAL &&
         targets.active->useAdmission == PresentationTargetUseAdmission::CLOSED &&
         targets.preparing->useAdmission == PresentationTargetUseAdmission::CLOSED &&
         targets.terminal->useAdmission == PresentationTargetUseAdmission::CLOSED &&
         targets.active->identity == targets.preparing->identity &&
         targets.terminal->identity == targets.preparing->identity &&
         targets.active->generation.value < targets.terminal->generation.value &&
         targets.terminal->generation.value < targets.preparing->generation.value;
}

enum class CandidatePublicationReadiness
{
  READY,
  WAITING,
  FAILED,
};

//! Readiness of prerequisites required before constructing a successor beside
//! an active runtime. WAITING is not a candidate-build failure: the active
//! runtime remains authoritative and BuildCandidate() must not be called.
enum class CandidateBuildReadiness
{
  READY,
  WAITING,
  FAILED,
};

//! Cross-thread observation that the owner accepted an environment-only successor recipe while
//! an exact active runtime remains usable. This is retry evidence only; it carries no execution,
//! target-use, activation, or presentation authority.
struct VulkanRuntimePendingEnvironmentTransitionObservation
{
  KODI::VIDEO::OutputEnvironmentSnapshot desiredEnvironment;
  VulkanNativeOutputPolicySnapshot outputPolicy;
  KODI::WINDOWING::RuntimeOutputRequest runtimeOutputRequest;
  KODI::WINDOWING::RuntimeOutputRequest activeRuntimeOutputRequest;
  KODI::VIDEO::OutputOwnerInstanceIdentity activeOwner;
  uint64_t activeRuntimeGeneration{};
  KODI::VIDEO::OutputEnvironmentIdentity activeEnvironment;
  KODI::VIDEO::PresentationTargetGeneration activeTargetGeneration;
  KODI::VIDEO::PresentationTargetIdentity activeTargetIdentity;
  uint64_t recipeRevision{};
};

//! Result of progressing the resources retained by a superseded runtime.
//! OWNER_ADMISSION_CLOSED is permanent for that owner-executor lifetime and must not be treated
//! as a retryable wait.
enum class VulkanRuntimeRetiredResourcesProgress
{
  COMPLETE,
  PENDING,
  OWNER_UNAVAILABLE,
  OWNER_ADMISSION_CLOSED,
  FAILED,
};

enum class VulkanRuntimeShutdownWaitStatus
{
  COMPLETE,
  NO_PENDING_TASKS,
  OWNER_UNAVAILABLE,
  OWNER_ADMISSION_CLOSED,
  WOULD_DEADLOCK,
};

enum class VulkanRuntimePresentationArmState
{
  NOT_REQUIRED,
  HELD_FOR_CORRELATION,
  ARMED,
};

enum class VulkanRuntimeExecutionHandoffResult
{
  HANDED_OFF,
  ALREADY_CURRENT,
  REJECTED_CONTROLLER_STATE,
  REJECTED_CANDIDATE_REQUEST,
  REJECTED_CANDIDATE_SCOPE,
  REJECTED_CANDIDATE_ARM,
  REJECTED_RECIPE_REVISION,
  REJECTED_RECIPE_REQUEST,
  REJECTED_CANDIDATE_RESOURCES,
  REJECTED_CANDIDATE_PREPARATION,
  REJECTED_PREDECESSOR_ROUTE,
  STALE,
};

struct VulkanRuntimeStagedPreparationObservation
{
  VulkanVideoOutputPreparationIntent intent;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidateOwner;
  uint64_t candidateRuntimeGeneration{};
  std::optional<VulkanRuntimeRealizationKey> realizationKey;
  VulkanRuntimePresentationArmState armState{VulkanRuntimePresentationArmState::NOT_REQUIRED};
};

struct VulkanRuntimeStagedOutputRequestObservation
{
  KODI::WINDOWING::RuntimeOutputRequest request;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidateOwner;
  uint64_t candidateRuntimeGeneration{};
  std::optional<VulkanRuntimeRealizationKey> realizationKey;
  VulkanRuntimePresentationArmState armState{VulkanRuntimePresentationArmState::NOT_REQUIRED};
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> presentationCorrelation;
  std::optional<KODI::VIDEO::RuntimeOutputCandidateScope> candidateScope;
  struct SigtQualification
  {
    uint64_t requestGeneration{};
    KODI::VIDEO::PresentationTargetGeneration presentationGeneration;
    KODI::VIDEO::PresentationTargetIdentity presentationIdentity;
    uint64_t imageDescriptionResourceGeneration{};
    uint64_t guiTargetPoolGeneration{};
    uint64_t executionContextGeneration{};
    bool surfaceQualified{};
    bool imageDescriptionQualified{};
    bool guiQualified{};
    enum class VideoRenderTargetRequirement
    {
      REQUIRED,
      NOT_REQUIRED,
    } videoRenderTarget{VideoRenderTargetRequirement::REQUIRED};
    std::optional<KODI::VIDEO::VideoOutputPreparationCandidateScope::NativeLinearSdrWitness>
        nativeLinearSdr{};
    //! FP16 linear storage of the logical PQ output (its PQ description is ext_linear).
    bool nativeLinearHdr{false};

    [[nodiscard]] bool IsValidFor(
        const KODI::WINDOWING::RuntimeOutputRequest& outputRequest) const noexcept
    {
      const bool imageDescriptionRequirementMatches =
          outputRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR
              ? imageDescriptionResourceGeneration != 0
              : outputRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR
                    ? imageDescriptionResourceGeneration == 0
                    : false;
      const bool linearWitnessValid = (!nativeLinearSdr ||
          (outputRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
           presentationIdentity.output.range == KODI::VIDEO::OutputColorRange::FULL &&
           nativeLinearSdr->IsValid())) &&
          (!nativeLinearHdr ||
           (outputRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR && !nativeLinearSdr &&
            presentationIdentity.output.range == KODI::VIDEO::OutputColorRange::FULL));
      return outputRequest.IsValid() && linearWitnessValid &&
             requestGeneration == outputRequest.generation &&
             outputRequest.participants ==
                 KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
             presentationGeneration.IsValid() && presentationIdentity.IsValid() &&
             imageDescriptionRequirementMatches && guiTargetPoolGeneration != 0 &&
             executionContextGeneration != 0 && surfaceQualified &&
             imageDescriptionQualified && guiQualified &&
             videoRenderTarget == VideoRenderTargetRequirement::NOT_REQUIRED;
    }
  };
  std::optional<SigtQualification> sigtQualification;
};

//! Exact VIDEO_GUI qualification facts sealed for a later compositor-confirmed activation.
//! The composed source witnesses qualification; presentation admission separately selects and
//! seals the actual source/ticket/output in a RenderManager permit and native attempt.
//! This carries qualification only; it is not an independent presentation or currentness authority.
struct VulkanVideoOutputCandidateOutputIdentity
{
  ::VideoPictureIdentity source;
  KODI::VIDEO::VideoPresentationWorkTicket workTicket;
  VulkanOutputTargetHandle target;
  uint64_t completionTimelineValue{};
  uint64_t outputTransformGeneration{};
  uint64_t publicationGeneration{};
  // Zero means the encoding has no swapchain-realization dependency (PQ). For SDR this
  // distinguishes the non-presentable pre-realization qualification image from the exact image
  // recomposed against the candidate's realized swapchain.
  uint64_t realizationGeneration{};
  std::optional<KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity>
      retentionLeaseIdentity;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return source.IsPresentationAdmissible() && workTicket.IsValid() &&
           workTicket.source == source && target.IsValid() && completionTimelineValue != 0 &&
           outputTransformGeneration != 0;
  }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  AsPresentationOutputIdentity() const noexcept
  {
    if (!IsValid())
      return std::nullopt;
    KODI::VIDEO::VideoPresentationOutputIdentity identity{
        workTicket.identity, source, publicationGeneration, target.poolGeneration,
        static_cast<uint64_t>(target.slot), target.slotGeneration, target.targetGeneration,
        target.imageGeneration, target.executionContext.contextGeneration,
        workTicket.runtimeOwnerIdentity, workTicket.runtimeGeneration,
        fieldOutputOperation, completionTimelineValue, outputTransformGeneration};
    return identity.IsValid() ? std::optional{identity} : std::nullopt;
  }
  friend bool operator==(const VulkanVideoOutputCandidateOutputIdentity&,
                         const VulkanVideoOutputCandidateOutputIdentity&) = default;
};

struct VulkanVideoOutputCandidatePreparation
{
  KODI::VIDEO::VideoOutputPreparationCandidateScope scope;
  KODI::VIDEO::VideoOutputAdapterPreparation preparation;
  KODI::VIDEO::OutputTransitionCorrelation correlation;
  std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization> frameAuthorization;
  ::VideoPictureIdentity composedVideoSourceIdentity;
  VulkanVideoOutputCandidateOutputIdentity outputIdentity;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return Validate(true);
  }

  //! Read-only preflight before the owner seals the PQ retention lease.
  //! This is not an activation or presentation authorization.
  [[nodiscard]] bool IsValidForReversiblePreflight() const noexcept
  {
    return Validate(false);
  }

private:
  [[nodiscard]] bool Validate(bool requireRetentionLease) const noexcept
  {
    using namespace KODI::VIDEO;
    const auto domain = ExpectedVideoGuiDomainContract(scope);
    const bool exactFrameAuthorization =
        frameAuthorization && frameAuthorization->IsValid() &&
        HasSameCandidateOutputEnvironment(frameAuthorization->candidateScope, scope) &&
        frameAuthorization->frameIdentity.epoch == scope.sourceIdentity.epoch &&
        frameAuthorization->frameIdentity.timelineGeneration ==
            scope.sourceIdentity.timelineGeneration &&
        frameAuthorization->candidateScope.sourceIdentity.sequence <=
            scope.sourceIdentity.sequence &&
        frameAuthorization->candidateScope.intentGeneration <= scope.intentGeneration;
    const bool exactComposedSource = frameAuthorization &&
        composedVideoSourceIdentity.IsPresentationAdmissible() &&
        composedVideoSourceIdentity == frameAuthorization->frameIdentity &&
        composedVideoSourceIdentity.epoch == scope.sourceIdentity.epoch &&
        composedVideoSourceIdentity.timelineGeneration ==
            scope.sourceIdentity.timelineGeneration &&
        frameAuthorization->candidateScope.sourceIdentity.sequence <=
            scope.sourceIdentity.sequence;
    const bool exactOutput = frameAuthorization && outputIdentity.IsValid() &&
        outputIdentity.source == composedVideoSourceIdentity &&
        outputIdentity.workTicket.source == composedVideoSourceIdentity &&
        outputIdentity.workTicket.handle == frameAuthorization->frameHandle &&
        outputIdentity.workTicket.runtimeOwnerIdentity == scope.runtimeCandidateOwner.value &&
        outputIdentity.workTicket.runtimeGeneration == scope.runtimeGeneration &&
        outputIdentity.workTicket.presentationTargetGeneration ==
            scope.presentationGeneration.value &&
        outputIdentity.workTicket.presentationTargetIdentity == scope.presentationIdentity &&
        outputIdentity.target.executionContext.contextGeneration ==
            scope.executionContextGeneration;
    const bool exactRetentionLease = domain &&
        (domain->surfaceEncoding == OutputSurfaceEncoding::PQ
             ? (outputIdentity.retentionLeaseIdentity
                    ? outputIdentity.retentionLeaseIdentity->IsValid() &&
                          outputIdentity.retentionLeaseIdentity->authorityGeneration ==
                              outputIdentity.workTicket.identity.authorityGeneration
                    : !requireRetentionLease)
             : !outputIdentity.retentionLeaseIdentity);
    const bool exactSurface =
        domain && preparation.surface.generation != 0 &&
        preparation.surface.encoding == domain->surfaceEncoding &&
        preparation.surface.channelDepth == domain->surfaceChannelDepth &&
        preparation.surface.range == scope.presentationIdentity.output.range;
    const bool exactMetadata =
        domain && preparation.metadata.generation != 0 &&
        preparation.metadata.encoding == domain->surfaceEncoding &&
        preparation.metadata.primaries == domain->primaries &&
        preparation.metadata.transfer == domain->transfer &&
        preparation.metadata.range == scope.presentationIdentity.output.range &&
        preparation.metadata.preparedResourceGeneration ==
            scope.imageDescriptionResourceGeneration &&
        preparation.metadata.kind == domain->metadataKind &&
        (domain->imageDescriptionResourceRequired ||
         (scope.gamescopeWsiHdr10.has_value()
              ? (preparation.metadata.staticMetadata == OutputPreparationSupport::SUPPORTED &&
                 preparation.metadata.nativeHlg == OutputPreparationSupport::UNSUPPORTED)
              : (preparation.metadata.staticMetadata == OutputPreparationSupport::UNSUPPORTED &&
                 preparation.metadata.nativeHlg == OutputPreparationSupport::UNSUPPORTED)));
    const bool exactTarget =
        domain && preparation.target.generation != 0 &&
        preparation.target.executionContextGeneration == scope.executionContextGeneration &&
        preparation.target.encoding == domain->targetEncoding &&
        preparation.target.range == scope.presentationIdentity.output.range &&
        preparation.target.allocationWidth != 0 && preparation.target.allocationHeight != 0 &&
        (domain->surfaceEncoding == OutputSurfaceEncoding::PQ
             ? (preparation.target.format == VideoRenderTargetFormat::RGBA16_FLOAT ||
                preparation.target.format == VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER)
             : (preparation.target.format == VideoRenderTargetFormat::RGBA8 ||
                preparation.target.format == VideoRenderTargetFormat::RGBA16_FLOAT ||
                preparation.target.format == VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER));
    const bool exactGui =
        domain && preparation.gui.generation != 0 &&
        preparation.gui.encoding == domain->guiEncoding &&
        preparation.gui.sdrReferenceWhiteNits > 0.0F &&
        (!scope.nativeLinearSdr ||
         scope.nativeLinearSdr->MatchesReferenceWhite(preparation.gui.sdrReferenceWhiteNits)) &&
        preparation.gui.range == scope.presentationIdentity.output.range &&
        preparation.gui.preparedResourceGeneration != 0;
    return scope.IsValid() && correlation.IsValid() && exactFrameAuthorization &&
           exactComposedSource && exactOutput && exactRetentionLease && exactSurface &&
           exactMetadata && exactTarget && exactGui;
  }

public:
  friend bool operator==(const VulkanVideoOutputCandidatePreparation& left,
                         const VulkanVideoOutputCandidatePreparation& right) noexcept
  {
    const auto& a = left.preparation;
    const auto& b = right.preparation;
    return left.scope == right.scope && left.correlation == right.correlation &&
           left.frameAuthorization == right.frameAuthorization &&
           left.composedVideoSourceIdentity == right.composedVideoSourceIdentity &&
           left.outputIdentity == right.outputIdentity &&
           a.surface.generation == b.surface.generation &&
           a.surface.encoding == b.surface.encoding &&
           a.surface.channelDepth == b.surface.channelDepth &&
           a.surface.range == b.surface.range && a.surface.nativeHlg == b.surface.nativeHlg &&
           a.metadata.generation == b.metadata.generation &&
           a.metadata.encoding == b.metadata.encoding &&
           a.metadata.primaries == b.metadata.primaries &&
           a.metadata.transfer == b.metadata.transfer && a.metadata.range == b.metadata.range &&
           a.metadata.staticMetadata == b.metadata.staticMetadata &&
           a.metadata.nativeHlg == b.metadata.nativeHlg &&
           a.metadata.preparedResourceGeneration == b.metadata.preparedResourceGeneration &&
           a.metadata.kind == b.metadata.kind && a.target.generation == b.target.generation &&
           a.target.executionContextGeneration == b.target.executionContextGeneration &&
           a.target.encoding == b.target.encoding && a.target.range == b.target.range &&
           a.target.allocationWidth == b.target.allocationWidth &&
           a.target.allocationHeight == b.target.allocationHeight && a.target.format == b.target.format &&
           a.target.nativeHlg == b.target.nativeHlg && a.gui.generation == b.gui.generation &&
           a.gui.encoding == b.gui.encoding &&
           a.gui.sdrReferenceWhiteNits == b.gui.sdrReferenceWhiteNits &&
           a.gui.range == b.gui.range && a.gui.nativeHlg == b.gui.nativeHlg &&
           a.gui.preparedResourceGeneration == b.gui.preparedResourceGeneration;
  }
};

//! A sealed T cannot be silently advanced to a newer completed source. A strictly newer
//! completed picture on the same epoch/timeline is evidence that the *current* completed
//! output can no longer satisfy T; the owner must retire/recreate the candidate instead.
//! This comparison alone carries no retirement or presentation authority.
[[nodiscard]] inline bool IsSealedCandidateVideoFrameOvertaken(
    const ::VideoPictureIdentity& authorized,
    const ::VideoPictureIdentity& completed) noexcept
{
  return authorized.IsPresentationAdmissible() && completed.IsPresentationAdmissible() &&
         authorized.epoch == completed.epoch &&
         authorized.timelineGeneration == completed.timelineGeneration &&
         completed.sequence > authorized.sequence;
}

//! Immutable source/request/output provenance for one VIDEO_GUI physical activation attempt.
struct VulkanVideoOutputActivationAuthority
{
  VulkanVideoOutputPreparationIntent intent;
  VulkanVideoOutputCandidatePreparation candidatePreparation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    using namespace KODI::VIDEO;
    const auto& scope = candidatePreparation.scope;
    const auto domain = ExpectedVideoGuiDomainContract(scope);
    if (!intent.IsValid() || !candidatePreparation.IsValid() ||
        scope.sourceIdentity.epoch != intent.sourceIdentity.epoch ||
        scope.sourceIdentity.sequence != intent.sourceIdentity.sequence ||
        scope.sourceIdentity.timelineGeneration != intent.sourceIdentity.timelineGeneration ||
        scope.intentGeneration != intent.intentGeneration ||
        scope.rendererGeneration != intent.rendererPolicyGeneration ||
        scope.displayGeneration != intent.displayPolicyGeneration ||
        scope.settingsGeneration != intent.settingsPolicyGeneration ||
        scope.presentationGeneration != intent.presentationTargetGeneration ||
        scope.presentationIdentity != intent.presentationTargetIdentity ||
        scope.outputPolicy.authorityIdentity != intent.outputPolicyAuthorityIdentity ||
        scope.outputPolicy.generation != intent.outputPolicyGeneration ||
        scope.desiredOutputState.encoding != intent.desiredOutputState.encoding ||
        scope.desiredOutputState.mode != intent.desiredOutputState.mode ||
        scope.desiredOutputState.renderTarget.mode != intent.desiredOutputState.renderTarget.mode ||
        scope.desiredOutputState.renderTarget.peakLuminanceNits !=
            intent.desiredOutputState.renderTarget.peakLuminanceNits ||
        scope.desiredOutputState.renderTarget.luminanceSource !=
            intent.desiredOutputState.renderTarget.luminanceSource ||
        !domain || !intent.outputImageDescription ||
        intent.outputImageDescription->encoding != scope.presentationIdentity.output.surfaceEncoding ||
        intent.outputImageDescription->primaries != scope.presentationIdentity.output.primaries ||
        intent.outputImageDescription->transfer != scope.presentationIdentity.output.transfer ||
        intent.outputImageDescription->range != scope.presentationIdentity.output.range ||
        candidatePreparation.preparation.metadata.encoding !=
            intent.outputImageDescription->encoding ||
        candidatePreparation.preparation.metadata.primaries !=
            intent.outputImageDescription->primaries ||
        candidatePreparation.preparation.metadata.transfer !=
            intent.outputImageDescription->transfer ||
        candidatePreparation.preparation.metadata.range != intent.outputImageDescription->range)
      return false;

    if (!intent.outputProcessingIntent)
      return true;

    const auto& processing = *intent.outputProcessingIntent;
    const auto& requirement = processing.sourceRequirement;
    const auto expectedDomain =
        domain->surfaceEncoding == OutputSurfaceEncoding::PQ
            ? KODI::WINDOWING::RuntimeOutputDomain::HDR
            : KODI::WINDOWING::RuntimeOutputDomain::SDR;
    return processing.IsValid() && processing.applicationRequest.IsValid() &&
           processing.applicationRequest.domain == expectedDomain &&
           processing.applicationRequest.participants ==
               KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
           requirement.sourceEpoch == intent.sourceIdentity.epoch &&
           requirement.sourceSequence == intent.sourceIdentity.sequence &&
           requirement.timelineGeneration == intent.sourceIdentity.timelineGeneration &&
           requirement.rendererLifecycleGeneration == intent.rendererLifecycleGeneration &&
           requirement.rendererExecutionGeneration == intent.rendererExecutionGeneration &&
           requirement.rendererPolicyGeneration == intent.rendererPolicyGeneration &&
           requirement.displayPolicyGeneration == intent.displayPolicyGeneration &&
           requirement.settingsPolicyGeneration == intent.settingsPolicyGeneration &&
           processing.outputEnvironment == scope.outputEnvironment &&
           processing.outputRange == scope.presentationIdentity.output.range &&
           processing.guiReferenceWhiteNits == candidatePreparation.preparation.gui.sdrReferenceWhiteNits;
  }

  friend bool operator==(const VulkanVideoOutputActivationAuthority& left,
                         const VulkanVideoOutputActivationAuthority& right) noexcept
  {
    return left.intent == right.intent && left.candidatePreparation == right.candidatePreparation;
  }
};

//! Platform and render-system effects required by the production generation transaction.
//! Implementations supply authorities; they do not own or mirror generation policy.
class VulkanRuntimeGenerationHost
{
public:
  //! Exact owner-thread state that can make a coordinator activation plan newly admissible.
  //! It is a retry key over existing authorities, not a second generation/authority.
  using OutputActivationProgressIdentity = std::array<uint64_t, 40>;
  struct HostActivationTicket
  {
    uint64_t value{};
    VulkanRuntimeBundle* candidate{};
    std::optional<KODI::VIDEO::PresentationTargetActivationTicket> presentation;

    [[nodiscard]] bool IsValid() const noexcept { return value != 0 && candidate != nullptr; }
    friend bool operator==(const HostActivationTicket&, const HostActivationTicket&) = default;
  };

  struct OutputActivationPreparationTicket
  {
    KODI::VIDEO::OutputTransitionCorrelation correlation;
    KODI::VIDEO::PhysicalActivationPlan physicalActivationPlan;
    int physicalPlanPreflightResult{-1};
    int physicalPlanPreflightRejection{-1};
    bool deferralBegun{};
    bool destructiveAttemptBegun{};
    bool previousSurfaceDestructionPerformed{};
    bool previousSurfaceDestroyed{};
    std::optional<uint64_t> activationAttemptGeneration;
    std::optional<KODI::VIDEO::OutputResourceToken> candidateSurfaceToken;
    std::optional<VulkanVideoOutputCandidatePreparation> videoOutputPreparation;

    [[nodiscard]] bool IsValid() const noexcept { return correlation.IsValid(); }
  };

  enum class FirstPresentationCancellationResult
  {
    CANCELLED,
    PRESENTED_WON,
    DISCARDED_WON,
    UNRESOLVED,
  };

  enum class OutputActivationPreparation
  {
    NOT_REQUIRED,
    READY,
    WAITING,
    WAITING_FOR_PREDECESSOR,
    FAILED,
  };

  virtual ~VulkanRuntimeGenerationHost() = default;
  [[nodiscard]] virtual std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept = 0;
  //! Read-only platform authority view for bounded staging diagnostics. This never grants or
  //! changes physical-presentation ownership.
  [[nodiscard]] virtual KODI::VIDEO::PresentationTargetCoordinatorSnapshot
  ObservePresentationTargets() const
  {
    return {};
  }
  //! Progress platform-owned state before BeginRender takes its freshness snapshot.
  virtual void ProgressRuntimeStateBeforeRender() noexcept {}
  //! Owner-sequence observation of an admitted compositor-native display mutation.
  //! No new activation may start while that mutation is being reconciled.
  [[nodiscard]] virtual bool NativeDisplayMutationInProgress() const noexcept { return false; }
  //! Terminal video withdrawal is independent of the published colour environment.
  [[nodiscard]] virtual bool IsTerminalVideoActivationWithdrawal(
      KODI::VIDEO::OutputTransitionCorrelation) noexcept
  {
    return false;
  }
  //! The native Wayland owner must re-probe this exact PREPARING candidate
  //! at irreversible commit. The earlier SDR PRESENTED receipt may establish
  //! surface/output association, but can never authorize successor frames.
  [[nodiscard]] virtual std::optional<VulkanGamescopePqAuthorityCandidate>
  RefreshGamescopePqAuthorityForCommit(
      const VulkanRuntimeBundle&, const VulkanRuntimeBundle*, bool) noexcept
  {
    return std::nullopt;
  }
  //! Revalidates the exact generic output candidate and its existing coordinator correlation
  //! immediately before GUI-only ARM. This grants no physical presentation currentness.
  [[nodiscard]] virtual bool IsRuntimeOutputCandidateArmCurrent(
      const KODI::VIDEO::RuntimeOutputCandidateScope&,
      KODI::VIDEO::OutputTransitionCorrelation) noexcept
  {
    return false;
  }
  //! Revalidates the exact coordinator transaction for a collector-owned SDR VIDEO_GUI
  //! successor. This grants only the controller's correlation arm; it does not bind output
  //! resources, make the coordinator READY, or authorize presentation.
  [[nodiscard]] virtual bool IsSdrVideoGuiCandidateCorrelationCurrent(
      const VulkanRuntimeBundle&,
      const KODI::WINDOWING::RuntimeOutputRequest&,
      KODI::VIDEO::OutputTransitionCorrelation) noexcept
  {
    return false;
  }
  //! Confirms that the current RenderManager frame already has exact candidate execution
  //! authority. This is used only to admit the render pass that produces the candidate's first
  //! completed target; it does not authorize composition or native presentation.
  [[nodiscard]] virtual bool IsExactPqGeometryCandidateFrameCurrent(
      const VulkanRuntimeBundle&,
      const VulkanVideoOutputPreparationIntent&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual VulkanNativeRuntimeBuilderResult BuildCandidate(
      const VulkanNativeRuntimeRecipe& recipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      VulkanRuntimeBundle* predecessor) noexcept = 0;
  //! Reconcile platform-owned target nomination before an ordinary replacement build.
  //! False defers construction; this grants neither execution nor presentation authority.
  [[nodiscard]] virtual bool EnsureReplacementPresentationTarget(
      const VulkanNativeRuntimeRecipe&, const VulkanNativeRuntimeSnapshot&,
      const VulkanRuntimeBundle*) noexcept
  {
    return true;
  }
  //! Retry the platform's existing exact GUI geometry supersession after consumed
  //! DISCARDED feedback and independently observed native resource terminality.
  [[nodiscard]] virtual bool RetryDiscardedGuiGeometrySupersession(
      const VulkanNativeRuntimeSnapshot&) noexcept
  {
    return false;
  }
  //! A capability query: true only when candidate-local preparation can coexist with
  //! this active runtime without changing any current presentation/resource authority.
  [[nodiscard]] virtual bool CanPrepareSuccessorWhileActive(
      const VulkanRuntimeBundle& active,
      const VulkanNativeRuntimeRecipe& desired,
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept
  {
    return false;
  }

  //! Query prerequisites that must exist before BuildCandidate() may mutate
  //! candidate-local or shared preparation state. This is separate from
  //! CanPrepareSuccessorWhileActive(), which only establishes that preparation
  //! may coexist with the active runtime.
  [[nodiscard]] virtual CandidateBuildReadiness EvaluateCandidateBuildReadiness(
      const VulkanRuntimeBundle&,
      const VulkanNativeRuntimeRecipe&,
      const VulkanNativeRuntimeSnapshot&) noexcept
  {
    return CandidateBuildReadiness::READY;
  }
  //! Read-only proof of generation-level revocation of the exact retained candidate work.
  //! Ordinary scheduler advancement does not establish this condition.
  [[nodiscard]] virtual bool HasRevokedCandidateVideoWorkAuthority(
      const VulkanRuntimeBundle&) noexcept
  {
    return false;
  }

  //! Read-only proof that the CURRENT completed VIDEO_GUI output has advanced beyond the
  //! candidate's immutable, correlated T on the same timeline. The host must check the
  //! candidate runtime, target, output environment and current coordinator correlation.
  //! False includes insufficient evidence and a still-fulfillable exact T. The controller
  //! alone owns revocation and resource retirement; this query must not mutate them.
  [[nodiscard]] virtual bool IsSealedCandidateVideoOutputOvertaken(
      const VulkanRuntimeBundle&,
      KODI::VIDEO::OutputTransitionCorrelation) noexcept
  {
    return false;
  }

  //! Retire only the exact PREPARING target owned by a failed candidate intent. A false result
  //! means an existing activation owner still prevents cancellation and must be rechecked later.
  [[nodiscard]] virtual bool CancelFailedVideoOutputPreparation(
      const VulkanVideoOutputPreparationIntent&) noexcept
  {
    return true;
  }

  //! Test/platform seam for presentation capability changes. Production defaults to the
  //! immutable candidate's own preparation facts.
  [[nodiscard]] virtual VulkanRuntimePresentationEligibility PresentationEligibility(
      const VulkanRuntimeBundle& candidate) const noexcept
  {
    return candidate.PresentationEligibility();
  }
  //! Reserve candidate-owned coordinator bindings only after snapshot freshness is proven.
  [[nodiscard]] virtual CandidatePublicationReadiness PrepareCandidatePublication(
      VulkanRuntimeBundle&) noexcept
  {
    return CandidatePublicationReadiness::READY;
  }
  //! Release unpublished candidate bindings after any later host/controller failure.
  virtual void CancelCandidatePublication(VulkanRuntimeBundle&) noexcept {}
  //! Revoke scheduler references to a drained, unpresented candidate before the
  //! execution-lifetime barrier. This does not complete physical retirement.
  virtual void RetireRevokedCandidateFrames(const VulkanRuntimeBundle&) noexcept {}
  //! Exact pre-submit PQ VIDEO_GUI geometry supersession. The host invalidates the queued
  //! description completion and cancels only the matching coordinator reservation/correlation.
  [[nodiscard]] virtual bool CancelUnsubmittedPqVideoGuiGeometryCandidate(
      VulkanRuntimeBundle&,
      const VulkanVideoOutputActivationAuthority&,
      const KODI::VIDEO::OutputActivationTransaction&) noexcept
  {
    return false;
  }
  //! Called only after the superseded candidate runtime and all external owners are terminal.
  //! The host then replaces the exact PREPARING PTA target and requalifies the immutable PQ
  //! preparation intent against the latest drawable.
  [[nodiscard]] virtual bool CompletePqVideoGuiGeometrySupersession(
      const KODI::VIDEO::PresentationTargetActivationTicket&,
      const KODI::VIDEO::PresentationTargetInstance&,
      const KODI::VIDEO::PresentationTargetIdentity&,
      const std::optional<KODI::VIDEO::OutputTransitionCorrelation>&,
      const char** rejectionReason = nullptr) noexcept
  {
    return false;
  }
  //! Release only the terminal, exact activation. No successor identity is required.
  [[nodiscard]] virtual bool ReleaseRetiredPqVideoGuiActivation(
      const KODI::VIDEO::PresentationTargetActivationTicket&,
      KODI::VIDEO::OutputTransitionCorrelation,
      bool /*shutdown*/) noexcept
  {
    return false;
  }
  //! Wake the application owner after exact candidate cancellation has been queued. This is a
  //! notification only; progression remains on the owner thread and revalidates current state.
  virtual void WakeApplicationOwnerForPqVideoGuiGeometrySupersession(
      KODI::VIDEO::PhysicalActivationRuntimeIdentity,
      KODI::VIDEO::OutputTransitionCorrelation) noexcept
  {
  }
  [[nodiscard]] virtual std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle&) noexcept = 0;
  virtual void CommitHostActivation(HostActivationTicket) noexcept = 0;
  virtual void CancelHostActivation(HostActivationTicket) noexcept = 0;
  [[nodiscard]] virtual bool IsHostActivationCurrent(HostActivationTicket) const noexcept
  {
    return true;
  }
  [[nodiscard]] virtual OutputActivationPreparation PrepareOutputActivation(
      VulkanRuntimeBundle& candidate,
      VulkanRuntimeBundle* predecessor,
      OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputActivationTransaction& reservation) noexcept
  {
    reservation = {};
    preparation = {};
    return candidate.OutputTransitionProvenance()
               ? OutputActivationPreparation::FAILED
               : OutputActivationPreparation::NOT_REQUIRED;
  }
  //! Reversible coordinator-plan preflight. It must not close predecessor use admission, alter
  //! PTA, or begin WSI work. The controller runs this before withdrawing predecessor execution.
  [[nodiscard]] virtual bool PreparePhysicalActivationPlan(
      VulkanRuntimeBundle&,
      VulkanRuntimeBundle*,
      OutputActivationPreparationTicket&) noexcept
  {
    return true;
  }
  [[nodiscard]] virtual OutputActivationProgressIdentity OutputActivationProgressState() const
      noexcept
  {
    return {};
  }
  //! True while the existing physical-output coordinator has a live transaction that can
  //! legitimately prevent an otherwise desired successor from being staged.
  [[nodiscard]] virtual bool HasPendingOutputTransition() const noexcept { return false; }
  [[nodiscard]] virtual KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputActivationTransaction&,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept
  {
    return commitHostAndRuntime && commitHostAndRuntime(commitContext)
               ? KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED
               : KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  }
  virtual void CancelOutputActivation(
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::OutputActivationTransaction& reservation) noexcept
  {
  }
  virtual void CancelOutputActivationTransaction(
      const OutputActivationPreparationTicket& preparation,
      const KODI::VIDEO::OutputActivationTransaction& reservation) noexcept
  {
    if (preparation.IsValid())
      CancelOutputActivation(preparation.correlation, reservation);
  }
  //! Release transaction-wide mailbox deferral only after coordinator reservation and candidate
  //! owner cleanup have both completed.
  virtual void FinishOutputActivationCancellation(
      const OutputActivationPreparationTicket&) noexcept
  {
  }
  virtual void OutputActivationCommitted(
      VulkanRuntimeBundle* predecessor,
      VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const HostActivationTicket& hostTicket) noexcept
  {
  }
  //! Some physical-output hosts must publish the candidate as execution-current while retaining
  //! coordinator/PTA promotion until authoritative first-presentation feedback. The default
  //! preserves legacy host behavior; Wayland Vulkan opts into the split explicitly.
  [[nodiscard]] virtual bool DefersPhysicalActivationPromotion() const noexcept { return false; }
  [[nodiscard]] virtual KODI::VIDEO::OutputActivationCommitGateResult PublishOutputExecution(
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      KODI::VIDEO::OutputActivationCommitFunction publishExecution,
      void* publishContext) noexcept
  {
    return CommitOutputActivation(reservation, publishExecution, publishContext);
  }
  virtual void OutputExecutionPublished(
      VulkanRuntimeBundle* predecessor,
      VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const HostActivationTicket& hostTicket,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>& runtimeOutputScope)
      noexcept
  {
    OutputActivationCommitted(predecessor, candidate, reservation, hostTicket);
  }
  //! Consume the exact, already-sealed activation reservation after its first presentation is
  //! proven by compositor feedback. The implementation must not discover a newer candidate.
  [[nodiscard]] virtual bool CommitPresentedOutputActivation(
      VulkanRuntimeBundle&,
      VulkanRuntimeBundle*,
      const KODI::VIDEO::OutputActivationTransaction&,
      const HostActivationTicket&,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>&,
      const std::optional<VulkanVideoOutputActivationAuthority>&) noexcept
  {
    return false;
  }
  //! Initial no-predecessor presentation consumes only its exact PTA ticket and immutable
  //! runtime/native realization proof. It does not fabricate a coordinator transition.
  [[nodiscard]] virtual bool CommitPresentedInitialOutputActivation(
      VulkanRuntimeBundle&,
      const HostActivationTicket&,
      const VulkanRuntimeRealizationKey&,
      const VulkanWaylandPresentationTargetIdentity&,
      const VulkanLogicalCompositionPreparation&) noexcept
  {
    return false;
  }
  //! Commit an uncorrelated GUI_ONLY SDR successor only after its own PRESENTED feedback.
  //! The exact retained SDR GUI or PQ VIDEO_GUI predecessor and shared native surface are
  //! required; this method cannot be used for a cross-surface or initial activation.
  [[nodiscard]] virtual bool CommitPresentedGuiOnlySdrReplacement(
      VulkanRuntimeBundle&,
      VulkanRuntimeBundle&,
      const HostActivationTicket&,
      const KODI::VIDEO::PresentationTargetInstance&,
      const VulkanRuntimeRealizationKey&,
      const VulkanWaylandPresentationTargetIdentity&,
      const VulkanWaylandPresentationTargetIdentity&,
      const VulkanLogicalCompositionPreparation&) noexcept
  {
    return false;
  }
  //! Commit an uncorrelated GUI_ONLY SDR geometry successor only after its own PRESENTED
  //! feedback. The full target/output identity must match except for a new drawable, and the
  //! exact ACTIVE predecessor remains retained until this commit.
  [[nodiscard]] virtual bool CommitPresentedGuiOnlyGeometryReplacement(
      VulkanRuntimeBundle&,
      VulkanRuntimeBundle&,
      const HostActivationTicket&,
      const KODI::VIDEO::PresentationTargetInstance&,
      const VulkanRuntimeRealizationKey&,
      const VulkanWaylandPresentationTargetIdentity&,
      const VulkanWaylandPresentationTargetIdentity&,
      const VulkanLogicalCompositionPreparation&) noexcept
  {
    return false;
  }
  //! Abandon only the pending physical activation after execution publication. Execution-current
  //! history and the last proven predecessor remain truthful; implementations consume the exact
  //! sealed coordinator/PTA/owner authorities in one prepared transaction.
  [[nodiscard]] virtual KODI::VIDEO::OutputActivationCommitGateResult
  AbandonPostExecutionPhysicalActivation(
      VulkanRuntimeBundle&,
      const KODI::VIDEO::OutputActivationTransaction&,
      const HostActivationTicket&,
      const std::optional<KODI::VIDEO::RuntimeOutputCandidateScope>&) noexcept
  {
    return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
  }
  //! Resolves the race on the exact native feedback association. A terminal callback that won
  //! remains authoritative; UNRESOLVED means no abandonment mutation is permitted yet.
  [[nodiscard]] virtual FirstPresentationCancellationResult
  CancelFirstPresentationFeedback(uint64_t, uint64_t) noexcept
  {
    return FirstPresentationCancellationResult::UNRESOLVED;
  }
  [[nodiscard]] virtual bool IsPresentationActivationCurrent(
      const KODI::VIDEO::PresentationTargetActivationTicket&) const noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool IsOutputActivationTransactionCurrent(
      const KODI::VIDEO::OutputActivationTransaction&) const noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool RetiredRuntimeResourcesTerminal(
      const VulkanRuntimeBundle& runtime) const noexcept
  {
    return !runtime.OutputTransitionProvenance().has_value();
  }
  //! Presentation roles may outlive the runtime-current role. Return true while this exact bundle
  //! backs an ACTIVE or RETIRING target; the controller retains it until the conductor makes the
  //! target terminal.
  [[nodiscard]] virtual bool RuntimeRequiredByPresentationAuthority(
      const VulkanRuntimeBundle&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool ProgressRetiredRuntimeResources(
      VulkanRuntimeBundle& runtime) noexcept
  {
    return true;
  }
  //! Typed companion preserves owner-task admission outcomes. Existing hosts that only implement
  //! the boolean hook retain their historical COMPLETE/PENDING behavior.
  [[nodiscard]] virtual VulkanRuntimeRetiredResourcesProgress
  ProgressRetiredRuntimeResourcesWithStatus(VulkanRuntimeBundle& runtime) noexcept
  {
    return ProgressRetiredRuntimeResources(runtime)
               ? VulkanRuntimeRetiredResourcesProgress::COMPLETE
               : VulkanRuntimeRetiredResourcesProgress::PENDING;
  }
  //! Wait only when a concrete owner task is outstanding; the default host has no such authority.
  [[nodiscard]] virtual VulkanRuntimeShutdownWaitStatus
  WaitForFinalShutdownOwnerTasks() noexcept
  {
    return VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS;
  }
  //! Used only after exact Foundation completion became unprovable. The host establishes final
  //! device authority while producers are stopped, then terminalizes a bundle without claiming
  //! ordinary runtime or Foundation quiescence.
  [[nodiscard]] virtual bool AuthorizeFinalShutdownRuntime(
      VulkanRuntimeBundle&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool HasFinalShutdownAuthority(
      const VulkanRuntimeBundle&) const noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool FinalizeRuntimeForFinalShutdown(
      VulkanRuntimeBundle&) noexcept
  {
    return false;
  }
  [[nodiscard]] virtual bool RetireSupersededRuntime(VulkanRuntimeBundle& runtime) noexcept
  {
    if (!Retire(runtime))
      return false;
    Detach(runtime);
    return true;
  }
  [[nodiscard]] virtual bool Attach(VulkanRuntimeBundle& runtime) noexcept = 0;
  [[nodiscard]] virtual bool Activate(VulkanRuntimeBundle& runtime) noexcept = 0;
  //! Called only after the runtime generation is the controller's successfully published active
  //! generation. This is notification, not an independent runtime activation authority.
  virtual void RuntimePublished(VulkanRuntimeBundle&) noexcept {}
  //! Exact active execution authority was withdrawn by the generation controller.
  virtual void RuntimeExecutionWithdrawn(
      const VulkanRuntimeExecutionAuthority::RecordHandle&) noexcept
  {
  }
  [[nodiscard]] virtual bool Retire(VulkanRuntimeBundle& runtime) noexcept = 0;
  virtual void Detach(VulkanRuntimeBundle& runtime) noexcept = 0;
  [[nodiscard]] virtual bool BeginBaseRender() noexcept = 0;
};

enum class VulkanRuntimeGenerationProgress
{
  CURRENT,
  WAITING,
  //! Required Wayland owner work cannot be admitted for this executor lifetime. Ownership remains
  //! retained; this is a shutdown-order failure, not a condition that Progress() can retry.
  OWNER_ADMISSION_CLOSED,
  UNAVAILABLE,
  SHUTDOWN,
};

//! Production-used, bounded side-effect transaction for native runtime generations.
class VulkanRuntimeGenerationController final
{
public:
  enum class ActivationTransactionPhase
  {
    PREPARING,
    RESERVED,
    COMMITTING,
    COMMITTED,
    CANCELLED,
    IRREVERSIBLE_FAILED,
  };

  //! Durable exact authority prepared for a later one-shot first presentation. It grants no
  //! ordinary presentation permission and is not physical-current proof.
  enum class PredecessorBackingDisposition
  {
    NO_PREDECESSOR,
    PRESERVED,
    DESTRUCTIVELY_RETIRED,
  };

  //! Exact proof that a successor runtime uses the predecessor's still-live Vulkan surface
  //! domain while owning a distinct Wayland swapchain/presentation target. The shared native
  //! backing is not the predecessor swapchain: each full target identity names its own
  //! swapchain and presentation generation.
  struct PreservedPredecessorBackingEvidence
  {
    KODI::VIDEO::PhysicalActivationRuntimeIdentity predecessorRuntime;
    KODI::VIDEO::PhysicalActivationRuntimeIdentity successorRuntime;
    VulkanWaylandPresentationTargetIdentity predecessorNativeTarget;
    VulkanWaylandPresentationTargetIdentity successorNativeTarget;
    KODI::WINDOWING::PresentationSurfaceIdentity sharedSurface;
    bool sharedSurfaceDomain{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return predecessorRuntime.IsValid() && successorRuntime.IsValid() &&
             predecessorRuntime != successorRuntime && predecessorNativeTarget.IsValid() &&
             successorNativeTarget.IsValid() && sharedSurface.IsValid() && sharedSurfaceDomain &&
             predecessorNativeTarget.surface == sharedSurface &&
             successorNativeTarget.surface == sharedSurface &&
             predecessorNativeTarget.executionContext == successorNativeTarget.executionContext &&
             predecessorNativeTarget.swapchainGeneration !=
                 successorNativeTarget.swapchainGeneration;
    }

    friend bool operator==(const PreservedPredecessorBackingEvidence&,
                           const PreservedPredecessorBackingEvidence&) = default;
  };

  enum class FirstPresentationProvenance
  {
    TRANSITION,
    INITIAL_NO_PREDECESSOR,
    // No video/coordinator transition exists after playback stops, but an exact
    // ACTIVE SDR or PQ predecessor still owns the surface. This is never INITIAL.
    GUI_ONLY_SDR_REPLACEMENT,
    // Same SDR output contract on a new native drawable, backed by the exact
    // retained ACTIVE predecessor until this successor is PRESENTED.
    GUI_ONLY_GEOMETRY_REPLACEMENT,
  };

  struct FirstPresentationAuthority
  {
    // Candidate/target activation authority, not source-selection or native-issue authority.
    // videoOutputActivationAuthority retains the original qualification witness; advancing the
    // scheduler does not bind a different frame here or mutate this sealed candidate record.
    FirstPresentationProvenance provenance{FirstPresentationProvenance::TRANSITION};
    uint64_t feedbackProvenanceIdentity{};
    KODI::VIDEO::PhysicalActivationPlan plan;
    KODI::VIDEO::OutputActivationTransaction reservation;
    VulkanRuntimeGenerationHost::HostActivationTicket hostTicket;
    KODI::VIDEO::PhysicalActivationRuntimeIdentity candidateRuntime;
    KODI::VIDEO::PresentationTargetInstance candidateTarget;
    std::optional<KODI::VIDEO::PresentationTargetInstance> predecessorTarget;
    std::optional<KODI::VIDEO::RuntimeOutputCandidateScope> runtimeOutputCandidateScope;
    std::optional<VulkanVideoOutputActivationAuthority> videoOutputActivationAuthority;
    std::optional<VulkanRuntimeRealizationKey> initialRealization;
    std::optional<VulkanWaylandPresentationTargetIdentity> initialNativeTarget;
    std::optional<VulkanLogicalCompositionPreparation> initialCompositionPreparation;
    PredecessorBackingDisposition predecessorBacking{PredecessorBackingDisposition::NO_PREDECESSOR};
    std::optional<VulkanWaylandPresentationTargetIdentity> predecessorRetiredTarget;
    std::optional<PreservedPredecessorBackingEvidence> preservedPredecessorBacking;

    [[nodiscard]] bool IsValid() const noexcept
    {
      if (provenance == FirstPresentationProvenance::INITIAL_NO_PREDECESSOR)
      {
        return feedbackProvenanceIdentity != 0 && hostTicket.IsValid() &&
               hostTicket.presentation && hostTicket.presentation->IsValid() &&
               !hostTicket.presentation->reaffirmsActive &&
               !hostTicket.presentation->expectedActive && candidateRuntime.IsValid() &&
               candidateTarget.IsStructurallyValid() &&
               candidateTarget.lifecycle ==
                   KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
               candidateTarget.useAdmission ==
                   KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
               candidateTarget.generation == hostTicket.presentation->generation &&
               candidateTarget.identity == hostTicket.presentation->identity &&
               !predecessorTarget && !runtimeOutputCandidateScope &&
               !videoOutputActivationAuthority &&
               predecessorBacking == PredecessorBackingDisposition::NO_PREDECESSOR &&
               !predecessorRetiredTarget && !preservedPredecessorBacking && !plan.IsValid() &&
               !reservation.IsValid() &&
               initialRealization && initialRealization->IsValid() &&
               initialRealization->surface == candidateTarget.identity.surface &&
               // RealizationKey::presentation belongs to PresentationGeometry's allocator;
               // the candidate/PTA generation is independently validated by the exact native
               // target identity below. Shared physical surface/drawable identity binds them.
               initialRealization->drawable == candidateTarget.identity.drawable &&
               initialNativeTarget && initialNativeTarget->IsValid() &&
               initialNativeTarget->presentationGeneration == candidateTarget.generation.value &&
               initialNativeTarget->surface == candidateTarget.identity.surface &&
               initialNativeTarget->drawable == candidateTarget.identity.drawable &&
               initialCompositionPreparation && initialCompositionPreparation->IsValid() &&
               initialCompositionPreparation->executionContext ==
                   initialNativeTarget->executionContext;
      }

      if (provenance == FirstPresentationProvenance::GUI_ONLY_SDR_REPLACEMENT)
      {
        // The successor is always GUI-only SDR. Its exact physical predecessor may be either
        // an existing SDR GUI baseline or a PQ VIDEO_GUI runtime. No output coordinator
        // correlation is invented for this uncorrelated GUI-only successor.
        const bool predecessorOutputValid =
            predecessorTarget &&
            ((predecessorTarget->identity.output.surfaceEncoding ==
                  KODI::VIDEO::OutputSurfaceEncoding::SDR &&
              predecessorTarget->identity.output.targetEncoding ==
                  KODI::VIDEO::OutputEncoding::SDR_BT709) ||
             (predecessorTarget->identity.output.surfaceEncoding ==
                  KODI::VIDEO::OutputSurfaceEncoding::PQ &&
              predecessorTarget->identity.output.targetEncoding ==
                  KODI::VIDEO::OutputEncoding::PQ_BT2020));
        return feedbackProvenanceIdentity != 0 && hostTicket.IsValid() &&
               hostTicket.presentation && hostTicket.presentation->IsValid() &&
               !hostTicket.presentation->reaffirmsActive &&
               hostTicket.presentation->expectedActive && candidateRuntime.IsValid() &&
               candidateTarget.IsStructurallyValid() &&
               candidateTarget.lifecycle ==
                   KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
               candidateTarget.useAdmission ==
                   KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
               candidateTarget.generation == hostTicket.presentation->generation &&
               candidateTarget.identity == hostTicket.presentation->identity &&
               candidateTarget.identity.output.surfaceEncoding ==
                   KODI::VIDEO::OutputSurfaceEncoding::SDR &&
               candidateTarget.identity.output.targetEncoding ==
                   KODI::VIDEO::OutputEncoding::SDR_BT709 &&
               predecessorTarget && predecessorTarget->IsStructurallyValid() &&
               predecessorTarget->lifecycle ==
                   KODI::VIDEO::PresentationTargetLifecycle::ACTIVE &&
               predecessorTarget->useAdmission ==
                   KODI::VIDEO::PresentationTargetUseAdmission::CLOSED &&
               predecessorTarget->generation == *hostTicket.presentation->expectedActive &&
               predecessorOutputValid &&
               predecessorTarget->identity.surface == candidateTarget.identity.surface &&
               predecessorTarget->identity.drawable == candidateTarget.identity.drawable &&
               predecessorTarget->generation != candidateTarget.generation &&
               predecessorBacking == PredecessorBackingDisposition::PRESERVED &&
               !predecessorRetiredTarget && preservedPredecessorBacking &&
               preservedPredecessorBacking->IsValid() &&
               preservedPredecessorBacking->successorRuntime == candidateRuntime &&
               preservedPredecessorBacking->predecessorNativeTarget.surface ==
                   predecessorTarget->identity.surface &&
               preservedPredecessorBacking->predecessorNativeTarget.drawable ==
                   predecessorTarget->identity.drawable &&
               preservedPredecessorBacking->successorNativeTarget.surface ==
                   candidateTarget.identity.surface &&
               preservedPredecessorBacking->successorNativeTarget.drawable ==
                   candidateTarget.identity.drawable &&
               preservedPredecessorBacking->predecessorNativeTarget.presentationGeneration ==
                   predecessorTarget->generation.value &&
               preservedPredecessorBacking->successorNativeTarget.presentationGeneration ==
                   candidateTarget.generation.value &&
               !plan.IsValid() && !reservation.IsValid() &&
               !runtimeOutputCandidateScope && !videoOutputActivationAuthority &&
               initialRealization && initialRealization->IsValid() &&
               initialRealization->surface == candidateTarget.identity.surface &&
               initialRealization->drawable == candidateTarget.identity.drawable &&
               initialNativeTarget && initialNativeTarget->IsValid() &&
               *initialNativeTarget == preservedPredecessorBacking->successorNativeTarget &&
               initialRealization->physicalDevice ==
                   initialNativeTarget->executionContext.physicalDevice &&
               initialCompositionPreparation && initialCompositionPreparation->IsValid() &&
               initialCompositionPreparation->executionContext ==
                   initialNativeTarget->executionContext;
      }

      if (provenance == FirstPresentationProvenance::GUI_ONLY_GEOMETRY_REPLACEMENT)
      {
        if (feedbackProvenanceIdentity == 0 || !hostTicket.IsValid() ||
            !hostTicket.presentation || !hostTicket.presentation->IsValid() ||
            hostTicket.presentation->reaffirmsActive ||
            !hostTicket.presentation->expectedActive || !candidateRuntime.IsValid() ||
            !candidateTarget.IsStructurallyValid() ||
            candidateTarget.lifecycle !=
                KODI::VIDEO::PresentationTargetLifecycle::PREPARING ||
            candidateTarget.useAdmission !=
                KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
            candidateTarget.generation != hostTicket.presentation->generation ||
            candidateTarget.identity != hostTicket.presentation->identity ||
            candidateTarget.identity.output.surfaceEncoding !=
                KODI::VIDEO::OutputSurfaceEncoding::SDR ||
            candidateTarget.identity.output.targetEncoding !=
                KODI::VIDEO::OutputEncoding::SDR_BT709 ||
            !predecessorTarget || !predecessorTarget->IsStructurallyValid() ||
            predecessorTarget->lifecycle !=
                KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
            predecessorTarget->useAdmission !=
                KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
            predecessorTarget->generation != *hostTicket.presentation->expectedActive ||
            predecessorTarget->identity.output.surfaceEncoding !=
                KODI::VIDEO::OutputSurfaceEncoding::SDR ||
            predecessorTarget->identity.output.targetEncoding !=
                KODI::VIDEO::OutputEncoding::SDR_BT709 ||
            predecessorTarget->identity.surface != candidateTarget.identity.surface ||
            predecessorTarget->identity.drawable == candidateTarget.identity.drawable ||
            predecessorTarget->generation == candidateTarget.generation ||
            predecessorBacking != PredecessorBackingDisposition::PRESERVED ||
            predecessorRetiredTarget || !preservedPredecessorBacking ||
            !preservedPredecessorBacking->IsValid() ||
            preservedPredecessorBacking->successorRuntime != candidateRuntime ||
            preservedPredecessorBacking->predecessorNativeTarget.surface !=
                predecessorTarget->identity.surface ||
            preservedPredecessorBacking->predecessorNativeTarget.drawable !=
                predecessorTarget->identity.drawable ||
            preservedPredecessorBacking->predecessorNativeTarget.presentationGeneration !=
                predecessorTarget->generation.value ||
            preservedPredecessorBacking->successorNativeTarget.surface !=
                candidateTarget.identity.surface ||
            preservedPredecessorBacking->successorNativeTarget.drawable !=
                candidateTarget.identity.drawable ||
            preservedPredecessorBacking->successorNativeTarget.presentationGeneration !=
                candidateTarget.generation.value ||
            plan.IsValid() || reservation.IsValid() || runtimeOutputCandidateScope ||
            videoOutputActivationAuthority || !initialRealization ||
            !initialRealization->IsValid() ||
            initialRealization->surface != candidateTarget.identity.surface ||
            initialRealization->drawable != candidateTarget.identity.drawable ||
            !initialNativeTarget || !initialNativeTarget->IsValid() ||
            *initialNativeTarget != preservedPredecessorBacking->successorNativeTarget ||
            initialRealization->physicalDevice !=
                initialNativeTarget->executionContext.physicalDevice ||
            !initialCompositionPreparation || !initialCompositionPreparation->IsValid() ||
            initialCompositionPreparation->executionContext !=
                initialNativeTarget->executionContext)
          return false;

        auto sameContractWithSuccessorDrawable = predecessorTarget->identity;
        sameContractWithSuccessorDrawable.drawable = candidateTarget.identity.drawable;
        return sameContractWithSuccessorDrawable == candidateTarget.identity;
      }

      const bool predecessorValid = [&] {
        if (!predecessorTarget)
          return predecessorBacking == PredecessorBackingDisposition::NO_PREDECESSOR &&
                 !predecessorRetiredTarget && !preservedPredecessorBacking &&
                 !plan.predecessorRuntimeIdentity &&
                 !plan.predecessorTargetUse;
        if (!predecessorTarget->IsStructurallyValid() ||
            predecessorTarget->lifecycle != KODI::VIDEO::PresentationTargetLifecycle::ACTIVE ||
            predecessorTarget->useAdmission !=
                KODI::VIDEO::PresentationTargetUseAdmission::CLOSED ||
            !plan.predecessorTargetUse ||
            plan.predecessorTargetUse->targetGeneration != predecessorTarget->generation ||
            plan.predecessorTargetUse->targetIdentity != predecessorTarget->identity ||
            !plan.predecessorRuntimeIdentity || !plan.predecessorRuntimeIdentity->IsValid())
          return false;

        if (predecessorBacking == PredecessorBackingDisposition::DESTRUCTIVELY_RETIRED)
          return predecessorRetiredTarget && predecessorRetiredTarget->IsValid() &&
                 !preservedPredecessorBacking &&
                 predecessorRetiredTarget->surface == predecessorTarget->identity.surface &&
                 predecessorRetiredTarget->drawable == predecessorTarget->identity.drawable &&
                 predecessorRetiredTarget->presentationGeneration ==
                     predecessorTarget->generation.value &&
                 plan.destructiveActivationRequired &&
                 plan.expectedDisposition ==
                     KODI::VIDEO::PreviousSurfaceDisposition::DESTROYED;

        return predecessorBacking == PredecessorBackingDisposition::PRESERVED &&
               !predecessorRetiredTarget && preservedPredecessorBacking &&
               preservedPredecessorBacking->IsValid() &&
               preservedPredecessorBacking->predecessorRuntime ==
                   *plan.predecessorRuntimeIdentity &&
               preservedPredecessorBacking->predecessorNativeTarget.surface ==
                   predecessorTarget->identity.surface &&
               preservedPredecessorBacking->predecessorNativeTarget.drawable ==
                   predecessorTarget->identity.drawable &&
               preservedPredecessorBacking->predecessorNativeTarget.presentationGeneration ==
                   predecessorTarget->generation.value &&
               plan.candidateRuntimeIdentity &&
               preservedPredecessorBacking->successorRuntime ==
                   *plan.candidateRuntimeIdentity &&
               preservedPredecessorBacking->successorNativeTarget.surface ==
                   candidateTarget.identity.surface &&
               preservedPredecessorBacking->successorNativeTarget.drawable ==
                   candidateTarget.identity.drawable &&
               preservedPredecessorBacking->successorNativeTarget.presentationGeneration ==
                   candidateTarget.generation.value &&
               plan.expectedDisposition == KODI::VIDEO::PreviousSurfaceDisposition::PRESERVED &&
               !plan.destructiveActivationRequired;
      }();

      return provenance == FirstPresentationProvenance::TRANSITION &&
             feedbackProvenanceIdentity != 0 && plan.IsValid() && reservation.IsValid() &&
             reservation.physicalPlan == plan && hostTicket.IsValid() &&
             hostTicket.presentation && hostTicket.presentation->IsValid() &&
             candidateRuntime.IsValid() && candidateTarget.IsStructurallyValid() &&
             candidateTarget.lifecycle == KODI::VIDEO::PresentationTargetLifecycle::PREPARING &&
             candidateTarget.generation == hostTicket.presentation->generation &&
             candidateTarget.identity == hostTicket.presentation->identity &&
             plan.candidateRuntimeIdentity &&
             candidateRuntime == *plan.candidateRuntimeIdentity &&
             !(runtimeOutputCandidateScope && videoOutputActivationAuthority) &&
             (!runtimeOutputCandidateScope ||
              (runtimeOutputCandidateScope->IsValid() &&
               runtimeOutputCandidateScope->runtimeCandidateOwner == candidateRuntime.owner &&
               runtimeOutputCandidateScope->runtimeGeneration ==
                   candidateRuntime.runtimeGeneration &&
               runtimeOutputCandidateScope->presentationGeneration == candidateTarget.generation &&
               runtimeOutputCandidateScope->presentationIdentity == candidateTarget.identity &&
               runtimeOutputCandidateScope->request.generation == plan.requestGeneration)) &&
             (!videoOutputActivationAuthority ||
              (videoOutputActivationAuthority->IsValid() &&
               videoOutputActivationAuthority->candidatePreparation.correlation ==
                   reservation.correlation &&
               videoOutputActivationAuthority->candidatePreparation.scope.runtimeCandidateOwner ==
                   candidateRuntime.owner &&
               videoOutputActivationAuthority->candidatePreparation.scope.runtimeGeneration ==
                   candidateRuntime.runtimeGeneration &&
               videoOutputActivationAuthority->candidatePreparation.scope.presentationGeneration ==
                   candidateTarget.generation &&
               videoOutputActivationAuthority->candidatePreparation.scope.presentationIdentity ==
                   candidateTarget.identity &&
               videoOutputActivationAuthority->intent.sourceIdentity.epoch ==
                   videoOutputActivationAuthority->candidatePreparation.scope.sourceIdentity.epoch &&
               videoOutputActivationAuthority->intent.sourceIdentity.sequence ==
                   videoOutputActivationAuthority->candidatePreparation.scope.sourceIdentity.sequence &&
               videoOutputActivationAuthority->intent.sourceIdentity.timelineGeneration ==
                   videoOutputActivationAuthority->candidatePreparation.scope.sourceIdentity.timelineGeneration)) &&
             (predecessorTarget.has_value() ==
              hostTicket.presentation->expectedActive.has_value()) &&
             predecessorValid &&
             (!predecessorTarget ||
              predecessorTarget->generation == *hostTicket.presentation->expectedActive);
    }
  };
  enum class FirstPresentationOutcome
  {
    PRESENTED,
    DISCARDED,
  };
  enum class FirstPresentationAttemptState
  {
    READY,
    SUBMITTED,
    SUBMISSION_UNCERTAIN,
    DISCARDED,
    PRESENTED,
    CANCELLED,
    ABANDONED,
  };

  explicit VulkanRuntimeGenerationController(VulkanRuntimeGenerationHost& host)
    : m_host{host}, m_executionAuthority{std::make_shared<VulkanRuntimeExecutionAuthority>()}
  {
  }
  ~VulkanRuntimeGenerationController();
  VulkanRuntimeGenerationController(const VulkanRuntimeGenerationController&) = delete;
  VulkanRuntimeGenerationController& operator=(const VulkanRuntimeGenerationController&) = delete;

  [[nodiscard]] bool SetRecipe(VulkanNativeRuntimeRecipe recipe) noexcept;
  //! True when replacing the desired recipe cannot invalidate a target already past the
  //! cancelable activation boundary.
  [[nodiscard]] bool CanCancelPreparingPresentationTarget(
      KODI::VIDEO::PresentationTargetGeneration generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept;
  //! An exact PREPARING target is still owned by a revoked, never-presented
  //! candidate whose independent retirement may terminalize that target.
  [[nodiscard]] bool IsUnpresentedTargetRetiring(
      KODI::VIDEO::PresentationTargetGeneration generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept;
  void ResetShutdownForNewWindowSystem() noexcept
  {
    if (!m_currentRuntime && m_state.CurrentState() == VulkanRuntimeGenerationState::State::NO_RUNTIME)
      m_state.ResetShutdown();
  }
  [[nodiscard]] VulkanRuntimeGenerationProgress Progress() noexcept;
  //! Final-only event-driven driver. Ordinary Progress() remains nonblocking.
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressFinalShutdown() noexcept;
  //! Reconcile host inputs and controller lifecycle without opening a rendering scope.
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressBeforeRender() noexcept;
  //! Consume the result of the immediately preceding owner progression. No cached permission.
  [[nodiscard]] bool BeginRenderAfterProgress(VulkanRuntimeGenerationProgress progress) noexcept;
  [[nodiscard]] bool BeginRender() noexcept;
  //! Exact pre-correlation PQ geometry successor gate shared with the owner that publishes the
  //! current source frame. It grants no output, activation, or presentation authority.
  [[nodiscard]] bool CanBeginUncorrelatedPqGeometryVideoFrame() const noexcept;
  void RequestShutdown() noexcept;
  //! Owner-sequence observation only; native admission cannot take precedence
  //! over an already sealed/committing or unpresented activation.
  [[nodiscard]] bool HasPresentationTransitionInFlight() const noexcept;
  //! A preserved-predecessor video activation or independent retirement still owns its ticket.
  //! Logical mailbox cancellation is not a physical retirement receipt.
  [[nodiscard]] bool HasUnreleasedVideoActivation() const noexcept;
  //! Owner-sequence retirement observation. Physical authority can release
  //! a predecessor before its independent resource retirement completes.
  [[nodiscard]] bool HasRetainedPredecessorAwaitingRetirement() const noexcept
  {
    return m_retainedPredecessor &&
           !m_host.RuntimeRequiredByPresentationAuthority(*m_retainedPredecessor);
  }
  //! A terminal withdrawal needs owner progression even without a frame callback.
  [[nodiscard]] bool NeedsTerminalVideoActivationProgress() noexcept;
  [[nodiscard]] bool RequiresTerminalDirectWriteTeardown() const noexcept;
  [[nodiscard]] bool CanBeginRender(uint64_t currentGeneration) const noexcept
  {
    return m_state.CanBeginRender(currentGeneration);
  }
  [[nodiscard]] const char* LastProgressFailureReason() const noexcept
  {
    return m_lastProgressFailureReason ? m_lastProgressFailureReason : "NONE";
  }
  [[nodiscard]] VulkanRuntimeGenerationState::State CurrentState() const noexcept
  {
    return m_state.CurrentState();
  }
  [[nodiscard]] uint64_t AdmittedGeneration() const noexcept
  {
    return m_state.AdmittedGeneration();
  }
  [[nodiscard]] uint64_t LatestRequestedGeneration() const noexcept
  {
    return m_state.LatestRequestedGeneration();
  }
  [[nodiscard]] uint64_t RuntimeInstanceGeneration() const noexcept
  {
    return m_state.RuntimeInstanceGeneration();
  }
  [[nodiscard]] VulkanRuntimeBundle* CurrentExecutionRuntime() const noexcept
  {
    // Execution selection is independent from physical presentation ownership. During the
    // Slice-2B handoff this may be the exact staged candidate while m_currentRuntime continues
    // to back PTA::active. The controller may be QUIESCING the physical predecessor while this
    // exact execution route remains selected for the activation transaction. Use the execution
    // authority, not the controller's physical-runtime state, to validate this observation.
    if (!m_activeExecutionRecord || !m_executionAuthority)
      return nullptr;
    const auto execution = m_executionAuthority->ObserveExecution();
    if (!execution.active.published ||
        execution.active.owner != m_activeExecutionRecord->OwnerIdentity() ||
        execution.active.runtimeGeneration != m_activeExecutionRecord->RuntimeGeneration())
      return nullptr;
    return m_activeExecutionRecord->Runtime();
  }
  //! Lock-protected value snapshot. Video admission may use it only to retain an exact picture
  //! while this controller-accepted environment successor is pending.
  [[nodiscard]] std::optional<VulkanRuntimePendingEnvironmentTransitionObservation>
  ObservePendingEnvironmentTransition() const noexcept
  {
    std::scoped_lock lock{m_pendingEnvironmentTransitionMutex};
    return m_pendingEnvironmentTransition;
  }
  //! Finds the committed bundle that owns the exact shared presentation target. The active
  //! runtime and its retained predecessor are the only eligible owners; staged candidates never
  //! stand in for the presentation authority's ACTIVE target.
  [[nodiscard]] VulkanRuntimeBundle* FindCommittedRuntimeForPresentationTarget(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept
  {
    if (!generation.IsValid() || !identity.IsValid())
      return nullptr;

    const auto ownsTarget = [&](VulkanRuntimeBundle* runtime)
    {
      if (!runtime || !runtime->HasNativeGraph() ||
          runtime->OutputPresentationTargetIdentity() != identity)
        return false;
      const auto* wayland = runtime->WaylandTarget();
      if (!wayland || !wayland->Target().IsReady())
        return false;
      const auto& native = wayland->Target().Identity();
      const auto* swapchain = wayland->Target().Swapchain();
      const auto& realization = wayland->Realization();
      return native.IsValid() && swapchain && swapchain->IsValid() &&
             native.surface == identity.surface && native.drawable == identity.drawable &&
             native.presentationGeneration == generation.value &&
             native.swapchainGeneration == swapchain->Generation() &&
             native.executionContext == swapchain->ExecutionContext() &&
             native.executionContext == realization.executionContext;
    };

    // Presentation ownership is independent from execution admission. The committed current
    // bundle can still physically back PTA::active while it is quiescing new execution work.
    // Resolve against the committed owner directly, never through CurrentExecutionRuntime().
    if (ownsTarget(m_currentRuntime.get()))
      return m_currentRuntime.get();
    return ownsTarget(m_retainedPredecessor.get()) ? m_retainedPredecessor.get() : nullptr;
  }
  //! Final shutdown only. A destructive activation releases the physical predecessor's Vulkan
  //! backing before the successor's first present; if that successor is then abandoned, the
  //! predecessor is still the exact committed owner of the PTA target, but no longer has a
  //! ready native target, so FindCommittedRuntimeForPresentationTarget() cannot resolve it.
  //! Resolve that exact owner by its committed target identity and released backing. The caller
  //! must also hold the coordinator's PREVIOUS_SURFACE_DESTROYED record for the active output.
  [[nodiscard]] VulkanRuntimeBundle* FindCommittedRuntimeForReleasedPresentationTarget(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept
  {
    if (!generation.IsValid() || !identity.IsValid())
      return nullptr;
    const auto ownsReleasedTarget = [&](VulkanRuntimeBundle* runtime)
    {
      if (!runtime || runtime->OutputPresentationTargetGeneration() != generation.value ||
          runtime->OutputPresentationTargetIdentity() != identity)
        return false;
      const auto* wayland = runtime->WaylandTarget();
      return !wayland || !wayland->Target().IsReady();
    };
    const bool current = ownsReleasedTarget(m_currentRuntime.get());
    const bool retained = ownsReleasedTarget(m_retainedPredecessor.get());
    if (current == retained)
      return nullptr;
    return current ? m_currentRuntime.get() : m_retainedPredecessor.get();
  }
  void ObserveOrdinaryGuiPresentationFeedback(
      uint64_t feedbackId, const KODI::WINDOWING::PresentationSurfaceIdentity& surface,
      bool presented) noexcept
  {
    if (m_currentRuntime &&
        m_currentRuntime->ObserveOrdinaryGuiPresentationFeedback(feedbackId, surface, presented))
      return;
    if (m_retainedPredecessor)
      static_cast<void>(m_retainedPredecessor->ObserveOrdinaryGuiPresentationFeedback(
          feedbackId, surface, presented));
  }
  [[nodiscard]] VulkanRuntimeBundle* StagedExecutionRuntime() const noexcept
  {
    if (m_stagedSuccessor && !m_stagedSuccessor->stale)
      return m_stagedSuccessor->candidate.get();
    return m_activationTransaction &&
                   m_activationTransaction->phase != ActivationTransactionPhase::CANCELLED &&
                   m_activationTransaction->phase !=
                       ActivationTransactionPhase::IRREVERSIBLE_FAILED
               ? m_activationTransaction->candidate.get()
               : nullptr;
  }
  [[nodiscard]] std::optional<VulkanRuntimeStagedPreparationObservation>
  StagedPreparationObservation() const noexcept;
  [[nodiscard]] std::optional<VulkanRuntimeStagedOutputRequestObservation>
  StagedOutputRequestObservation() const noexcept;
  [[nodiscard]] std::optional<VulkanRuntimeStagedOutputRequestObservation>
  CandidateOutputRequestObservation() const noexcept;
  //! Arms only the exact staged candidate/intent named by a post-submission binding. The caller
  //! must construct that binding from the exact current-frame authorization which yielded the
  //! supplied coordinator correlation.
  [[nodiscard]] bool ArmStagedCandidateForPresentation(
      const VulkanVideoOutputPresentationBinding& binding) noexcept;
  //! Arms an exact GUI-only RuntimeOutputRequest candidate after the generic coordinator has
  //! accepted its PENDING correlation. No video intent or render-target identity is involved.
  [[nodiscard]] bool ArmStagedRuntimeOutputCandidate(
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept;
  //! Arms only a fully qualified collector-SDR VIDEO_GUI candidate whose recipe and exact
  //! current coordinator transaction already carry the same correlation.
  [[nodiscard]] bool ArmStagedSdrVideoGuiCandidate(
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept;
  //! Selects the exact ARMED GUI-only output candidate as the execution route. This is
  //! deliberately separate from host/WSI activation and leaves PTA/coordinator state unchanged.
  [[nodiscard]] VulkanRuntimeExecutionHandoffResult HandoffArmedRuntimeOutputCandidate(
      const KODI::VIDEO::RuntimeOutputCandidateScope& scope,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept;
  [[nodiscard]] bool IsActive() const noexcept
  {
    return m_state.CurrentState() == VulkanRuntimeGenerationState::State::ACTIVE &&
           m_currentRuntime != nullptr;
  }
  [[nodiscard]] std::optional<ActivationTransactionPhase> ActivationPhase() const noexcept
  {
    return m_activationTransaction
               ? std::optional<ActivationTransactionPhase>{m_activationTransaction->phase}
               : std::nullopt;
  }
  [[nodiscard]] std::optional<FirstPresentationAuthority> PendingFirstPresentationAuthority()
      const noexcept
  {
    return m_pendingFirstPresentationAuthority;
  }
  //! Consume the only authorization for the candidate's first physical submission. Claiming is
  //! not submission or physical-current proof; it only prevents duplicate use of the exact lane.
  [[nodiscard]] std::optional<FirstPresentationAuthority> ClaimFirstPresentationAuthority(
      const FirstPresentationAuthority& authority) noexcept;
  //! Exact drawable supersession may revoke only an initial authority that has not been claimed
  //! or submitted. A transition first-present authority remains sealed to its transaction.
  [[nodiscard]] bool RevokeUnsubmittedInitialFirstPresentation(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket) noexcept;
  [[nodiscard]] bool RevokeUnsubmittedGeometryReplacementFirstPresentation(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
      const KODI::VIDEO::PresentationTargetIdentity& successorIdentity) noexcept;
  [[nodiscard]] bool BeginUnsubmittedPqVideoGuiGeometrySupersession(
      const KODI::VIDEO::PresentationTargetActivationTicket& ticket,
      const KODI::VIDEO::PresentationTargetIdentity& successorIdentity,
      bool exactDiscardedPresentationTerminal = false,
      bool releaseForFreshPreparation = false) noexcept;
  [[nodiscard]] bool UpdatePendingPqVideoGuiGeometrySupersession(
      const KODI::VIDEO::PresentationTargetIdentity& successorIdentity) noexcept;
  [[nodiscard]] bool HasPendingPqVideoGuiGeometrySupersession() const noexcept
  {
    return m_discardedGeometrySuccessorRetirement &&
           m_discardedGeometrySuccessorRetirement->videoGui &&
           m_discardedGeometrySuccessorRetirement->activationTicket.has_value();
  }
  [[nodiscard]] bool IsPendingFirstPresentationAuthorityCurrent(
      const FirstPresentationAuthority& authority) const noexcept;
  [[nodiscard]] bool IsPresentedFirstPresentationAuthorityCurrent(
      const FirstPresentationAuthority& authority) const noexcept;
  [[nodiscard]] bool IsExactRetiredPredecessorProvenanceCurrent(
      const FirstPresentationAuthority& authority) const noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress CommitPresentedFirstPresentation() noexcept;
  //! Resolve only the exact candidate-scoped feedback provenance. This records a terminal
  //! observation; it does not promote coordinator, owner, or presentation authority.
  [[nodiscard]] bool RecordFirstPresentationFeedback(
      uint64_t feedbackId,
      uint64_t feedbackProvenanceIdentity,
      FirstPresentationOutcome outcome) noexcept;
  //! Records the successful native submission edge exactly once. It does not promote any
  //! physical-current authority; compositor feedback remains outstanding afterward.
  [[nodiscard]] bool MarkFirstPresentationSubmitted(
      uint64_t feedbackId,
      uint64_t feedbackProvenanceIdentity) noexcept;
  //! Records an entered native call whose queue outcome is ambiguous. Exact compositor feedback
  //! may still resolve it; shutdown must retain the feedback cancellation race meanwhile.
  [[nodiscard]] bool MarkFirstPresentationSubmissionUncertain(
      uint64_t feedbackId,
      uint64_t feedbackProvenanceIdentity) noexcept;
  [[nodiscard]] bool IsFirstPresentationPending() const noexcept
  {
    return m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMITTED ||
           m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMISSION_UNCERTAIN;
  }
  [[nodiscard]] bool HasFirstPresentationBeenSubmitted() const noexcept
  {
    return m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMITTED ||
           m_firstPresentationAttemptState == FirstPresentationAttemptState::SUBMISSION_UNCERTAIN ||
           m_firstPresentationAttemptState == FirstPresentationAttemptState::PRESENTED;
  }
  [[nodiscard]] FirstPresentationAttemptState FirstPresentationAttemptStatus() const noexcept
  {
    return m_firstPresentationAttemptState;
  }
  [[nodiscard]] std::optional<FirstPresentationOutcome> PendingFirstPresentationOutcome() const
      noexcept
  {
    return m_pendingFirstPresentationOutcome;
  }
  [[nodiscard]] bool FirstPresentationPromotionConsumed() const noexcept
  {
    return m_firstPresentationPromotionConsumed;
  }

private:
  friend class TEST::VulkanRuntimeGenerationControllerTestAccess;

  struct ActivationTransaction;
  struct StagedSuccessor;

  struct DiscardedGeometrySuccessorRetirement
  {
    KODI::VIDEO::PhysicalActivationRuntimeIdentity executionRuntime;
    KODI::VIDEO::PresentationTargetGeneration executionTargetGeneration;
    KODI::VIDEO::PresentationTargetIdentity executionTargetIdentity;
    // Retain the exact record after revoking its published execution route. This grants no new
    // work, but lets retirement wait for leases already acquired from that route to drain.
    VulkanRuntimeExecutionAuthority::RecordHandle executionRecord;
    KODI::VIDEO::PhysicalActivationRuntimeIdentity physicalPredecessorRuntime;
    KODI::VIDEO::PresentationTargetInstance physicalPredecessorTarget;
    KODI::VIDEO::PresentationTargetIdentity initiallyRequestedSuccessor;
    KODI::VIDEO::OutputTransitionCorrelation cancelledCorrelation;
    bool videoGui{};
    std::optional<KODI::VIDEO::PresentationTargetActivationTicket> activationTicket;
    bool executionRuntimeRetired{};
    // Unlike a geometry-only continuation, environment recovery releases the obsolete
    // activation without nominating a successor from its sealed output requirements.
    bool releaseForFreshPreparation{};
    // Copied backend facts, not an execution lease. Only usable on the preserved Foundation.
    std::optional<KODI::VIDEO::RendererColorCapabilities> freshPlanningCapabilities{};
    std::weak_ptr<VulkanRuntimeFoundation> freshPlanningFoundation{};
  };

  [[nodiscard]] VulkanRuntimeGenerationProgress BuildAndPublishInitial(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress BuildAndPublishReplacement() noexcept;
  [[nodiscard]] bool HasExactClosedSameDrawableRecovery(
      const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& targets) const noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressActiveRuntime(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress ProgressDiscardedGeometrySuccessorRetirement(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] bool IsDiscardedGeometrySuccessorRetirementCurrent(
      const VulkanNativeRuntimeSnapshot& snapshot,
      const KODI::VIDEO::PresentationTargetCoordinatorSnapshot& targets,
      bool requireInitialSuccessor) const noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress PromoteStagedSuccessor(
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] bool HostCanStageBesideActive(
      const VulkanNativeRuntimeRecipe& desired,
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept;
  [[nodiscard]] bool RetireActive() noexcept;
  void RevokeStagedSuccessor(const char* reason = "CONTROLLER_INVALIDATION") noexcept;
  [[nodiscard]] bool ProgressStagedSuccessorRetirement() noexcept;
  [[nodiscard]] bool DesiredPreparationTargetWasTerminalized() const noexcept;
  void ReportStagedSuccessorRetirement(
      const StagedSuccessor& staged,
      const char* reason,
      VulkanRuntimeRetiredResourcesProgress hostProgress =
          VulkanRuntimeRetiredResourcesProgress::PENDING,
      bool hostResourcesTerminal = false,
      bool runtimeRetired = false) noexcept;
  [[nodiscard]] VulkanRuntimeGenerationProgress ContinueActivationTransaction() noexcept;
  void ConsumeDeferredShutdownRequest() noexcept;
  void CancelActivationTransaction() noexcept;
  void RetainCancelledCandidateForRetirement(ActivationTransaction& transaction) noexcept;
  [[nodiscard]] VulkanRuntimeRetiredResourcesProgress ReapRetainedPredecessor() noexcept;
  [[nodiscard]] std::vector<uint64_t> ShutdownProgressSnapshot() const;
  static bool CommitHostAndRuntime(void* context) noexcept;

  struct ActivationTransaction
  {
    ActivationTransactionPhase phase{ActivationTransactionPhase::PREPARING};
    std::shared_ptr<VulkanRuntimeBundle> candidate;
    VulkanRuntimeExecutionAuthority::RecordHandle executionRecord;
    // During GUI-only 2B handoff the staged candidate is execution-current while the
    // committed predecessor still owns PTA::active. Preserve that exact route identity through
    // activation so commit retains the predecessor record, not the already-current candidate.
    VulkanRuntimeExecutionAuthority::RecordHandle predecessorExecutionRecord;
    bool initial{};
    uint64_t drawableGeneration{};
    std::optional<VulkanRuntimeRealizationKey> realizationKey;
    bool presentationCommitAttempted{};
    bool presentationCommitted{};
    std::optional<VulkanRuntimeOutputRealizationResult> presentationCommitResult;
    std::optional<KODI::VIDEO::OutputTransitionCorrelation> correlation;
    std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;
    std::optional<KODI::VIDEO::RuntimeOutputCandidateScope> runtimeOutputCandidateScope;
    std::optional<VulkanVideoOutputPreparationIntent> videoOutputPreparationIntent;
    VulkanRuntimeGenerationHost::OutputActivationPreparationTicket outputPreparation;
    std::optional<VulkanRuntimeGenerationHost::HostActivationTicket> hostTicket;
    std::optional<VulkanRuntimeGenerationState::PublicationTicket> runtimeTicket;
    KODI::VIDEO::OutputActivationTransaction outputReservation;
    std::optional<VulkanRuntimeGenerationHost::OutputActivationProgressIdentity>
        blockedOutputPlanState;
    bool outputPlanPreflightComplete{};
    std::optional<std::array<uint64_t, 7>> lastActivationDiagnosticState;
    std::optional<std::array<uint64_t, 5>> lastOutputPreparationDiagnosticState;
    bool candidatePublicationAttempted{};
    bool candidatePublicationReady{};
    // VIDEO_GUI/PQ may need a fresh source frame to become presentation-eligible. Publish only
    // this exact candidate execution route while its output is being prepared; physical
    // activation remains behind the output seal and matching PRESENTED feedback.
    bool candidateVideoExecutionPublished{};
    bool cancelledCandidateRetirementRequired{};
  };

  struct CommitContext
  {
    VulkanRuntimeGenerationController* controller{};
    ActivationTransaction* transaction{};
  };

  struct StagedSuccessor
  {
    std::shared_ptr<VulkanRuntimeBundle> candidate;
    VulkanRuntimeExecutionAuthority::RecordHandle executionRecord;
    std::optional<VulkanRuntimeRealizationKey> realizationKey;
    uint64_t recipeRevision{};
    bool stale{};
    bool executionPublished{};
    bool executionClosed{};
    bool executionReadinessDiagnosticEmitted{};
    bool executionHandedOff{};
    VulkanRuntimeExecutionAuthority::RecordHandle executionPredecessorRecord;
    bool candidatePublicationAttempted{};
    bool candidatePublicationReady{};
    std::optional<VulkanVideoOutputPreparationIntent> preparationIntent;
    std::optional<KODI::WINDOWING::RuntimeOutputRequest> outputRequest;
    std::optional<KODI::VIDEO::OutputTransitionCorrelation> presentationCorrelation;
    std::optional<KODI::VIDEO::RuntimeOutputCandidateScope> outputCandidateScope;
    VulkanRuntimePresentationArmState presentationArm{VulkanRuntimePresentationArmState::NOT_REQUIRED};
    VulkanRuntimeGenerationHost::OutputActivationPreparationTicket outputPreparation;
    KODI::VIDEO::OutputActivationTransaction outputReservation;
    std::optional<VulkanRuntimeGenerationHost::OutputActivationProgressIdentity>
        blockedOutputPlanState;
    bool outputPlanPreflightComplete{};
  };

  struct StagedPreparationFailureKey
  {
    std::optional<VulkanRuntimeRealizationKey> activeKey;
    uint64_t recipeRevision{};
    uint64_t outputRequestGeneration{};
    uint64_t preparingTargetGeneration{};
    uint64_t preparingSurfaceGeneration{};
    uint64_t preparingDrawable{};
    friend bool operator==(const StagedPreparationFailureKey&,
                           const StagedPreparationFailureKey&) = default;
  };

  struct RecipeWaitDiagnostic
  {
    uint16_t reason{};
    std::array<uint64_t, 12> facts{};
    uint64_t repetitions{};
  };

  struct DeferredSuccessorAdmission
  {
    uint64_t recipeRevision{};
    VulkanRuntimeGenerationHost::OutputActivationProgressIdentity coordinatorState{};
  };

  VulkanRuntimeGenerationHost& m_host;
  void RefreshPendingEnvironmentTransitionObservation() noexcept;
  std::shared_ptr<VulkanRuntimeExecutionAuthority> m_executionAuthority;
  VulkanRuntimeGenerationState m_state;
  VulkanNativeRuntimeRecipe m_recipe;
  std::shared_ptr<VulkanRuntimeBundle> m_currentRuntime;
  VulkanRuntimeExecutionAuthority::RecordHandle m_activeExecutionRecord;
  std::shared_ptr<VulkanRuntimeBundle> m_retainedPredecessor;
  VulkanRuntimeExecutionAuthority::RecordHandle m_retainedExecutionRecord;
  std::optional<DiscardedGeometrySuccessorRetirement>
      m_discardedGeometrySuccessorRetirement;
  std::optional<ActivationTransaction> m_activationTransaction;
  std::optional<FirstPresentationAuthority> m_pendingFirstPresentationAuthority;
  std::optional<FirstPresentationOutcome> m_pendingFirstPresentationOutcome;
  FirstPresentationAttemptState m_firstPresentationAttemptState{
      FirstPresentationAttemptState::READY};
  bool m_firstPresentationAuthorityClaimed{};
  bool m_firstPresentationPromotionConsumed{};
  uint64_t m_firstPresentationFeedbackId{};
  std::optional<StagedSuccessor> m_stagedSuccessor;
  std::optional<StagedPreparationFailureKey> m_stagedPreparationFailure;
  bool m_failedPreparationTargetCancellationComplete{};
  std::optional<DeferredSuccessorAdmission> m_deferredSuccessorAdmission;
  std::optional<RecipeWaitDiagnostic> m_recipeWaitDiagnostic;
  const char* m_lastProgressFailureReason{};
  int m_lastProgressFailureCode{-1};
  uint64_t m_recipeRevision{};
  uint64_t m_nextFeedbackProvenanceIdentity{1};
  bool m_hasRecipe{};
  bool m_shutdownAfterCommit{};
  std::vector<uint64_t> m_lastStageGateDiagnostic;
  std::vector<uint64_t> m_lastRetainedReapDiagnostic;
  std::vector<uint64_t> m_lastBeginRenderDiagnostic;
  // Diagnostic-only snapshot of the exact PQ geometry bootstrap groups evaluated by the most
  // recent BeginRender() pass. Appended to m_lastBeginRenderDiagnostic for joined regressions.
  mutable std::vector<uint64_t> m_lastPqGeometryBootstrapGate;
  bool m_lastBeginRenderRefused{false};
  std::vector<uint64_t> m_lastStagedSuccessorRetirementDiagnostic;
  mutable std::mutex m_pendingEnvironmentTransitionMutex;
  std::optional<VulkanRuntimePendingEnvironmentTransitionObservation>
      m_pendingEnvironmentTransition;
  std::array<uint64_t, 18> m_pendingEnvironmentTransitionStateKey{};
  bool m_pendingEnvironmentTransitionStateKeyValid{};
  // Diagnostic-only key: report an eligible SDR GUI_ONLY -> VIDEO_GUI environment successor
  // once per exact request/environment/runtime identity, not once per advancing video recipe.
  std::array<uint64_t, 11> m_lastSdrVideoSuccessorDiagnosticKey{};
  bool m_lastSdrVideoSuccessorDiagnosticKeyValid{};
};
} // namespace KODI::RENDERING::VULKAN
