/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanLibplaceboCompletionProvider.h"

#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
const char* PollStatusName(KODI::RENDERING::VULKAN::VulkanCompletionPollStatus status) noexcept
{
  using Status = KODI::RENDERING::VULKAN::VulkanCompletionPollStatus;
  switch (status)
  {
    case Status::PENDING: return "PENDING";
    case Status::COMPLETE: return "COMPLETE";
    case Status::INVALID_TOKEN: return "INVALID_TOKEN";
    case Status::WRONG_EXECUTION_DOMAIN: return "WRONG_EXECUTION_DOMAIN";
    case Status::QUERY_FAILED: return "QUERY_FAILED";
    case Status::WAIT_FAILED: return "WAIT_FAILED";
    case Status::DEVICE_LOST: return "DEVICE_LOST";
  }
  return "UNKNOWN";
}
} // namespace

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
    KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency dependency;
    uint64_t pollCount{};
    LibplaceboPostRenderReceipt receipt;
    RendererCompletionPollDisposition containedDisposition{
        RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE};
  };

  uint64_t lastReservationGeneration{};
  std::vector<Record> records;
};

VulkanLibplaceboCompletionProvider::VulkanLibplaceboCompletionProvider(
    pl_gpu gpu,
    KODI::RENDERING::VULKAN::VulkanCompletionAuthority& authority,
    GraphicsExecutionContextIdentity context,
    const LibplaceboExecutionDomain& domain,
    uint32_t capacity,
    VulkanLibplaceboCompletionApi api)
  : m_gpu(gpu),
    m_authority(&authority),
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
  const auto containReceipt = [&](const void* acceptedProof) noexcept
  {
    if (receipt.context && receipt.containAfterIssue)
      receipt.containAfterIssue(receipt.context, acceptedProof);
  };
  if (!reservation.IsValid())
  {
    containReceipt(nullptr);
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  }
  const auto record =
      std::find_if(m_registry->records.begin(), m_registry->records.end(),
                   [&reservation](const auto& item) { return item.reservation == reservation; });
  if (record == m_registry->records.end())
  {
    containReceipt(nullptr);
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  }
  if (record->state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
  {
    containReceipt(nullptr);
    return RendererCompletionProviderStatus::INVALID_STATE;
  }
  if (reservation.executionContext != m_context || reservation.executionDomain != m_domain ||
      m_authority == nullptr || m_authority->ExecutionContext() != m_context)
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    containReceipt(nullptr);
    return reservation.executionContext != m_context
               ? RendererCompletionProviderStatus::STALE_CONTEXT
               : RendererCompletionProviderStatus::STALE_DOMAIN;
  }

  if (!receipt.IsValid() || !receipt.validate(receipt.context, reservation))
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    containReceipt(nullptr);
    return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }

  // The Vulkan execution receipt proves that the flush and hold have already
  // been submitted on the serialized queue. This is the sole semantic marker.
  record->receipt = receipt;
  KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency dependency;
  using namespace KODI::RENDERING::VULKAN;
  VulkanCompletionWaits waits{};
  const auto issue = receipt.nativeCompletionWaits
      ? (receipt.nativeCompletionWaits(receipt.context, &waits)
             ? m_authority->IssueMarkerAfterWaits(dependency, waits)
             : VulkanCompletionIssueStatus::INVALID_AUTHORITY)
      : m_authority->IssueMarkerWithDependency(dependency);
  if (issue != KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::SUCCESS)
  {
    record->state = RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE;
    containReceipt(nullptr);
    record->containedDisposition =
        issue == KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::DEVICE_LOST
            ? RendererCompletionPollDisposition::BACKEND_LOST
            : RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE;
    return issue == KODI::RENDERING::VULKAN::VulkanCompletionIssueStatus::DEVICE_LOST
               ? RendererCompletionProviderStatus::BACKEND_LOST
               : RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }
  record->dependency = dependency;
  record->token = dependency.Token();
  record->state = RendererCompletionReservationState::ATTACHED_PENDING;
  if (receipt.acceptNativeCompletion &&
      !receipt.acceptNativeCompletion(receipt.context, reservation, &dependency))
  {
    containReceipt(&dependency);
    return RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE;
  }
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

    uint64_t observedCounter{};
    const auto status = m_authority->Poll(record.token, observedCounter);
    using PollStatus = KODI::RENDERING::VULKAN::VulkanCompletionPollStatus;
    if (status == PollStatus::PENDING)
    {
      ++record.pollCount;
      if (record.pollCount == 1 || record.pollCount % 120 == 0)
      {
        const auto& work = record.reservation.key.renderWork;
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGINFO,
            "VULKAN-VIDEO-COMPLETION TOKEN_POLL disposition=PENDING polls={} "
            "sourceWorkSlot={}:{} sourceWorkGeneration={} resourceAuxiliaryId={} "
            "resourceAuxiliaryGeneration={} primaryHandle={}:{} reservationGeneration={} "
            "executionGeneration={} queue={}:{} semaphore={} tokenValue={} "
            "observedCounter={}",
            record.pollCount, work.slot.index, work.slot.generation, work.workGeneration,
            work.resource.auxiliaryIdentity ? work.resource.auxiliaryIdentity->resourceId : 0,
            work.resource.auxiliaryIdentity ? work.resource.auxiliaryIdentity->lifetimeGeneration
                                            : 0,
            work.resource.primaryHandle ? work.resource.primaryHandle->index : -1,
            work.resource.primaryHandle ? work.resource.primaryHandle->generation : 0,
            record.reservation.reservationGeneration,
            record.token.executionContext.contextGeneration, record.token.queue.family,
            record.token.queue.index,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(record.token.semaphore)),
            record.token.timelineValue, observedCounter);
      }
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::PENDING});
    }
    else if (status == PollStatus::COMPLETE)
    {
      const auto& work = record.reservation.key.renderWork;
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-VIDEO-COMPLETION TOKEN_POLL disposition=COMPLETE polls={} "
          "sourceWorkSlot={}:{} sourceWorkGeneration={} reservationGeneration={} "
          "executionGeneration={} queue={}:{} semaphore={} tokenValue={} "
          "observedCounter={}",
          record.pollCount + 1, work.slot.index, work.slot.generation, work.workGeneration,
          record.reservation.reservationGeneration, record.token.executionContext.contextGeneration,
          record.token.queue.family, record.token.queue.index,
          static_cast<uint64_t>(reinterpret_cast<uintptr_t>(record.token.semaphore)),
          record.token.timelineValue, observedCounter);
      record.state = RendererCompletionReservationState::TERMINAL;
      if (record.receipt.complete != nullptr)
        record.receipt.complete(record.receipt.context);
      batch.results.push_back({record.reservation, RendererCompletionPollDisposition::COMPLETE});
    }
    else
    {
      const auto& work = record.reservation.key.renderWork;
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "VULKAN-VIDEO-COMPLETION TOKEN_POLL disposition={} polls={} "
          "sourceWorkSlot={}:{} sourceWorkGeneration={} reservationGeneration={} "
          "executionGeneration={} queue={}:{} semaphore={} tokenValue={} "
          "observedCounter={}",
          PollStatusName(status), record.pollCount + 1, work.slot.index, work.slot.generation,
          work.workGeneration, record.reservation.reservationGeneration,
          record.token.executionContext.contextGeneration, record.token.queue.family,
          record.token.queue.index,
          static_cast<uint64_t>(reinterpret_cast<uintptr_t>(record.token.semaphore)),
          record.token.timelineValue, observedCounter);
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
std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
VulkanLibplaceboCompletionProvider::AcceptedCompletionDependency(
    const RendererCompletionReservation& reservation) const
{
  if (!m_registry || !m_authority || !reservation.IsValid() ||
      reservation.executionContext != m_context || reservation.executionDomain != m_domain ||
      m_authority->ExecutionContext() != m_context)
    return std::nullopt;
  const auto record = std::find_if(m_registry->records.cbegin(), m_registry->records.cend(),
                                   [&reservation](const auto& item)
                                   { return item.reservation == reservation; });
  if (record == m_registry->records.cend() ||
      (record->state != RendererCompletionReservationState::ATTACHED_PENDING &&
       record->state != RendererCompletionReservationState::TERMINAL) ||
      !record->dependency.IsValid() || record->dependency.Token() != record->token ||
      record->token.semaphore != m_authority->Semaphore() ||
      record->token.queue != m_authority->QueueCoordinate())
    return std::nullopt;
  return record->dependency;
}

