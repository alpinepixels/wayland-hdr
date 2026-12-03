#include "VulkanCompositionTargetPool.h"

#include "utils/FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
} // namespace

std::optional<VulkanCompositionTargetPreparation>
VulkanCompositionTargetPool::ObservePreparation() const noexcept
{
  if (m_slots.empty() || m_poolGeneration == 0 || m_extent.width == 0 || m_extent.height == 0 ||
      !m_executionContext.IsValid())
    return std::nullopt;

  const auto& first = m_slots.front();
  if (!first.view.IsStructurallyValid() || first.identity.poolGeneration != m_poolGeneration ||
      first.identity.executionContext != m_executionContext || first.view.extent.width != m_extent.width ||
      first.view.extent.height != m_extent.height || first.view.mode != m_mode ||
      (first.view.layout != VK_IMAGE_LAYOUT_UNDEFINED &&
       first.view.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
    return std::nullopt;
  for (const auto& slot : m_slots)
  {
    if (!slot.view.IsStructurallyValid() || slot.identity.poolGeneration != m_poolGeneration ||
        slot.identity.executionContext != m_executionContext || slot.view.extent.width != m_extent.width ||
        slot.view.extent.height != m_extent.height || slot.view.mode != m_mode ||
        (slot.view.layout != VK_IMAGE_LAYOUT_UNDEFINED &&
         slot.view.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
      return std::nullopt;
  }

  VulkanCompositionTargetPreparation preparation{
      m_extent, first.view.format, m_mode, m_poolGeneration, first.identity, first.view,
      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, m_executionContext};
  if (!preparation.IsValid())
    return std::nullopt;
  return preparation;
}
namespace
{
std::atomic<uint64_t> g_nextTargetGeneration{1};

uint64_t NextTargetGeneration()
{
  const auto value = g_nextTargetGeneration.fetch_add(1, std::memory_order_relaxed);
  return value == 0 ? g_nextTargetGeneration.fetch_add(1, std::memory_order_relaxed) : value;
}
} // namespace

VulkanCompositionTargetLease::VulkanCompositionTargetLease(
    VulkanCompositionTargetPool* pool,
    VulkanCompositionTargetIdentity identity,
    VulkanCompositionTargetView view) noexcept
  : m_pool(pool), m_identity(identity), m_view(view), m_active(true)
{
}

VulkanCompositionTargetLease::~VulkanCompositionTargetLease()
{
  if (m_pool && m_active)
    m_pool->AbandonLease(*this);
}

VulkanCompositionTargetLease::VulkanCompositionTargetLease(
    VulkanCompositionTargetLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_identity(other.m_identity),
    m_view(other.m_view),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanCompositionTargetLease& VulkanCompositionTargetLease::operator=(
    VulkanCompositionTargetLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      m_pool->AbandonLease(*this);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_identity = other.m_identity;
    m_view = other.m_view;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetLease::MarkPending(
    const VulkanCompletionToken& token) noexcept
{
  return m_pool ? m_pool->MarkPending(*this, token)
                : VulkanCompositionTargetPoolStatus::INVALID_LEASE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetLease::MarkPending(
    const VulkanCompletionToken& token,
    const VulkanGpuCompletionDependency& acceptedSubmission) noexcept
{
  return m_pool ? m_pool->MarkPending(*this, token, acceptedSubmission)
                : VulkanCompositionTargetPoolStatus::INVALID_LEASE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetLease::ReleaseUnconsumed() noexcept
{
  return m_pool ? m_pool->ReleaseUnconsumed(*this)
                : VulkanCompositionTargetPoolStatus::INVALID_LEASE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetLease::ReleaseCompleted() noexcept
{
  return m_pool ? m_pool->ReleaseCompleted(*this)
                : VulkanCompositionTargetPoolStatus::INVALID_LEASE;
}

bool VulkanCompositionTargetLease::RecordAcquiredLayoutBarrier(
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordAcquiredLayoutBarrier(*this, commandBuffer, oldLayout, newLayout);
}

bool VulkanCompositionTargetLease::ReserveDependentRead(
    const VulkanGpuCompletionDependency& dependency,
    VulkanCompositionTargetReadLease& readLease) noexcept
{
  return m_pool && m_pool->ReserveDependentRead(*this, dependency, readLease);
}

VulkanCompositionTargetReadLease::VulkanCompositionTargetReadLease(
    VulkanCompositionTargetPool* pool,
    VulkanCompositionTargetIdentity identity,
    VulkanGpuCompletionDependency dependency) noexcept
  : m_pool(pool), m_identity(identity), m_dependency(std::move(dependency)), m_active(true)
{
}

VulkanCompositionTargetReadLease::~VulkanCompositionTargetReadLease()
{
  if (m_pool && m_active)
    static_cast<void>(m_pool->ReleaseUnsubmittedDependentRead(*this));
}

VulkanCompositionTargetReadLease::VulkanCompositionTargetReadLease(
    VulkanCompositionTargetReadLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_identity(other.m_identity),
    m_dependency(std::move(other.m_dependency)),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanCompositionTargetReadLease& VulkanCompositionTargetReadLease::operator=(
    VulkanCompositionTargetReadLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      static_cast<void>(m_pool->ReleaseUnsubmittedDependentRead(*this));
    m_pool = std::exchange(other.m_pool, nullptr);
    m_identity = other.m_identity;
    m_dependency = std::move(other.m_dependency);
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetReadLease::MarkSubmitted(
    const VulkanGpuCompletionDependency& consumer) noexcept
{
  return m_pool ? m_pool->MarkDependentReadSubmitted(*this, consumer)
                : VulkanCompositionTargetPoolStatus::INVALID_LEASE;
}

bool VulkanCompositionTargetReadLease::RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                                            VkImageLayout oldLayout,
                                                            VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordDependentReadLayoutBarrier(*this, commandBuffer, oldLayout,
                                                             newLayout);
}

bool VulkanCompositionTargetReadLease::ReleaseUnsubmitted() noexcept
{
  return m_pool && m_pool->ReleaseUnsubmittedDependentRead(*this);
}

bool VulkanCompositionTargetReadLease::ReleaseCompleted() noexcept
{
  return m_pool && m_pool->ReleaseCompletedDependentRead(*this);
}

void VulkanCompositionTargetReadLease::ContainAfterUncertainUse() noexcept
{
  if (m_pool && m_active)
    m_pool->ContainDependentRead(*this);
}

VulkanCompositionTargetPool::VulkanCompositionTargetPool(
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VkExtent2D extent,
    VulkanCompositionWorkingMode mode,
    uint64_t poolGeneration)
  : m_completion(&completion),
    m_executionContext(executionContext),
    m_extent(extent),
    m_mode(mode),
    m_poolGeneration(poolGeneration)
{
  if (m_completion == nullptr || !m_executionContext.IsValid() || m_poolGeneration == 0 ||
      m_extent.width == 0 || m_extent.height == 0 ||
      m_completion->ExecutionContext() != m_executionContext || targets.empty())
    return;

  m_slots.reserve(targets.size());
  for (auto& target : targets)
  {
    if (!target || target->State() != VulkanOffscreenTargetState::READY ||
        target->ExecutionContext() != m_executionContext || !target->Image() ||
        !target->Image()->IsValid() || target->Image()->Format() != VulkanGuiWorkingTargetContract::FORMAT ||
        (target->Image()->Usage() & VulkanGuiWorkingTargetContract::USAGE) !=
            VulkanGuiWorkingTargetContract::USAGE ||
        target->Image()->Extent().width != m_extent.width ||
        target->Image()->Extent().height != m_extent.height ||
        (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
         target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
    {
      m_slots.clear();
      return;
    }

    Slot slot;
    slot.identity = {m_poolGeneration, m_slots.size(), 1, NextTargetGeneration(),
                     target->ImageGeneration(), m_executionContext};
    slot.view = {target->Image()->Image(), target->Image()->View(), target->Image()->Format(),
                 target->Image()->Extent(), target->Image()->Layout(), slot.identity, m_mode};
    slot.target = std::move(target);
    slot.state = VulkanCompositionTargetSlotState::FREE;
    m_slots.emplace_back(std::move(slot));
  }
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::Acquire(
    VulkanCompositionTargetLease& lease) noexcept
{
  lease = {};
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanCompositionTargetSlotState::FREE || !slot.target)
      continue;
    const auto before = slot.state;
    slot.state = VulkanCompositionTargetSlotState::ACQUIRED;
    slot.view.layout = slot.target->Image()->Layout();
    lease = VulkanCompositionTargetLease{this, slot.identity, slot.view};
    TraceTargetTransition(slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                          KODI::UTILS::FlightEvent::ADMIT,
                          VulkanCompositionTargetPoolStatus::ACQUIRED, before, slot.state);
    return VulkanCompositionTargetPoolStatus::ACQUIRED;
  }
  return VulkanCompositionTargetPoolStatus::NO_SLOT_AVAILABLE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::MarkPending(
    VulkanCompositionTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  return MarkPending(lease, token, {});
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::MarkPending(
    VulkanCompositionTargetLease& lease,
    const VulkanCompletionToken& token,
    const VulkanGpuCompletionDependency& acceptedSubmission) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::ACQUIRED ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() || token.semaphore != m_completion->Semaphore() ||
      token.timelineValue == 0 ||
      (acceptedSubmission.IsValid() && acceptedSubmission.Token() != token) ||
      !slot->target || !slot->target->Image() ||
      slot->target->Image()->Layout() != slot->view.layout ||
      (slot->hasRecordedLayoutTransition
           ? (slot->recordedOldLayout != slot->view.layout ||
              slot->recordedNewLayout != lease.m_view.layout ||
              lease.m_view.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
           : lease.m_view.layout != slot->view.layout))
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  slot->token = token;
  slot->acceptedSubmission = acceptedSubmission;
  slot->producerComplete = false;
  slot->dependentToken = {};
  slot->dependentReadReserved = false;
  slot->dependentReadSubmitted = false;
  slot->dependentComplete = false;
  slot->dependentLayoutRecorded = false;
  slot->dependentLayoutOld = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->dependentLayoutNew = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->dependentQueuedLayout = slot->hasRecordedLayoutTransition
                                    ? slot->recordedNewLayout
                                    : slot->view.layout;
  const auto before = slot->state;
  slot->state = VulkanCompositionTargetSlotState::PENDING;
  TraceTargetTransition(*slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                        KODI::UTILS::FlightEvent::SUBMIT,
                        VulkanCompositionTargetPoolStatus::PENDING, before, slot->state, &token);
  return VulkanCompositionTargetPoolStatus::PENDING;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::ReleaseUnconsumed(
    VulkanCompositionTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::ACQUIRED)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  const auto before = slot->state;
  slot->state = VulkanCompositionTargetSlotState::FREE;
  slot->token = {};
  slot->acceptedSubmission = {};
  slot->producerComplete = false;
  slot->dependentToken = {};
  slot->dependentReadReserved = false;
  slot->dependentReadSubmitted = false;
  slot->dependentComplete = false;
  slot->dependentLayoutRecorded = false;
  slot->hasRecordedLayoutTransition = false;
  slot->recordedOldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->recordedNewLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  lease.m_active = false;
  lease.m_pool = nullptr;
  TraceTargetTransition(*slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                        KODI::UTILS::FlightEvent::FREE,
                        VulkanCompositionTargetPoolStatus::ACQUIRED, before, slot->state);
  return VulkanCompositionTargetPoolStatus::ACQUIRED;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::Poll() noexcept
{
  bool pending = false;
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanCompositionTargetSlotState::PENDING)
      continue;
    const auto producerStatus = !slot.producerComplete && slot.token.IsValid()
                                    ? m_completion->Poll(slot.token)
                                    : VulkanCompletionPollStatus::COMPLETE;
    const auto consumerStatus = slot.dependentReadSubmitted
                                    ? m_completion->Poll(slot.dependentToken)
                                    : slot.dependentReadReserved && !slot.dependentComplete
                                          ? VulkanCompletionPollStatus::PENDING
                                          : VulkanCompletionPollStatus::COMPLETE;
    if (!slot.producerComplete && producerStatus == VulkanCompletionPollStatus::COMPLETE)
    {
      if (slot.hasRecordedLayoutTransition)
      {
        if (!slot.target ||
            !slot.target->CommitRecordedLayout(slot.recordedOldLayout, slot.recordedNewLayout))
        {
          Contain(slot);
          continue;
        }
        slot.view.layout = slot.recordedNewLayout;
        slot.hasRecordedLayoutTransition = false;
        slot.recordedOldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        slot.recordedNewLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      }
      slot.producerComplete = true;
    }
    else if (!slot.producerComplete && producerStatus == VulkanCompletionPollStatus::PENDING)
      pending = true;
    else if (!slot.producerComplete)
      Contain(slot);

    if (slot.state == VulkanCompositionTargetSlotState::CONTAINED)
      continue;
    if (consumerStatus == VulkanCompletionPollStatus::COMPLETE && slot.dependentReadSubmitted)
    {
      if (slot.dependentLayoutRecorded)
      {
        if (!slot.target || !slot.target->CommitRecordedLayout(slot.dependentLayoutOld,
                                                                 slot.dependentLayoutNew))
        {
          Contain(slot);
          continue;
        }
        slot.view.layout = slot.dependentLayoutNew;
        slot.dependentLayoutRecorded = false;
      }
      slot.dependentToken = {};
      slot.dependentReadSubmitted = false;
      slot.dependentComplete = true;
    }
    else if (consumerStatus == VulkanCompletionPollStatus::PENDING)
      pending = true;
    else if (consumerStatus != VulkanCompletionPollStatus::COMPLETE)
      Contain(slot);

    const auto beforeFinalize = slot.state;
    if (slot.producerComplete &&
        (!slot.dependentReadReserved || slot.dependentComplete) &&
        !slot.dependentReadSubmitted)
      slot.state = VulkanCompositionTargetSlotState::COMPLETE;
    else
      pending = true;
    if (slot.state != beforeFinalize)
      TraceTargetTransition(slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                            KODI::UTILS::FlightEvent::COMPLETE,
                            VulkanCompositionTargetPoolStatus::COMPLETE, beforeFinalize,
                            slot.state, slot.token.IsValid() ? &slot.token : nullptr);
  }
  return std::any_of(m_slots.cbegin(), m_slots.cend(),
                     [](const Slot& slot)
                     { return slot.state == VulkanCompositionTargetSlotState::CONTAINED; })
             ? VulkanCompositionTargetPoolStatus::CONTAINED
             : pending ? VulkanCompositionTargetPoolStatus::PENDING
                       : VulkanCompositionTargetPoolStatus::COMPLETE;
}

std::optional<VulkanCompositionTargetSlotObservation>
VulkanCompositionTargetPool::ObserveSlot(std::size_t slotIndex) const noexcept
{
  if (slotIndex >= m_slots.size())
    return std::nullopt;
  const auto& slot = m_slots[slotIndex];
  return VulkanCompositionTargetSlotObservation{
      slot.identity, slot.state, slot.token, slot.dependentToken,
      slot.target != nullptr,
      slot.target && slot.target->State() == VulkanOffscreenTargetState::READY &&
          slot.target->Image() && slot.target->Image()->IsValid() &&
          slot.identity.executionContext == m_executionContext &&
          slot.identity.poolGeneration == m_poolGeneration,
      slot.producerComplete, slot.dependentReadReserved, slot.dependentReadSubmitted,
      slot.dependentComplete};
}

bool VulkanCompositionTargetPool::HasOutstandingOwnership() const noexcept
{
  for (const auto& slot : m_slots)
  {
    if (slot.state != VulkanCompositionTargetSlotState::FREE &&
        slot.state != VulkanCompositionTargetSlotState::CONTAINED)
      return true;
  }
  return false;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::ReleaseCompleted(
    VulkanCompositionTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::COMPLETE)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  if (slot->dependentReadReserved || slot->dependentReadSubmitted)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  const auto before = slot->state;
  slot->state = VulkanCompositionTargetSlotState::FREE;
  slot->token = {};
  slot->acceptedSubmission = {};
  slot->producerComplete = false;
  slot->dependentToken = {};
  slot->dependentComplete = false;
  slot->hasRecordedLayoutTransition = false;
  slot->recordedOldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->recordedNewLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  lease.m_active = false;
  lease.m_pool = nullptr;
  TraceTargetTransition(*slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                        KODI::UTILS::FlightEvent::FREE,
                        VulkanCompositionTargetPoolStatus::ACQUIRED, before, slot->state);
  return VulkanCompositionTargetPoolStatus::ACQUIRED;
}

bool VulkanCompositionTargetPool::ReserveDependentRead(
    VulkanCompositionTargetLease& lease,
    const VulkanGpuCompletionDependency& dependency,
    VulkanCompositionTargetReadLease& readLease) noexcept
{
  readLease = {};
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active ||
      (slot->state != VulkanCompositionTargetSlotState::PENDING &&
       slot->state != VulkanCompositionTargetSlotState::COMPLETE) ||
      !dependency.IsValid() || slot->token != dependency.Token() ||
      slot->acceptedSubmission != dependency || slot->dependentReadReserved ||
      slot->dependentReadSubmitted)
    return false;
  slot->dependentReadReserved = true;
  slot->dependentComplete = false;
  slot->dependentQueuedLayout = slot->state == VulkanCompositionTargetSlotState::COMPLETE
                                    ? slot->view.layout
                                    : slot->dependentQueuedLayout;
  const auto before = slot->state;
  slot->state = VulkanCompositionTargetSlotState::PENDING;
  TraceTargetTransition(*slot,
                        KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_DEPENDENT_READ,
                        KODI::UTILS::FlightEvent::ADMIT,
                        VulkanCompositionTargetPoolStatus::PENDING, before, slot->state,
                        &dependency.Token());
  readLease = VulkanCompositionTargetReadLease{this, lease.m_identity, dependency};
  return true;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::MarkDependentReadSubmitted(
    VulkanCompositionTargetReadLease& lease,
    const VulkanGpuCompletionDependency& consumer) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || !slot->dependentReadReserved ||
      slot->dependentReadSubmitted || !slot->token.IsValid() || !consumer.IsValid() ||
      consumer.Token().executionContext != m_executionContext ||
      consumer.Token().queue != m_completion->QueueCoordinate() ||
      consumer.Token().semaphore != m_completion->Semaphore() ||
      consumer.Token().timelineValue <= slot->token.timelineValue ||
      (slot->dependentLayoutRecorded && slot->dependentLayoutOld != slot->dependentQueuedLayout))
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  slot->dependentToken = consumer.Token();
  slot->dependentReadSubmitted = true;
  slot->dependentComplete = false;
  return VulkanCompositionTargetPoolStatus::PENDING;
}

bool VulkanCompositionTargetPool::RecordDependentReadLayoutBarrier(
    VulkanCompositionTargetReadLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || !slot->dependentReadReserved ||
      slot->dependentReadSubmitted || commandBuffer == VK_NULL_HANDLE ||
      oldLayout != slot->dependentQueuedLayout || !slot->target ||
      !slot->target->RecordQueuedLayoutBarrier(commandBuffer, oldLayout, newLayout))
    return false;
  if (!slot->dependentLayoutRecorded)
    slot->dependentLayoutOld = oldLayout;
  slot->dependentLayoutNew = newLayout;
  slot->dependentLayoutRecorded = true;
  slot->dependentQueuedLayout = newLayout;
  return true;
}

bool VulkanCompositionTargetPool::ReleaseUnsubmittedDependentRead(
    VulkanCompositionTargetReadLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || !slot->dependentReadReserved || slot->dependentReadSubmitted)
    return false;
  slot->dependentReadReserved = false;
  slot->dependentComplete = false;
  slot->dependentLayoutRecorded = false;
  slot->dependentLayoutOld = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->dependentLayoutNew = VK_IMAGE_LAYOUT_UNDEFINED;
  slot->dependentQueuedLayout = slot->hasRecordedLayoutTransition ? slot->recordedNewLayout
                                                                  : slot->view.layout;
  lease.m_active = false;
  lease.m_pool = nullptr;
  return true;
}

bool VulkanCompositionTargetPool::ReleaseCompletedDependentRead(
    VulkanCompositionTargetReadLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || !slot->dependentReadReserved ||
      slot->dependentReadSubmitted || slot->state != VulkanCompositionTargetSlotState::COMPLETE)
    return false;
  slot->dependentReadReserved = false;
  lease.m_active = false;
  lease.m_pool = nullptr;
  return true;
}

void VulkanCompositionTargetPool::ContainDependentRead(
    VulkanCompositionTargetReadLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
    Contain(*slot);
  lease.m_active = false;
  lease.m_pool = nullptr;
}

bool VulkanCompositionTargetPool::RecordLayoutBarrier(
    const VulkanCompositionTargetLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  auto* slot = Find(lease.m_identity);
  return slot != nullptr && lease.m_active && slot->state == VulkanCompositionTargetSlotState::COMPLETE &&
         slot->target && slot->target->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout);
}

bool VulkanCompositionTargetPool::RecordAcquiredLayoutBarrier(
    VulkanCompositionTargetLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::ACQUIRED ||
      commandBuffer == VK_NULL_HANDLE || !slot->target || !slot->target->Image() ||
      slot->target->State() != VulkanOffscreenTargetState::READY ||
      oldLayout != VK_IMAGE_LAYOUT_UNDEFINED ||
      newLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || slot->hasRecordedLayoutTransition ||
      slot->target->Image()->Layout() != oldLayout || slot->view.layout != oldLayout ||
      lease.m_view.layout != oldLayout || !slot->target->IsSupportedTransition(oldLayout, newLayout))
    return false;

  if (!slot->target->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout))
    return false;

  slot->hasRecordedLayoutTransition = true;
  slot->recordedOldLayout = oldLayout;
  slot->recordedNewLayout = newLayout;
  lease.m_view.layout = newLayout;
  return true;
}

bool VulkanCompositionTargetPool::CommitLayout(const VulkanCompositionTargetLease& lease,
                                               VkImageLayout expectedOld,
                                               VkImageLayout newLayout) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || !slot->target ||
      !slot->target->CommitRecordedLayout(expectedOld, newLayout))
    return false;
  slot->view.layout = newLayout;
  return true;
}

VulkanCompositionTargetSlotState VulkanCompositionTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_slots.size() ? m_slots[slot].state : VulkanCompositionTargetSlotState::CONTAINED;
}

