/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanCompletedVideoTargetPublication.h"

#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
bool SameSource(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool SameSourceLifetime(const VideoPictureIdentity& source,
                        const VideoSourceLifetimeIdentity& currentLifetime)
{
  return source.IsPresentationAdmissible() && currentLifetime.IsValid() &&
         source.epoch == currentLifetime.epoch &&
         source.timelineGeneration == currentLifetime.timelineGeneration;
}
} // namespace

//! Holds the publication owner's operation order for one lease operation. Constructed from the
//! lease's publication before the lease changes which publication it names.
class VulkanCompletedVideoTargetLeaseOperationScope final
{
public:
  explicit VulkanCompletedVideoTargetLeaseOperationScope(
      const VulkanCompletedVideoTargetPublication* publication) noexcept
    : m_order(publication ? publication->m_operationOrder : nullptr),
      m_entered(m_order && m_order->EnterLeaseOperation())
  {
  }
  ~VulkanCompletedVideoTargetLeaseOperationScope()
  {
    if (m_entered)
      m_order->LeaveLeaseOperation();
  }
  VulkanCompletedVideoTargetLeaseOperationScope(
      const VulkanCompletedVideoTargetLeaseOperationScope&) = delete;
  VulkanCompletedVideoTargetLeaseOperationScope& operator=(
      const VulkanCompletedVideoTargetLeaseOperationScope&) = delete;

private:
  IVulkanCompletedVideoTargetOperationOrder* m_order{};
  bool m_entered{};
};

VulkanCompletedVideoTargetPreparationReadLease::VulkanCompletedVideoTargetPreparationReadLease(
    VulkanCompletedVideoTargetPublication* publication,
    LibplaceboTargetPreparationReadLease lease,
    VulkanCompletedVideoTargetView view,
    KODI::VIDEO::VideoPresentationPreparationSnapshot preparationSnapshot,
    VulkanCompletionAuthority* completion) noexcept
  : m_publication(publication),
    m_lease(std::move(lease)),
    m_view(view),
    m_preparationSnapshot(std::move(preparationSnapshot)),
    m_completion(completion)
{
}

VulkanCompletedVideoTargetPreparationReadLease::~VulkanCompletedVideoTargetPreparationReadLease()
{
  // The target-level read lease cancels itself on the target when it is destroyed, so it is
  // destroyed here, inside the same order, rather than after this body as a member.
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  if (m_publication && m_lease.IsValid())
    static_cast<void>(ReleaseUnconsumed());
  [[maybe_unused]] const auto dropped = std::move(m_lease);
}

VulkanCompletedVideoTargetPreparationReadLease::VulkanCompletedVideoTargetPreparationReadLease(
    VulkanCompletedVideoTargetPreparationReadLease&& other) noexcept
  : m_publication(std::exchange(other.m_publication, nullptr)),
    m_lease(std::move(other.m_lease)),
    m_view(other.m_view),
    m_preparationSnapshot(std::move(other.m_preparationSnapshot)),
    m_completion(std::exchange(other.m_completion, nullptr))
{
}

