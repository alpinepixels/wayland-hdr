/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparationPlatform.h"

#include "utils/log.h"

#include <algorithm>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
using namespace KODI::VIDEO;

bool SameRequest(const WaylandImageDescriptionPreparationRequest& left,
                 const WaylandImageDescriptionPreparationRequest& right)
{
  return left.bindingGeneration == right.bindingGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputCommandMailboxGeneration == right.outputCommandMailboxGeneration &&
         left.transitionGeneration == right.transitionGeneration &&
         left.rendererGeneration == right.rendererGeneration &&
         left.displayGeneration == right.displayGeneration &&
         left.settingsGeneration == right.settingsGeneration &&
         left.revocationGeneration == right.revocationGeneration &&
         left.qualification.requestGeneration == right.qualification.requestGeneration &&
         left.qualification.qualificationGeneration ==
             right.qualification.qualificationGeneration &&
         HasSameOutputImageDescriptionContract(left.parameters, right.parameters);
}

bool MatchesPromotedPreparation(
    const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
    const WaylandImageDescriptionPreparationSnapshot& preparation)
{
  const auto& request = preparation.request;
  return preparation.preparedResourceGeneration != 0 && request.IsValid() &&
         command.requestGeneration == request.qualification.requestGeneration &&
         command.collectorQualificationGeneration == request.qualification.qualificationGeneration &&
         command.outputCommandMailboxGeneration == request.outputCommandMailboxGeneration &&
         command.transitionGeneration == request.transitionGeneration &&
         command.authorization.rendererGeneration == request.rendererGeneration &&
         command.authorization.displayGeneration == request.displayGeneration &&
         command.authorization.settingsGeneration == request.settingsGeneration &&
         KODI::VIDEO::HasSameOutputImageDescriptionContract(command.parameters, request.parameters);
}

WaylandImageDescriptionCommitStatus MapCommitStatus(
    OutputImageDescriptionPreparationCommitStatus status)
{
  switch (status)
  {
    case OutputImageDescriptionPreparationCommitStatus::PUBLISHED:
      return WaylandImageDescriptionCommitStatus::PUBLISHED;
    case OutputImageDescriptionPreparationCommitStatus::UNCHANGED:
      return WaylandImageDescriptionCommitStatus::UNCHANGED;
    case OutputImageDescriptionPreparationCommitStatus::REVOKED:
      return WaylandImageDescriptionCommitStatus::REVOKED;
    case OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION:
      return WaylandImageDescriptionCommitStatus::STALE_QUALIFICATION;
    case OutputImageDescriptionPreparationCommitStatus::STALE_RESOURCE:
      return WaylandImageDescriptionCommitStatus::STALE_RESOURCE;
    case OutputImageDescriptionPreparationCommitStatus::STALE_TRANSITION:
      return WaylandImageDescriptionCommitStatus::STALE_QUALIFICATION;
    case OutputImageDescriptionPreparationCommitStatus::GENERATION_EXHAUSTED:
      return WaylandImageDescriptionCommitStatus::GENERATION_EXHAUSTED;
    case OutputImageDescriptionPreparationCommitStatus::PUBLICATION_REJECTED:
      return WaylandImageDescriptionCommitStatus::PUBLICATION_REJECTED;
    case OutputImageDescriptionPreparationCommitStatus::INVALID:
      return WaylandImageDescriptionCommitStatus::INVALID;
  }
  return WaylandImageDescriptionCommitStatus::INVALID;
}

OutputImageDescriptionPreparationSubmissionStatus MapCreateStatus(
    WaylandImageDescriptionPreparationCreateStatus status)
{
  switch (status)
  {
    case WaylandImageDescriptionPreparationCreateStatus::NOT_REQUESTED:
      return OutputImageDescriptionPreparationSubmissionStatus::INVALID;
    case WaylandImageDescriptionPreparationCreateStatus::CREATED:
      return OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED;
    case WaylandImageDescriptionPreparationCreateStatus::OWNER_ADMISSION_CLOSED:
    case WaylandImageDescriptionPreparationCreateStatus::OWNER_UNAVAILABLE:
      return OutputImageDescriptionPreparationSubmissionStatus::OWNER_UNAVAILABLE;
    case WaylandImageDescriptionPreparationCreateStatus::GENERATION_EXHAUSTED:
      return OutputImageDescriptionPreparationSubmissionStatus::GENERATION_EXHAUSTED;
    case WaylandImageDescriptionPreparationCreateStatus::PHYSICAL_CREATE_FAILED:
      return OutputImageDescriptionPreparationSubmissionStatus::UNSUPPORTED;
    case WaylandImageDescriptionPreparationCreateStatus::INVALID_REQUEST:
    case WaylandImageDescriptionPreparationCreateStatus::INVALID_OWNER_TASK:
      return OutputImageDescriptionPreparationSubmissionStatus::INVALID;
  }
  return OutputImageDescriptionPreparationSubmissionStatus::INVALID;
}

