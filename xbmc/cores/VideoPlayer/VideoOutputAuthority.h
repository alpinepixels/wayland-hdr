/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputContractBuilder.h"
#include "VideoOutputPreparationCollector.h"
#include "VideoOutputPreparationProducer.h"
#include "VideoColorRenderExecution.h"
#include "VideoGuiCompositeParticipant.h"
#include "PresentationTargetRealization.h"

#include <cstdint>
#include <cstddef>
#include <array>
#include <optional>
#include <deque>
#include <map>
#include <mutex>
#include <memory>
#include <vector>

class CTestRenderManagerFlushAccess;
class CTestVulkanNativeTransportAccess;

namespace KODI::VIDEO
{

enum class QualifiedOutputPresentationReadiness
{
  UNKNOWN,
  NOT_READY,
  READY,
};

struct CurrentOutputAuthorizationCommand
{
  OutputPresentationAuthorization authorization;
  VideoOutputPolicyContract policy;
  std::optional<VideoOutputAdapterPreparation> preparation;
  uint64_t mailboxGeneration{0};
  uint64_t qualificationGeneration{0};
  // Present only when the modern output decision has produced an exact GUI
  // contract from the same immutable output environment. This is logical
  // preparation authority only; it deliberately has no physical GUI resource
  // generation until a backend reports one.
  std::optional<GuiCompositePreparationRequest> guiPreparation;
  // Present only for the exact pre-correlation Vulkan candidate tuple. It
  // carries candidate provenance into the existing coordinator request; it
  // does not make that candidate physically current.
  std::optional<VideoOutputPreparationCandidateScope> candidatePreparationScope;
  // Exact frame admission that produced this candidate's T. The candidate scope carries stable
  // output facts; this authorization carries the independent source-frame identity.
  std::optional<CandidateFrameExecutionAuthorization> candidateFrameAuthorization;
  // Generic GUI-only runtime candidate facts. This is deliberately separate
  // from video preparation/mailbox authority and contains no fabricated T.
  std::optional<RuntimeOutputCandidateScope> runtimeOutputCandidateScope;
  std::optional<VideoOutputContracts> runtimeOutputContracts;

