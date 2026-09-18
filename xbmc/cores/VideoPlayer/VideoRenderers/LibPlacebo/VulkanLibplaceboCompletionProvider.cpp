/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanLibplaceboCompletionProvider.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
RendererCompletionProviderStatus VulkanLibplaceboCompletionProvider::AttachAfterIssue(
    const RendererCompletionReservation& reservation)
{
  return AttachAfterIssue(reservation, LibplaceboPostRenderReceipt{});
}

struct VulkanLibplaceboCompletionProvider::NativeRegistry
{
  struct Record
  {
    RendererCompletionReservation reservation;
    RendererCompletionReservationState state{RendererCompletionReservationState::INVALID};
    KODI::RENDERING::VULKAN::VulkanCompletionToken token;
    LibplaceboPostRenderReceipt receipt;
    RendererCompletionPollDisposition containedDisposition{
        RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE};
  };

  uint64_t lastReservationGeneration{};
  std::vector<Record> records;
};

VulkanLibplaceboCompletionProvider::VulkanLibplaceboCompletionProvider(
    pl_gpu gpu,
    std::unique_ptr<KODI::RENDERING::VULKAN::VulkanCompletionAuthority> authority,
    GraphicsExecutionContextIdentity context,
    const LibplaceboExecutionDomain& domain,
    uint32_t capacity,
    VulkanLibplaceboCompletionApi api)
  : m_gpu(gpu),
    m_authority(std::move(authority)),
    m_context(context),
    m_domain(domain),
    m_api(api),
    m_capacity(capacity),
    m_registry(std::make_unique<NativeRegistry>())
{
}

VulkanLibplaceboCompletionProvider::~VulkanLibplaceboCompletionProvider() = default;

RendererCompletionReservationResult VulkanLibplaceboCompletionProvider::Reserve(
    const RendererCompletionKey& key,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain)
{
  if (!key.IsValid() || !context.IsValid() || !domain.IsValid() || m_gpu == nullptr ||
      m_authority == nullptr || context != m_context || domain != m_domain ||
      m_authority->ExecutionContext() != m_context || m_api.flush == nullptr)
    return {context != m_context ? RendererCompletionProviderStatus::STALE_CONTEXT
            : domain != m_domain ? RendererCompletionProviderStatus::STALE_DOMAIN
                                 : RendererCompletionProviderStatus::EXPLICIT_EVIDENCE_UNAVAILABLE,
            {}};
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

RendererCompletionProviderStatus VulkanLibplaceboCompletionProvider::CancelPreIssue(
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

RendererCompletionProviderStatus VulkanLibplaceboCompletionProvider::AttachAfterIssue(
    const RendererCompletionReservation& reservation, const LibplaceboPostRenderReceipt& receipt)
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
  if (reservation.executionContext != m_context || reservation.executionDomain != m_domain ||
      m_authority == nullptr || m_authority->ExecutionContext() != m_context)
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    return reservation.executionContext != m_context
               ? RendererCompletionProviderStatus::STALE_CONTEXT
               : RendererCompletionProviderStatus::STALE_DOMAIN;
  }

  if (!receipt.IsValid() || !receipt.validate(receipt.context, reservation))
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }

  // The Vulkan execution receipt proves that the flush and hold have already
  // been submitted on the serialized queue. This is the sole semantic marker.
  record->receipt = receipt;
  KODI::RENDERING::VULKAN::VulkanCompletionToken token;
  const auto issue = m_authority->IssueMarker(token);
  if (issue != KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::SUCCESS)
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    record->containedDisposition =
        issue == KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::DEVICE_LOST
            ? RendererCompletionPollDisposition::BACKEND_LOST
            : RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE;
    return issue == KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::DEVICE_LOST
               ? RendererCompletionProviderStatus::BACKEND_LOST
               : RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }
  record->token = token;
  record->state = RendererCompletionReservationState::ATTACHED_PENDING;
  return RendererCompletionProviderStatus::SUCCESS;
}

RendererCompletionPollBatch VulkanLibplaceboCompletionProvider::Poll(
    const GraphicsExecutionContextIdentity& context, const LibplaceboExecutionDomain& domain)
{
  if (context != m_context)
    return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
  if (domain != m_domain)
    return {RendererCompletionProviderStatus::STALE_DOMAIN, {}};
  if (m_authority == nullptr)
    return {RendererCompletionProviderStatus::BACKEND_LOST, {}};

  RendererCompletionPollBatch batch;
  for (auto& record : m_registry->records)
  {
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

    const auto status = m_authority->Poll(record.token);
    using PollStatus = KODI::RENDERING::VULKAN::VulkanCompletionPollStatus;
    if (status == PollStatus::PENDING)
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::PENDING});
    else if (status == PollStatus::COMPLETE)
    {
      record.state = RendererCompletionReservationState::TERMINAL;
      if (record.receipt.complete != nullptr)
        record.receipt.complete(record.receipt.context);
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::COMPLETE});
    }
    else
    {
      record.state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
      record.containedDisposition =
          status == PollStatus::DEVICE_LOST ? RendererCompletionPollDisposition::BACKEND_LOST
          : status == PollStatus::WRONG_EXECUTION_DOMAIN
              ? RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE
              : RendererCompletionPollDisposition::POLL_FAILED;
      batch.results.push_back({record.reservation, record.containedDisposition});
    }
  }
  return batch;
}

RendererCompletionProviderStatus VulkanLibplaceboCompletionProvider::RemoveTerminal(
    const RendererCompletionReservation& reservation)
{
  const auto record =
      std::find_if(m_registry->records.begin(), m_registry->records.end(),
                   [&reservation](const auto& item) { return item.reservation == reservation; });
  if (record == m_registry->records.end())
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  if (record->state != RendererCompletionReservationState::TERMINAL)
    return RendererCompletionProviderStatus::INVALID_STATE;
  m_registry->records.erase(record);
  return RendererCompletionProviderStatus::SUCCESS;
}

RendererCompletionRegistrySnapshot VulkanLibplaceboCompletionProvider::Snapshot() const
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

std::optional<KODI::RENDERING::VULKAN::VulkanCompletionToken>
VulkanLibplaceboCompletionProvider::CompletionToken(
    const RendererCompletionReservation& reservation) const
{
  if (!m_registry)
    return std::nullopt;
  const auto record = std::find_if(m_registry->records.cbegin(), m_registry->records.cend(),
                                   [&reservation](const auto& item)
                                   { return item.reservation == reservation; });
  if (record == m_registry->records.cend() ||
      record->state != RendererCompletionReservationState::TERMINAL)
    return std::nullopt;
  return record->token;
}
} // namespace KODI::VIDEO::LIBPLACEBO
