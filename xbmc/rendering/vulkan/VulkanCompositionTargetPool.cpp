#include "VulkanCompositionTargetPool.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
std::optional<VulkanCompositionTargetPreparation>
VulkanCompositionTargetPool::ObservePreparation() const noexcept
{
  if (m_slots.empty() || m_poolGeneration == 0 || m_extent.width == 0 || m_extent.height == 0 ||
      !m_executionContext.IsValid())
    return std::nullopt;

  const auto& first = m_slots.front();
  if (!first.view.IsValid() || first.identity.poolGeneration != m_poolGeneration ||
      first.identity.executionContext != m_executionContext || first.view.extent.width != m_extent.width ||
      first.view.extent.height != m_extent.height || first.view.mode != m_mode)
    return std::nullopt;
  for (const auto& slot : m_slots)
  {
    if (!slot.view.IsValid() || slot.identity.poolGeneration != m_poolGeneration ||
        slot.identity.executionContext != m_executionContext || slot.view.extent.width != m_extent.width ||
        slot.view.extent.height != m_extent.height || slot.view.mode != m_mode)
      return std::nullopt;
  }

  VulkanCompositionTargetPreparation preparation{
      m_extent, first.view.format, m_mode, m_poolGeneration, first.identity, first.view,
      m_executionContext};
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
        target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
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
    slot.state = VulkanCompositionTargetSlotState::ACQUIRED;
    slot.view.layout = slot.target->Image()->Layout();
    lease = VulkanCompositionTargetLease{this, slot.identity, slot.view};
    return VulkanCompositionTargetPoolStatus::ACQUIRED;
  }
  return VulkanCompositionTargetPoolStatus::NO_SLOT_AVAILABLE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::MarkPending(
    VulkanCompositionTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::ACQUIRED ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() || token.semaphore != m_completion->Semaphore() ||
      token.timelineValue == 0)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  slot->token = token;
  slot->state = VulkanCompositionTargetSlotState::PENDING;
  return VulkanCompositionTargetPoolStatus::PENDING;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::ReleaseUnconsumed(
    VulkanCompositionTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::ACQUIRED)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanCompositionTargetSlotState::FREE;
  slot->token = {};
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanCompositionTargetPoolStatus::ACQUIRED;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::Poll() noexcept
{
  bool pending = false;
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanCompositionTargetSlotState::PENDING)
      continue;
    const auto status = m_completion->Poll(slot.token);
    if (status == VulkanCompletionPollStatus::COMPLETE)
    {
      slot.token = {};
      slot.state = VulkanCompositionTargetSlotState::COMPLETE;
    }
    else if (status == VulkanCompletionPollStatus::PENDING)
      pending = true;
    else
      Contain(slot);
  }
  return std::any_of(m_slots.cbegin(), m_slots.cend(),
                     [](const Slot& slot)
                     { return slot.state == VulkanCompositionTargetSlotState::CONTAINED; })
             ? VulkanCompositionTargetPoolStatus::CONTAINED
             : pending ? VulkanCompositionTargetPoolStatus::PENDING
                       : VulkanCompositionTargetPoolStatus::COMPLETE;
}

VulkanCompositionTargetPoolStatus VulkanCompositionTargetPool::ReleaseCompleted(
    VulkanCompositionTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanCompositionTargetSlotState::COMPLETE)
    return VulkanCompositionTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanCompositionTargetSlotState::FREE;
  slot->token = {};
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanCompositionTargetPoolStatus::ACQUIRED;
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

VulkanCompositionTargetPool::Slot* VulkanCompositionTargetPool::Find(
    const VulkanCompositionTargetIdentity& identity) noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

void VulkanCompositionTargetPool::Contain(Slot& slot) noexcept
{
  if (slot.target && slot.target->Image())
    slot.target->Image()->AbandonForDeviceTeardown();
  slot.state = VulkanCompositionTargetSlotState::CONTAINED;
  slot.token = {};
}

void VulkanCompositionTargetPool::AbandonLease(VulkanCompositionTargetLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
    Contain(*slot);
  lease.m_active = false;
  lease.m_pool = nullptr;
}
} // namespace KODI::RENDERING::VULKAN