  // A command crosses the RenderManager/window-system boundary only after the
  // output-authority mailbox has assigned its existing exact generations.  The
  // policy and authorization stay together; callers must not reconstruct one
  // from a separate asynchronous path.
  [[nodiscard]] bool IsTransportValid() const
  {
    if (!authorization.IsValid() || mailboxGeneration == 0 || qualificationGeneration == 0)
      return false;
    if (authorization.owner == OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
    {
      if (!runtimeOutputCandidateScope || !runtimeOutputCandidateScope->IsValid() ||
          !runtimeOutputContracts || !authorization.runtimeOutputRequest || preparation ||
          guiPreparation || candidatePreparationScope ||
          runtimeOutputCandidateScope->request != *authorization.runtimeOutputRequest ||
          !authorization.targetUse ||
          authorization.targetUse->targetGeneration !=
              runtimeOutputCandidateScope->presentationGeneration ||
          authorization.targetUse->targetIdentity !=
              runtimeOutputCandidateScope->presentationIdentity)
        return false;
      const auto& contracts = *runtimeOutputContracts;
      const auto requestDomain = authorization.runtimeOutputRequest->domain;
      if (requestDomain != KODI::WINDOWING::RuntimeOutputDomain::HDR &&
          requestDomain != KODI::WINDOWING::RuntimeOutputDomain::SDR)
        return false;
      const auto expectedSurface = requestDomain == KODI::WINDOWING::RuntimeOutputDomain::HDR
                                       ? OutputSurfaceEncoding::PQ
                                       : OutputSurfaceEncoding::SDR;
      const auto expectedPrimaries = requestDomain == KODI::WINDOWING::RuntimeOutputDomain::HDR
                                         ? OutputColorPrimaries::BT2020
                                         : OutputColorPrimaries::BT709;
      const auto expectedTransfer = requestDomain == KODI::WINDOWING::RuntimeOutputDomain::HDR
                                        ? OutputColorTransfer::PQ
                                        : OutputColorTransfer::SDR;
      const auto expectedGui = requestDomain == KODI::WINDOWING::RuntimeOutputDomain::HDR
                                   ? GuiCompositeEncoding::SDR_IN_PQ
                                   : GuiCompositeEncoding::SDR_DIRECT;
      return authorization.runtimeOutputRequest->participants ==
                 KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
             contracts.participants == OutputParticipantComposition::GUI_ONLY &&
             !contracts.videoRenderTargetRequired &&
             contracts.surface.encoding == expectedSurface &&
             (!runtimeOutputCandidateScope->nativeLinearSdr ||
              (contracts.surface.channelDepth == 16 &&
               contracts.surface.range == OutputColorRange::FULL &&
               runtimeOutputCandidateScope->nativeLinearSdr->MatchesReferenceWhite(
                   contracts.gui.sdrReferenceWhiteNits))) &&
             (!runtimeOutputCandidateScope->nativeLinearHdr ||
              (contracts.surface.channelDepth == 16 &&
               contracts.surface.range == OutputColorRange::FULL)) &&
             contracts.metadata.primaries == expectedPrimaries &&
             contracts.metadata.transfer == expectedTransfer &&
             contracts.surface.range == contracts.metadata.range &&
             contracts.metadata.encoding == expectedSurface &&
             contracts.gui.encoding == expectedGui &&
             contracts.gui.range == contracts.surface.range &&
             contracts.outputWidth == runtimeOutputCandidateScope->outputWidth &&
             contracts.outputHeight == runtimeOutputCandidateScope->outputHeight &&
             contracts.executionContextGeneration ==
                 runtimeOutputCandidateScope->executionContextGeneration;
    }
    return IsVideoColorOutputStateValid(policy.desiredOutput) &&
           policy.rendererGeneration == authorization.rendererGeneration &&
           policy.displayGeneration == authorization.displayGeneration &&
           policy.settingsGeneration == authorization.settingsGeneration &&
           mailboxGeneration != 0 && qualificationGeneration != 0 &&
           !runtimeOutputCandidateScope && !runtimeOutputContracts &&
           (!preparation || !preparation->metadata.retainedRuntimeMetadata ||
            (preparation->metadata.retainedRuntimeMetadata->IsValid() &&
             authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
             !candidatePreparationScope && !candidateFrameAuthorization &&
             policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
             policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020)) &&
           (!candidatePreparationScope ||
            (candidatePreparationScope->IsValid() && authorization.targetUse &&
             authorization.targetUse->targetGeneration ==
                 candidatePreparationScope->presentationGeneration &&
             authorization.targetUse->targetIdentity ==
                 candidatePreparationScope->presentationIdentity &&
             (candidateFrameAuthorization
                  ? (HasSameCandidateOutputEnvironment(
                         candidateFrameAuthorization->candidateScope,
                         *candidatePreparationScope) &&
                     candidatePreparationScope->sourceIdentity.epoch ==
                         candidateFrameAuthorization->frameIdentity.epoch &&
                     candidatePreparationScope->sourceIdentity.timelineGeneration ==
                         candidateFrameAuthorization->frameIdentity.timelineGeneration &&
                     candidateFrameAuthorization->candidateScope.sourceIdentity.sequence <=
                         candidatePreparationScope->sourceIdentity.sequence &&
                     candidateFrameAuthorization->candidateScope.intentGeneration <=
                         candidatePreparationScope->intentGeneration)
                  : (authorization.identity.epoch ==
                         candidatePreparationScope->sourceIdentity.epoch &&
                     authorization.identity.sequence ==
                         candidatePreparationScope->sourceIdentity.sequence &&
                     authorization.identity.timelineGeneration ==
                         candidatePreparationScope->sourceIdentity.timelineGeneration)))) &&
           (!candidateFrameAuthorization ||
            (candidateFrameAuthorization->IsValid() && candidatePreparationScope &&
             candidateFrameAuthorization->frameIdentity == authorization.identity &&
             candidateFrameAuthorization->frameHandle == authorization.handle));
  }

  // A GUI participant is required only when this immutable command actually
  // carries GUI preparation authority. Initial output admission may precede
  // backend GUI preparation; treating that absence as a required-but-missing
  // participant would reject a valid Phase-8 output successor.
  [[nodiscard]] bool RequiresGuiParticipant() const { return guiPreparation.has_value(); }
};

// Exact immutable output-authority equality used when correlating a qualified
// draw or native presentation with the command that remains current. These
// comparisons contain no platform realization state.
[[nodiscard]] inline bool HasSameQualifiedPhysicalAuthorization(
    const OutputPresentationAuthorization& left,
    const OutputPresentationAuthorization& right)
{
  return left.owner == right.owner && left.runtimeOutputRequest == right.runtimeOutputRequest &&
         left.identity.epoch == right.identity.epoch &&
         left.identity.sequence == right.identity.sequence &&
         left.identity.timelineGeneration == right.identity.timelineGeneration &&
         left.handle == right.handle && left.rendererGeneration == right.rendererGeneration &&
         left.displayGeneration == right.displayGeneration &&
         left.settingsGeneration == right.settingsGeneration;
}

[[nodiscard]] inline bool HasSameQualifiedPhysicalOutput(
    const VideoOutputColorState& left,
    const VideoOutputColorState& right)
{
  return left.encoding == right.encoding && left.mode == right.mode &&
         left.renderTarget.minimumLuminanceNits == right.renderTarget.minimumLuminanceNits &&
         left.renderTarget.peakLuminanceNits == right.renderTarget.peakLuminanceNits &&
         left.renderTarget.luminanceSource == right.renderTarget.luminanceSource &&
         left.outputSignal.decision == right.outputSignal.decision &&
         left.outputSignal.equivalence == right.outputSignal.equivalence &&
         HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                  right.outputSignal.staticMetadata);
}

[[nodiscard]] inline bool HasSameQualifiedOutputCommand(
    const CurrentOutputAuthorizationCommand& left,
    const CurrentOutputAuthorizationCommand& right)
{
  return left.mailboxGeneration == right.mailboxGeneration &&
         left.qualificationGeneration == right.qualificationGeneration &&
         HasSameQualifiedPhysicalAuthorization(left.authorization, right.authorization) &&
         left.policy.rendererGeneration == right.policy.rendererGeneration &&
         left.policy.displayGeneration == right.policy.displayGeneration &&
         left.policy.settingsGeneration == right.policy.settingsGeneration &&
         left.policy.execution == right.policy.execution &&
         left.policy.safeFallbackExecution == right.policy.safeFallbackExecution &&
         left.candidatePreparationScope == right.candidatePreparationScope &&
         left.runtimeOutputCandidateScope == right.runtimeOutputCandidateScope &&
         (left.preparation ? left.preparation->metadata.retainedRuntimeMetadata : std::nullopt) ==
             (right.preparation ? right.preparation->metadata.retainedRuntimeMetadata : std::nullopt) &&
         left.runtimeOutputContracts.has_value() == right.runtimeOutputContracts.has_value() &&
         (!left.runtimeOutputContracts ||
          HasSameVideoOutputContracts(*left.runtimeOutputContracts,
                                      *right.runtimeOutputContracts)) &&
         HasSameQualifiedPhysicalOutput(left.policy.desiredOutput, right.policy.desiredOutput);
}

// Preserve an already-authorized candidate-owned image description when the next
// picture comes from the same stream/output lifetime but reports a *different*
// metadata resource.  The new picture does not inherit or replace that resource:
// the sealed candidate retains its original exact owner/metadata binding until
// the coordinator physically promotes or cancels it.  Resource changes outside
// that narrow window still require ordinary output replacement.
[[nodiscard]] inline bool IsCandidateMetadataResourceOnlyFrameAdvance(
    const CurrentOutputAuthorizationCommand& stable,
    const CurrentOutputAuthorizationCommand& next)
{
  if (!stable.candidatePreparationScope || !stable.candidateFrameAuthorization ||
      !stable.preparation || !next.preparation ||
      stable.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      next.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      !stable.candidatePreparationScope->runtimeCandidateOwner.IsValid() ||
      stable.candidatePreparationScope->runtimeGeneration == 0 ||
      stable.candidatePreparationScope->imageDescriptionResourceGeneration == 0 ||
      stable.preparation->metadata.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE ||
      next.preparation->metadata.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE ||
      stable.preparation->metadata.preparedResourceGeneration !=
          stable.candidatePreparationScope->imageDescriptionResourceGeneration ||
      next.preparation->metadata.preparedResourceGeneration == 0 ||
      next.preparation->metadata.preparedResourceGeneration ==
          stable.preparation->metadata.preparedResourceGeneration ||
      stable.authorization.identity.epoch != next.authorization.identity.epoch ||
      stable.authorization.identity.timelineGeneration !=
          next.authorization.identity.timelineGeneration ||
      next.authorization.identity.sequence <= stable.authorization.identity.sequence ||
      !HasSameQualifiedOutputPolicyContract(stable.policy, next.policy))
    return false;

  // A newly qualified *different* candidate always takes the normal replacement
  // path.  A frame without candidate evidence cannot supersede an exact staged
  // metadata owner simply by carrying an unrelated producer generation.
  if (next.candidatePreparationScope &&
      *next.candidatePreparationScope != *stable.candidatePreparationScope)
    return false;

  // Compare every other stable surface, metadata, render-target and GUI fact,
  // excluding only the frame-local target generation (already excluded by the
  // stable-environment predicate).  Never rewrite the real command or scope.
  auto comparable = *next.preparation;
  comparable.metadata.preparedResourceGeneration =
      stable.preparation->metadata.preparedResourceGeneration;
  return HasSameOutputAdapterEnvironment(*stable.preparation, comparable);
}

// A one-shot bridge from an exact renderer draw to the next physical present.
// It carries the already-issued output command; it does not create a second
// output or frame authority.
struct QualifiedVideoDrawToken
{
  // The draw tuple identifies the exact video realization. outputCommand is
  // the independently issued stable output-contract authority; its
  // originating frame may legitimately be different.
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{0};
  CurrentOutputAuthorizationCommand outputCommand;

  [[nodiscard]] bool IsValid() const
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration() &&
           rendererExecutionGeneration != 0 && outputCommand.IsTransportValid();
  }

  bool operator==(const QualifiedVideoDrawToken& other) const
  {
    return identity.epoch == other.identity.epoch && identity.sequence == other.identity.sequence &&
           identity.timelineGeneration == other.identity.timelineGeneration && handle == other.handle &&
           rendererExecutionGeneration == other.rendererExecutionGeneration &&
           outputCommand.mailboxGeneration == other.outputCommand.mailboxGeneration &&
           outputCommand.qualificationGeneration == other.outputCommand.qualificationGeneration;
  }

  bool operator!=(const QualifiedVideoDrawToken& other) const { return !(*this == other); }
};

// Platform-neutral correlation fact published only after a backend has proven
// that this exact qualified draw was successfully submitted through the native
// EGL/Wayland path under the carried output command. This is submission
// evidence, not compositor/display completion. Physical platform lifetime
// proof remains owned by the backend and is deliberately not represented here.
struct QualifiedNativePresentationSubmissionObservation
{
  uint64_t publicationGeneration{0};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{0};
  CurrentOutputAuthorizationCommand outputCommand;

  [[nodiscard]] bool IsValid() const
  {
    return publicationGeneration != 0 && identity.IsPresentationAdmissible() &&
           handle.HasGeneration() && rendererExecutionGeneration != 0 &&
           outputCommand.IsTransportValid();
  }
};

enum class CurrentOutputAuthorizationCommandDeliveryStatus
{
  ACCEPTED,
  DUPLICATE,
  // Physical surface replacement was accepted for this command, invalidated
  // its old preparation lifetime, and requires an exact successor command.
  PENDING,
  STALE,
  REJECTED,
  UNAVAILABLE,
  INVALID,
};

enum class CurrentOutputMailboxEventType
{
  COMMAND,
  INVALIDATION,
};

