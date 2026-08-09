/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputPreparationCollector.h"
#include "VideoColorRenderExecution.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace KODI::VIDEO
{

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
  uint64_t executionContextGeneration{0};
  uint64_t requestGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return authorization.IsValid() && IsVideoColorOutputStateValid(desiredOutput) &&
           outputCommandMailboxGeneration != 0 && transitionGeneration != 0 &&
           collectorQualificationGeneration != 0 &&
           executionContextGeneration != 0 && requestGeneration != 0;
  }
};

[[nodiscard]] inline bool HasSameOutputImageDescriptionPhysicalPreparation(
    const OutputImageDescriptionPreparationCommand& left,
    const OutputImageDescriptionPreparationCommand& right)
{
  // Frame sequence/handle, transition generation, collector qualification and
  // request generation are logical qualification domains. The exact current-output mailbox
  // generation is intentionally an exception: a successor replacement must not let an older
  // prepared resource stand in for the new command's physical proof.
  return left.authorization.owner == right.authorization.owner &&
         left.authorization.identity.epoch == right.authorization.identity.epoch &&
         left.authorization.identity.timelineGeneration ==
             right.authorization.identity.timelineGeneration &&
         left.authorization.rendererGeneration == right.authorization.rendererGeneration &&
         left.authorization.displayGeneration == right.authorization.displayGeneration &&
         left.authorization.settingsGeneration == right.authorization.settingsGeneration &&
         left.desiredOutput.encoding == right.desiredOutput.encoding &&
         left.desiredOutput.mode == right.desiredOutput.mode &&
         HasSameOutputImageDescriptionContract(left.parameters, right.parameters) &&
         left.outputCommandMailboxGeneration == right.outputCommandMailboxGeneration &&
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
         left.executionContextGeneration == right.executionContextGeneration;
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
};

} // namespace KODI::VIDEO