bool IsTerminalLivenessState(OutputImageDescriptionPreparationLivenessState state)
{
  return state == OutputImageDescriptionPreparationLivenessState::PHYSICALLY_COMPLETED ||
         state == OutputImageDescriptionPreparationLivenessState::PROMOTED ||
         state == OutputImageDescriptionPreparationLivenessState::FAILED ||
         state == OutputImageDescriptionPreparationLivenessState::REVOKED ||
         state == OutputImageDescriptionPreparationLivenessState::SUPERSEDED;
}

} // namespace

bool CWaylandImageDescriptionPreparationPlatform::RecordPromotedPhysicalOwnershipTransfer(
    const WaylandImageDescriptionPreparationSnapshot& preparation)
{
  if (preparation.preparedResourceGeneration == 0 || !preparation.request.IsValid())
    return false;

  std::unique_lock lock(m_mutex);
  const auto record = std::find_if(
      m_liveness.rbegin(), m_liveness.rend(), [&](const LivenessRecord& candidate)
      {
        return candidate.preparedResourceGeneration == preparation.preparedResourceGeneration &&
               MatchesPromotedPreparation(candidate.command, preparation);
      });
  if (record == m_liveness.rend() ||
      record->state != KODI::VIDEO::OutputImageDescriptionPreparationLivenessState::READY ||
      !record->outstandingPhysicalWork)
  {
    return false;
  }

  record->state = KODI::VIDEO::OutputImageDescriptionPreparationLivenessState::PROMOTED;
  record->lastProgressCause =
      KODI::VIDEO::OutputImageDescriptionPreparationProgressCause::PHYSICAL_OWNERSHIP_TRANSFERRED;
  ++record->progressSequence;
  record->lastProgress = std::chrono::steady_clock::now();
  record->outstandingPhysicalWork = false;
  ++m_livenessDispatcherProgressSequence;
  TrimTerminalLivenessHistoryLocked();
  return true;
}

std::shared_ptr<CWaylandImageDescriptionPreparationPlatform>
CWaylandImageDescriptionPreparationPlatform::Create(
    std::shared_ptr<CWaylandImageDescriptionPreparationOwner> owner)
{
  if (!owner)
    return {};

  auto platform = std::shared_ptr<CWaylandImageDescriptionPreparationPlatform>(
      new CWaylandImageDescriptionPreparationPlatform(std::move(owner)));
  platform->m_handoff =
      std::make_shared<CWaylandImageDescriptionPreparationHandoff>(platform, platform);
  return platform;
}

CWaylandImageDescriptionPreparationPlatform::CWaylandImageDescriptionPreparationPlatform(
    std::shared_ptr<CWaylandImageDescriptionPreparationOwner> owner)
  : m_owner(std::move(owner))
{
}

void CWaylandImageDescriptionPreparationPlatform::BindFactory(
    CWaylandImageDescriptionPreparationFactory* factory)
{
  std::unique_lock lock(m_mutex);
  m_factory = factory;
}

void CWaylandImageDescriptionPreparationPlatform::UnbindFactory(
    CWaylandImageDescriptionPreparationFactory* factory)
{
  std::unique_lock lock(m_mutex);
  if (m_factory == factory)
    m_factory = nullptr;
}

std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher>
CWaylandImageDescriptionPreparationPlatform::GetEventDispatcher() const
{
  std::unique_lock lock(m_mutex);
  return m_handoff;
}

void CWaylandImageDescriptionPreparationPlatform::SetReadyProgressionWake(
    std::function<void()> wake)
{
  std::shared_ptr<CWaylandImageDescriptionPreparationHandoff> handoff;
  {
    std::unique_lock lock(m_mutex);
    handoff = m_handoff;
  }
  if (handoff)
    handoff->SetReadyProgressionWake(std::move(wake));
}

void CWaylandImageDescriptionPreparationPlatform::SetCommitter(
    std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> committer)
{
  std::unique_lock lock(m_mutex);
  m_committer = std::move(committer);
}

void CWaylandImageDescriptionPreparationPlatform::SetReadyActivationRouter(
    ReadyActivationRouter router)
{
  std::unique_lock lock(m_mutex);
  m_readyActivationRouter = std::move(router);
}

void CWaylandImageDescriptionPreparationPlatform::SetActiveEquivalentSuccessorRouter(
    ActiveEquivalentSuccessorRouter router)
{
  std::unique_lock lock(m_mutex);
  m_activeEquivalentSuccessorRouter = std::move(router);
}

void CWaylandImageDescriptionPreparationPlatform::SetPhysicalCandidateAdmission(
    std::function<bool(const KODI::VIDEO::OutputImageDescriptionPreparationCommand&)> admission)
{
  std::unique_lock lock(m_mutex);
  m_physicalCandidateAdmission = std::move(admission);
}