// Logical output qualification can be revoked without implying that the
// committed physical output ceased to exist. Generic invalidation still tears
// down coordinator state; collector-originated output requalification may
// preserve the exact committed output as the predecessor baseline.
enum class CurrentOutputInvalidationMode
{
  DISCARD_COORDINATOR,
  REQUALIFY_COMMITTED_OUTPUT,
  REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE,
};

// An invalidation revokes the authority/coordinator state observed when it was
// requested. Coordinator-wide counters are not a record identity: one pending
// transaction can become ACTIVE without changing those counters. Keep the
// enqueue-time active/pending/retiring roles and their exact owner/PTA lineage
// so a delayed invalidation cannot discard a promoted successor.
struct CurrentOutputInvalidationProvenance
{
  OutputCoordinatorGenerationState coordinator;

  struct ActiveRecord
  {
    OutputActiveOwnerIdentity ownerIdentity;
    uint64_t outputGeneration{0};
    OutputAuthorizationOwner authorizationOwner{OutputAuthorizationOwner::PRESENTATION};
    VideoPictureIdentity authorizationIdentity;
    uint64_t rendererGeneration{0};
    uint64_t displayGeneration{0};
    uint64_t settingsGeneration{0};
    std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;
    std::optional<PresentationTargetUseCorrelation> targetUse;
    std::optional<OutputTransitionCorrelation> transitionProvenance;
    ActiveOutputRecord::PhysicalAvailability physicalAvailability{
        ActiveOutputRecord::PhysicalAvailability::DRAWABLE};
    OutputResourceTokens resources;
    bool operator==(const ActiveRecord&) const = default;
  };

  struct PendingRecord
  {
    OutputTransitionCorrelation correlation;
    std::optional<PresentationTargetUseCorrelation> targetUse;
    bool operator==(const PendingRecord&) const = default;
  };

  struct RetiringRecord
  {
    uint64_t retirementGeneration{0};
    std::optional<uint64_t> outputGeneration;
    std::optional<PresentationTargetUseCorrelation> targetUse;
    OutputActiveOwnerIdentity ownerIdentity;
    RetiringOutputState state{RetiringOutputState::PENDING};
    RetiringOutputResource surface;
    RetiringOutputResource metadata;
    RetiringOutputResource target;
    RetiringOutputResource runtimeOutputTarget;
    RetiringOutputResource gui;
    bool operator==(const RetiringRecord&) const = default;
  };

  // These are record identities, not another generation clock. In particular, promotion
  // changes a transition from PENDING to ACTIVE while coordinator-wide counters may remain
  // unchanged. The role and exact PTA target must therefore be part of invalidation scope.
  std::optional<ActiveRecord> active;
  std::optional<PendingRecord> pending;
  std::vector<RetiringRecord> retiring;

  [[nodiscard]] static CurrentOutputInvalidationProvenance Capture(
      const VideoOutputCoordinator& coordinator);
  [[nodiscard]] bool Matches(const VideoOutputCoordinator& coordinator) const;
};

struct CurrentOutputMailboxEvent
{
  CurrentOutputMailboxEventType type{CurrentOutputMailboxEventType::INVALIDATION};
  uint64_t qualificationGeneration{0};
  std::optional<CurrentOutputAuthorizationCommand> command;
  // Commands published while runtime activation is deferred have not yet crossed the platform
  // handoff boundary. The drain must deliver them before applying their authority event.
  bool requiresPlatformHandoff{false};
  CurrentOutputInvalidationMode invalidationMode{
      CurrentOutputInvalidationMode::DISCARD_COORDINATOR};
  std::optional<CurrentOutputInvalidationProvenance> invalidationProvenance;
};

// Exact physical facts for an already-live Vulkan output. The window system stages these only
// after validating its active runtime/Wayland target against PresentationTargetAuthority; the
// authority later adopts them only when a qualified output command names that same target.
struct OutputExistingPhysicalBaselineFacts
{
  PresentationTargetUseCorrelation targetUse;
  OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{0};
  uint64_t swapchainGeneration{0};
  uint64_t executionContextGeneration{0};
  OutputSurfacePreparationProducerFacts surface;
  // Realized drawable extent. Required by geometry-only replacement so the coordinator adopts
  // the dimensions that were built for this exact native target, rather than caller-selected
  // dimensions that merely happen to differ from its predecessor.
  uint32_t drawableWidth{0};
  uint32_t drawableHeight{0};

  [[nodiscard]] bool IsValid() const
  {
    return targetUse.IsValid() && runtimeOwner.IsValid() && runtimeGeneration != 0 &&
           swapchainGeneration != 0 && executionContextGeneration != 0 && surface.IsValid() &&
           surface.availability == OutputPreparationAvailability::AVAILABLE;
  }
};

// The exact old physical output whose PTA role has already moved to RETIRING after
// the new GUI-only SDR swapchain received its own PRESENTED acknowledgement. The old
// output may be either an SDR GUI baseline or a PQ VIDEO_GUI runtime. This is a narrow
// semantic-replacement input, not a video-output transition ticket.
struct OutputPresentedGuiSdrPredecessor
{
  PresentationTargetUseCorrelation targetUse;
  OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{0};
  uint64_t swapchainGeneration{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return targetUse.IsValid() && runtimeOwner.IsValid() && runtimeGeneration != 0 &&
           swapchainGeneration != 0;
  }
};

// Exact predecessor evidence for a GUI-only SDR handoff where the new target differs only by
// drawable generation. Kept distinct so the same-drawable replacement contract stays strict.
struct OutputPresentedGuiGeometryPredecessor
{
  PresentationTargetUseCorrelation targetUse;
  OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{0};
  uint64_t swapchainGeneration{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return targetUse.IsValid() && runtimeOwner.IsValid() && runtimeGeneration != 0 &&
           swapchainGeneration != 0;
  }
};

enum class CurrentOutputMailboxResult
{
  PUBLISHED,
  INVALIDATED,
  EMPTY,
  TRANSFERRED_TO_PLATFORM,
  GENERATION_EXHAUSTED,
  ALLOCATION_FAILED,
  DEFERRED,
};

enum class SystemNeutralOutputCompletionLedgerResult
{
  PREPARED,
  ACCEPTED,
  COMPLETED_SUCCESS,
  COMPLETED_FAILURE,
  CANCELLED,
  DUPLICATE,
  STALE,
  INVALID,
};

// Application-scoped transport ledger for exact system-neutral output commands. This records
// command admission and terminal delivery only; physical/current output truth remains owned by
// the platform output coordinator.
class SystemNeutralOutputCompletionLedger
{
public:
  [[nodiscard]] SystemNeutralOutputCompletionLedgerResult Prepare(
      const CurrentOutputAuthorizationCommand& command);
  [[nodiscard]] SystemNeutralOutputCompletionLedgerResult Accept(
      const CurrentOutputAuthorizationCommand& command);
  [[nodiscard]] SystemNeutralOutputCompletionLedgerResult RejectAdmission(
      const CurrentOutputAuthorizationCommand& command);
  [[nodiscard]] SystemNeutralOutputCompletionLedgerResult Complete(
      const CurrentOutputAuthorizationCommand& command, bool physicalSuccess);
  [[nodiscard]] SystemNeutralOutputCompletionLedgerResult Cancel(
      const CurrentOutputAuthorizationCommand& command);
  void CancelPending() noexcept;
  [[nodiscard]] size_t OutstandingCount();

private:
  struct Entry
  {
    CurrentOutputAuthorizationCommand command;
    SystemNeutralOutputCompletionLedgerResult result{
        SystemNeutralOutputCompletionLedgerResult::PREPARED};
  };

  [[nodiscard]] Entry* FindExact(const CurrentOutputAuthorizationCommand& command) noexcept;
  [[nodiscard]] const Entry* FindExact(
      const CurrentOutputAuthorizationCommand& command) const noexcept;
  [[nodiscard]] bool HasConflictingIdentity(
      const CurrentOutputAuthorizationCommand& command) const noexcept;

