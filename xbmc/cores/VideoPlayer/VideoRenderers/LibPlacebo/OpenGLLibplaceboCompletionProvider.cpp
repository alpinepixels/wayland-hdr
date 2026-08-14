/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboCompletionProvider.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
struct COpenGLLibplaceboCompletionProvider::NativeRegistry
{
  struct Record
  {
    RendererCompletionReservation reservation;
    RendererCompletionReservationState state{RendererCompletionReservationState::INVALID};
    GLsync sync{};
    bool firstPollFlushPending{};
    RendererCompletionPollDisposition containedDisposition{
        RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE};
  };

  uint64_t lastReservationGeneration{};
  std::vector<Record> records;
};

COpenGLLibplaceboCompletionProvider::COpenGLLibplaceboCompletionProvider(
    const ILibplaceboBackend& backend, uint32_t capacity, OpenGLLibplaceboCompletionApi api)
  : m_backend(backend),
    m_api(api),
    m_capacity(capacity),
    m_registry(std::make_unique<NativeRegistry>())
{
}

COpenGLLibplaceboCompletionProvider::~COpenGLLibplaceboCompletionProvider() = default;

RendererCompletionProviderStatus COpenGLLibplaceboCompletionProvider::Admit(
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain,
    bool requireCompletionCapability) const
{
  const auto snapshot = m_backend.Snapshot();
  if (!snapshot.IsReady())
    return RendererCompletionProviderStatus::BACKEND_LOST;
  if (snapshot.executionContext != context)
    return RendererCompletionProviderStatus::STALE_CONTEXT;
  if (snapshot.executionDomain != domain)
    return RendererCompletionProviderStatus::STALE_DOMAIN;
  if (requireCompletionCapability && !snapshot.capabilities.explicitCompletionEvidence)
    return RendererCompletionProviderStatus::EXPLICIT_EVIDENCE_UNAVAILABLE;

  const auto lease = m_backend.AcquireExecutionLease(context, domain);
  if (lease.status == LibplaceboExecutionLeaseStatus::ACCEPTED)
    return RendererCompletionProviderStatus::SUCCESS;
  if (lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST)
    return RendererCompletionProviderStatus::BACKEND_LOST;
  if (lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER)
    return RendererCompletionProviderStatus::RETRY_LATER;
  return lease.executionContext == context ? RendererCompletionProviderStatus::STALE_DOMAIN
                                           : RendererCompletionProviderStatus::STALE_CONTEXT;
}

RendererCompletionReservationResult COpenGLLibplaceboCompletionProvider::Reserve(
    const RendererCompletionKey& key,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain)
{
  if (!key.IsValid())
    return {RendererCompletionProviderStatus::INVALID_RESERVATION, {}};
  const auto admission = Admit(context, domain, true);
  if (admission != RendererCompletionProviderStatus::SUCCESS)
    return {admission, {}};
  if (m_api.fenceSync == nullptr || m_api.clientWaitSync == nullptr || m_api.deleteSync == nullptr)
    return {RendererCompletionProviderStatus::EXPLICIT_EVIDENCE_UNAVAILABLE, {}};
  if (m_capacity == 0 || m_registry->records.size() >= m_capacity ||
      m_registry->lastReservationGeneration == std::numeric_limits<uint64_t>::max())
    return {RendererCompletionProviderStatus::RETRY_LATER, {}};
  if (std::any_of(m_registry->records.begin(), m_registry->records.end(),
                  [&key](const auto& record) { return record.reservation.key == key; }))
    return {RendererCompletionProviderStatus::INVALID_STATE, {}};

  NativeRegistry::Record record;
  record.reservation = {key, context, domain, ++m_registry->lastReservationGeneration};
  record.state = RendererCompletionReservationState::RESERVED_PRE_ISSUE;
  m_registry->records.push_back(record);
  return {RendererCompletionProviderStatus::SUCCESS, record.reservation};
}

