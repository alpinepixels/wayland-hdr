/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparationHandoff.h"

#include <limits>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
bool IsValidEvent(const WaylandImageDescriptionPreparationEvent& event)
{
  bool validTypedCombination{false};
  switch (event.kind)
  {
    case WaylandImageDescriptionPreparationEventKind::READY:
      validTypedCombination =
          event.failureDisposition == WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED;
      break;
    case WaylandImageDescriptionPreparationEventKind::FAILED:
      validTypedCombination =
          event.failureDisposition == WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED ||
          event.failureDisposition ==
              WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE;
      break;
  }
  return validTypedCombination && event.preparedResourceGeneration != 0 && event.request.IsValid();
}

bool SameExactRequest(const WaylandImageDescriptionPreparationEvent& left,
                      const WaylandImageDescriptionPreparationEvent& right)
{
  const auto& leftRequest = left.request;
  const auto& rightRequest = right.request;
  return left.preparedResourceGeneration == right.preparedResourceGeneration &&
         leftRequest.bindingGeneration == rightRequest.bindingGeneration &&
         leftRequest.surfaceLifetimeToken == rightRequest.surfaceLifetimeToken &&
         leftRequest.outputCommandMailboxGeneration == rightRequest.outputCommandMailboxGeneration &&
         leftRequest.transitionGeneration == rightRequest.transitionGeneration &&
         leftRequest.rendererGeneration == rightRequest.rendererGeneration &&
         leftRequest.displayGeneration == rightRequest.displayGeneration &&
         leftRequest.settingsGeneration == rightRequest.settingsGeneration &&
         leftRequest.revocationGeneration == rightRequest.revocationGeneration &&
         leftRequest.qualification.requestGeneration ==
             rightRequest.qualification.requestGeneration &&
         leftRequest.qualification.qualificationGeneration ==
             rightRequest.qualification.qualificationGeneration &&
         KODI::VIDEO::HasSameOutputImageDescriptionContract(leftRequest.parameters,
                                                            rightRequest.parameters);
}

KODI::VIDEO::OutputImageDescriptionPreparationPublication MakePublication(
    const WaylandImageDescriptionPreparationEvent& event, uint64_t publicationGeneration)
{
  using namespace KODI::VIDEO;
  const auto& parameters = event.request.parameters;
  const bool ready = event.kind == WaylandImageDescriptionPreparationEventKind::READY;
  const bool hasStaticMetadata =
      parameters.staticMetadata.masteringDisplay || parameters.staticMetadata.contentLight;
  return {publicationGeneration,
          ready ? OutputPreparationAvailability::AVAILABLE
                : OutputPreparationAvailability::UNSUPPORTED,
          parameters.encoding,
          parameters.primaries,
          parameters.transfer,
          parameters.range,
          hasStaticMetadata ? OutputPreparationSupport::SUPPORTED
                            : OutputPreparationSupport::UNSUPPORTED,
          parameters.encoding == OutputSurfaceEncoding::HLG ? OutputPreparationSupport::SUPPORTED
                                                            : OutputPreparationSupport::UNSUPPORTED,
          ready ? event.preparedResourceGeneration : 0};
}

class CDrainClaim
{
public:
  explicit CDrainClaim(std::atomic<bool>& draining) : m_draining(draining) {}
  ~CDrainClaim() { m_draining.store(false); }

private:
  std::atomic<bool>& m_draining;
};
} // namespace

void CWaylandImageDescriptionPreparationHandoff::Post(WaylandImageDescriptionPreparationEvent event)
{
  std::function<void()> wake;
  {
    std::unique_lock lock(m_mutex);
    const bool ready = event.kind == WaylandImageDescriptionPreparationEventKind::READY;
    m_pending.emplace_back(std::move(event));
    if (ready)
      wake = m_readyProgressionWake;
  }
  if (wake)
    wake();
}

void CWaylandImageDescriptionPreparationHandoff::SetReadyProgressionWake(
    std::function<void()> wake)
{
  std::unique_lock lock(m_mutex);
  m_readyProgressionWake = std::move(wake);
}

WaylandImageDescriptionHandoffResult CWaylandImageDescriptionPreparationHandoff::MapValidation(
    WaylandImageDescriptionAuthorityValidation validation)
{
  switch (validation)
  {
    case WaylandImageDescriptionAuthorityValidation::CURRENT:
      return WaylandImageDescriptionHandoffResult::ACCEPTED;
    case WaylandImageDescriptionAuthorityValidation::REVOKED:
      return WaylandImageDescriptionHandoffResult::REVOKED;
    case WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION:
      return WaylandImageDescriptionHandoffResult::STALE_QUALIFICATION;
    case WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE:
      return WaylandImageDescriptionHandoffResult::STALE_RESOURCE;
    case WaylandImageDescriptionAuthorityValidation::STALE_BINDING:
      return WaylandImageDescriptionHandoffResult::STALE_BINDING;
    case WaylandImageDescriptionAuthorityValidation::STALE_SURFACE:
      return WaylandImageDescriptionHandoffResult::STALE_SURFACE;
    case WaylandImageDescriptionAuthorityValidation::INVALID:
      return WaylandImageDescriptionHandoffResult::INVALID_EVENT;
  }
  return WaylandImageDescriptionHandoffResult::INVALID_EVENT;
}

