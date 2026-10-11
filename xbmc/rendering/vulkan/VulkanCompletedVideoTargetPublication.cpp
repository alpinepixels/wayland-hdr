/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanCompletedVideoTargetPublication.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <algorithm>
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

VulkanCompletedVideoTargetReadLease::VulkanCompletedVideoTargetReadLease(
    VulkanCompletedVideoTargetPublication* publication,
    RendererPresentationUseIdentity use,
    VulkanCompletedVideoTargetView view,
    uint64_t targetGeneration,
    uint64_t imageGeneration,
    VulkanCompletionAuthority* completion) noexcept
  : m_publication(publication),
    m_use(std::move(use)),
    m_view(view),
    m_targetGeneration(targetGeneration),
    m_imageGeneration(imageGeneration),
    m_completion(completion),
    m_active(true)
{
}

VulkanCompletedVideoTargetReadLease::~VulkanCompletedVideoTargetReadLease()
{
  if (m_publication && m_active)
    m_publication->AbandonRead(*this);
}

VulkanCompletedVideoTargetReadLease::VulkanCompletedVideoTargetReadLease(
    VulkanCompletedVideoTargetReadLease&& other) noexcept
  : m_publication(std::exchange(other.m_publication, nullptr)),
    m_use(other.m_use),
    m_view(other.m_view),
    m_targetGeneration(other.m_targetGeneration),
    m_imageGeneration(other.m_imageGeneration),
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
      m_publication->AbandonRead(*this);
    m_publication = std::exchange(other.m_publication, nullptr);
    m_use = other.m_use;
    m_view = other.m_view;
    m_targetGeneration = other.m_targetGeneration;
    m_imageGeneration = other.m_imageGeneration;
    m_completion = std::exchange(other.m_completion, nullptr);
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::ReleaseUnconsumed() noexcept
{
  return m_publication ? m_publication->ReleaseUnconsumed(*this)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::MarkReadPending(
    const VulkanCompletionToken& token) noexcept
{
  return m_publication ? m_publication->MarkReadPending(*this, token)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetReadLease::ContainAfterIssue() noexcept
{
  return m_publication ? m_publication->ContainRead(*this)
                       : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetPublicationStatus VulkanCompletedVideoTargetPublication::Publish(
    CLibplaceboIsolatedTargetPool& pool,
    LibplaceboRenderTargetResource& target,
    const VulkanCompletedVideoTargetCandidate& candidate,
    const VideoSourceLifetimeIdentity& currentLifetime)
{
  if (m_current && SameSource(m_current->source, candidate.source) &&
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
                                       candidate.workTicket};
  if (!completed.IsStructurallyValid())
    return VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE;
  if (!pool.PromoteStable(candidate.work,
                          KODI::VIDEO::LIBPLACEBO::StableTargetPromotionPolicy::RETAIN_PREVIOUS))
    return VulkanCompletedVideoTargetPublicationStatus::RETENTION_FAILED;

  m_pool = &pool;
  m_retained.push_back({completed, candidate.work});
  m_current = std::move(completed);
  return VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
}

void VulkanCompletedVideoTargetPublication::Invalidate()
{
  if (m_pool)
    for (const auto& retained : m_retained)
      m_pool->InvalidateStable(retained.work);
  m_retained.clear();
  m_current.reset();
  if (m_pendingReads.empty())
    m_pool = nullptr;
}

bool VulkanCompletedVideoTargetPublication::RetireSource(
    const VideoPictureIdentity& source)
{
  const auto retained = std::find_if(m_retained.begin(), m_retained.end(),
                                     [&](const RetainedPublication& entry)
                                     { return SameSource(entry.target.source, source); });
  if (retained == m_retained.end())
    return false;

  if (m_pool)
    m_pool->InvalidateStable(retained->work);
  if (m_current && SameSource(m_current->source, source))
    m_current.reset();
  m_retained.erase(retained);
  if (m_retained.empty() && m_pendingReads.empty())
    m_pool = nullptr;
  return true;
}

const VulkanCompletedVideoTarget* VulkanCompletedVideoTargetPublication::FindExact(
    const VideoPictureIdentity& source) const noexcept
{
  const auto retained = std::find_if(m_retained.cbegin(), m_retained.cend(),
                                     [&](const RetainedPublication& entry)
                                     { return SameSource(entry.target.source, source); });
  return retained == m_retained.cend() ? nullptr : &retained->target;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::AcquireStableRead(
    const GraphicsExecutionContextIdentity& context,
    const VideoPictureIdentity& source,
    VulkanCompletionAuthority& completion,
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  lease = {};
  if (!m_pool)
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  const auto retained = std::find_if(m_retained.begin(), m_retained.end(),
                                     [&](const RetainedPublication& entry)
                                     { return SameSource(entry.target.source, source); });
  if (retained == m_retained.end())
    return m_retained.empty() ? VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT
                              : VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  const auto& publication = retained->target;
  if (publication.executionContext != context || completion.ExecutionContext() != context ||
      completion.Semaphore() == VK_NULL_HANDLE)
    return VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT;
  auto* target = m_pool->Find(retained->work);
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
  RendererPresentationUseIdentity use{source,
                                     retained->work,
                                     content->identity,
                                     target->Descriptor().identity,
                                     context,
                                     ++m_nextReadGeneration};
  if (target->ReservePresentationUse(use) != LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_CURRENT;
  lease = VulkanCompletedVideoTargetReadLease{this, use, MakeVulkanCompletedVideoTargetView(publication),
                                              publication.targetGeneration, publication.imageGeneration,
                                              &completion};
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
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

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::ReleaseUnconsumed(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (!lease.m_active || lease.m_publication != this || !m_pool)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  auto* target = m_pool->Find(lease.m_use.renderedWork);
  if (!target || target->CancelPresentationUse(lease.m_use) != LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  lease.m_active = false;
  lease.m_publication = nullptr;
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::MarkReadPending(
    VulkanCompletedVideoTargetReadLease& lease, const VulkanCompletionToken& token) noexcept
{
  if (!lease.m_active || lease.m_publication != this || !m_pool || !lease.m_completion ||
      !token.IsValid())
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  auto* target = m_pool->Find(lease.m_use.renderedWork);
  if (!target || token.executionContext != lease.m_use.executionContext ||
      token.executionContext != lease.m_completion->ExecutionContext() ||
      token.queue != lease.m_completion->QueueCoordinate() ||
      token.semaphore != lease.m_completion->Semaphore() ||
      target->SubmitPresentationUse(lease.m_use, true) != LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  m_pendingReads.push_back({lease.m_use.renderedWork, lease.m_use, lease.m_completion, token});
  lease.m_active = false;
  lease.m_publication = nullptr;
  return VulkanCompletedVideoTargetReadStatus::ACQUIRED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::ContainRead(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (!lease.m_active || lease.m_publication != this || !m_pool)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  auto* target = m_pool->Find(lease.m_use.renderedWork);
  if (!target ||
      target->SubmitPresentationUse(lease.m_use, true) != LibplaceboRenderTargetStatus::SUCCESS)
    return VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
  m_pendingReads.push_back({lease.m_use.renderedWork, lease.m_use, nullptr, {}});
  lease.m_active = false;
  lease.m_publication = nullptr;
  return VulkanCompletedVideoTargetReadStatus::CONTAINED;
}

VulkanCompletedVideoTargetReadStatus VulkanCompletedVideoTargetPublication::PollReadCompletions() noexcept
{
  bool pending = false;
  bool contained = false;
  for (auto& read : m_pendingReads)
  {
    if (!read.completion)
      contained = true;
    else
    {
      const auto status = read.completion->Poll(read.token);
      if (status == VulkanCompletionPollStatus::PENDING)
        pending = true;
      else if (status == VulkanCompletionPollStatus::COMPLETE)
      {
        auto* target = m_pool ? m_pool->Find(read.work) : nullptr;
        const auto reconcile = target
                                   ? target->ReconcilePresentationUse(
                                         {read.token.executionContext, read.use,
                                          RendererCompletionState::COMPLETE})
                                   : LibplaceboRenderTargetStatus::STALE_TARGET;
        if (target && reconcile == LibplaceboRenderTargetStatus::SUCCESS)
          read.completion = nullptr;
        else
          contained = true;
      }
      else
        contained = true;
    }
  }
  std::erase_if(m_pendingReads, [](const PendingRead& read) { return read.completion == nullptr; });
  if (m_retained.empty() && m_pendingReads.empty())
    m_pool = nullptr;
  return contained ? VulkanCompletedVideoTargetReadStatus::CONTAINED
                   : pending ? VulkanCompletedVideoTargetReadStatus::PENDING
                             : VulkanCompletedVideoTargetReadStatus::COMPLETE;
}

void VulkanCompletedVideoTargetPublication::AbandonRead(
    VulkanCompletedVideoTargetReadLease& lease) noexcept
{
  if (lease.m_publication == this && lease.m_active)
    static_cast<void>(ReleaseUnconsumed(lease));
}

bool VulkanCompletedVideoTargetPublication::IsCurrentFor(
    const GraphicsExecutionContextIdentity& context,
    const VideoPictureIdentity& source) const noexcept
{
  return m_current && m_current->IsCurrentFor(context, source, m_current->targetGeneration,
                                               m_current->imageGeneration);
}
} // namespace KODI::RENDERING::VULKAN