  std::mutex m_mutex;
  // Only PREPARED/ACCEPTED native obligations are retained. Mailbox generations are assigned
  // monotonically by the application-lifetime CurrentOutputAuthorizationMailbox before a
  // command can be submitted. The high-water mark therefore rejects an absent terminal replay
  // without retaining one tombstone per completed command. Earlier commands already admitted
  // remain independently addressable in m_entries and may complete out of order.
  std::map<uint64_t, Entry> m_entries;
  uint64_t m_highestPreparedMailboxGeneration{0};
  bool m_cancelled{false};
};

class CurrentOutputAuthorizationMailbox
{
public:
  [[nodiscard]] CurrentOutputMailboxResult Publish(CurrentOutputAuthorizationCommand command);
  [[nodiscard]] CurrentOutputMailboxResult Invalidate(
      CurrentOutputInvalidationMode mode =
          CurrentOutputInvalidationMode::DISCARD_COORDINATOR,
      std::optional<CurrentOutputInvalidationProvenance> provenance = std::nullopt);
  // Unlike Peek(), this exposes the exact latest command even while a prior invalidation is still
  // pending for the output authority. It is used only by the publisher to copy its just-assigned
  // transport command before releasing the mailbox lock.
  [[nodiscard]] std::optional<CurrentOutputAuthorizationCommand> LatestCommand() const;
  // A coalesced non-timeline invalidation must not inherit the timeline-only rebind exception.
  // Preserve the original generation and provenance, but restore ordinary requalification.
  void DisallowPendingTimelineRebind() noexcept;
  [[nodiscard]] std::optional<CurrentOutputMailboxEvent> Peek() const;
  [[nodiscard]] bool Matches(const CurrentOutputMailboxEvent& event) const;
  [[nodiscard]] bool Consume(const CurrentOutputMailboxEvent& event);
  [[nodiscard]] CurrentOutputMailboxResult TransferSystemNeutralToPlatform(
      const CurrentOutputAuthorizationCommand& command);
  [[nodiscard]] std::optional<CurrentOutputMailboxEvent> Take();
  [[nodiscard]] bool BeginActivationDeferral(OutputTransitionCorrelation correlation);
  [[nodiscard]] bool EndActivationDeferral(OutputTransitionCorrelation correlation) noexcept;
  void EndActivationDeferralAfterValidation(OutputTransitionCorrelation correlation) noexcept;
  [[nodiscard]] bool ActivationDeferred() const noexcept
  {
    return m_activationDeferral.has_value();
  }
  [[nodiscard]] std::optional<OutputTransitionCorrelation> ActivationDeferral() const noexcept
  {
    return m_activationDeferral;
  }
  [[nodiscard]] uint64_t QualificationGeneration() const { return m_qualificationGeneration; }
  [[nodiscard]] bool Empty() const
  {
    return m_activationDeferredEvents.empty() && !m_pendingInvalidation && !m_latestCommand;
  }
  [[nodiscard]] size_t PendingCount() const
  {
    return m_activationDeferredEvents.size() + static_cast<size_t>(m_pendingInvalidation.has_value()) +
           (m_activationDeferredEvents.empty() ? static_cast<size_t>(m_latestCommand.has_value()) : 0U);
  }

private:
  friend class VideoOutputAuthorityTestAccess;
  friend class ::CTestRenderManagerFlushAccess;

  uint64_t m_mailboxGeneration{0};
  uint64_t m_qualificationGeneration{1};
  std::optional<uint64_t> m_pendingInvalidation;
  CurrentOutputInvalidationMode m_pendingInvalidationMode{
      CurrentOutputInvalidationMode::DISCARD_COORDINATOR};
  std::optional<CurrentOutputInvalidationProvenance> m_pendingInvalidationProvenance;
  std::optional<CurrentOutputAuthorizationCommand> m_latestCommand;
  std::optional<OutputTransitionCorrelation> m_activationDeferral;
  std::deque<CurrentOutputMailboxEvent> m_activationDeferredEvents;
};

enum class VideoOutputAuthorityClassification
{
  NEW_AUTHORIZATION,
  SYSTEM_NEUTRAL_IDLE,
  UNCHANGED,
  CONTRACT_CHANGED,
  REJECTED,
  STALE_INVALIDATION,
};

enum class VideoOutputAuthorityReason
{
  NONE,
  STALE_MAILBOX_GENERATION,
  INVALID_COMMAND_TRANSPORT,
  MISSING_ADAPTER_PREPARATION,
  CONTRACT_BUILD_REJECTED,
  COORDINATOR_REJECTED,
  GENERATION_EXHAUSTED,
  STALE_CANDIDATE_PRESENTATION_TARGET,
  ROUTINE_PREDECESSOR_FRAME_DEFERRED,
};

struct VideoOutputAuthorityObservation
{
  VideoOutputAuthorityClassification classification{VideoOutputAuthorityClassification::REJECTED};
  VideoOutputAuthorityReason reason{VideoOutputAuthorityReason::NONE};
  VideoOutputContractBuildStatus buildStatus{VideoOutputContractBuildStatus::VALID};
  uint64_t observationGeneration{0};
  std::optional<uint64_t> transitionGeneration;
  std::optional<OutputTransitionCorrelation> correlation;
  std::optional<OutputCoordinatorResult> coordinatorRequest;
  bool shouldLog{false};
};

enum class OutputOwnerBindingStatus
{
  BOUND,
  DUPLICATE,
  NOT_REQUIRED,
  WAITING_FOR_OTHER_RESOURCE,
  WAITING_FOR_RENDER_TARGET,
  STALE_TRANSITION,
  INVALID,
  CONFLICT,
  TOKEN_EXHAUSTED,
};

enum class OutputOwnerBindingPromotionFailure
{
  NONE,
  ACTIVATION_SURFACE_TOKEN,
  SUCCESSOR_SURFACE_GENERATION,
  READY_REQUIREMENT_WITHOUT_TOKEN,
  NOT_REQUIRED_REQUIREMENT_WITH_TOKEN,
  CHANGED_BINDING_REQUIREMENT,
  CHANGED_BINDING_COUNT,
  RUNTIME_BINDING_REQUIREMENT,
  MULTIPLE_SUCCESSOR_RUNTIME_OWNERS,
  RUNTIME_BINDING_COUNT,
  CANDIDATE_SURFACE_BINDING_COUNT,
  ACTIVE_OWNER_IDENTITY,
  TERMINAL_PREDECESSOR_SURFACE_BINDING_COUNT,
  ACTIVE_METADATA_PROVENANCE,
  ACTIVE_BINDING_COUNT,
  EXCEPTION,
};

struct OutputOwnerBindingPromotionDiagnostics
{
  OutputOwnerBindingPromotionFailure failure{OutputOwnerBindingPromotionFailure::NONE};
  std::optional<OutputResourceKind> resourceKind;
  size_t matchingBindings{};
};

enum class OutputActivationTransactionPreparationStage
{
  NONE,
  MAILBOX_CORRELATION,
  COORDINATOR_PREPARATION,
  OWNER_BINDING_PROMOTION,
  BOUND,
};