WaylandImageDescriptionHandoffResult CWaylandImageDescriptionPreparationHandoff::MapCommit(
    WaylandImageDescriptionCommitStatus status)
{
  switch (status)
  {
    case WaylandImageDescriptionCommitStatus::PUBLISHED:
    case WaylandImageDescriptionCommitStatus::UNCHANGED:
      return WaylandImageDescriptionHandoffResult::ACCEPTED;
    case WaylandImageDescriptionCommitStatus::REVOKED:
      return WaylandImageDescriptionHandoffResult::REVOKED;
    case WaylandImageDescriptionCommitStatus::STALE_QUALIFICATION:
      return WaylandImageDescriptionHandoffResult::STALE_QUALIFICATION;
    case WaylandImageDescriptionCommitStatus::STALE_RESOURCE:
      return WaylandImageDescriptionHandoffResult::STALE_RESOURCE;
    case WaylandImageDescriptionCommitStatus::STALE_BINDING:
      return WaylandImageDescriptionHandoffResult::STALE_BINDING;
    case WaylandImageDescriptionCommitStatus::STALE_SURFACE:
      return WaylandImageDescriptionHandoffResult::STALE_SURFACE;
    case WaylandImageDescriptionCommitStatus::INVALID:
      return WaylandImageDescriptionHandoffResult::INVALID_EVENT;
    case WaylandImageDescriptionCommitStatus::PUBLICATION_REJECTED:
      return WaylandImageDescriptionHandoffResult::PUBLICATION_REJECTED;
    case WaylandImageDescriptionCommitStatus::GENERATION_EXHAUSTED:
      return WaylandImageDescriptionHandoffResult::GENERATION_EXHAUSTED;
  }
  return WaylandImageDescriptionHandoffResult::INVALID_EVENT;
}

WaylandImageDescriptionHandoffResult CWaylandImageDescriptionPreparationHandoff::
    CheckTerminalHistory(const WaylandImageDescriptionPreparationEvent& event) const
{
  std::unique_lock lock(m_mutex);
  for (const auto& record : m_terminalHistory)
  {
    if (!SameExactRequest(record.event, event))
      continue;
    const bool ready = event.kind == WaylandImageDescriptionPreparationEventKind::READY;
    if ((ready && record.state == AcceptedTerminalState::READY) ||
        (!ready && record.state == AcceptedTerminalState::FAILED))
      return WaylandImageDescriptionHandoffResult::DUPLICATE;
    return WaylandImageDescriptionHandoffResult::CLEANUP_ONLY;
  }
  return WaylandImageDescriptionHandoffResult::ACCEPTED;
}

void CWaylandImageDescriptionPreparationHandoff::RecordAccepted(
    const WaylandImageDescriptionPreparationEvent& event,
    const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication,
    const KODI::VIDEO::OutputPreparationPublicationResult& sinkResult)
{
  std::unique_lock lock(m_mutex);
  m_terminalHistory.push_back(
      {event, event.kind == WaylandImageDescriptionPreparationEventKind::READY
                  ? AcceptedTerminalState::READY
                  : AcceptedTerminalState::FAILED});
  m_acceptedHistory.push_back({event, publication, sinkResult});
}

WaylandImageDescriptionHandoffResult CWaylandImageDescriptionPreparationHandoff::DrainOne()
{
  bool expected = false;
  if (!m_draining.compare_exchange_strong(expected, true))
    return WaylandImageDescriptionHandoffResult::DRAIN_BUSY;
  const CDrainClaim drainClaim(m_draining);

  WaylandImageDescriptionPreparationEvent event;
  std::function<void()> beforeCommit;
  {
    std::unique_lock lock(m_mutex);
    if (m_pending.empty())
      return WaylandImageDescriptionHandoffResult::EMPTY;
    event = std::move(m_pending.front());
    m_pending.pop_front();
    beforeCommit = m_beforeCommitHook;
  }

  if (!IsValidEvent(event))
    return WaylandImageDescriptionHandoffResult::INVALID_EVENT;

  // A late callback may retain the dispatcher after its platform receiver has been destroyed.
  // It has no logical authority in that state; physical retirement remains owned by the exact
  // preparation lifetime and is never inferred from this handoff result.
  const auto authority = m_authorityValidator.lock();
  const auto committer = m_committer.lock();
  if (!authority || !committer)
    return WaylandImageDescriptionHandoffResult::REVOKED;

  auto validation = MapValidation(authority->Validate(event));
  if (validation != WaylandImageDescriptionHandoffResult::ACCEPTED)
    return validation;

  if (beforeCommit)
    beforeCommit();

  const auto terminal = CheckTerminalHistory(event);
  if (terminal != WaylandImageDescriptionHandoffResult::ACCEPTED)
    return terminal;
  if (m_publicationGeneration == std::numeric_limits<uint64_t>::max())
    return WaylandImageDescriptionHandoffResult::GENERATION_EXHAUSTED;

  const auto publication = MakePublication(event, m_publicationGeneration + 1);
  const auto commitResult = committer->Commit(event, publication);
  const auto committed = MapCommit(commitResult.status);
  if (committed != WaylandImageDescriptionHandoffResult::ACCEPTED)
    return committed;

  ++m_publicationGeneration;
  RecordAccepted(event, publication, commitResult.publicationResult);
  return WaylandImageDescriptionHandoffResult::ACCEPTED;
}

size_t CWaylandImageDescriptionPreparationHandoff::PendingCount() const
{
  std::unique_lock lock(m_mutex);
  return m_pending.size();
}

std::vector<WaylandImageDescriptionAcceptedPublication> CWaylandImageDescriptionPreparationHandoff::
    GetAcceptedHistory() const
{
  std::unique_lock lock(m_mutex);
  return m_acceptedHistory;
}

void CWaylandImageDescriptionPreparationHandoff::SetBeforeCommitHookForTest(
    std::function<void()> hook)
{
  std::unique_lock lock(m_mutex);
  m_beforeCommitHook = std::move(hook);
}

} // namespace KODI::WINDOWING::WAYLAND