bool VulkanCompositionTargetPool::HasFreeTarget() const noexcept
{
  return std::any_of(m_slots.begin(), m_slots.end(), [](const Slot& slot)
  {
    return slot.target && slot.state == VulkanCompositionTargetSlotState::FREE;
  });
}

std::optional<uint8_t> VulkanCompositionTargetPool::DependentReadCount(
    const VulkanCompositionTargetIdentity& identity) const noexcept
{
  if (identity.slot >= m_slots.size())
    return std::nullopt;
  const auto& slot = m_slots[identity.slot];
  if (slot.identity != identity)
    return std::nullopt;
  return static_cast<uint8_t>(slot.dependentReadReserved || slot.dependentReadSubmitted);
}

VulkanCompositionTargetPool::Slot* VulkanCompositionTargetPool::Find(
    const VulkanCompositionTargetIdentity& identity) noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

void VulkanCompositionTargetPool::TraceTargetTransition(
    const Slot& slot,
    KODI::UTILS::FlightVulkanResourceReason reason,
    KODI::UTILS::FlightEvent event,
    VulkanCompositionTargetPoolStatus status,
    VulkanCompositionTargetSlotState before,
    VulkanCompositionTargetSlotState after,
    const VulkanCompletionToken* completion) const noexcept
{
  if (!KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    return;
  const auto token = completion ? *completion : VulkanCompletionToken{};
  const auto origin = slot.target ? slot.target->CommandOrigin() : VulkanCommandOrigin{};
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_RESOURCE, event,
      static_cast<uint16_t>(status), static_cast<uint16_t>(reason),
      {slot.identity.poolGeneration, slot.identity.slot, slot.identity.slotGeneration,
       slot.identity.targetGeneration, slot.identity.imageGeneration, origin.ownerIdentity,
       origin.runtimeGeneration, m_executionContext.contextGeneration,
       static_cast<uint64_t>(before), static_cast<uint64_t>(after), token.timelineValue,
       (static_cast<uint64_t>(token.queue.family) << 32) | token.queue.index});
}

void VulkanCompositionTargetPool::Contain(Slot& slot) noexcept
{
  const auto before = slot.state;
  const auto completion = slot.token;
  if (slot.target && slot.target->Image())
    slot.target->Image()->AbandonForDeviceTeardown();
  slot.state = VulkanCompositionTargetSlotState::CONTAINED;
  slot.token = {};
  slot.hasRecordedLayoutTransition = false;
  slot.recordedOldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  slot.recordedNewLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  TraceTargetTransition(slot, KODI::UTILS::FlightVulkanResourceReason::COMPOSITION_TARGET,
                        KODI::UTILS::FlightEvent::RETIRE,
                        VulkanCompositionTargetPoolStatus::CONTAINED, before, slot.state,
                        completion.IsValid() ? &completion : nullptr);
}

void VulkanCompositionTargetPool::AbandonLease(VulkanCompositionTargetLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
    Contain(*slot);
  lease.m_active = false;
  lease.m_pool = nullptr;
}
} // namespace KODI::RENDERING::VULKAN
