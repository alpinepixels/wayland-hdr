/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputPreparationCollector.h"
#include "VideoColorRenderExecution.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <memory>

namespace KODI::VIDEO
{

// Identifies the authority that qualifies one retained Wayland image-description
// preparation. DIRECT_OUTPUT_SIGNAL has no renderer-owned target; its output
// contract is authorized directly by the exact presentation/output command.
// PROCESSED_RENDER_TARGET additionally binds the Wayland resource to the exact
// renderer target/context that produced the processed output.
enum class OutputImageDescriptionPreparationQualificationMode
{
  INVALID,
  DIRECT_OUTPUT_SIGNAL,
  PROCESSED_RENDER_TARGET,
};

struct OutputImageDescriptionPreparationCommand
{
  OutputPresentationAuthorization authorization;
  VideoOutputColorState desiredOutput;
  OutputImageDescriptionContract parameters;
  // This is the existing CurrentOutputAuthorizationCommand transport identity, copied into the
  // preparation path. It does not allocate a preparation or recovery generation; it prevents a
  // same-authorization command replacement from reusing an older command as authority.
  uint64_t outputCommandMailboxGeneration{0};
  uint64_t transitionGeneration{0};
  uint64_t collectorQualificationGeneration{0};
  OutputImageDescriptionPreparationQualificationMode qualificationMode{
      OutputImageDescriptionPreparationQualificationMode::INVALID};
  uint64_t executionContextGeneration{0};
  uint64_t requestGeneration{0};
  // The GUI participant is not an image-description parameter and therefore
  // never creates a native image-description lifetime. It is nevertheless
  // part of the exact active-output tuple: a newly READY GUI resource must
  // drive the existing equivalent-successor path even when every image
  // description fact is unchanged. Zero explicitly means no backend GUI
  // resource is attached to this command.
  uint64_t guiPreparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    if (!authorization.IsValid() || !IsVideoColorOutputStateValid(desiredOutput) ||
        outputCommandMailboxGeneration == 0 || transitionGeneration == 0 ||
        collectorQualificationGeneration == 0 || requestGeneration == 0)
    {
      return false;
    }

    switch (qualificationMode)
    {
      case OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL:
        // Direct output has no processed renderer target or execution context.
        return executionContextGeneration == 0;
      case OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET:
        return executionContextGeneration != 0;
      case OutputImageDescriptionPreparationQualificationMode::INVALID:
        return false;
    }
    return false;
  }
};

[[nodiscard]] inline bool HasSameOutputImageDescriptionPhysicalPreparation(
    const OutputImageDescriptionPreparationCommand& left,
    const OutputImageDescriptionPreparationCommand& right)
{
  // Frame sequence/handle, transition, collector qualification, output-command
  // mailbox and request generations are logical qualification domains. They do
  // not create a new physical image-description lifetime when the physical
  // preparation facts remain unchanged.
  const bool samePhysicalFacts =
      left.authorization.owner == right.authorization.owner &&
      left.authorization.identity.epoch == right.authorization.identity.epoch &&
      left.authorization.identity.timelineGeneration ==
          right.authorization.identity.timelineGeneration &&
      left.authorization.rendererGeneration == right.authorization.rendererGeneration &&
      left.authorization.displayGeneration == right.authorization.displayGeneration &&
      left.authorization.settingsGeneration == right.authorization.settingsGeneration &&
      left.desiredOutput.encoding == right.desiredOutput.encoding &&
      left.desiredOutput.mode == right.desiredOutput.mode &&
      HasSameOutputImageDescriptionContract(left.parameters, right.parameters);
  if (!samePhysicalFacts)
    return false;

  // The qualification mode is logical authority, not a native image-description
  // parameter. A renderer context remains a physical reuse boundary only when
  // both commands are qualified processed-target preparations.
  return left.qualificationMode !=
                 OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET ||
         right.qualificationMode !=
                 OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET ||
         left.executionContextGeneration == right.executionContextGeneration;
}

[[nodiscard]] inline bool HasSameOutputImageDescriptionPreparationIntent(
    const OutputImageDescriptionPreparationCommand& left,
    const OutputImageDescriptionPreparationCommand& right)
{
  return left.authorization.owner == right.authorization.owner &&
         left.authorization.identity.epoch == right.authorization.identity.epoch &&
         left.authorization.identity.sequence == right.authorization.identity.sequence &&
         left.authorization.identity.timelineGeneration ==
             right.authorization.identity.timelineGeneration &&
         left.authorization.handle == right.authorization.handle &&
         left.authorization.rendererGeneration == right.authorization.rendererGeneration &&
         left.authorization.displayGeneration == right.authorization.displayGeneration &&
         left.authorization.settingsGeneration == right.authorization.settingsGeneration &&
         left.desiredOutput.encoding == right.desiredOutput.encoding &&
         left.desiredOutput.mode == right.desiredOutput.mode &&
         HasSameOutputImageDescriptionContract(left.parameters, right.parameters) &&
         left.outputCommandMailboxGeneration == right.outputCommandMailboxGeneration &&
         left.transitionGeneration == right.transitionGeneration &&
         left.collectorQualificationGeneration == right.collectorQualificationGeneration &&
         left.qualificationMode == right.qualificationMode &&
         left.executionContextGeneration == right.executionContextGeneration &&
         left.guiPreparedResourceGeneration == right.guiPreparedResourceGeneration;
}

[[nodiscard]] inline bool HasSameOutputImageDescriptionPreparationCommand(
    const OutputImageDescriptionPreparationCommand& left,
    const OutputImageDescriptionPreparationCommand& right)
{
  return HasSameOutputImageDescriptionPreparationIntent(left, right) &&
         left.requestGeneration == right.requestGeneration;
}

