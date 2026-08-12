/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputShadow.h"

#include <limits>

namespace KODI::VIDEO
{
namespace
{
uint64_t AdvanceOrInvalidate(uint64_t value)
{
  return value == std::numeric_limits<uint64_t>::max() ? 0 : value + 1;
}
} // namespace

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::Publish(
    CurrentOutputAuthorizationCommand command)
{
  const uint64_t generation = AdvanceOrInvalidate(m_mailboxGeneration);
  if (generation == 0 || m_qualificationGeneration == 0)
    return CurrentOutputMailboxResult::GENERATION_EXHAUSTED;

  m_mailboxGeneration = generation;
  command.mailboxGeneration = generation;
  command.qualificationGeneration = m_qualificationGeneration;
  m_latestCommand = std::move(command);
  return CurrentOutputMailboxResult::PUBLISHED;
}

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::Invalidate()
{
  const uint64_t generation = AdvanceOrInvalidate(m_qualificationGeneration);
  if (generation == 0)
    return CurrentOutputMailboxResult::GENERATION_EXHAUSTED;

  m_qualificationGeneration = generation;
  m_latestCommand.reset();
  m_pendingInvalidation = generation;
  return CurrentOutputMailboxResult::INVALIDATED;
}

std::optional<CurrentOutputAuthorizationCommand>
CurrentOutputAuthorizationMailbox::LatestCommand() const
{
  return m_latestCommand;
}

std::optional<CurrentOutputMailboxEvent> CurrentOutputAuthorizationMailbox::Peek() const
{
  if (m_pendingInvalidation)
  {
    return CurrentOutputMailboxEvent{CurrentOutputMailboxEventType::INVALIDATION,
                                     *m_pendingInvalidation, std::nullopt};
  }
  if (!m_latestCommand)
    return std::nullopt;

  return CurrentOutputMailboxEvent{CurrentOutputMailboxEventType::COMMAND,
                                   m_latestCommand->qualificationGeneration, m_latestCommand};
}

bool CurrentOutputAuthorizationMailbox::Consume(const CurrentOutputMailboxEvent& event)
{
  if (!Matches(event))
    return false;

  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
  {
    m_pendingInvalidation.reset();
    return true;
  }

  m_latestCommand.reset();
  return true;
}

bool CurrentOutputAuthorizationMailbox::Matches(const CurrentOutputMailboxEvent& event) const
{
  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
    return m_pendingInvalidation && *m_pendingInvalidation == event.qualificationGeneration;

  return event.command && m_latestCommand &&
         event.command->mailboxGeneration == m_latestCommand->mailboxGeneration &&
         event.qualificationGeneration == m_latestCommand->qualificationGeneration;
}

std::optional<CurrentOutputMailboxEvent> CurrentOutputAuthorizationMailbox::Take()
{
  const auto event = Peek();
  if (event)
    static_cast<void>(Consume(*event));
  return event;
}

uint64_t VideoOutputShadowObserver::NextObservationGeneration()
{
  m_observationGeneration = AdvanceOrInvalidate(m_observationGeneration);
  return m_observationGeneration;
}

VideoOutputShadowObservation VideoOutputShadowObserver::Observe(
    const CurrentOutputMailboxEvent& event, uint64_t currentQualificationGeneration)
{
  return CommitPrepared(PrepareVideoOutputShadowEvent(event), currentQualificationGeneration);
}

PreparedVideoOutputShadowEvent PrepareVideoOutputShadowEvent(const CurrentOutputMailboxEvent& event)
{
  PreparedVideoOutputShadowEvent prepared{event, std::nullopt};
  if (event.type == CurrentOutputMailboxEventType::COMMAND && event.command &&
      event.command->preparation)
  {
    prepared.build = BuildVideoOutputContracts(event.command->policy, *event.command->preparation);
  }
  return prepared;
}

VideoOutputShadowObservation VideoOutputShadowObserver::CommitPrepared(
    const PreparedVideoOutputShadowEvent& prepared, uint64_t currentQualificationGeneration)
{
  const CurrentOutputMailboxEvent& event = prepared.event;
  VideoOutputShadowObservation observation;
  if (m_observationGeneration == std::numeric_limits<uint64_t>::max())
  {
    observation.observationGeneration = m_observationGeneration;
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::GENERATION_EXHAUSTED;
    return observation;
  }
  observation.observationGeneration = NextObservationGeneration();

  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
  {
    if (event.qualificationGeneration == 0 || currentQualificationGeneration == 0 ||
        event.qualificationGeneration != currentQualificationGeneration ||
        event.qualificationGeneration <= m_qualificationGeneration)
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::STALE_MAILBOX_GENERATION;
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
    else
    {
      m_qualificationGeneration = event.qualificationGeneration;
      m_coordinator = VideoOutputCoordinator{};
      m_authorization.reset();
      m_currentCommand.reset();
      observation.classification = VideoOutputShadowClassification::STALE_INVALIDATION;
      observation.reason = VideoOutputShadowReason::NONE;
      observation.shouldLog = m_lastLoggedClassification != observation.classification;
    }
  }
  else if (!event.command || currentQualificationGeneration == 0 ||
           event.qualificationGeneration != currentQualificationGeneration ||
           event.qualificationGeneration != m_qualificationGeneration ||
           event.command->qualificationGeneration != event.qualificationGeneration)
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::STALE_MAILBOX_GENERATION;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!event.command->IsTransportValid())
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::INVALID_COMMAND_TRANSPORT;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!event.command->preparation)
  {
    // A direct output signal has complete current-output authority but does not create an
    // adapter-preparation transition. Keep its exact immutable transport command after the
    // one-shot mailbox is consumed so asynchronous image-description READY can revalidate it.
    m_authorization = event.command->authorization;
    m_currentCommand = event.command;
    if (event.command->authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    {
      // Canonical idle SDR is an explicit non-presentation successor. It has
      // no frame target or adapter bundle by design, but remains complete
      // logical output authority while the platform owns physical completion.
      observation.classification = VideoOutputShadowClassification::SYSTEM_NEUTRAL_IDLE;
      observation.reason = VideoOutputShadowReason::NONE;
    }
    else
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::MISSING_ADAPTER_PREPARATION;
    }
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!prepared.build)
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::CONTRACT_BUILD_REJECTED;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else
  {
    const auto& built = *prepared.build;
    observation.buildStatus = built.status;
    if (!built.IsValid())
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::CONTRACT_BUILD_REJECTED;
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
    else if (m_coordinator.GetPending() &&
             HasSameVideoOutputContracts(m_coordinator.GetPending()->contracts, built.contracts))
    {
      observation.classification = VideoOutputShadowClassification::UNCHANGED;
      m_authorization = event.command->authorization;
      m_currentCommand = event.command;
      observation.transitionGeneration = m_coordinator.GetPending()->transitionGeneration;
      observation.shouldLog = false;
    }
    else
    {
      const bool replacing = m_coordinator.GetPending().has_value();
      const auto requested =
          m_coordinator.Request(event.command->authorization, built.contracts, 0);
      if (requested.code != OutputCoordinatorResultCode::REQUESTED &&
          requested.code != OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING)
      {
        observation.classification = VideoOutputShadowClassification::REJECTED;
        observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
      }
      else
      {
        observation.classification = replacing ? VideoOutputShadowClassification::CONTRACT_CHANGED
                                               : VideoOutputShadowClassification::NEW_AUTHORIZATION;
        observation.transitionGeneration = requested.transitionGeneration;
        m_authorization = event.command->authorization;
        m_currentCommand = event.command;
      }
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
  }

  if (observation.shouldLog)
  {
    m_lastLoggedClassification = observation.classification;
    m_lastLoggedReason = observation.reason;
  }
  return observation;
}

} // namespace KODI::VIDEO