struct OutputActivationTransactionPreparationDiagnostics
{
  OutputActivationTransactionPreparationStage stage{
      OutputActivationTransactionPreparationStage::NONE};
  OutputCoordinatorResultCode coordinatorResult{OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  OutputOwnerBindingStatus ownerBindingStatus{OutputOwnerBindingStatus::INVALID};
  uint64_t coordinatorPhysicalActivationPlanGeneration{};
  OutputOwnerBindingPromotionDiagnostics ownerBinding;
};

enum class OutputOwnerBindingLifecycle
{
  PENDING,
  PREPARED,
  ACTIVE,
  RETIRING,
  TERMINAL,
  FAILED,
};

enum class OutputOwnerRetirementStatus
{
  UPDATED,
  COMPLETE,
  TERMINAL_AFTER_COORDINATOR_INVALIDATION,
  FAILED,
  STALE,
};

struct OutputOwnerRetirementResult
{
  OutputOwnerRetirementStatus status{OutputOwnerRetirementStatus::STALE};
  OutputCoordinatorResult coordinator;
};

// Integration-layer correlation between one exact owner resource and the opaque identity
// allocated by VideoOutputCoordinator. The owner generation remains provenance, never the token.
struct OutputOwnerResourceBinding
{
  // Optional immutable creation provenance. Startup-adopted physical resources have no creating
  // output transition.
  std::optional<OutputTransitionCorrelation> correlation;
  // Current coordinator owner. It is assigned on activation/adoption and transferred without
  // changing the physical token or creation provenance.
  OutputActiveOwnerIdentity currentOwner;
  OutputResourceKind kind{OutputResourceKind::METADATA};
  OutputResourceRequirement requirement;
  // For METADATA this is the exact promoted Wayland preparation lifetime, owned by the active
  // output authority outside VulkanRuntimeBundle. It is not the candidate-local PQ image
  // description held and retired by a runtime bundle.
  std::optional<uint64_t> ownerResourceGeneration;
  // Current runtime owner where applicable. Creation owner remains separately auditable.
  std::optional<OutputOwnerInstanceIdentity> ownerInstanceIdentity;
  std::optional<OutputOwnerInstanceIdentity> creationOwnerInstanceIdentity;
  OutputOwnerBindingLifecycle lifecycle{OutputOwnerBindingLifecycle::PENDING};
};

// A read-only, fully validated owner-binding promotion plan. Indices refer to the observer's
// append-only binding registry and are guarded by bindingRevision. The plan is prepared before
// coordinator publication and applied only after the matching coordinator activation commits.
struct OutputOwnerBindingPromotionTicket
{
  struct SealedBinding
  {
    size_t index{};
    OutputOwnerResourceBinding binding;
  };

  OutputTransitionCorrelation correlation;
  OutputCoordinatorActivationTicket activation;
  uint64_t bindingRevision{};
  // A promotion may be held across asynchronous presentation feedback. Retain the exact
  // bindings this plan will mutate so unrelated registry revisions do not revoke it, while any
  // change to one of these physical owners still makes the plan stale.
  std::vector<SealedBinding> sealedBindings;
  std::vector<size_t> activate;
  std::vector<size_t> transfer;
  std::vector<size_t> retire;
  std::vector<size_t> terminalize;
  std::optional<OutputOwnerInstanceIdentity> successorOwnerInstanceIdentity;
  // For a transferred physical surface, bind the successor's exact Wayland swapchain
  // generation at the same sealed promotion boundary as the owner transfer.
  std::optional<uint64_t> successorSurfaceResourceGeneration;
  std::optional<uint64_t> sealedSuccessorSurfaceResourceGeneration;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return correlation.IsValid() && activation.IsValid() && bindingRevision != 0 &&
           successorSurfaceResourceGeneration == sealedSuccessorSurfaceResourceGeneration;
  }
};

struct OutputActivationTransaction
{
  // One VideoOutputAuthority owns both the coordinator-output and runtime-binding registries.
  // The owner-binding proof incorporates the coordinator activation proof and additionally seals
  // the exact runtime bindings to mutate. Either registry can invalidate its proof independently;
  // the transaction revalidates both at the common commit boundary.
  OutputTransitionCorrelation correlation;
  OutputCoordinatorActivationTicket coordinator;
  OutputOwnerBindingPromotionTicket ownerBindings;
  PhysicalActivationPlan physicalPlan;

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool planLineage = physicalPlan.IsValid()
                                 ? physicalPlan.correlation == correlation &&
                                       physicalPlan.generation ==
                                           coordinator.physicalActivationPlanGeneration
                                 : coordinator.physicalActivationPlanGeneration == 0;
    return planLineage && correlation.IsValid() && coordinator.IsValid() && ownerBindings.IsValid() &&
           ownerBindings.correlation == correlation && ownerBindings.activation == coordinator;
  }
};

//! Prepared exact abandonment of a post-execution physical activation. This seals existing
//! coordinator and owner-binding authority; it does not create another output-current authority.
struct OutputActivationAbandonmentTicket
{
  OutputTransitionCorrelation correlation;
  OutputCoordinatorActivationAbandonmentTicket coordinator;
  OutputOwnerBindingPromotionTicket ownerBindings;
  OutputOwnerInstanceIdentity candidateRuntimeOwner;
  std::vector<size_t> terminalizeCandidateBindings;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return correlation.IsValid() && coordinator.IsValid() &&
           coordinator.correlation == correlation && ownerBindings.IsValid() &&
           ownerBindings.correlation == correlation && !terminalizeCandidateBindings.empty();
  }
};

enum class OutputActivationCommitGateResult
{
  COMMITTED,
  BUSY,
  STALE,
};

enum class OutputActivationDeferralResult
{
  BEGUN,
  WAITING_FOR_PENDING_READY,
  STALE_CORRELATION,
};

// The callback first revalidates host/runtime tickets while the final gate is held. Returning
// false leaves every authority untouched; after it returns true its publication segment is
// contractually no-fail.
using OutputActivationCommitFunction = bool (*)(void*) noexcept;

struct PreparedVideoOutputAuthorityEvent
{
  CurrentOutputMailboxEvent event;
  std::optional<VideoOutputContractBuildResult> build;
};

[[nodiscard]] PreparedVideoOutputAuthorityEvent PrepareVideoOutputAuthorityEvent(
    const CurrentOutputMailboxEvent& event);

// Evidence from a compatibility backend that has already installed its physical output.
// No native runtime output pool is involved. All generations name real producer lifetimes.
struct ExternalOutputActivationEvidence
{
  OutputOwnerInstanceIdentity surfaceOwner;
  uint64_t surfaceGeneration{0};
  PhysicalOutputSurfaceContract surface;
  uint64_t metadataGeneration{0};
  std::optional<GuiCompositeResourceIdentity> gui;
  uint64_t destroyedSurfaceGeneration{0};
};