void CWaylandImageDescriptionPreparationPlatform::TrimTerminalLivenessHistoryLocked()
{
  // Preserve a bounded terminal history so a late predecessor callback stays
  // observable without retaining an unbounded stream of old preparations.
  constexpr size_t maxTerminalRecords{16};
  size_t terminalCount = static_cast<size_t>(std::count_if(
      m_liveness.cbegin(), m_liveness.cend(),
      [](const LivenessRecord& record) { return IsTerminalLivenessState(record.state); }));
  for (auto it = m_liveness.begin(); terminalCount > maxTerminalRecords && it != m_liveness.end();)
  {
    if (IsTerminalLivenessState(it->state))
    {
      it = m_liveness.erase(it);
      --terminalCount;
    }
    else
    {
      ++it;
    }
  }
}

void CWaylandImageDescriptionPreparationPlatform::RecordLivenessTransitionLocked(
    const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
    uint64_t preparedResourceGeneration,
    KODI::VIDEO::OutputImageDescriptionPreparationLivenessState state,
    KODI::VIDEO::OutputImageDescriptionPreparationProgressCause cause,
    bool outstandingPhysicalWork)
{
  const auto now = std::chrono::steady_clock::now();
  auto record = std::find_if(
      m_liveness.rbegin(), m_liveness.rend(), [&](const LivenessRecord& candidate)
      {
        return KODI::VIDEO::HasSameOutputImageDescriptionPreparationCommand(candidate.command,
                                                                              command) &&
               (candidate.preparedResourceGeneration == preparedResourceGeneration ||
                candidate.preparedResourceGeneration == 0 || preparedResourceGeneration == 0);
      });
  if (record == m_liveness.rend())
  {
    m_liveness.push_back({command, preparedResourceGeneration, state, cause, 1, now, now,
                          outstandingPhysicalWork});
  }
  else
  {
    if (IsTerminalLivenessState(record->state))
      return;
    record->preparedResourceGeneration = preparedResourceGeneration != 0
                                             ? preparedResourceGeneration
                                             : record->preparedResourceGeneration;
    record->state = state;
    record->lastProgressCause = cause;
    ++record->progressSequence;
    record->lastProgress = now;
    record->outstandingPhysicalWork = outstandingPhysicalWork;
  }
  ++m_livenessDispatcherProgressSequence;
  TrimTerminalLivenessHistoryLocked();
}

void CWaylandImageDescriptionPreparationPlatform::RecordEventLivenessTransitionLocked(
    const WaylandImageDescriptionPreparationEvent& event,
    KODI::VIDEO::OutputImageDescriptionPreparationLivenessState state,
    KODI::VIDEO::OutputImageDescriptionPreparationProgressCause cause,
    bool outstandingPhysicalWork)
{
  if (event.preparedResourceGeneration == 0)
    return;

  const auto record = std::find_if(
      m_liveness.rbegin(), m_liveness.rend(), [&](const LivenessRecord& candidate)
      {
        return candidate.preparedResourceGeneration == event.preparedResourceGeneration &&
               candidate.command.requestGeneration == event.request.qualification.requestGeneration &&
               candidate.command.collectorQualificationGeneration ==
                   event.request.qualification.qualificationGeneration &&
               candidate.command.outputCommandMailboxGeneration ==
                   event.request.outputCommandMailboxGeneration &&
               candidate.command.transitionGeneration == event.request.transitionGeneration;
      });
  if (record == m_liveness.rend())
    return;
  if (IsTerminalLivenessState(record->state))
    return;

  record->state = state;
  record->lastProgressCause = cause;
  ++record->progressSequence;
  record->lastProgress = std::chrono::steady_clock::now();
  record->outstandingPhysicalWork = outstandingPhysicalWork;
  ++m_livenessDispatcherProgressSequence;
  TrimTerminalLivenessHistoryLocked();
}

KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot
CWaylandImageDescriptionPreparationPlatform::GetLivenessSnapshot(
    std::chrono::steady_clock::time_point now,
    const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds& thresholds) const
{
  using namespace KODI::VIDEO;
  std::unique_lock lock(m_mutex);
  OutputImageDescriptionPreparationLivenessSnapshot snapshot;
  snapshot.pendingCallbackCount = m_handoff ? m_handoff->PendingCount() : 0;
  snapshot.dispatcherProgressSequence = m_livenessDispatcherProgressSequence;
  const auto owner = m_owner->GetSnapshot();
  for (const LivenessRecord& source : m_liveness)
  {
    const auto elapsed = [now](std::chrono::steady_clock::time_point then)
    {
      if (then == std::chrono::steady_clock::time_point{} || now < then)
        return std::chrono::milliseconds{};
      return std::chrono::duration_cast<std::chrono::milliseconds>(now - then);
    };
    OutputImageDescriptionPreparationLivenessRecord record;
    record.command = source.command;
    record.preparedResourceGeneration = source.preparedResourceGeneration;
    const bool ownerRevokedCurrent =
        source.preparedResourceGeneration != 0 && source.outstandingPhysicalWork &&
        source.preparedResourceGeneration == m_currentPreparedResourceGeneration &&
        m_currentRequest &&
        (owner.preparedResourceGeneration != source.preparedResourceGeneration ||
         owner.bindingGeneration != m_currentRequest->bindingGeneration ||
         owner.surfaceLifetimeToken != m_currentRequest->surfaceLifetimeToken ||
         owner.revocationGeneration != m_currentRequest->revocationGeneration ||
         owner.shutdownPending || owner.shutdownComplete);
    record.state = ownerRevokedCurrent ? OutputImageDescriptionPreparationLivenessState::REVOKED
                                       : source.state;
    record.lastProgressCause = source.lastProgressCause;
    record.progressSequence = source.progressSequence;
    record.age = elapsed(source.admittedSince);
    record.sinceLastProgress = elapsed(source.lastProgress);
    record.outstandingPhysicalWork = source.outstandingPhysicalWork;
    record.canStillProgress = !IsTerminalLivenessState(record.state);
    if (record.state == OutputImageDescriptionPreparationLivenessState::FAILED)
      record.escalation = OutputImageDescriptionPreparationLivenessEscalation::TERMINAL_FAULT;
    else if (thresholds.IsValid() && record.canStillProgress)
    {
      record.escalation = record.sinceLastProgress >= thresholds.stalled
                              ? OutputImageDescriptionPreparationLivenessEscalation::STALLED
                          : record.sinceLastProgress >= thresholds.delayed
                              ? OutputImageDescriptionPreparationLivenessEscalation::DELAYED
                              : OutputImageDescriptionPreparationLivenessEscalation::NORMAL;
    }
    snapshot.operations.emplace_back(std::move(record));
  }
  return snapshot;
}

KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus
CWaylandImageDescriptionPreparationPlatform::Submit(
    const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command)
{
  using namespace KODI::VIDEO;
  if (!command.IsValid())
    return OutputImageDescriptionPreparationSubmissionStatus::INVALID;

  bool requalifiedCurrent{false};
  uint64_t requalifiedResourceGeneration{0};
  bool requalifyActive{false};
  ActiveEquivalentSuccessorRouter activeEquivalentSuccessorRouter;
  {
    std::unique_lock lock(m_mutex);
    if (m_committer.expired())
      return OutputImageDescriptionPreparationSubmissionStatus::OWNER_UNAVAILABLE;
    if (m_currentAuthorized && m_currentCommand &&
        HasSameOutputImageDescriptionPreparationCommand(*m_currentCommand, command))
    {
      return OutputImageDescriptionPreparationSubmissionStatus::DUPLICATE;
    }

    // A logically newer command may name a different exact frame while still
    // describing the same physical image-description preparation. Rebind only
    // while the current owner/binding/surface/revocation tuple is still exact;
    // never resurrect a resource whose retirement has begun.
    if (m_currentAuthorized && !m_retirementRequested && !m_pendingCommand &&
        m_currentCommand && m_currentRequest &&
        m_currentPreparedResourceGeneration != 0 &&
        HasSameOutputImageDescriptionPhysicalPreparation(*m_currentCommand, command))
    {
      const auto owner = m_owner->GetSnapshot();
      if (owner.preparedResourceGeneration == m_currentPreparedResourceGeneration &&
          owner.bindingGeneration == m_currentRequest->bindingGeneration &&
          owner.surfaceLifetimeToken == m_currentRequest->surfaceLifetimeToken &&
          owner.revocationGeneration == m_currentRequest->revocationGeneration)
      {
        m_currentCommand = command;
        requalifiedResourceGeneration = m_currentPreparedResourceGeneration;
        requalifiedCurrent = true;
      }
      else if (owner.preparedResourceGeneration == 0 &&
               owner.bindingGeneration == m_currentRequest->bindingGeneration &&
               owner.surfaceLifetimeToken == m_currentRequest->surfaceLifetimeToken &&
               owner.revocationGeneration == m_currentRequest->revocationGeneration &&
               m_activeEquivalentSuccessorRouter)
      {
        // A successful Phase-8 transfer correctly leaves the preparation owner empty. The
        // coordinator is then the sole owner of this resource; ask it to advance only logical
        // authority rather than retiring an owner that no longer owns anything.
        requalifiedResourceGeneration = m_currentPreparedResourceGeneration;
        activeEquivalentSuccessorRouter = m_activeEquivalentSuccessorRouter;
        requalifyActive = true;
      }
    }

    if (!requalifiedCurrent && !requalifyActive)
    {
      if (m_pendingCommand &&
          HasSameOutputImageDescriptionPreparationCommand(*m_pendingCommand, command))
      {
        return OutputImageDescriptionPreparationSubmissionStatus::DUPLICATE;
      }

      if (m_pendingCommand)
      {
        RecordLivenessTransitionLocked(
            *m_pendingCommand, 0,
            OutputImageDescriptionPreparationLivenessState::SUPERSEDED,
            OutputImageDescriptionPreparationProgressCause::AUTHORITY_REVOKED, false);
      }
      m_pendingCommand = command;
      RecordLivenessTransitionLocked(command, 0,
                                     OutputImageDescriptionPreparationLivenessState::QUEUED,
                                     OutputImageDescriptionPreparationProgressCause::ADMITTED,
                                     false);
      if (m_currentCommand &&
          !HasSameOutputImageDescriptionPreparationCommand(*m_currentCommand, command))
      {
        m_currentAuthorized = false;
      }
    }
  }

  if (requalifiedCurrent)
  {
    CLog::LogF(LOGDEBUG,
               "WAYLAND-PREPARATION state=REQUALIFIED request={} resource={} "
               "transition={} collector={} execution={} renderer={} display={} settings={}",
               command.requestGeneration, requalifiedResourceGeneration,
               command.transitionGeneration, command.collectorQualificationGeneration,
               command.executionContextGeneration, command.authorization.rendererGeneration,
               command.authorization.displayGeneration, command.authorization.settingsGeneration);
    return OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED;
  }

  if (requalifyActive)
  {
    const auto status = activeEquivalentSuccessorRouter(command, requalifiedResourceGeneration);
    if (status == WaylandActiveEquivalentSuccessorRoutingStatus::REQUALIFIED)
    {
      std::unique_lock lock(m_mutex);
      // A concurrent successor may have replaced this platform view while the coordinator was
      // atomically advancing the active identity. Do not overwrite that newer command.
      if (m_currentAuthorized && !m_retirementRequested && !m_pendingCommand && m_currentCommand &&
          m_currentPreparedResourceGeneration == requalifiedResourceGeneration &&
          HasSameOutputImageDescriptionPhysicalPreparation(*m_currentCommand, command))
      {
        m_currentCommand = command;
        CLog::LogF(LOGDEBUG,
                   "WAYLAND-PREPARATION state=ACTIVE_REQUALIFIED request={} resource={} "
                   "transition={} collector={} execution={} renderer={} display={} settings={}",
                   command.requestGeneration, requalifiedResourceGeneration,
                   command.transitionGeneration, command.collectorQualificationGeneration,
                   command.executionContextGeneration, command.authorization.rendererGeneration,
                   command.authorization.displayGeneration, command.authorization.settingsGeneration);
        return OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED;
      }
      return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;
    }
    if (status == WaylandActiveEquivalentSuccessorRoutingStatus::RETRY_LATER)
      return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;

    std::unique_lock lock(m_mutex);
    // The active coordinator proved the physical facts differ. Fall through to the existing
    // physical replacement path; only this branch may revoke/replace the prior resource.
    if (!m_pendingCommand)
    {
      m_pendingCommand = command;
      if (m_currentCommand &&
          !HasSameOutputImageDescriptionPreparationCommand(*m_currentCommand, command))
      {
        m_currentAuthorized = false;
      }
    }
  }

  CLog::LogF(LOGDEBUG,
             "WAYLAND-PREPARATION state=QUEUED request={} transition={} collector={} "
             "execution={} renderer={} display={} settings={}",
             command.requestGeneration, command.transitionGeneration,
             command.collectorQualificationGeneration, command.executionContextGeneration,
             command.authorization.rendererGeneration, command.authorization.displayGeneration,
             command.authorization.settingsGeneration);
  return TryStartPending();
}

void CWaylandImageDescriptionPreparationPlatform::ClearCurrentLocked()
{
  m_currentCommand.reset();
  m_currentRequest.reset();
  m_currentPreparedResourceGeneration = 0;
  m_currentAuthorized = false;
  m_retirementRequested = false;
}

KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus
CWaylandImageDescriptionPreparationPlatform::TryStartPending()
{
  using namespace KODI::VIDEO;
  std::unique_lock startLock(m_startMutex);

  OutputImageDescriptionPreparationCommand command;
  CWaylandImageDescriptionPreparationFactory* factory{nullptr};
  std::function<bool(const OutputImageDescriptionPreparationCommand&)> physicalCandidateAdmission;
  WaylandImageDescriptionPreparationOwnerSnapshot currentOwner;
  bool hasCurrent{false};
  bool retirementRequested{false};
  {
    std::unique_lock lock(m_mutex);
    if (!m_pendingCommand)
      return OutputImageDescriptionPreparationSubmissionStatus::DUPLICATE;
    if (m_committer.expired())
      return OutputImageDescriptionPreparationSubmissionStatus::OWNER_UNAVAILABLE;
    command = *m_pendingCommand;
    factory = m_factory;
    physicalCandidateAdmission = m_physicalCandidateAdmission;
    currentOwner = m_owner->GetSnapshot();
    hasCurrent = m_currentCommand.has_value() ||
                 currentOwner.preparedResourceGeneration != 0;
    retirementRequested = m_retirementRequested;
  }

  if (!factory)
    return OutputImageDescriptionPreparationSubmissionStatus::OWNER_UNAVAILABLE;

  // This call intentionally occurs after platform locks are released. It observes only the
  // transaction coordinator and cannot create a platform/coordinator lock inversion.
  if (physicalCandidateAdmission && !physicalCandidateAdmission(command))
    return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;

  if (hasCurrent)
  {
    if (!retirementRequested)
    {
      const auto result = m_owner->Revoke(
          {VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER,
           {VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
            VideoAuthorityRevocationScope::PLATFORM_PREPARATION}});
      {
        std::unique_lock lock(m_mutex);
        m_retirementRequested = true;
        m_currentAuthorized = false;
        if (m_currentCommand)
        {
          RecordLivenessTransitionLocked(
              *m_currentCommand, m_currentPreparedResourceGeneration,
              OutputImageDescriptionPreparationLivenessState::RETIRING,
              OutputImageDescriptionPreparationProgressCause::RETIREMENT_REQUESTED, true);
        }
      }
      CLog::LogF(LOGDEBUG,
                 "WAYLAND-PREPARATION state=RETIRING request={} resource={} binding={} "
                 "surface={} revocation={} outcome={} cleanup={}",
                 command.requestGeneration, currentOwner.preparedResourceGeneration,
                 currentOwner.bindingGeneration, currentOwner.surfaceLifetimeToken,
                 currentOwner.revocationGeneration, static_cast<int>(result.outcome),
                 result.cleanup ? static_cast<int>(result.cleanup->state) : -1);
      if (result.outcome == VideoAuthorityTargetOutcome::FAILED)
        return OutputImageDescriptionPreparationSubmissionStatus::OWNER_UNAVAILABLE;
    }

    if (!m_owner->ReleaseCompletedPreparation())
    {
      CLog::LogF(LOGDEBUG,
                 "WAYLAND-PREPARATION state=RETIRING request={} resource={} "
                 "physicalComplete=no",
                 command.requestGeneration, currentOwner.preparedResourceGeneration);
      return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;
    }

    CLog::LogF(LOGDEBUG,
               "WAYLAND-PREPARATION state=COMPLETE request={} resource={} "
               "physicalComplete=yes",
               command.requestGeneration, currentOwner.preparedResourceGeneration);
    std::unique_lock lock(m_mutex);
    if (m_currentCommand)
    {
      RecordLivenessTransitionLocked(
          *m_currentCommand, m_currentPreparedResourceGeneration,
          OutputImageDescriptionPreparationLivenessState::PHYSICALLY_COMPLETED,
          OutputImageDescriptionPreparationProgressCause::PHYSICAL_COMPLETION, false);
    }
    ClearCurrentLocked();
  }

  const auto owner = m_owner->GetSnapshot();
  if (owner.bindingGeneration == 0 || owner.surfaceLifetimeToken == 0 ||
      owner.revocationGeneration == 0 || owner.shutdownPending || owner.shutdownComplete)
  {
    return OutputImageDescriptionPreparationSubmissionStatus::STALE;
  }

  WaylandImageDescriptionPreparationRequest request{
      owner.bindingGeneration,
      owner.surfaceLifetimeToken,
      command.outputCommandMailboxGeneration,
      command.transitionGeneration,
      command.authorization.rendererGeneration,
      command.authorization.displayGeneration,
      command.authorization.settingsGeneration,
      owner.revocationGeneration,
      command.parameters,
      {command.requestGeneration, command.collectorQualificationGeneration},
      std::nullopt};
  if (!request.IsValid() || !m_owner->ValidateRequest(request))
    return OutputImageDescriptionPreparationSubmissionStatus::STALE;

  CLog::LogF(LOGINFO,
             "WAYLAND-PREPARATION state=PREPARING request={} binding={} surface={} "
             "revocation={} transition={} collector={} execution={}",
             command.requestGeneration, request.bindingGeneration, request.surfaceLifetimeToken,
             request.revocationGeneration, request.transitionGeneration,
             request.qualification.qualificationGeneration,
             command.executionContextGeneration);
  auto created = factory->Create(request);
  if (!created.IsCreated())
    return MapCreateStatus(created.status);

  if (!m_owner->AdoptPreparation(created.preparation))
  {
    static_cast<void>(created.preparation->Retire());
    return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;
  }

  const uint64_t preparedResourceGeneration =
      created.preparation->GetSnapshot().preparedResourceGeneration;
  CLog::LogF(LOGDEBUG,
             "WAYLAND-PREPARATION state=PREPARING request={} resource={} binding={} "
             "surface={} revocation={} adopted=yes",
             command.requestGeneration, preparedResourceGeneration, request.bindingGeneration,
             request.surfaceLifetimeToken, request.revocationGeneration);
  bool superseded{false};
  {
    std::unique_lock lock(m_mutex);
    superseded = !m_pendingCommand ||
                 !HasSameOutputImageDescriptionPreparationCommand(*m_pendingCommand, command);
    m_currentCommand = command;
    m_currentRequest = request;
    m_currentPreparedResourceGeneration = preparedResourceGeneration;
    m_currentAuthorized = !superseded;
    m_retirementRequested = false;
    RecordLivenessTransitionLocked(
        command, preparedResourceGeneration,
        superseded ? OutputImageDescriptionPreparationLivenessState::SUPERSEDED
                   : OutputImageDescriptionPreparationLivenessState::WAITING_EXTERNAL,
        OutputImageDescriptionPreparationProgressCause::PHYSICAL_PREPARATION_STARTED,
        !superseded);
    if (!superseded)
      m_pendingCommand.reset();
  }

  if (superseded)
  {
    static_cast<void>(m_owner->Revoke(
        {VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER,
         {VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
          VideoAuthorityRevocationScope::PLATFORM_PREPARATION}}));
    return OutputImageDescriptionPreparationSubmissionStatus::RETRY_LATER;
  }

  return OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED;
}