std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
VulkanLibplaceboCompletionProvider::ObservePendingCompletion(
    const RendererCompletionReservation& reservation) const
{
  if (!m_registry || !reservation.IsValid() || reservation.executionContext != m_context ||
      reservation.executionDomain != m_domain || !m_authority ||
      m_authority->ExecutionContext() != m_context)
    return std::nullopt;
  const auto record = std::find_if(m_registry->records.cbegin(), m_registry->records.cend(),
                                   [&reservation](const auto& item)
                                   { return item.reservation == reservation; });
  if (record == m_registry->records.cend() ||
      record->state != RendererCompletionReservationState::ATTACHED_PENDING ||
      !record->dependency.IsValid() || record->dependency.Token() != record->token ||
      record->token.semaphore != m_authority->Semaphore() ||
      record->token.queue != m_authority->QueueCoordinate())
    return std::nullopt;
  return record->dependency;
}
std::optional<KODI::RENDERING::VULKAN::VulkanGpuCompletionDependency>
VulkanLibplaceboCompletionProvider::ObservePendingRenderCompletion(
    const RendererWorkIdentity& work) const
{
  if (!m_registry || !work.IsValid())
    return std::nullopt;
  const auto key = RendererCompletionKey::Render(work);
  const auto record = std::find_if(m_registry->records.cbegin(), m_registry->records.cend(),
                                   [&key](const auto& item)
                                   { return item.reservation.key == key; });
  // Reserve rejects duplicate keys. Reuse the full reservation validation.
  return record != m_registry->records.cend() ? ObservePendingCompletion(record->reservation)
                                              : std::nullopt;
}

bool VulkanLibplaceboCompletionProvider::IsSoleRenderCompletionPending(
    const RendererWorkIdentity& work,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain) const
{
  if (!m_registry || m_registry->records.size() != 1 || context != m_context ||
      domain != m_domain || !m_authority)
    return false;
  const auto dependency = ObservePendingRenderCompletion(work);
  // Do not mutate the registry or acknowledge a receipt here. COMPLETE and
  // query failures must pass through the existing completion coordinator.
  return dependency && m_authority->Poll(dependency->Token()) ==
                           KODI::RENDERING::VULKAN::VulkanCompletionPollStatus::PENDING;
}
} // namespace KODI::VIDEO::LIBPLACEBO