class VideoOutputAuthority
{
public:
  [[nodiscard]] VideoOutputAuthorityObservation Observe(const CurrentOutputMailboxEvent& event,
                                                     uint64_t currentQualificationGeneration,
                                                     std::optional<PresentationTargetUseCorrelation>
                                                         exactActiveTarget = std::nullopt);
  [[nodiscard]] VideoOutputAuthorityObservation CommitPrepared(
      const PreparedVideoOutputAuthorityEvent& prepared, uint64_t currentQualificationGeneration,
      std::optional<PresentationTargetUseCorrelation> exactActiveTarget = std::nullopt,
      std::optional<PresentationTargetUseCorrelation> exactCurrentCandidateTarget = std::nullopt);
  // Only a successfully requalified timeline invalidation needs a fresh active-target
  // observation at the subsequent command commit. Caller holds the output authority mutex.
  [[nodiscard]] bool NeedsTimelineRebindWitness() const noexcept
  {
    return m_requiresRequalification && m_timelineRequalification.has_value();
  }
  [[nodiscard]] const VideoOutputCoordinator& Coordinator() const { return m_coordinator; }
  [[nodiscard]] uint64_t OwnerBindingRevision() const noexcept { return m_ownerBindingRevision; }
  // Caller holds the transition service mutex and has independently qualified the current
  // physical output. Never call this for a native runtime candidate.
  [[nodiscard]] OutputOwnerBindingStatus ReconcileExternalOutputActivation(
      OutputTransitionCorrelation correlation,
      const CurrentOutputAuthorizationCommand& command,
      const ExternalOutputActivationEvidence& evidence);
  [[nodiscard]] OutputCoordinatorResult PrepareCoordinatorActivation(
      OutputTransitionCorrelation correlation,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      OutputCoordinatorActivationTicket& ticket);
  [[nodiscard]] OutputCoordinatorResult PreparePhysicalActivationPlan(
      OutputTransitionCorrelation correlation,
      PhysicalActivationPlan& plan,
      PhysicalActivationPlanContext context = {});
  [[nodiscard]] OutputCoordinatorResult PrepareCoordinatorActivation(
      const PhysicalActivationPlan& plan,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      OutputCoordinatorActivationTicket& ticket);
  [[nodiscard]] bool StageExistingPhysicalBaseline(
      OutputExistingPhysicalBaselineFacts facts) noexcept;
  [[nodiscard]] const std::optional<OutputExistingPhysicalBaselineFacts>&
  ExistingPhysicalBaseline() const noexcept
  {
    return m_existingPhysicalBaseline;
  }
  [[nodiscard]] OutputCoordinatorResult AdoptExistingPhysicalBaseline(
      const OutputExistingPhysicalBaselineFacts& facts,
      const VideoOutputContracts& contracts) noexcept;
  // Called only for the exact GUI-only SDR successor after successor PRESENTED. The
  // retained predecessor may be an SDR GUI baseline or a PQ VIDEO_GUI runtime. All old
  // physical tokens enter normal owner retirement.
  [[nodiscard]] OutputCoordinatorResult AdoptPresentedGuiSdrReplacement(
      const OutputPresentedGuiSdrPredecessor& predecessor,
      const OutputExistingPhysicalBaselineFacts& successor,
      const VideoOutputContracts& contracts) noexcept;
  [[nodiscard]] OutputCoordinatorResult AdoptPresentedGuiGeometryReplacement(
      const OutputPresentedGuiGeometryPredecessor& predecessor,
      const OutputExistingPhysicalBaselineFacts& successor,
      const VideoOutputContracts& contracts) noexcept;
  [[nodiscard]] OutputCoordinatorResult BeginCoordinatorDestructiveActivation(
      OutputTransitionCorrelation correlation);
  [[nodiscard]] OutputCoordinatorResult BeginCoordinatorDestructiveActivation(
      const PhysicalActivationPlan& plan);
  [[nodiscard]] bool AbortCoordinatorDestructiveActivationBeforeDisposition(
      OutputTransitionCorrelation correlation, uint64_t activationAttemptGeneration) noexcept;
  [[nodiscard]] bool RequiresCoordinatorDestructiveSurfaceActivation(
      OutputTransitionCorrelation correlation) const noexcept;
  [[nodiscard]] std::optional<uint64_t> CoordinatorDestructiveActivationAttempt(
      OutputTransitionCorrelation correlation) const noexcept;
  [[nodiscard]] bool CoordinatorPreviousSurfaceDestroyed(
      OutputTransitionCorrelation correlation) const noexcept;
  [[nodiscard]] OutputCoordinatorResult RecordCoordinatorSurfaceDisposition(
      OutputTransitionCorrelation correlation,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] OutputCoordinatorResult RecordCoordinatorSurfaceDisposition(
      const PhysicalActivationPlan& plan,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] std::optional<OutputResourceToken> PreparedSurfaceOwnerToken(
      OutputTransitionCorrelation correlation) const noexcept;
  [[nodiscard]] bool IsCoordinatorActivationCurrent(
      OutputCoordinatorActivationTicket ticket) const noexcept;
  void CommitCoordinatorActivation(OutputCoordinatorActivationTicket ticket) noexcept;
  void CancelCoordinatorActivation(OutputCoordinatorActivationTicket ticket) noexcept;
  // Compatibility view derived from the retained exact command. No second authorization copy
  // is stored by the authority.
  [[nodiscard]] std::optional<OutputPresentationAuthorization> Authorization() const
  {
    return m_currentCommand ? std::optional{m_currentCommand->authorization} : std::nullopt;
  }
  // The output authority already owns the current accepted command's authority. Retain
  // its immutable transport identity after mailbox consumption so preparation can never
  // reconstruct command ordering from authorization alone.
  [[nodiscard]] const std::optional<CurrentOutputAuthorizationCommand>& CurrentCommand() const
  {
    return m_currentCommand;
  }
  [[nodiscard]] OutputOwnerBindingStatus ReportMetadataOwnerReady(
      OutputTransitionCorrelation correlation,
      std::optional<uint64_t> preparedResourceGeneration);
  [[nodiscard]] OutputOwnerBindingStatus ReportGuiOwnerReady(
      OutputTransitionCorrelation correlation,
      std::optional<GuiCompositeResourceIdentity> resource);
  [[nodiscard]] OutputOwnerBindingStatus RegisterRuntimeOutputOwnersCandidate(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity ownerIdentity,
      std::optional<GuiCompositeResourceIdentity> directGuiOwner = std::nullopt);
  [[nodiscard]] OutputOwnerBindingStatus CancelRuntimeOutputOwnersCandidate(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity ownerIdentity) noexcept;
  [[nodiscard]] OutputOwnerBindingStatus CancelUnsubmittedVideoGuiCandidate(
      const OutputActivationTransaction& reservation,
      OutputOwnerInstanceIdentity ownerIdentity,
      OutputSurfaceEncoding expectedEncoding = OutputSurfaceEncoding::PQ) noexcept;
  // Observe retained runtime metadata only for an exact recovered frame on the
  // committed target. Caller has validated the current work ticket and PTA lease.
  [[nodiscard]] std::optional<OutputImageDescriptionPreparationPublication>
  ObserveRetainedPqTimelineMetadata(
      const CurrentOutputAuthorizationCommand& command,
      const VideoPresentationWorkTicket& ticket,
      const PresentationTargetUseCorrelation& exactActiveTarget) const;
  //! Whether the exact current physical output already owns the requested description.
  [[nodiscard]] bool HasActiveRuntimeMetadataFor(
      const CurrentOutputAuthorizationCommand& command,
      const OutputImageDescriptionContract& description) const noexcept;
  [[nodiscard]] const OutputOwnerResourceBinding* MetadataOwnerBinding() const
  {
    return FindOwnerBinding(OutputResourceKind::METADATA);
  }
  [[nodiscard]] const OutputOwnerResourceBinding* GuiOwnerBinding() const
  {
    return FindOwnerBinding(OutputResourceKind::GUI_COMPOSITE);
  }
  [[nodiscard]] const std::vector<OutputOwnerResourceBinding>& OwnerBindings() const noexcept
  {
    return m_ownerBindings;
  }
  [[nodiscard]] std::vector<OutputOwnerResourceBinding> OwnerBindingsFor(
      OutputTransitionCorrelation correlation) const;
  [[nodiscard]] std::vector<OutputOwnerResourceBinding> OwnerBindingsFor(
      OutputActiveOwnerIdentity ownerIdentity) const;
  [[nodiscard]] OutputOwnerBindingStatus MarkOwnerBindingsActive(
      OutputTransitionCorrelation correlation);
  // An abandoned, unactivated candidate may leave its runtime-scoped GUI token
  // PENDING after the coordinator discarded its prepared target. This is exact
  // *cancellation*, never a completion of an ACTIVE/RETIRING physical owner.
  // The caller must independently prove runtime-local and GUI pool quiescence.
  [[nodiscard]] OutputOwnerBindingStatus CancelAbandonedGuiCandidateBinding(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity owner,
      GuiCompositeResourceIdentity resource,
      OutputResourceToken token) noexcept;
  // The caller must prove the exact never-presented candidate image description is terminal.
  [[nodiscard]] OutputOwnerBindingStatus CancelAbandonedMetadataCandidateBinding(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity owner,
      uint64_t resourceGeneration,
      OutputResourceToken token) noexcept;
  [[nodiscard]] OutputOwnerBindingStatus PrepareOwnerBindingPromotion(
      OutputTransitionCorrelation correlation,
      OutputCoordinatorActivationTicket activation,
      OutputOwnerBindingPromotionTicket& ticket,
      OutputOwnerBindingPromotionDiagnostics* diagnostics = nullptr,
      std::optional<uint64_t> successorSurfaceResourceGeneration = std::nullopt) const noexcept;
  [[nodiscard]] bool IsOwnerBindingPromotionCurrent(
      const OutputOwnerBindingPromotionTicket& ticket) const noexcept;
  void CommitOwnerBindingPromotion(const OutputOwnerBindingPromotionTicket& ticket) noexcept;
  [[nodiscard]] OutputOwnerBindingStatus MarkOwnerBindingRetiring(
      uint64_t retirementGeneration,
      OutputResourceKind kind,
      OutputResourceToken token);
  [[nodiscard]] OutputOwnerBindingStatus MarkOwnerBindingRetiring(
      OutputActiveOwnerIdentity ownerIdentity,
      OutputResourceKind kind,
      OutputResourceToken token);
  [[nodiscard]] OutputOwnerRetirementResult CompleteOwnerResourceRetirement(
      uint64_t retirementGeneration,
      OutputResourceKind kind,
      OutputResourceToken token,
      OutputResourceCompletion completion);
  [[nodiscard]] OutputOwnerRetirementResult CompleteOwnerResourceRetirement(
      OutputActiveOwnerIdentity ownerIdentity,
      OutputResourceKind kind,
      OutputResourceToken token,
      OutputResourceCompletion completion);
  [[nodiscard]] std::optional<OutputResourceToken> PendingSurfaceOwnerToken(
      OutputTransitionCorrelation correlation) const noexcept;

private:
  friend class VideoOutputTransitionService;
  friend class VideoOutputAuthorityTestAccess;
  friend class ::CTestRenderManagerFlushAccess;
  friend class ::CTestVulkanNativeTransportAccess;