WaylandImageDescriptionAuthorityValidation
CWaylandImageDescriptionPreparationPlatform::ValidateLocked(
    const WaylandImageDescriptionPreparationEvent& event) const
{
  if (!m_currentAuthorized || !m_currentCommand || !m_currentRequest)
    return WaylandImageDescriptionAuthorityValidation::REVOKED;

  // The owner is the immediate binding/surface/revocation authority. Recheck
  // it at handoff-drain time so an event copied before a registry removal or
  // surface teardown cannot commit while the central invalidation message is
  // still queued behind this event-loop drain.
  const auto owner = m_owner->GetSnapshot();
  if (event.request.revocationGeneration != owner.revocationGeneration)
    return WaylandImageDescriptionAuthorityValidation::REVOKED;
  if (event.request.bindingGeneration != owner.bindingGeneration)
    return WaylandImageDescriptionAuthorityValidation::STALE_BINDING;
  if (event.request.surfaceLifetimeToken != owner.surfaceLifetimeToken)
    return WaylandImageDescriptionAuthorityValidation::STALE_SURFACE;

  if (event.request.revocationGeneration != m_currentRequest->revocationGeneration)
    return WaylandImageDescriptionAuthorityValidation::REVOKED;
  if (event.request.bindingGeneration != m_currentRequest->bindingGeneration)
    return WaylandImageDescriptionAuthorityValidation::STALE_BINDING;
  if (event.request.surfaceLifetimeToken != m_currentRequest->surfaceLifetimeToken)
    return WaylandImageDescriptionAuthorityValidation::STALE_SURFACE;
  if (event.preparedResourceGeneration != m_currentPreparedResourceGeneration)
    return WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE;
  return SameRequest(event.request, *m_currentRequest)
             ? WaylandImageDescriptionAuthorityValidation::CURRENT
             : WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION;
}

WaylandImageDescriptionAuthorityValidation
CWaylandImageDescriptionPreparationPlatform::Validate(
    const WaylandImageDescriptionPreparationEvent& event) const
{
  std::unique_lock lock(m_mutex);
  return ValidateLocked(event);
}