enum class OutputImageDescriptionPreparationSubmissionStatus
{
  ACCEPTED,
  DUPLICATE,
  RETRY_LATER,
  STALE,
  OWNER_UNAVAILABLE,
  UNSUPPORTED,
  INVALID,
  GENERATION_EXHAUSTED,
};

enum class OutputImageDescriptionPreparationEventKind
{
  READY,
  FAILED,
};

enum class OutputImageDescriptionPreparationFailureDisposition
{
  CLEANUP_REQUIRED,
  TERMINAL_PHYSICAL_COMPLETE,
};

struct OutputImageDescriptionPreparationEvent
{
  OutputImageDescriptionPreparationEventKind kind{
      OutputImageDescriptionPreparationEventKind::FAILED};
  OutputImageDescriptionPreparationCommand command;
  uint64_t preparedResourceGeneration{0};
  OutputImageDescriptionPreparationFailureDisposition failureDisposition{
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};

  [[nodiscard]] bool IsValid() const
  {
    if (!command.IsValid())
      return false;
    if (kind == OutputImageDescriptionPreparationEventKind::READY)
      return preparedResourceGeneration != 0;
    return failureDisposition ==
               OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED ||
           failureDisposition ==
               OutputImageDescriptionPreparationFailureDisposition::TERMINAL_PHYSICAL_COMPLETE;
  }
};

enum class OutputImageDescriptionPreparationCommitStatus
{
  PUBLISHED,
  UNCHANGED,
  REVOKED,
  STALE_QUALIFICATION,
  STALE_RESOURCE,
  STALE_TRANSITION,
  INVALID,
  PUBLICATION_REJECTED,
  GENERATION_EXHAUSTED,
};

struct OutputImageDescriptionPreparationCommitResult
{
  OutputImageDescriptionPreparationCommitStatus status{
      OutputImageDescriptionPreparationCommitStatus::INVALID};
  OutputPreparationPublicationResult publicationResult;
};

// Phase-9 observation only. These states describe whether one exact output
// preparation can still make its next legitimate transition; they neither
// grant output authority nor perform physical cleanup.
enum class OutputImageDescriptionPreparationLivenessState
{
  QUEUED,
  PREPARING,
  WAITING_EXTERNAL,
  READY,
  // The preparation-side owner transferred its exact physical lifetime to a
  // successor owner. This is terminal only for preparation liveness; it does
  // not claim physical completion of the transferred resource.
  PROMOTED,
  RETIRING,
  PHYSICALLY_COMPLETED,
  FAILED,
  REVOKED,
  SUPERSEDED,
};

enum class OutputImageDescriptionPreparationProgressCause
{
  ADMITTED,
  PHYSICAL_PREPARATION_STARTED,
  EXTERNAL_CALLBACK,
  READY_PUBLISHED,
  PHYSICAL_OWNERSHIP_TRANSFERRED,
  FAILURE_PUBLISHED,
  RETIREMENT_REQUESTED,
  PHYSICAL_COMPLETION,
  AUTHORITY_REVOKED,
};

struct OutputImageDescriptionPreparationLivenessThresholds
{
  std::chrono::milliseconds delayed{};
  std::chrono::milliseconds stalled{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return delayed.count() > 0 && delayed <= stalled;
  }
};

enum class OutputImageDescriptionPreparationLivenessEscalation
{
  NORMAL,
  DELAYED,
  STALLED,
  TERMINAL_FAULT,
};

struct OutputImageDescriptionPreparationLivenessRecord
{
  OutputImageDescriptionPreparationCommand command;
  uint64_t preparedResourceGeneration{0};
  OutputImageDescriptionPreparationLivenessState state{
      OutputImageDescriptionPreparationLivenessState::QUEUED};
  OutputImageDescriptionPreparationProgressCause lastProgressCause{
      OutputImageDescriptionPreparationProgressCause::ADMITTED};
  uint64_t progressSequence{0};
  std::chrono::milliseconds age{};
  std::chrono::milliseconds sinceLastProgress{};
  bool outstandingPhysicalWork{false};
  bool canStillProgress{false};
  OutputImageDescriptionPreparationLivenessEscalation escalation{
      OutputImageDescriptionPreparationLivenessEscalation::NORMAL};
};

struct OutputImageDescriptionPreparationLivenessSnapshot
{
  std::vector<OutputImageDescriptionPreparationLivenessRecord> operations;
  size_t pendingCallbackCount{0};
  uint64_t dispatcherProgressSequence{0};
};

class IOutputImageDescriptionPreparationCommitter
{
public:
  virtual ~IOutputImageDescriptionPreparationCommitter() = default;
  [[nodiscard]] virtual OutputImageDescriptionPreparationCommitResult Commit(
      const OutputImageDescriptionPreparationEvent& event,
      const OutputImageDescriptionPreparationPublication& publication) = 0;
};

class IOutputImageDescriptionPreparationPlatform
{
public:
  virtual ~IOutputImageDescriptionPreparationPlatform() = default;

  virtual void SetCommitter(
      std::weak_ptr<IOutputImageDescriptionPreparationCommitter> committer) = 0;
  [[nodiscard]] virtual OutputImageDescriptionPreparationSubmissionStatus Submit(
      const OutputImageDescriptionPreparationCommand& command) = 0;
  virtual size_t ProcessEvents(size_t maximumEvents) = 0;
  // A read-only health view for the independent Phase-9 observer. Platforms
  // without asynchronous preparation may return the empty default snapshot.
  [[nodiscard]] virtual OutputImageDescriptionPreparationLivenessSnapshot GetLivenessSnapshot(
      std::chrono::steady_clock::time_point,
      const OutputImageDescriptionPreparationLivenessThresholds&) const
  {
    return {};
  }
};

} // namespace KODI::VIDEO