  // CommitPrepared branches. The two that return true have finished the commit early.
  [[nodiscard]] bool CommitInvalidationEvent(
      const CurrentOutputMailboxEvent& event, uint64_t currentQualificationGeneration,
      const std::optional<PresentationTargetUseCorrelation>& exactActiveTarget,
      VideoOutputAuthorityObservation& observation);
  void CommitFirstAuthorization(const CurrentOutputMailboxEvent& event,
                                const VideoOutputContractBuildResult& built,
                                const std::optional<ActiveOutputRecord>& activeBeforeBaseline,
                                const std::optional<PendingOutputRecord>& pendingBeforeBaseline,
                                VideoOutputAuthorityObservation& observation);
  [[nodiscard]] bool CommitSuccessorAuthorization(
      const CurrentOutputMailboxEvent& event, const VideoOutputContractBuildResult& built,
      const std::optional<PresentationTargetUseCorrelation>& exactActiveTarget,
      bool exactCandidateVideoTargetSuccessor, VideoOutputAuthorityObservation& observation);
  [[nodiscard]] OutputCoordinatorResult AdoptPresentedGuiReplacement(
      const PresentationTargetUseCorrelation& predecessorTargetUse,
      OutputOwnerInstanceIdentity predecessorRuntimeOwner,
      uint64_t predecessorRuntimeGeneration,
      uint64_t predecessorSwapchainGeneration,
      const OutputExistingPhysicalBaselineFacts& successor,
      const VideoOutputContracts& contracts,
      bool geometryOnly) noexcept;

  [[nodiscard]] uint64_t NextObservationGeneration();
  [[nodiscard]] OutputOwnerBindingStatus ReportOwnerReady(
      OutputTransitionCorrelation correlation,
      OutputResourceKind kind,
      std::optional<uint64_t> ownerResourceGeneration,
      std::optional<OutputOwnerInstanceIdentity> ownerInstanceIdentity = std::nullopt);
  [[nodiscard]] OutputOwnerBindingStatus TryMarkCoordinatorReady();
  [[nodiscard]] VideoOutputAuthorityObservation CommitRuntimeOutputCandidate(
      VideoOutputAuthorityObservation observation,
      const CurrentOutputMailboxEvent& event,
      uint64_t currentQualificationGeneration,
      const VideoOutputContracts& contracts);
  [[nodiscard]] const OutputOwnerResourceBinding* FindOwnerBinding(
      OutputResourceKind kind) const noexcept;
  [[nodiscard]] const OutputOwnerResourceBinding* FindOwnerBinding(
      OutputTransitionCorrelation correlation,
      OutputResourceKind kind,
      OutputOwnerBindingLifecycle lifecycle) const noexcept;
  [[nodiscard]] bool RequiresMetadataOwnerReplacement(
      const VideoOutputContractChangePlan& changes,
      const PendingOutputRecord& pending) const noexcept;
  [[nodiscard]] bool RequiresGuiCompositeOwnerReplacement(
      const VideoOutputContractChangePlan& changes,
      const PendingOutputRecord& pending) const noexcept;
  [[nodiscard]] bool RetainedRuntimeMetadataMatchesActive(
      const OutputImageDescriptionPreparation& requested) const noexcept;
  [[nodiscard]] bool MetadataPhysicalPreparationMatchesActive(
      const OutputImageDescriptionPreparation& requested) const noexcept;
  void MarkCorrelationBindingsRetiring(OutputTransitionCorrelation correlation) noexcept;
  void TryCompletePresentedGuiSdrPending() noexcept;
  void BumpOwnerBindingRevision() noexcept;
  void CommitCoordinatorActivationAfterValidation() noexcept;
  void CommitOwnerBindingPromotionAfterValidation(
      const OutputOwnerBindingPromotionTicket& ticket) noexcept;
  void CommitOwnerBindingAbandonmentAfterValidation(
      const OutputActivationAbandonmentTicket& ticket) noexcept;

  VideoOutputCoordinator m_coordinator;
  std::optional<CurrentOutputAuthorizationCommand> m_currentCommand;
  // Exact evidence from CancelRuntimeOutputOwnersCandidate, not a guess from
  // REQUESTED state. Never reused for a subsequent candidate or correlation.
  struct CancelledRuntimeCandidate
  {
    OutputTransitionCorrelation correlation;
    OutputOwnerInstanceIdentity owner;
  };
  std::optional<CancelledRuntimeCandidate> m_cancelledRuntimeCandidate;
  struct PresentedGuiSdrCompletion
  {
    PresentationTargetUseCorrelation target;
    OutputActiveOwnerIdentity activeOwner;
  };
  std::optional<PresentedGuiSdrCompletion> m_presentedGuiSdrCompletion;
  std::vector<OutputOwnerResourceBinding> m_ownerBindings;
  uint64_t m_ownerBindingRevision{1};
  uint64_t m_qualificationGeneration{1};
  uint64_t m_observationGeneration{0};
  bool m_requiresRequalification{false};
  // Enqueue-time exact physical predecessor of a successfully reconciled timeline invalidation.
  // This is output provenance only, not permission to execute a new frame.
  std::optional<CurrentOutputInvalidationProvenance> m_timelineRequalification;
  std::optional<OutputExistingPhysicalBaselineFacts> m_existingPhysicalBaseline;
  bool m_baselineAdoptionDecisionLogged{false};
  std::optional<VideoOutputAuthorityClassification> m_lastLoggedClassification;
  std::optional<VideoOutputAuthorityReason> m_lastLoggedReason;
  // One log per changed coordinator-readiness state for a transition. This is diagnostic only;
  // owner bindings and their exact qualification remain authoritative.
  std::array<uint64_t, 6> m_lastCoordinatorReadinessDiagnosticKey{};
  bool m_lastCoordinatorReadinessDiagnosticKeyValid{};
  std::array<uint64_t, 7> m_lastRuntimeOwnerRegistrationFailureKey{};
  bool m_lastRuntimeOwnerRegistrationFailureKeyValid{};
};

// Application-presentation-lifetime owner for the existing output transition
// transport and authority. The mutex, mailbox, and authority form one synchronized
// state unit: mailbox qualification generations must not restart when a video
// RenderManager is replaced.
class VideoOutputTransitionService
{
public:
  struct PresentationTargetVideoRetirementFacts
  {
    PresentationTargetGeneration generation;
    PresentationTargetIdentity identity;
    std::optional<PresentationTargetRetirementEvidenceState> frameReferences;
    std::vector<PresentationTargetRealizationParticipantIdentity> realizations;
    std::vector<PresentationTargetRealizationParticipantIdentity> terminalities;
  };