WaylandImageDescriptionCommitResult CWaylandImageDescriptionPreparationPlatform::Commit(
    const WaylandImageDescriptionPreparationEvent& event,
    const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication)
{
  using namespace KODI::VIDEO;
  std::shared_ptr<IOutputImageDescriptionPreparationCommitter> committer;
  OutputImageDescriptionPreparationCommand command;
  {
    std::unique_lock lock(m_mutex);
    const auto validation = ValidateLocked(event);
    if (validation != WaylandImageDescriptionAuthorityValidation::CURRENT)
    {
      RecordEventLivenessTransitionLocked(
          event, OutputImageDescriptionPreparationLivenessState::REVOKED,
          OutputImageDescriptionPreparationProgressCause::AUTHORITY_REVOKED, true);
      CLog::LogF(LOGDEBUG,
                 "WAYLAND-PREPARATION callback-rejected kind={} validation={} request={} "
                 "resource={} binding={} surface={} revocation={}",
                 static_cast<int>(event.kind), static_cast<int>(validation),
                 event.request.qualification.requestGeneration,
                 event.preparedResourceGeneration, event.request.bindingGeneration,
                 event.request.surfaceLifetimeToken, event.request.revocationGeneration);
      switch (validation)
      {
        case WaylandImageDescriptionAuthorityValidation::REVOKED:
          return {WaylandImageDescriptionCommitStatus::REVOKED, {}};
        case WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION:
          return {WaylandImageDescriptionCommitStatus::STALE_QUALIFICATION, {}};
        case WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE:
          return {WaylandImageDescriptionCommitStatus::STALE_RESOURCE, {}};
        case WaylandImageDescriptionAuthorityValidation::STALE_BINDING:
          return {WaylandImageDescriptionCommitStatus::STALE_BINDING, {}};
        case WaylandImageDescriptionAuthorityValidation::STALE_SURFACE:
          return {WaylandImageDescriptionCommitStatus::STALE_SURFACE, {}};
        case WaylandImageDescriptionAuthorityValidation::INVALID:
        case WaylandImageDescriptionAuthorityValidation::CURRENT:
          break;
      }
      return {WaylandImageDescriptionCommitStatus::INVALID, {}};
    }
    committer = m_committer.lock();
    command = *m_currentCommand;
    RecordEventLivenessTransitionLocked(
        event,
        event.kind == WaylandImageDescriptionPreparationEventKind::READY
            ? OutputImageDescriptionPreparationLivenessState::READY
            : OutputImageDescriptionPreparationLivenessState::FAILED,
        OutputImageDescriptionPreparationProgressCause::EXTERNAL_CALLBACK,
        event.kind == WaylandImageDescriptionPreparationEventKind::READY);
  }

  if (!committer)
    return {WaylandImageDescriptionCommitStatus::PUBLICATION_REJECTED, {}};

  OutputImageDescriptionPreparationEvent genericEvent{
      event.kind == WaylandImageDescriptionPreparationEventKind::READY
          ? OutputImageDescriptionPreparationEventKind::READY
          : OutputImageDescriptionPreparationEventKind::FAILED,
      command,
      event.preparedResourceGeneration,
      event.failureDisposition == WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE
          ? OutputImageDescriptionPreparationFailureDisposition::TERMINAL_PHYSICAL_COMPLETE
          : OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  const auto result = committer->Commit(genericEvent, publication);
  {
    std::unique_lock lock(m_mutex);
    RecordEventLivenessTransitionLocked(
        event,
        result.status == OutputImageDescriptionPreparationCommitStatus::PUBLISHED ||
                result.status == OutputImageDescriptionPreparationCommitStatus::UNCHANGED
            ? (event.kind == WaylandImageDescriptionPreparationEventKind::READY
                   ? OutputImageDescriptionPreparationLivenessState::READY
                   : OutputImageDescriptionPreparationLivenessState::FAILED)
            : OutputImageDescriptionPreparationLivenessState::REVOKED,
        event.kind == WaylandImageDescriptionPreparationEventKind::READY
            ? OutputImageDescriptionPreparationProgressCause::READY_PUBLISHED
            : OutputImageDescriptionPreparationProgressCause::FAILURE_PUBLISHED,
        event.kind == WaylandImageDescriptionPreparationEventKind::READY);
  }
  CLog::LogF(LOGINFO,
             "WAYLAND-PREPARATION callback-commit kind={} status={} request={} resource={} "
             "binding={} surface={} revocation={}",
             static_cast<int>(event.kind), static_cast<int>(result.status),
             event.request.qualification.requestGeneration,
             event.preparedResourceGeneration, event.request.bindingGeneration,
             event.request.surfaceLifetimeToken, event.request.revocationGeneration);
  if (event.kind == WaylandImageDescriptionPreparationEventKind::READY &&
      (result.status == OutputImageDescriptionPreparationCommitStatus::PUBLISHED ||
       result.status == OutputImageDescriptionPreparationCommitStatus::UNCHANGED))
  {
    ReadyActivationRouter router;
    {
      std::unique_lock lock(m_mutex);
      router = m_readyActivationRouter;
    }
    if (router)
    {
      router(command, event.preparedResourceGeneration, event.request.bindingGeneration,
             event.request.surfaceLifetimeToken);
    }
  }

  return {MapCommitStatus(result.status), result.publicationResult};
}

size_t CWaylandImageDescriptionPreparationPlatform::ProcessEvents(size_t maximumEvents)
{
  size_t processed{0};
  if (m_handoff)
  {
    while (processed < maximumEvents)
    {
      const auto result = m_handoff->DrainOne();
      if (result == WaylandImageDescriptionHandoffResult::EMPTY ||
          result == WaylandImageDescriptionHandoffResult::DRAIN_BUSY)
      {
        break;
      }
      ++processed;
    }
  }
  static_cast<void>(TryStartPending());
  return processed;
}

} // namespace KODI::WINDOWING::WAYLAND
