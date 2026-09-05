/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputContractBuilder.h"
#include "VideoColorRenderExecution.h"
#include "VideoGuiCompositeParticipant.h"

#include <cstdint>
#include <optional>

class CTestRenderManagerFlushAccess;

namespace KODI::VIDEO
{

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

  // A command crosses the RenderManager/window-system boundary only after the
  // output-shadow mailbox has assigned its existing exact generations.  The
  // policy and authorization stay together; callers must not reconstruct one
  // from a separate asynchronous path.
  [[nodiscard]] bool IsTransportValid() const
  {
    return authorization.IsValid() && IsVideoColorOutputStateValid(policy.desiredOutput) &&
           policy.rendererGeneration == authorization.rendererGeneration &&
           policy.displayGeneration == authorization.displayGeneration &&
           policy.settingsGeneration == authorization.settingsGeneration &&
           mailboxGeneration != 0 && qualificationGeneration != 0;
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
  return left.owner == right.owner && left.identity.epoch == right.identity.epoch &&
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
         HasSameQualifiedPhysicalOutput(left.policy.desiredOutput, right.policy.desiredOutput);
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
// that this exact qualified draw was successfully natively presented under
// the carried output command. Physical platform lifetime proof remains owned
// by the backend and is deliberately not represented here.
struct QualifiedNativePresentationObservation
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

struct QualifiedWaylandCommitSnapshot
{
  // This combines the exact draw tuple with the stable output contract used
  // for the successful physical commit. The two identity domains are kept
  // independent by design.
  uint64_t publicationGeneration{0};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{0};
  CurrentOutputAuthorizationCommand outputCommand;
  uint64_t surfacePublicationGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return publicationGeneration != 0 && identity.IsPresentationAdmissible() &&
           handle.HasGeneration() && rendererExecutionGeneration != 0 &&
           outputCommand.IsTransportValid() && surfacePublicationGeneration != 0;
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

struct CurrentOutputMailboxEvent
{
  CurrentOutputMailboxEventType type{CurrentOutputMailboxEventType::INVALIDATION};
  uint64_t qualificationGeneration{0};
  std::optional<CurrentOutputAuthorizationCommand> command;
};

enum class CurrentOutputMailboxResult
{
  PUBLISHED,
  INVALIDATED,
  EMPTY,
  GENERATION_EXHAUSTED,
};

class CurrentOutputAuthorizationMailbox
{
public:
  [[nodiscard]] CurrentOutputMailboxResult Publish(CurrentOutputAuthorizationCommand command);
  [[nodiscard]] CurrentOutputMailboxResult Invalidate();
  // Unlike Peek(), this exposes the exact latest command even while a prior invalidation is still
  // pending for the shadow observer. It is used only by the publisher to copy its just-assigned
  // transport command before releasing the mailbox lock.
  [[nodiscard]] std::optional<CurrentOutputAuthorizationCommand> LatestCommand() const;
  [[nodiscard]] std::optional<CurrentOutputMailboxEvent> Peek() const;
  [[nodiscard]] bool Matches(const CurrentOutputMailboxEvent& event) const;
  [[nodiscard]] bool Consume(const CurrentOutputMailboxEvent& event);
  [[nodiscard]] std::optional<CurrentOutputMailboxEvent> Take();
  [[nodiscard]] uint64_t QualificationGeneration() const { return m_qualificationGeneration; }
  [[nodiscard]] bool Empty() const { return !m_pendingInvalidation && !m_latestCommand; }
  [[nodiscard]] size_t PendingCount() const
  {
    return static_cast<size_t>(m_pendingInvalidation.has_value()) +
           static_cast<size_t>(m_latestCommand.has_value());
  }

private:
  friend class VideoOutputShadowTestAccess;
  friend class ::CTestRenderManagerFlushAccess;

  uint64_t m_mailboxGeneration{0};
  uint64_t m_qualificationGeneration{1};
  std::optional<uint64_t> m_pendingInvalidation;
  std::optional<CurrentOutputAuthorizationCommand> m_latestCommand;
};

enum class VideoOutputShadowClassification
{
  NEW_AUTHORIZATION,
  SYSTEM_NEUTRAL_IDLE,
  UNCHANGED,
  CONTRACT_CHANGED,
  REJECTED,
  STALE_INVALIDATION,
};

enum class VideoOutputShadowReason
{
  NONE,
  STALE_MAILBOX_GENERATION,
  INVALID_COMMAND_TRANSPORT,
  MISSING_ADAPTER_PREPARATION,
  CONTRACT_BUILD_REJECTED,
  COORDINATOR_REJECTED,
  GENERATION_EXHAUSTED,
};

struct VideoOutputShadowObservation
{
  VideoOutputShadowClassification classification{VideoOutputShadowClassification::REJECTED};
  VideoOutputShadowReason reason{VideoOutputShadowReason::NONE};
  VideoOutputContractBuildStatus buildStatus{VideoOutputContractBuildStatus::VALID};
  uint64_t observationGeneration{0};
  std::optional<uint64_t> transitionGeneration;
  bool shouldLog{false};
};

struct PreparedVideoOutputShadowEvent
{
  CurrentOutputMailboxEvent event;
  std::optional<VideoOutputContractBuildResult> build;
};

[[nodiscard]] PreparedVideoOutputShadowEvent PrepareVideoOutputShadowEvent(
    const CurrentOutputMailboxEvent& event);

class VideoOutputShadowObserver
{
public:
  [[nodiscard]] VideoOutputShadowObservation Observe(const CurrentOutputMailboxEvent& event,
                                                     uint64_t currentQualificationGeneration);
  [[nodiscard]] VideoOutputShadowObservation CommitPrepared(
      const PreparedVideoOutputShadowEvent& prepared, uint64_t currentQualificationGeneration);
  [[nodiscard]] const VideoOutputCoordinator& Coordinator() const { return m_coordinator; }
  [[nodiscard]] const std::optional<OutputPresentationAuthorization>& Authorization() const
  {
    return m_authorization;
  }
  // The output-shadow observer already owns the current accepted command's authority. Retain
  // its immutable transport identity after mailbox consumption so preparation can never
  // reconstruct command ordering from authorization alone.
  [[nodiscard]] const std::optional<CurrentOutputAuthorizationCommand>& CurrentCommand() const
  {
    return m_currentCommand;
  }

private:
  friend class VideoOutputShadowTestAccess;
  friend class ::CTestRenderManagerFlushAccess;

  [[nodiscard]] uint64_t NextObservationGeneration();

  VideoOutputCoordinator m_coordinator;
  std::optional<OutputPresentationAuthorization> m_authorization;
  std::optional<CurrentOutputAuthorizationCommand> m_currentCommand;
  uint64_t m_qualificationGeneration{1};
  uint64_t m_observationGeneration{0};
  std::optional<VideoOutputShadowClassification> m_lastLoggedClassification;
  std::optional<VideoOutputShadowReason> m_lastLoggedReason;
};

} // namespace KODI::VIDEO