RendererCompletionProviderStatus COpenGLLibplaceboCompletionProvider::CancelPreIssue(
    const RendererCompletionReservation& reservation)
{
  const auto record =
      std::find_if(m_registry->records.begin(), m_registry->records.end(),
                   [&reservation](const auto& item) { return item.reservation == reservation; });
  if (record == m_registry->records.end())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  if (record->state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
    return RendererCompletionProviderStatus::INVALID_STATE;
  m_registry->records.erase(record);
  return RendererCompletionProviderStatus::SUCCESS;
}

RendererCompletionProviderStatus COpenGLLibplaceboCompletionProvider::AttachAfterIssue(
    const RendererCompletionReservation& reservation)
{
  if (!reservation.IsValid())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  const auto record =
      std::find_if(m_registry->records.begin(), m_registry->records.end(),
                   [&reservation](const auto& item) { return item.reservation == reservation; });
  if (record == m_registry->records.end())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  if (record->state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
    return RendererCompletionProviderStatus::INVALID_STATE;
  const auto admission = Admit(reservation.executionContext, reservation.executionDomain, true);
  if (admission != RendererCompletionProviderStatus::SUCCESS)
  {
    // AttachAfterIssue is only legal after GPU commands may have issued. A
    // vanished/replaced context therefore removes neither the exact record nor
    // its ownership obligation; it contains it without fabricating COMPLETE.
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    return admission;
  }

  record->sync = m_api.fenceSync ? m_api.fenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0) : nullptr;
  if (record->sync == nullptr)
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }
  record->state = RendererCompletionReservationState::ATTACHED_PENDING;
  record->firstPollFlushPending = true;
  return RendererCompletionProviderStatus::SUCCESS;
}

RendererCompletionPollBatch COpenGLLibplaceboCompletionProvider::Poll(
    const GraphicsExecutionContextIdentity& context, const LibplaceboExecutionDomain& domain)
{
  const auto admission = Admit(context, domain, false);
  if (admission != RendererCompletionProviderStatus::SUCCESS)
    return {admission, {}};

  RendererCompletionPollBatch batch;
  for (auto& record : m_registry->records)
  {
    if (record.reservation.executionContext != context ||
        record.reservation.executionDomain != domain)
      continue;
    if (record.state == RendererCompletionReservationState::TERMINAL)
    {
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::COMPLETE});
      continue;
    }
    if (record.state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
    {
      batch.results.push_back({record.reservation, record.containedDisposition});
      continue;
    }
    if (record.state != RendererCompletionReservationState::ATTACHED_PENDING)
      continue;

    const GLbitfield flags = record.firstPollFlushPending ? GL_SYNC_FLUSH_COMMANDS_BIT : 0;
    record.firstPollFlushPending = false;
    const GLenum outcome =
        m_api.clientWaitSync ? m_api.clientWaitSync(record.sync, flags, 0) : GL_WAIT_FAILED;
    if (outcome == GL_ALREADY_SIGNALED || outcome == GL_CONDITION_SATISFIED)
    {
      record.state = RendererCompletionReservationState::TERMINAL;
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::COMPLETE});
    }
    else if (outcome == GL_TIMEOUT_EXPIRED)
    {
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::PENDING});
    }
    else
    {
      record.state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
      record.containedDisposition = RendererCompletionPollDisposition::POLL_FAILED;
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::POLL_FAILED});
    }
  }
  return batch;
}

RendererCompletionProviderStatus COpenGLLibplaceboCompletionProvider::RemoveTerminal(
    const RendererCompletionReservation& reservation)
{
  if (!reservation.IsValid())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  const auto admission = Admit(reservation.executionContext, reservation.executionDomain, false);
  if (admission != RendererCompletionProviderStatus::SUCCESS)
    return admission;
  const auto record =
      std::find_if(m_registry->records.begin(), m_registry->records.end(),
                   [&reservation](const auto& item) { return item.reservation == reservation; });
  if (record == m_registry->records.end())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  if (record->state != RendererCompletionReservationState::TERMINAL || record->sync == nullptr)
    return RendererCompletionProviderStatus::INVALID_STATE;
  if (m_api.deleteSync == nullptr)
    return RendererCompletionProviderStatus::BACKEND_LOST;

  m_api.deleteSync(record->sync);
  record->sync = nullptr;
  m_registry->records.erase(record);
  return RendererCompletionProviderStatus::SUCCESS;
}

RendererCompletionRegistrySnapshot COpenGLLibplaceboCompletionProvider::Snapshot() const
{
  RendererCompletionRegistrySnapshot snapshot{
      m_capacity, static_cast<uint32_t>(m_registry->records.size()), 0, 0};
  for (const auto& record : m_registry->records)
  {
    if (record.state == RendererCompletionReservationState::ATTACHED_PENDING)
      ++snapshot.attachedPending;
    if (record.state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
      ++snapshot.contained;
  }
  return snapshot;
}

} // namespace KODI::VIDEO::LIBPLACEBO