  [[nodiscard]] CurrentOutputAuthorizationMailbox& Mailbox() noexcept { return m_mailbox; }
  [[nodiscard]] const CurrentOutputAuthorizationMailbox& Mailbox() const noexcept
  {
    return m_mailbox;
  }
  [[nodiscard]] VideoOutputAuthority& Authority() noexcept { return m_authority; }
  [[nodiscard]] const VideoOutputAuthority& Authority() const noexcept { return m_authority; }
  [[nodiscard]] std::mutex& Mutex() noexcept { return m_mutex; }
  [[nodiscard]] std::mutex& Mutex() const noexcept { return m_mutex; }
  [[nodiscard]] VideoOutputAuthorityObservation AdmitRuntimeOutputCandidate(
      CurrentOutputAuthorizationCommand command);
  [[nodiscard]] OutputOwnerBindingStatus RegisterRuntimeOutputOwnersCandidate(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity ownerIdentity,
      std::optional<GuiCompositeResourceIdentity> directGuiOwner = std::nullopt);
  [[nodiscard]] OutputOwnerBindingStatus CancelRuntimeOutputOwnersCandidate(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity ownerIdentity) noexcept;
  [[nodiscard]] OutputOwnerBindingStatus CancelAbandonedGuiCandidateBinding(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity owner,
      GuiCompositeResourceIdentity resource,
      OutputResourceToken token) noexcept;
  // The caller must prove the exact never-presented candidate image description is terminal.
  [[nodiscard]] OutputOwnerBindingStatus CancelAbandonedMetadataCandidateBinding(
      OutputTransitionCorrelation correlation,
      OutputOwnerInstanceIdentity owner,
      uint64_t resourceGeneration,
      OutputResourceToken token) noexcept;
  [[nodiscard]] OutputActivationDeferralResult BeginActivationDeferral(
      OutputTransitionCorrelation correlation);
  [[nodiscard]] bool EndActivationDeferral(OutputTransitionCorrelation correlation) noexcept;
  [[nodiscard]] OutputCoordinatorResult PreparePhysicalActivationPlan(
      OutputTransitionCorrelation correlation,
      PhysicalActivationPlan& plan,
      PhysicalActivationPlanContext context = {});
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivation(
      OutputTransitionCorrelation correlation);
  [[nodiscard]] OutputCoordinatorResult BeginDestructiveActivation(
      const PhysicalActivationPlan& plan);
  [[nodiscard]] bool AbortDestructiveActivationBeforeDisposition(
      OutputTransitionCorrelation correlation,
      uint64_t activationAttemptGeneration) noexcept;
  [[nodiscard]] bool RequiresDestructiveActivation(
      OutputTransitionCorrelation correlation) const;
  [[nodiscard]] std::optional<uint64_t> DestructiveActivationAttempt(
      OutputTransitionCorrelation correlation) const;
  [[nodiscard]] bool PreviousSurfaceDestroyed(OutputTransitionCorrelation correlation) const;
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      OutputTransitionCorrelation correlation,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] OutputCoordinatorResult RecordPreviousSurfaceDisposition(
      const PhysicalActivationPlan& plan,
      uint64_t activationAttemptGeneration,
      PreviousSurfaceDisposition disposition);
  [[nodiscard]] std::optional<OutputResourceToken> PreparedSurfaceOwnerToken(
      OutputTransitionCorrelation correlation) const;
  [[nodiscard]] OutputOwnerBindingStatus PrepareOutputActivation(
      const PhysicalActivationPlan& plan,
      std::optional<OutputResourceToken> surfaceToken,
      std::optional<uint64_t> activationAttemptGeneration,
      OutputActivationTransaction& reservation,
      OutputActivationTransactionPreparationDiagnostics* diagnostics = nullptr,
      std::optional<uint64_t> successorSurfaceResourceGeneration = std::nullopt);
  [[nodiscard]] bool IsOutputActivationCurrent(
      const OutputActivationTransaction& reservation) const;
  [[nodiscard]] OutputActivationCommitGateResult CommitOutputActivation(
      const OutputActivationTransaction& reservation,
      OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept;
  [[nodiscard]] OutputActivationCommitGateResult PublishOutputExecution(
      const OutputActivationTransaction& reservation,
      OutputActivationCommitFunction publishExecution,
      void* publishContext) noexcept;
  [[nodiscard]] std::optional<OutputActivationAbandonmentTicket>
  PrepareOutputActivationAbandonment(
      const OutputActivationTransaction& reservation,
      OutputOwnerInstanceIdentity candidateRuntimeOwner) noexcept;
  [[nodiscard]] OutputActivationCommitGateResult CommitOutputActivationAbandonment(
      const OutputActivationAbandonmentTicket& ticket,
      OutputActivationCommitFunction abandonPresentationTarget,
      void* commitContext) noexcept;
  void CancelOutputActivationTransaction(
      OutputTransitionCorrelation correlation,
      const OutputActivationTransaction& reservation) noexcept;
  [[nodiscard]] OutputCoordinatorResult AdoptExistingPhysicalBaseline(
      const OutputExistingPhysicalBaselineFacts& facts,
      const VideoOutputContracts& contracts);
  [[nodiscard]] OutputCoordinatorResult AdoptPresentedGuiSdrReplacement(
      const OutputPresentedGuiSdrPredecessor& predecessor,
      const OutputExistingPhysicalBaselineFacts& successor,
      const VideoOutputContracts& contracts);
  [[nodiscard]] OutputCoordinatorResult AdoptPresentedGuiGeometryReplacement(
      const OutputPresentedGuiGeometryPredecessor& predecessor,
      const OutputExistingPhysicalBaselineFacts& successor,
      const VideoOutputContracts& contracts);
  //! Called only after final window destruction closes owner admission. Binds the exact active
  //! runtime to the coordinator's retirement record before native owner completion begins.
  [[nodiscard]] OutputCoordinatorResult BeginFinalShutdownRetirement(
      OutputOwnerInstanceIdentity runtimeOwner);
  void RecordPresentationTargetRealization(
      const PresentationTargetRealizationParticipantIdentity& participant);
  void RecordPresentationTargetRealizationTerminality(
      const PresentationTargetRealizationParticipantIdentity& participant);
  void RecordPresentationTargetFrameReferencesComplete(
      const PresentationTargetGeneration& generation,
      const PresentationTargetIdentity& identity);
  [[nodiscard]] PresentationTargetVideoRetirementFacts
  ObservePresentationTargetVideoRetirement(
      const PresentationTargetGeneration& generation,
      const PresentationTargetIdentity& identity) const;
  void ForgetPresentationTargetVideoRetirement(
      const PresentationTargetGeneration& generation,
      const PresentationTargetIdentity& identity);
  [[nodiscard]] std::vector<OutputOwnerResourceBinding> OwnerBindingsFor(
      OutputActiveOwnerIdentity ownerIdentity) const;
  [[nodiscard]] std::vector<OutputOwnerResourceBinding> OwnerBindingsForRuntimeOwner(
      OutputOwnerInstanceIdentity ownerIdentity) const;
  [[nodiscard]] std::vector<OutputOwnerResourceBinding> OwnerBindingsFor(
      OutputTransitionCorrelation correlation) const;
  [[nodiscard]] PresentationTargetRetirementEvidenceState
  ObservePresentationTargetOutputRetirement(
      const PresentationTargetUseCorrelation& target) const;
  [[nodiscard]] OutputOwnerRetirementResult CompleteOwnerResourceRetirement(
      OutputActiveOwnerIdentity ownerIdentity,
      OutputResourceKind kind,
      OutputResourceToken token,
      OutputResourceCompletion completion);
  [[nodiscard]] OutputOwnerRetirementResult CompleteOwnerResourceRetirement(
      OutputTransitionCorrelation correlation,
      OutputResourceKind kind,
      OutputResourceToken token,
      OutputResourceCompletion completion);

private:
  // Caller holds m_mutex. Both registry proofs are checked together at every final activation
  // gate; preparation and operation-specific validation remain at their existing boundaries.
  [[nodiscard]] bool AreOutputActivationProofsCurrentLocked(
      const OutputActivationTransaction& reservation) const noexcept;

  struct PresentationTargetVideoRetirementRecord
  {
    PresentationTargetGeneration generation;
    PresentationTargetIdentity identity;
    bool frameReferencesComplete{};
    std::vector<PresentationTargetRealizationParticipantIdentity> realizations;
    std::vector<PresentationTargetRealizationParticipantIdentity> terminalities;
  };

  CurrentOutputAuthorizationMailbox m_mailbox;
  VideoOutputAuthority m_authority;
  std::vector<PresentationTargetVideoRetirementRecord> m_videoRetirementRecords;
  mutable std::mutex m_mutex;
};

} // namespace KODI::VIDEO