VulkanCompletedVideoTargetPreparationReadLease&
VulkanCompletedVideoTargetPreparationReadLease::operator=(
    VulkanCompletedVideoTargetPreparationReadLease&& other) noexcept
{
  if (this != &other)
  {
    {
      const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
      if (m_publication && m_lease.IsValid())
        static_cast<void>(ReleaseUnconsumed());
      [[maybe_unused]] const auto dropped = std::move(m_lease);
    }
    m_publication = std::exchange(other.m_publication, nullptr);
    m_lease = std::move(other.m_lease);
    m_view = other.m_view;
    m_preparationSnapshot = std::move(other.m_preparationSnapshot);
    m_completion = std::exchange(other.m_completion, nullptr);
  }
  return *this;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPreparationReadLease::ReleaseUnconsumed() noexcept
{
  if (!m_publication)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  const auto result = m_publication->ReleasePreparationRead(*this);
  if (result == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    m_publication = nullptr;
  return result;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPreparationReadLease::MarkReadPending(
    const VulkanCompletionToken& token) noexcept
{
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  return m_publication ? m_publication->MarkPreparationReadPending(*this, token)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPreparationReadLease::ContainAfterIssue() noexcept
{
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  return m_publication ? m_publication->ContainPreparationRead(*this)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadLease::VulkanCompletedVideoTargetReadLease(
    VulkanCompletedVideoTargetPublication* publication,
    RendererPresentationUseIdentity use,
    VulkanCompletedVideoTargetView view,
    uint64_t targetGeneration,
    uint64_t imageGeneration,
    uint64_t publicationIdentity,
    VulkanCompletionAuthority* completion) noexcept
  : m_publication(publication),
    m_use(std::move(use)),
    m_view(view),
    m_targetGeneration(targetGeneration),
    m_imageGeneration(imageGeneration),
    m_publicationIdentity(publicationIdentity),
    m_completion(completion),
    m_active(true)
{
}

VulkanCompletedVideoTargetReadLease::~VulkanCompletedVideoTargetReadLease()
{
  if (m_publication && m_active)
  {
    const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
    m_publication->AbandonRead(*this);
  }
}

VulkanCompletedVideoTargetReadLease::VulkanCompletedVideoTargetReadLease(
    VulkanCompletedVideoTargetReadLease&& other) noexcept
  : m_publication(std::exchange(other.m_publication, nullptr)),
    m_use(other.m_use),
    m_view(other.m_view),
    m_targetGeneration(other.m_targetGeneration),
    m_imageGeneration(other.m_imageGeneration),
    m_publicationIdentity(other.m_publicationIdentity),
    m_completion(std::exchange(other.m_completion, nullptr)),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanCompletedVideoTargetReadLease& VulkanCompletedVideoTargetReadLease::operator=(
    VulkanCompletedVideoTargetReadLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_publication && m_active)
    {
      const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
      m_publication->AbandonRead(*this);
    }
    m_publication = std::exchange(other.m_publication, nullptr);
    m_use = other.m_use;
    m_view = other.m_view;
    m_targetGeneration = other.m_targetGeneration;
    m_imageGeneration = other.m_imageGeneration;
    m_publicationIdentity = other.m_publicationIdentity;
    m_completion = std::exchange(other.m_completion, nullptr);
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::ReleaseUnconsumed() noexcept
{
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  return m_publication ? m_publication->ReleaseUnconsumed(*this)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::MarkReadPending(
    const VulkanCompletionToken& token) noexcept
{
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  return m_publication ? m_publication->MarkReadPending(*this, token)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::ContainAfterIssue() noexcept
{
  const VulkanCompletedVideoTargetLeaseOperationScope order(m_publication);
  return m_publication ? m_publication->ContainRead(*this)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetPublicationStatus VulkanCompletedVideoTargetPublication::Publish(
    CLibplaceboIsolatedTargetPool& pool,
    LibplaceboRenderTargetResource& target,
    const VulkanCompletedVideoTargetCandidate& candidate,
    const VideoSourceLifetimeIdentity& currentLifetime)
{
  if (candidate.work.fieldRealization.outputOperation)
  {
    const auto& operation = *candidate.work.fieldRealization.outputOperation;
    if (!operation.IsValid() || operation.source != candidate.source)
      return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
    const auto existingOperation = std::find_if(
        m_retained.cbegin(), m_retained.cend(), [&](const RetainedPublication& entry)
        {
          return entry.target.fieldOutputOperation == operation;
        });
    if (existingOperation != m_retained.cend())
    {
      const bool samePublication = existingOperation->work == candidate.work &&
                                   existingOperation->target.targetGeneration ==
                                       candidate.targetGeneration &&
                                   existingOperation->target.imageGeneration ==
                                       candidate.imageGeneration &&
                                   existingOperation->target.producerCompletion.semaphore ==
                                       candidate.producerCompletion.semaphore &&
                                   existingOperation->target.producerCompletion.timelineValue ==
                                       candidate.producerCompletion.timelineValue;
      return samePublication ? VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT
                             : VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
    }
  }
  if (m_current && SameSource(m_current->source, candidate.source) &&
      m_current->fieldOutputOperation == candidate.work.fieldRealization.outputOperation &&
      m_current->producerCompletion.semaphore == candidate.producerCompletion.semaphore &&
      m_current->producerCompletion.timelineValue == candidate.producerCompletion.timelineValue)
    return VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT;

  if (!candidate.source.IsPresentationAdmissible() || !candidate.work.IsValid() ||
      !candidate.content.IsValid() || !candidate.executionContext.IsValid() ||
      !candidate.producerCompletion.IsValid() ||
      candidate.producerCompletion.executionContext != candidate.executionContext ||
      candidate.producerCompletion.timelineValue == 0 || candidate.targetGeneration == 0 ||
      candidate.imageGeneration == 0 || !candidate.color.IsStructurallyValid() ||
      !candidate.referenceWhiteIsSdr || !candidate.alphaOpaque ||
      !candidate.signalEnvelope.IsAssociatedWith(candidate.targetGeneration))
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;

  if (!SameSourceLifetime(candidate.source, currentLifetime))
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  if (target.Lifecycle() != LibplaceboRenderTargetLifecycle::ACTIVE)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;
  if (candidate.executionContext != target.Descriptor().identity.executionContext)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_CONTEXT;
  if (candidate.content.target != target.Descriptor().identity ||
      candidate.content.renderedWork != candidate.work ||
      candidate.targetGeneration != target.Descriptor().identity.targetGeneration)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;

  const auto& content = target.CurrentContent();
  if (!content || content->identity != candidate.content ||
      content->physicalCompletion != RendererCompletionState::COMPLETE)
    return VulkanCompletedVideoTargetPublicationStatus::PENDING_COMPLETION;
  if (!content->IsPresentable())
    return VulkanCompletedVideoTargetPublicationStatus::CONTAINED_TARGET;

  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical)
    return VulkanCompletedVideoTargetPublicationStatus::NOT_POOL_TARGET;
  if (physical->Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD)
    return VulkanCompletedVideoTargetPublicationStatus::CONTAINED_TARGET;
  if (physical->ImageGeneration() != candidate.imageGeneration ||
      physical->ExecutionContext() != candidate.executionContext ||
      physical->Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;
  if (pool.Find(candidate.work) != &target)
    return VulkanCompletedVideoTargetPublicationStatus::NOT_POOL_TARGET;

  VulkanCompletedVideoTarget completed{candidate.source,
                                       candidate.executionContext,
                                       physical->ImageHandle(),
                                       physical->ImageView(),
                                       physical->Format(),
                                       physical->Extent(),
                                       physical->Layout(),
                                       candidate.targetGeneration,
                                       candidate.imageGeneration,
                                       physical->Image()->Usage(),
                                       candidate.color,
                                       candidate.referenceWhiteIsSdr,
                                       candidate.alphaOpaque,
                                       candidate.signalEnvelope,
                                       candidate.producerCompletion,
                                       candidate.signalEnvelopePolicy,
                                       candidate.workTicket,
                                       candidate.work.fieldRealization.outputOperation,
                                       candidate.work,
                                       0,
                                       candidate.qualifiedRpuRenderInputAttached};
  if (!completed.IsStructurallyValid())
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
  if (m_nextPublicationIdentity == std::numeric_limits<uint64_t>::max())
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;
  completed.work = candidate.work;
  completed.publicationIdentity = m_nextPublicationIdentity + 1;
  if (!pool.PromoteStable(candidate.work,
                          KODI::VIDEO::LIBPLACEBO::StableTargetPromotionPolicy::RETAIN_PREVIOUS))
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;

  m_pool = &pool;
  m_retained.push_back({completed, candidate.work, &pool});
  m_nextPublicationIdentity = completed.publicationIdentity;
  // CURRENT's legacy accessor is source-only and several established runtime
  // consumers still use it without an operation selector. A field result must
  // therefore never become an implicit choice for those consumers.
  if (completed.fieldOutputOperation)
    m_current.reset();
  else
    m_current = std::move(completed);
  return VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

VulkanCompletedVideoTargetPublicationStatus
VulkanCompletedVideoTargetPublication::RetainForPreparation(
    CLibplaceboIsolatedTargetPool& pool,
    LibplaceboRenderTargetResource& target,
    const VulkanCompletedVideoTargetCandidate& candidate,
    const VideoSourceLifetimeIdentity& currentLifetime)
{
  if (m_prepared && m_prepared->candidate.workTicket == candidate.workTicket &&
      m_prepared->candidate.work == candidate.work &&
      m_prepared->candidate.content == candidate.content)
    return VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT;
  if (m_prepared)
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;
  if (!candidate.workTicket || !candidate.workTicket->IsValid() ||
      candidate.workTicket->source != candidate.source ||
      !candidate.work.resource.primaryHandle ||
      candidate.workTicket->handle != *candidate.work.resource.primaryHandle)
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
  if (!candidate.source.IsPresentationAdmissible() || !candidate.work.IsValid() ||
      !candidate.content.IsValid() || !candidate.executionContext.IsValid() ||
      !candidate.producerCompletion.IsValid() ||
      candidate.producerCompletion.executionContext != candidate.executionContext ||
      candidate.producerCompletion.timelineValue == 0 || candidate.targetGeneration == 0 ||
      candidate.imageGeneration == 0 || !candidate.color.IsStructurallyValid() ||
      !candidate.referenceWhiteIsSdr || !candidate.alphaOpaque ||
      !candidate.signalEnvelope.IsAssociatedWith(candidate.targetGeneration))
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
  if (!SameSourceLifetime(candidate.source, currentLifetime))
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  if (target.Lifecycle() != LibplaceboRenderTargetLifecycle::ACTIVE ||
      candidate.executionContext != target.Descriptor().identity.executionContext ||
      candidate.content.target != target.Descriptor().identity ||
      candidate.content.renderedWork != candidate.work ||
      candidate.targetGeneration != target.Descriptor().identity.targetGeneration ||
      pool.Find(candidate.work) != &target)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;
  const auto& content = target.CurrentContent();
  if (!content || content->identity != candidate.content ||
      content->physicalCompletion != RendererCompletionState::COMPLETE ||
      !content->IsPresentable())
    return VulkanCompletedVideoTargetPublicationStatus::PENDING_COMPLETION;
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical || physical->Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD ||
      physical->ImageGeneration() != candidate.imageGeneration ||
      physical->ExecutionContext() != candidate.executionContext ||
      physical->Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;
  if (!pool.PromoteStable(candidate.work, StableTargetPromotionPolicy::RETAIN_PREVIOUS))
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;

  m_pool = &pool;
  m_prepared.emplace(PreparedCandidate{candidate});
  return VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

VulkanCompletedVideoTargetPublicationStatus VulkanCompletedVideoTargetPublication::AdoptPrepared(
    CLibplaceboIsolatedTargetPool& pool,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const VideoSourceLifetimeIdentity& currentLifetime)
{
  if (!ticket.IsValid() || !m_prepared || m_pool != &pool ||
      m_prepared->candidate.workTicket != ticket || m_prepared->candidate.source != ticket.source)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  if (!SameSourceLifetime(ticket.source, currentLifetime))
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  auto* target = pool.Find(m_prepared->candidate.work);
  const auto& candidate = m_prepared->candidate;
  if (!target || target->Lifecycle() != LibplaceboRenderTargetLifecycle::ACTIVE ||
      target->Descriptor().identity.targetGeneration != candidate.targetGeneration ||
      target->Descriptor().identity.executionContext != candidate.executionContext ||
      !target->CurrentContent() || target->CurrentContent()->identity != candidate.content ||
      target->CurrentContent()->physicalCompletion != RendererCompletionState::COMPLETE ||
      !target->CurrentContent()->IsPresentable())
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*target);
  if (!physical || physical->Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD ||
      physical->ImageGeneration() != candidate.imageGeneration ||
      physical->Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_TARGET;

  VulkanCompletedVideoTarget completed{candidate.source,
                                       candidate.executionContext,
                                       physical->ImageHandle(),
                                       physical->ImageView(),
                                       physical->Format(),
                                       physical->Extent(),
                                       physical->Layout(),
                                       candidate.targetGeneration,
                                       candidate.imageGeneration,
                                       physical->Image()->Usage(),
                                       candidate.color,
                                       candidate.referenceWhiteIsSdr,
                                       candidate.alphaOpaque,
                                       candidate.signalEnvelope,
                                       candidate.producerCompletion,
                                       candidate.signalEnvelopePolicy,
                                       candidate.workTicket,
                                       candidate.work.fieldRealization.outputOperation,
                                       candidate.work,
                                       0,
                                       candidate.qualifiedRpuRenderInputAttached};
  if (!completed.IsStructurallyValid())
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
  if (m_nextPublicationIdentity == std::numeric_limits<uint64_t>::max())
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;
  completed.work = candidate.work;
  completed.publicationIdentity = m_nextPublicationIdentity + 1;
  m_retained.push_back({completed, candidate.work, &pool});
  m_nextPublicationIdentity = completed.publicationIdentity;
  m_current = std::move(completed);
  m_prepared.reset();
  return VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquirePreparationRead(
    CLibplaceboIsolatedTargetPool& pool,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& preparationSnapshot,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  if (!preparationSnapshot.IsValid() || !m_prepared || m_pool != &pool ||
      m_preparationReadActive || m_pendingPreparationRead.has_value() ||
      m_prepared->candidate.source != preparationSnapshot.workTicket.source ||
      m_prepared->candidate.workTicket != preparationSnapshot.workTicket ||
      m_prepared->candidate.work.fieldRealization.outputOperation !=
          preparationSnapshot.fieldOutputOperation)
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  auto* target = pool.Find(m_prepared->candidate.work);
  return target ? AcquirePreparationRead(pool, *target, m_prepared->candidate,
                                         preparationSnapshot, completion, lease)
                : VulkanCompletedVideoTargetReadStatus::STALE_TARGET;
}

void VulkanCompletedVideoTargetPublication::Invalidate()
{
  for (const auto& retained : m_retained)
  {
    if (retained.pool)
      retained.pool->InvalidateStable(retained.work);
  }
  m_retained.clear();
  if (m_prepared && m_pool)
    m_pool->InvalidateStable(m_prepared->candidate.work);
  m_prepared.reset();
  m_current.reset();
  ClearPoolIfUnowned();
}

bool VulkanCompletedVideoTargetPublication::RetireSource(
    const VideoPictureIdentity& source)
{
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::OWNERSHIP, LOGDEBUG,
      "VULKAN-VIDEO-PUBLICATION retire_source requested={}:{}:{} prepared={}:{}:{} ticket={} "
      "retainedCount={} current={}:{}:{}",
      source.epoch, source.sequence, source.timelineGeneration,
      m_prepared ? m_prepared->candidate.source.epoch : 0,
      m_prepared ? m_prepared->candidate.source.sequence : 0,
      m_prepared ? m_prepared->candidate.source.timelineGeneration : 0,
      m_prepared && m_prepared->candidate.workTicket
          ? m_prepared->candidate.workTicket->identity.value
          : 0,
      m_retained.size(), m_current ? m_current->source.epoch : 0,
      m_current ? m_current->source.sequence : 0,
      m_current ? m_current->source.timelineGeneration : 0);
  const bool hasPrepared = m_prepared && SameSource(m_prepared->candidate.source, source);
  const bool hasRetained = std::any_of(m_retained.begin(), m_retained.end(),
                                      [&](const RetainedPublication& entry)
                                      { return SameSource(entry.target.source, source); });
  if (!hasRetained && !hasPrepared)
    return false;

  for (auto retained = m_retained.begin(); retained != m_retained.end();)
  {
    if (!SameSource(retained->target.source, source))
    {
      ++retained;
      continue;
    }
    if (retained->pool)
      retained->pool->InvalidateStable(retained->work);
    retained = m_retained.erase(retained);
  }
  if (m_current && SameSource(m_current->source, source))
    m_current.reset();
  if (hasPrepared)
  {
    if (m_pool)
      m_pool->InvalidateStable(m_prepared->candidate.work);
    m_prepared.reset();
  }
  ClearPoolIfUnowned();
  return true;
}

bool VulkanCompletedVideoTargetPublication::RetireOutput(
    const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation)
{
  if (!operation.IsValid())
    return false;
  const auto retained = std::find_if(m_retained.begin(), m_retained.end(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return entry.target.fieldOutputOperation == operation;
                                     });
  if (retained == m_retained.end())
    return false;

  if (retained->pool)
    retained->pool->InvalidateStable(retained->work);
  const bool wasCurrent = m_current && m_current->fieldOutputOperation == operation;
  m_retained.erase(retained);
  if (wasCurrent)
  {
    m_current.reset();
    if (!m_retained.empty())
      m_current = m_retained.back().target;
  }
  ClearPoolIfUnowned();
  return true;
}

const VulkanCompletedVideoTarget* VulkanCompletedVideoTargetPublication::FindExact(
    const VideoPictureIdentity& source) const noexcept
{
  // Publications are retained in completion order. With a successor-ticket re-execution a
  // source can briefly hold two progressive publications; the source-only accessor names the
  // newest, matching CURRENT.
  const auto retained = std::find_if(m_retained.crbegin(), m_retained.crend(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return SameSource(entry.target.source, source) &&
                                              !entry.target.fieldOutputOperation;
                                     });
  return retained == m_retained.crend() ? nullptr : &retained->target;
}

const VulkanCompletedVideoTarget* VulkanCompletedVideoTargetPublication::FindExactForTicket(
    const VideoPictureIdentity& source,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
    const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field) const noexcept
{
  const auto retained = std::find_if(m_retained.crbegin(), m_retained.crend(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return SameSource(entry.target.source, source) &&
                                              entry.target.fieldOutputOperation == field &&
                                              entry.target.workTicket == ticket;
                                     });
  return retained == m_retained.crend() ? nullptr : &retained->target;
}

bool VulkanCompletedVideoTargetPublication::RetireSupersededSourceWork(
    const VideoPictureIdentity& source,
    const KODI::VIDEO::VideoPresentationWorkTicket& retainedTicket)
{
  if (!retainedTicket.IsValid() || retainedTicket.source != source)
    return false;
  const auto kept = std::find_if(m_retained.crbegin(), m_retained.crend(),
                                 [&](const RetainedPublication& entry)
                                 {
                                   return SameSource(entry.target.source, source) &&
                                          !entry.target.fieldOutputOperation &&
                                          entry.target.workTicket == std::optional{retainedTicket};
                                 });
  if (kept == m_retained.crend())
    return false;
  // Superseded means older: only publications completed before the retained one retire. A
  // newer publication of the source is never retired in favour of an older ticket.
  const auto keptPublicationIdentity = kept->target.publicationIdentity;
  bool retired = false;
  for (auto retained = m_retained.begin(); retained != m_retained.end();)
  {
    if (retained->target.publicationIdentity == keptPublicationIdentity)
      break;
    if (!SameSource(retained->target.source, source) || retained->target.fieldOutputOperation ||
        retained->target.workTicket == std::optional{retainedTicket})
    {
      ++retained;
      continue;
    }
    if (retained->pool)
      retained->pool->InvalidateStable(retained->work);
    retained = m_retained.erase(retained);
    retired = true;
  }
  if (retired && m_current && SameSource(m_current->source, source) &&
      !m_current->fieldOutputOperation && m_current->workTicket != std::optional{retainedTicket})
  {
    const auto* const kept = FindExactForTicket(source, retainedTicket);
    m_current = kept ? std::optional{*kept} : std::nullopt;
  }
  ClearPoolIfUnowned();
  return retired;
}

const VulkanCompletedVideoTarget* VulkanCompletedVideoTargetPublication::FindExact(
    const VideoPictureIdentity& source,
    const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation) const noexcept
{
  if (!operation.IsValid() || operation.source != source)
    return nullptr;
  const auto retained = std::find_if(m_retained.cbegin(), m_retained.cend(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return SameSource(entry.target.source, source) &&
                                              entry.target.fieldOutputOperation == operation;
                                     });
  return retained == m_retained.cend() ? nullptr : &retained->target;
}

const VulkanCompletedVideoTarget* VulkanCompletedVideoTargetPublication::FindForOutputPreparation(
    const VideoPictureIdentity& source) const noexcept
{
  if (const auto* const progressive = FindExact(source))
    return progressive;
  // Publications are retained in completion order; the newest field output is last.
  const auto field = std::find_if(m_retained.crbegin(), m_retained.crend(),
                                  [&](const RetainedPublication& entry)
                                  {
                                    return SameSource(entry.target.source, source) &&
                                           entry.target.fieldOutputOperation.has_value();
                                  });
  return field == m_retained.crend() ? nullptr : &field->target;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveExact(
    const VideoPictureIdentity& source,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
    uint64_t runtimeGeneration,
    uint64_t rendererExecutionGeneration) const noexcept
{
  const auto* target = operation ? FindExact(source, *operation) : FindExact(source);
  if (!target)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *target, runtimeGeneration, rendererExecutionGeneration);
  return snapshot.IsStructurallyValid() ? std::optional{std::move(snapshot)} : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveCurrent(
    uint64_t runtimeGeneration, uint64_t rendererExecutionGeneration) const noexcept
{
  if (!m_current)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *m_current, runtimeGeneration, rendererExecutionGeneration);
  return snapshot.IsStructurallyValid() ? std::optional{std::move(snapshot)} : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveForOutputPreparation(
    const VideoPictureIdentity& source,
    uint64_t runtimeGeneration,
    uint64_t rendererExecutionGeneration) const noexcept
{
  const auto* target = FindForOutputPreparation(source);
  if (!target)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *target, runtimeGeneration, rendererExecutionGeneration);
  return snapshot.IsStructurallyValid() ? std::optional{std::move(snapshot)} : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveExactCurrent(
    const KODI::VIDEO::VideoPresentationInfo& current, uint64_t runtimeGeneration) const noexcept
{
  if (!current.IsCurrent() || !current.workTicket)
    return std::nullopt;
  const auto* const target = FindExactForTicket(current.identity, current.workTicket);
  if (!target)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *target, runtimeGeneration,
      current.workTicket ? current.workTicket->rendererExecutionGeneration
      : current.rendererExecution ? current.rendererExecution->rendererExecutionGeneration
                                  : 0);
  return snapshot.IsStructurallyValid() && snapshot.key.workTicket == current.workTicket
             ? std::optional{std::move(snapshot)}
             : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveExactCurrent(
    const KODI::VIDEO::VideoPresentationInfo& current,
    const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
    uint64_t runtimeGeneration) const noexcept
{
  if (!current.IsCurrent() || !current.workTicket || !operation.IsValid() ||
      current.identity != operation.source ||
      current.workTicket->rendererExecutionGeneration !=
          operation.rendererExecutionGeneration ||
      current.workTicket->runtimeGeneration != operation.runtimeGeneration)
    return std::nullopt;
  auto snapshot = ObserveExact(current.identity, operation, runtimeGeneration,
                              current.workTicket->rendererExecutionGeneration);
  return snapshot && snapshot->key.workTicket == current.workTicket ? snapshot : std::nullopt;
}

std::optional<VulkanCompletedVideoTargetSnapshot>
VulkanCompletedVideoTargetPublication::ObserveExactCurrentSource(
    const KODI::VIDEO::VideoPresentationInfo& current, uint64_t runtimeGeneration) const noexcept
{
  if (!current.IsCurrent())
    return std::nullopt;
  const auto* const target = FindExactForTicket(current.identity, current.workTicket);
  if (!target)
    return std::nullopt;
  auto snapshot = MakeVulkanCompletedVideoTargetSnapshot(
      *target, runtimeGeneration,
      current.workTicket ? current.workTicket->rendererExecutionGeneration
      : current.rendererExecution ? current.rendererExecution->rendererExecutionGeneration
                                  : 0);
  return snapshot.IsStructurallyValid() && snapshot.key.workTicket == current.workTicket
             ? std::optional{std::move(snapshot)}
             : std::nullopt;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquireStableRead(
    const GraphicsExecutionContextIdentity& context,
    const VideoPictureIdentity& source,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  return AcquireStableReadImpl(context, source, nullptr, 0, completion, lease);
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPublication::AcquireStableReadForOutput(
    const GraphicsExecutionContextIdentity& context,
    const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (!operation.IsValid())
  {
    lease = {};
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  }
  return AcquireStableReadImpl(context, operation.source, &operation, 0, completion, lease);
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquireStableRead(
    const VulkanCompletedVideoTargetSnapshot& snapshot,
    const GraphicsExecutionContextIdentity& context,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  lease = {};
  if (!snapshot.IsStructurallyValid())
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  if (snapshot.key.executionContext != context || completion.ExecutionContext() != context)
    return VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT;

  const auto retained = std::find_if(m_retained.cbegin(), m_retained.cend(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return entry.target.publicationIdentity ==
                                              snapshot.key.publicationIdentity;
                                     });
  if (retained == m_retained.cend())
    return VulkanCompletedVideoTargetReadStatus::STALE_PUBLICATION;

  const auto observed = MakeVulkanCompletedVideoTargetSnapshot(
      retained->target, snapshot.key.runtimeGeneration,
      snapshot.key.rendererExecutionGeneration);
  if (observed.key != snapshot.key || observed.format != snapshot.format ||
      observed.extent.width != snapshot.extent.width ||
      observed.extent.height != snapshot.extent.height || observed.layout != snapshot.layout ||
      observed.usage != snapshot.usage || observed.color != snapshot.color ||
      observed.referenceWhiteIsSdr != snapshot.referenceWhiteIsSdr ||
      observed.alphaOpaque != snapshot.alphaOpaque ||
      observed.signalEnvelope != snapshot.signalEnvelope ||
      observed.signalEnvelopePolicy != snapshot.signalEnvelopePolicy)
    return VulkanCompletedVideoTargetReadStatus::STALE_PUBLICATION;

  return AcquireStableReadImpl(context, snapshot.key.source,
                               snapshot.key.fieldOutputOperation
                                   ? &*snapshot.key.fieldOutputOperation
                                   : nullptr,
                               snapshot.key.publicationIdentity, completion, lease);
}

bool VulkanCompletedVideoTargetPublication::IsExactReadLease(
    const VulkanCompletedVideoTargetSnapshot& snapshot,
    const VulkanCompletedVideoTargetReadLease& lease) const noexcept
{
  if (!snapshot.IsStructurallyValid() || !lease.IsValid() ||
      lease.PublicationIdentity() != snapshot.key.publicationIdentity ||
      lease.Work() != snapshot.key.work)
    return false;
  const auto view = lease.View();
  return view.publicationIdentity == snapshot.key.publicationIdentity &&
         view.source == snapshot.key.source &&
         view.executionContext == snapshot.key.executionContext &&
         view.targetGeneration == snapshot.key.targetGeneration &&
         view.imageGeneration == snapshot.key.imageGeneration &&
         view.workTicket == snapshot.key.workTicket &&
         view.fieldOutputOperation == snapshot.key.fieldOutputOperation &&
         view.format == snapshot.format && view.extent.width == snapshot.extent.width &&
         view.extent.height == snapshot.extent.height && view.layout == snapshot.layout;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquireStableReadImpl(
    const GraphicsExecutionContextIdentity& context,
    const VideoPictureIdentity& source,
    const KODI::VIDEO::VideoFieldOutputOperationIdentity* operation,
    uint64_t publicationIdentity,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  lease = {};
  if (!m_pool)
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  const auto retained = std::find_if(m_retained.begin(), m_retained.end(),
                                     [&](const RetainedPublication& entry)
                                     {
                                       return SameSource(entry.target.source, source) &&
                                              (publicationIdentity == 0 ||
                                               entry.target.publicationIdentity ==
                                                   publicationIdentity) &&
                                              entry.target.fieldOutputOperation ==
                                                  (operation ? std::optional{*operation}
                                                             : std::nullopt);
                                     });
  if (retained == m_retained.end())
    return m_retained.empty() ? VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT
                              : VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  if (!retained->pool)
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;
  const auto& publication = retained->target;
  if (publication.executionContext != context || completion.ExecutionContext() != context ||
      completion.Semaphore() == VK_NULL_HANDLE)
    return VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT;
  auto* target = retained->pool->Find(retained->work);
  auto* physical = target ? KODI::RENDERING::VULKAN::GetVulkanLibplaceboRenderTargetPhysicalResource(*target)
                           : nullptr;
  if (!target || !physical || physical->ImageHandle() != publication.image ||
      physical->ImageView() != publication.consumerImageView ||
      physical->ImageGeneration() != publication.imageGeneration ||
      target->Descriptor().identity.targetGeneration != publication.targetGeneration ||
      physical->Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD)
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;
  if (m_nextReadGeneration == UINT64_MAX)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  const auto& content = target->CurrentContent();
  if (!content || content->identity.renderedWork != retained->work ||
      !target->IsCurrentPresentableContent(source, content->identity, context))
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;
  const uint64_t readGeneration = m_nextReadGeneration + 1;
  RendererPresentationUseIdentity use{source, retained->work, content->identity,
                                     target->Descriptor().identity, context, readGeneration};

  // Allocate provider ownership before the target is changed. Once the target
  // use is reserved, this record is the non-allocating handoff used by every
  // later lease transition, including transitions after publication retirement.
  try
  {
    if (m_failNextReadOwnershipRegistrationForTesting)
    {
      m_failNextReadOwnershipRegistrationForTesting = false;
      throw std::bad_alloc{};
    }
    m_readOwnership.push_back({retained->pool, target, retained->work, use,
                               publication.targetGeneration, publication.imageGeneration,
                               publication.image, publication.consumerImageView,
                               publication.publicationIdentity, &completion, {},
                               ReadOwnershipState::PROVISIONAL});
  }
  catch (const std::bad_alloc&)
  {
    return VulkanCompletedVideoTargetReadStatus::ALLOCATION_FAILED;
  }
  catch (const std::length_error&)
  {
    return VulkanCompletedVideoTargetReadStatus::ALLOCATION_FAILED;
  }

  const auto reserveStatus = target->ReservePresentationUse(use);
  if (reserveStatus != LibplaceboRenderTargetStatus::SUCCESS)
  {
    const auto record = std::find_if(m_readOwnership.begin(), m_readOwnership.end(),
                                     [&](const ReadOwnershipRecord& read)
                                     { return read.use == use; });
    if (record != m_readOwnership.end())
      m_readOwnership.erase(record);
    return reserveStatus == LibplaceboRenderTargetStatus::UNAVAILABLE
               ? VulkanCompletedVideoTargetReadStatus::ALLOCATION_FAILED
               : VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  }
  m_nextReadGeneration = readGeneration;
  lease = VulkanCompletedVideoTargetReadLease{this, use, MakeVulkanCompletedVideoTargetView(publication),
                                              publication.targetGeneration, publication.imageGeneration,
                                              publication.publicationIdentity,
                                              &completion};
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-SIGNAL-ENVELOPE STABLE_READ source={}:{}:{} targetGeneration={} "
      "imageGeneration={} known={} minimum={} maximum={} unit={} provenance={} "
      "envelopeGeneration={} policyKind={} policyGeneration={}",
      source.epoch, source.sequence, source.timelineGeneration, publication.targetGeneration,
      publication.imageGeneration, publication.signalEnvelope.IsKnown(),
      publication.signalEnvelope.minimumLinearComponent,
      publication.signalEnvelope.maximumLinearComponent,
      static_cast<int>(publication.signalEnvelope.unit),
      static_cast<int>(publication.signalEnvelope.provenance),
      publication.signalEnvelope.compositionGeneration,
      static_cast<int>(publication.signalEnvelopePolicy.kind),
      publication.signalEnvelopePolicy.generation);
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquirePreparationRead(
    CLibplaceboIsolatedTargetPool& pool,
    LibplaceboRenderTargetResource& target,
    const VulkanCompletedVideoTargetCandidate& candidate,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& preparationSnapshot,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  const auto& ticket = preparationSnapshot.workTicket;
  if (!preparationSnapshot.IsValid() ||
      preparationSnapshot.geometry.frame != candidate.source ||
      !ticket.IsValid() || !candidate.workTicket || *candidate.workTicket != ticket ||
      candidate.work.fieldRealization.outputOperation !=
          preparationSnapshot.fieldOutputOperation ||
      candidate.source != ticket.source || !candidate.work.IsValid() ||
      !candidate.content.IsValid() || candidate.content.renderedWork != candidate.work ||
      !candidate.executionContext.IsValid() || candidate.executionContext != completion.ExecutionContext() ||
      ticket.executionContextGeneration != candidate.executionContext.contextGeneration ||
      !candidate.producerCompletion.IsValid() ||
      candidate.producerCompletion.executionContext != candidate.executionContext ||
      candidate.producerCompletion.semaphore != completion.Semaphore() ||
      candidate.producerCompletion.queue != completion.QueueCoordinate() ||
      !candidate.color.IsStructurallyValid() || !candidate.referenceWhiteIsSdr ||
      !candidate.alphaOpaque || !candidate.signalEnvelope.IsAssociatedWith(candidate.targetGeneration))
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;

  if (completion.Poll(candidate.producerCompletion) != VulkanCompletionPollStatus::COMPLETE)
    return VulkanCompletedVideoTargetReadStatus::PENDING;

  if (target.Lifecycle() != LibplaceboRenderTargetLifecycle::ACTIVE ||
      pool.Find(candidate.work) != &target ||
      target.Descriptor().identity.executionContext != candidate.executionContext ||
      target.Descriptor().identity.targetGeneration != candidate.targetGeneration ||
      candidate.content.target != target.Descriptor().identity)
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;

  const auto& content = target.CurrentContent();
  if (!content || content->identity != candidate.content ||
      content->physicalCompletion != RendererCompletionState::COMPLETE ||
      content->lifecycle != RenderTargetContentLifecycle::PRESENTABLE ||
      !target.IsCurrentPresentableContent(candidate.source, candidate.content,
                                          candidate.executionContext))
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;

  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
  if (!physical || physical->Ownership() != VulkanLibplaceboPhysicalOwnership::NATIVE_HELD ||
      physical->ImageGeneration() != candidate.imageGeneration ||
      physical->ImageHandle() == VK_NULL_HANDLE || physical->ImageView() == VK_NULL_HANDLE ||
      physical->Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    return VulkanCompletedVideoTargetReadStatus::STALE_TARGET;
  LibplaceboTargetPreparationReadLease targetLease;
  const auto reserve = target.ReservePreparationRead(
      candidate.source, ticket.identity, candidate.work, candidate.content,
      candidate.executionContext, targetLease);
  if (reserve != LibplaceboRenderTargetStatus::SUCCESS)
    return reserve == LibplaceboRenderTargetStatus::PENDING_CONTENT
               ? VulkanCompletedVideoTargetReadStatus::PENDING
               : VulkanCompletedVideoTargetReadStatus::STALE_TARGET;

  VulkanCompletedVideoTarget prepared{candidate.source,
                                      candidate.executionContext,
                                      physical->ImageHandle(),
                                      physical->ImageView(),
                                      physical->Format(),
                                      physical->Extent(),
                                      physical->Layout(),
                                      candidate.targetGeneration,
                                      candidate.imageGeneration,
                                      physical->Image()->Usage(),
                                      candidate.color,
                                      candidate.referenceWhiteIsSdr,
                                      candidate.alphaOpaque,
                                      candidate.signalEnvelope,
                                      candidate.producerCompletion,
                                      candidate.signalEnvelopePolicy,
                                      candidate.workTicket,
                                      candidate.work.fieldRealization.outputOperation,
                                      candidate.work,
                                      0,
                                      candidate.qualifiedRpuRenderInputAttached};
  if (!prepared.IsStructurallyValid())
  {
    static_cast<void>(targetLease.Cancel());
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  }
  m_pool = &pool;
  lease = VulkanCompletedVideoTargetPreparationReadLease{
      this, std::move(targetLease), MakeVulkanCompletedVideoTargetView(prepared),
      preparationSnapshot,
      &completion};
  m_preparationReadActive = true;
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::ReleaseUnconsumed(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (!lease.m_active || lease.m_publication != this)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  const auto read = std::find_if(m_readOwnership.begin(), m_readOwnership.end(),
                                 [&](const ReadOwnershipRecord& item)
                                 { return item.use == lease.m_use; });
  if (read == m_readOwnership.end() || read->state != ReadOwnershipState::PROVISIONAL ||
      read->work != lease.m_use.renderedWork ||
      read->targetGeneration != lease.m_targetGeneration ||
      read->imageGeneration != lease.m_imageGeneration || !IsExactReadTarget(*read))
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  if (m_failNextReadReleaseForTesting)
  {
    m_failNextReadReleaseForTesting = false;
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  }
  if (read->target->CancelPresentationUse(lease.m_use) != LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  m_readOwnership.erase(read);
  lease.m_active = false;
  lease.m_publication = nullptr;
  ClearPoolIfUnowned();
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::MarkReadPending(
    VulkanCompletedVideoTargetReadLease& lease, const VulkanCompletionToken& token) noexcept
{
  if (!lease.m_active || lease.m_publication != this || !lease.m_completion || !token.IsValid())
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  const auto read = std::find_if(m_readOwnership.begin(), m_readOwnership.end(),
                                 [&](const ReadOwnershipRecord& item)
                                 { return item.use == lease.m_use; });
  if (read == m_readOwnership.end() || read->state != ReadOwnershipState::PROVISIONAL ||
      read->completion != lease.m_completion ||
      read->work != lease.m_use.renderedWork ||
      read->targetGeneration != lease.m_targetGeneration ||
      read->imageGeneration != lease.m_imageGeneration || !IsExactReadTarget(*read) ||
      token.executionContext != lease.m_use.executionContext ||
      token.executionContext != lease.m_completion->ExecutionContext() ||
      token.queue != lease.m_completion->QueueCoordinate() ||
      token.semaphore != lease.m_completion->Semaphore() ||
      read->target->SubmitPresentationUse(lease.m_use, true) !=
          LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  read->token = token;
  read->state = ReadOwnershipState::PENDING;
  lease.m_active = false;
  lease.m_publication = nullptr;
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::ContainRead(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (!lease.m_active || lease.m_publication != this)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  const auto read = std::find_if(m_readOwnership.begin(), m_readOwnership.end(),
                                 [&](const ReadOwnershipRecord& item)
                                 { return item.use == lease.m_use; });
  if (read == m_readOwnership.end() || read->state != ReadOwnershipState::PROVISIONAL ||
      read->work != lease.m_use.renderedWork ||
      read->targetGeneration != lease.m_targetGeneration ||
      read->imageGeneration != lease.m_imageGeneration)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  // After command issue, uncertainty must retain the exact read even if the
  // target-side state transition itself cannot be confirmed.
  if (IsExactReadTarget(*read))
    static_cast<void>(read->target->SubmitPresentationUse(lease.m_use, true));
  read->completion = nullptr;
  read->token = {};
  read->state = ReadOwnershipState::CONTAINED;
  lease.m_active = false;
  lease.m_publication = nullptr;
  return VulkanCompletedVideoTargetReadStatus::CONTAINED;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPublication::ReleasePreparationRead(
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  if (!lease.m_lease.IsValid() || lease.m_publication != this || !m_pool)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  if (!lease.m_lease.Cancel())
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  m_preparationReadActive = false;
  lease.m_completion = nullptr;
  ClearPoolIfUnowned();
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPublication::MarkPreparationReadPending(
    VulkanCompletedVideoTargetPreparationReadLease& lease,
    const VulkanCompletionToken& token) noexcept
{
  if (!lease.m_lease.IsValid() || lease.m_publication != this || !m_pool ||
      m_pendingPreparationRead ||
      !lease.m_completion || !token.IsValid() ||
      token.executionContext != lease.m_lease.Identity().executionContext ||
      token.executionContext != lease.m_completion->ExecutionContext() ||
      token.queue != lease.m_completion->QueueCoordinate() ||
      token.semaphore != lease.m_completion->Semaphore())
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  // The API permits only one preparation read at a time. Store its completion
  // identity inline so this noexcept post-submit transition cannot allocate.
  m_pendingPreparationRead.emplace(PendingPreparationRead{
      lease.m_lease.Identity().renderedWork, lease.m_lease.Identity(), lease.m_completion, token});
  if (!lease.m_lease.MarkSubmitted())
  {
    m_pendingPreparationRead.reset();
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  }
  m_preparationReadActive = false;
  lease.m_publication = nullptr;
  lease.m_completion = nullptr;
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus
VulkanCompletedVideoTargetPublication::ContainPreparationRead(
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  if (!lease.m_lease.IsValid() || lease.m_publication != this || !m_pool ||
      m_pendingPreparationRead)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  m_pendingPreparationRead.emplace(PendingPreparationRead{
      lease.m_lease.Identity().renderedWork, lease.m_lease.Identity(), nullptr, {}});
  if (!lease.m_lease.MarkSubmitted())
  {
    m_pendingPreparationRead.reset();
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  }
  m_preparationReadActive = false;
  lease.m_publication = nullptr;
  lease.m_completion = nullptr;
  return VulkanCompletedVideoTargetReadStatus::CONTAINED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::PollReadCompletions() noexcept
{
  bool pending = false;
  bool provisional = false;
  bool contained = false;
  for (auto read = m_readOwnership.begin(); read != m_readOwnership.end();)
  {
    switch (read->state)
    {
      case ReadOwnershipState::PROVISIONAL:
        // This use is CPU-owned but has not entered the GPU completion path.
        provisional = true;
        ++read;
        break;
      case ReadOwnershipState::ABANDONED_PROVISIONAL:
        if (IsExactReadTarget(*read) &&
            read->target->CancelPresentationUse(read->use) ==
                                LibplaceboRenderTargetStatus::SUCCESS)
          read = m_readOwnership.erase(read);
        else
        {
          contained = true;
          ++read;
        }
        break;
      case ReadOwnershipState::PENDING:
      {
        if (!read->completion || !read->token.IsValid() || !IsExactReadTarget(*read))
        {
          read->state = ReadOwnershipState::CONTAINED;
          contained = true;
          ++read;
          break;
        }
        const auto status = read->completion->Poll(read->token);
        if (status == VulkanCompletionPollStatus::PENDING)
        {
          pending = true;
          ++read;
        }
        else if (status == VulkanCompletionPollStatus::COMPLETE &&
                 read->target->ReconcilePresentationUse(
                     {read->token.executionContext, read->use,
                      RendererCompletionState::COMPLETE}) == LibplaceboRenderTargetStatus::SUCCESS)
          read = m_readOwnership.erase(read);
        else
        {
          // Keep the exact token and target record so reconciliation can be
          // retried; an error is containment, not permission to release it.
          contained = true;
          ++read;
        }
        break;
      }
      case ReadOwnershipState::CONTAINED:
        contained = true;
        ++read;
        break;
    }
  }
  if (m_pendingPreparationRead)
  {
    auto& read = *m_pendingPreparationRead;
    if (!read.completion || !read.token.IsValid())
    {
      contained = true;
    }
    else
    {
      const auto status = read.completion->Poll(read.token);
      auto* target = m_pool ? m_pool->Find(read.work) : nullptr;
      if (status == VulkanCompletionPollStatus::PENDING)
        pending = true;
      else if (status == VulkanCompletionPollStatus::COMPLETE && target &&
               target->ReconcilePreparationRead(read.use, RendererCompletionState::COMPLETE) ==
                   LibplaceboRenderTargetStatus::SUCCESS)
        m_pendingPreparationRead.reset();
      else
      {
        if (target)
          static_cast<void>(target->ReconcilePreparationRead(read.use,
                                                             RendererCompletionState::FAILED));
        contained = true;
      }
    }
  }
  ClearPoolIfUnowned();
  return contained ? VulkanCompletedVideoTargetReadStatus::CONTAINED
                   : pending ? VulkanCompletedVideoTargetReadStatus::PENDING
                   : provisional ? VulkanCompletedVideoTargetReadStatus::PROVISIONAL
                                 : VulkanCompletedVideoTargetReadStatus::COMPLETE;
}

void VulkanCompletedVideoTargetPublication::AbandonRead(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (lease.m_publication != this || !lease.m_active)
    return;
  if (ReleaseUnconsumed(lease) == VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    return;
  const auto read = std::find_if(m_readOwnership.begin(), m_readOwnership.end(),
                                 [&](const ReadOwnershipRecord& item)
                                 { return item.use == lease.m_use; });
  if (read != m_readOwnership.end() && read->state == ReadOwnershipState::PROVISIONAL)
    read->state = ReadOwnershipState::ABANDONED_PROVISIONAL;
  lease.m_active = false;
  lease.m_publication = nullptr;
}

void VulkanCompletedVideoTargetPublication::ClearPoolIfUnowned() noexcept
{
  if (m_retained.empty() && !m_prepared && m_readOwnership.empty() &&
      !m_pendingPreparationRead && !m_preparationReadActive)
    m_pool = nullptr;
}

bool VulkanCompletedVideoTargetPublication::IsExactReadTarget(
    const ReadOwnershipRecord& read) const noexcept
{
  if (!read.pool || !read.target || !read.use.IsValid() || read.work != read.use.renderedWork ||
      read.target->Descriptor().identity != read.use.target ||
      read.target->Descriptor().identity.targetGeneration != read.targetGeneration ||
      read.pool->Find(read.work) != read.target)
    return false;
  const auto* const physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*read.target);
  return physical && physical->ImageHandle() == read.image &&
         physical->ImageView() == read.imageView &&
         physical->ImageGeneration() == read.imageGeneration;
}

bool VulkanCompletedVideoTargetPublication::IsCurrentFor(
    const GraphicsExecutionContextIdentity& context,
    const VideoPictureIdentity& source) const noexcept
{
  return m_current && m_current->IsCurrentFor(context, source, m_current->targetGeneration,
                                               m_current->imageGeneration);
}
} // namespace KODI::RENDERING::VULKAN
