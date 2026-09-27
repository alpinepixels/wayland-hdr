#include "VulkanOutputTargetPool.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
bool IsVulkanOutputTargetFormat(VkFormat format) noexcept
{
  return IsVulkanSdrOutputTargetFormat(format) ||
         format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
         format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
}

bool IsVulkanSdrOutputTargetFormat(VkFormat format) noexcept
{
  return format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM;
}

namespace
{
std::atomic<uint64_t> g_nextOutputTargetGeneration{1};

uint64_t NextGeneration()
{
  const auto value = g_nextOutputTargetGeneration.fetch_add(1, std::memory_order_relaxed);
  return value == 0 ? g_nextOutputTargetGeneration.fetch_add(1, std::memory_order_relaxed) : value;
}

bool ValidToken(const VulkanCompletionToken& token,
                const VulkanCompletionAuthority& completion,
                const GraphicsExecutionContextIdentity& identity)
{
  return token.IsValid() && token.executionContext == identity &&
         token.executionContext == completion.ExecutionContext() &&
         token.queue == completion.QueueCoordinate() && token.semaphore == completion.Semaphore() &&
         token.timelineValue != 0;
}
} // namespace

VulkanOutputTargetLease::VulkanOutputTargetLease(VulkanOutputTargetPool* pool,
                                                 VulkanOutputTargetHandle handle,
                                                 VulkanOutputTargetView view) noexcept
  : m_pool(pool), m_handle(handle), m_view(view), m_active(true)
{
}

VulkanOutputTargetLease::~VulkanOutputTargetLease()
{
  if (m_pool && m_active)
    m_pool->AbandonLease(*this);
}

VulkanOutputTargetLease::VulkanOutputTargetLease(VulkanOutputTargetLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)),
    m_handle(other.m_handle),
    m_view(other.m_view),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanOutputTargetLease& VulkanOutputTargetLease::operator=(VulkanOutputTargetLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      m_pool->AbandonLease(*this);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_handle = other.m_handle;
    m_view = other.m_view;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkSubmitted(
    const VulkanCompletionToken& token) noexcept
{
  return m_pool ? m_pool->MarkSubmitted(*this, token)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::ReleaseAcquired() noexcept
{
  return m_pool ? m_pool->ReleaseAcquired(*this) : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::RetireComplete() noexcept
{
  return m_pool ? m_pool->RetireComplete(*this) : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::MarkCompletedReadSubmitted(
    const VulkanCompletionToken& token) noexcept
{
  return m_pool ? m_pool->MarkCompletedReadSubmitted(*this, token)
                : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetLease::Poll() noexcept
{
  return m_pool ? m_pool->Poll(m_handle) : VulkanOutputTargetPoolStatus::INVALID_HANDLE;
}

bool VulkanOutputTargetLease::RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                                  VkImageLayout oldLayout,
                                                  VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordLayoutBarrier(*this, commandBuffer, oldLayout, newLayout);
}

bool VulkanOutputTargetLease::CommitLayout(VkImageLayout expectedOld,
                                           VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->CommitLayout(*this, expectedOld, newLayout);
}

bool VulkanOutputTargetLease::RecordCompletedReadLayoutBarrier(VkCommandBuffer commandBuffer,
                                                               VkImageLayout oldLayout,
                                                               VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->RecordCompletedReadLayoutBarrier(*this, commandBuffer, oldLayout,
                                                              newLayout);
}

bool VulkanOutputTargetLease::CommitCompletedReadLayout(VkImageLayout expectedOld,
                                                        VkImageLayout newLayout) noexcept
{
  return m_pool && m_pool->CommitCompletedReadLayout(*this, expectedOld, newLayout);
}

VulkanOutputTargetPool::VulkanOutputTargetPool(
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VkExtent2D extent,
    VkFormat format,
    uint64_t poolGeneration)
  : m_completion(&completion),
    m_executionContext(executionContext),
    m_extent(extent),
    m_format(format),
    m_poolGeneration(poolGeneration)
{
  if (!m_executionContext.IsValid() || m_poolGeneration == 0 || m_extent.width == 0 ||
      m_extent.height == 0 || !IsVulkanOutputTargetFormat(m_format) ||
      m_completion->ExecutionContext() != m_executionContext || targets.empty())
    return;

  m_targets.reserve(targets.size());
  for (auto& target : targets)
  {
    if (!target || target->State() != VulkanOffscreenTargetState::READY ||
        target->ExecutionContext() != m_executionContext || target->Image() == nullptr ||
        !target->Image()->IsValid() || target->Image()->Format() != m_format ||
        (target->Image()->Usage() & VULKAN_OUTPUT_TARGET_REQUIRED_USAGE) !=
            VULKAN_OUTPUT_TARGET_REQUIRED_USAGE ||
        target->Image()->Extent().width != m_extent.width ||
        target->Image()->Extent().height != m_extent.height ||
        target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED)
    {
      m_targets.clear();
      return;
    }

    Target entry;
    entry.target = std::make_unique<VulkanOutputTarget>(std::move(target));
    entry.handle = {m_poolGeneration, m_targets.size(), 1, NextGeneration(),
                    entry.target->Resource()->ImageGeneration(), m_executionContext};
    entry.view = {entry.target->Resource()->Image()->Image(), entry.target->Resource()->Image()->View(), m_format,
                  m_extent, VK_IMAGE_LAYOUT_UNDEFINED, entry.handle};
    m_targets.emplace_back(std::move(entry));
  }
  m_valid = !m_targets.empty();
}

VulkanOutputTargetPool::~VulkanOutputTargetPool()
{
  for (auto& target : m_targets)
  {
    if (target.state == VulkanOutputTargetState::PENDING ||
        target.state == VulkanOutputTargetState::ACQUIRED)
    {
      Contain(target);
    }
  }
}

bool VulkanOutputTargetPool::HasFreeTarget() const noexcept
{
  if (!m_valid)
    return false;
  return std::any_of(m_targets.begin(), m_targets.end(), [](const Target& target) {
    return target.state == VulkanOutputTargetState::FREE;
  });
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Acquire(
    VulkanOutputTargetLease& lease) noexcept
{
  lease = {};
  if (!m_valid)
    return VulkanOutputTargetPoolStatus::INVALID_POOL;
  for (auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::FREE)
      continue;
    target.state = VulkanOutputTargetState::ACQUIRED;
    target.view.layout = target.target->Resource()->Image()->Layout();
    lease = VulkanOutputTargetLease{this, target.handle, target.view};
    return VulkanOutputTargetPoolStatus::ACQUIRED;
  }
  return VulkanOutputTargetPoolStatus::NO_TARGET_AVAILABLE;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkSubmitted(
    VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::ACQUIRED)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!ValidToken(token, *m_completion, m_executionContext))
    return VulkanOutputTargetPoolStatus::INVALID_MARKER;
  target->token = token;
  target->state = VulkanOutputTargetState::PENDING;
  return VulkanOutputTargetPoolStatus::PENDING;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::ReleaseAcquired(
    VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::ACQUIRED)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  target->state = VulkanOutputTargetState::FREE;
  target->token = {};
  AdvanceGeneration(*target);
  InvalidateLease(lease);
  return VulkanOutputTargetPoolStatus::RETIRED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Poll() noexcept
{
  bool pending = false;
  bool contained = false;
  bool complete = false;
  for (auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::PENDING)
      continue;
    const auto status = PollTarget(target);
    pending |= status == VulkanOutputTargetPoolStatus::PENDING;
    contained |= status == VulkanOutputTargetPoolStatus::CONTAINED;
    complete |= status == VulkanOutputTargetPoolStatus::COMPLETE;
  }
  if (contained)
    return VulkanOutputTargetPoolStatus::CONTAINED;
  if (pending)
    return VulkanOutputTargetPoolStatus::PENDING;
  return complete ? VulkanOutputTargetPoolStatus::COMPLETE
                  : VulkanOutputTargetPoolStatus::RETIRED;
}

bool VulkanOutputTargetPool::HasOutstandingOwnership() const noexcept
{
  for (const auto& target : m_targets)
  {
    if (target.state != VulkanOutputTargetState::FREE)
      return true;
  }
  return false;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::Poll(
    const VulkanOutputTargetHandle& handle) noexcept
{
  auto* target = Find(handle);
  if (!target || target->state != VulkanOutputTargetState::PENDING)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  return PollTarget(*target);
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::PollTarget(Target& target) noexcept
{
  const auto status = m_completion->Poll(target.token);
  if (status == VulkanCompletionPollStatus::PENDING)
    return VulkanOutputTargetPoolStatus::PENDING;
  if (status == VulkanCompletionPollStatus::COMPLETE)
  {
    target.token = {};
    target.state = VulkanOutputTargetState::COMPLETE;
    return VulkanOutputTargetPoolStatus::COMPLETE;
  }
  Contain(target);
  return VulkanOutputTargetPoolStatus::CONTAINED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::RetireComplete(
    VulkanOutputTargetLease& lease) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  target->state = VulkanOutputTargetState::FREE;
  target->token = {};
  AdvanceGeneration(*target);
  InvalidateLease(lease);
  return VulkanOutputTargetPoolStatus::RETIRED;
}

VulkanOutputTargetPoolStatus VulkanOutputTargetPool::MarkCompletedReadSubmitted(
    VulkanOutputTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE ||
      target->token.semaphore != VK_NULL_HANDLE)
    return VulkanOutputTargetPoolStatus::INVALID_HANDLE;
  if (!ValidToken(token, *m_completion, m_executionContext))
  {
    // Work may already have been submitted by the caller. Without its exact
    // completion identity this live-device resource cannot safely be reused.
    Contain(*target);
    InvalidateLease(lease);
    return VulkanOutputTargetPoolStatus::CONTAINED;
  }
  target->token = token;
  target->state = VulkanOutputTargetState::PENDING;
  return VulkanOutputTargetPoolStatus::PENDING;
}

bool VulkanOutputTargetPool::RecordLayoutBarrier(const VulkanOutputTargetLease& lease,
                                                VkCommandBuffer commandBuffer,
                                                VkImageLayout oldLayout,
                                                VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  return target != nullptr && lease.m_active && target->state == VulkanOutputTargetState::ACQUIRED &&
         target->target && target->target->Resource() &&
         target->target->Resource()->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout);
}

bool VulkanOutputTargetPool::CommitLayout(const VulkanOutputTargetLease& lease,
                                          VkImageLayout expectedOld,
                                          VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || !target->target || !target->target->Resource() ||
      !target->target->Resource()->CommitRecordedLayout(expectedOld, newLayout))
    return false;
  target->view.layout = newLayout;
  return true;
}

bool VulkanOutputTargetPool::RecordCompletedReadLayoutBarrier(
    const VulkanOutputTargetLease& lease,
    VkCommandBuffer commandBuffer,
    VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  return target != nullptr && lease.m_active && target->state == VulkanOutputTargetState::COMPLETE &&
         target->token.semaphore == VK_NULL_HANDLE && target->target && target->target->Resource() &&
         target->view.layout == oldLayout && commandBuffer != VK_NULL_HANDLE &&
         target->target->Resource()->RecordLayoutBarrier(commandBuffer, oldLayout, newLayout);
}

bool VulkanOutputTargetPool::CommitCompletedReadLayout(VulkanOutputTargetLease& lease,
                                                       VkImageLayout expectedOld,
                                                       VkImageLayout newLayout) noexcept
{
  auto* target = Find(lease.m_handle);
  if (!target || !lease.m_active || target->state != VulkanOutputTargetState::COMPLETE ||
      target->token.semaphore != VK_NULL_HANDLE || !target->target ||
      !target->target->Resource() || target->view.layout != expectedOld ||
      !target->target->Resource()->CommitRecordedLayout(expectedOld, newLayout))
    return false;
  target->view.layout = newLayout;
  lease.m_view.layout = newLayout;
  return true;
}

VulkanOutputTargetState VulkanOutputTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_targets.size() ? m_targets[slot].state : VulkanOutputTargetState::RETIRING;
}

VulkanOutputTargetPool::Target* VulkanOutputTargetPool::Find(
    const VulkanOutputTargetHandle& handle) noexcept
{
  if (handle.slot >= m_targets.size())
    return nullptr;
  auto& target = m_targets[handle.slot];
  return target.handle == handle ? &target : nullptr;
}

const VulkanOutputTargetPool::Target* VulkanOutputTargetPool::Find(
    const VulkanOutputTargetHandle& handle) const noexcept
{
  if (handle.slot >= m_targets.size())
    return nullptr;
  const auto& target = m_targets[handle.slot];
  return target.handle == handle ? &target : nullptr;
}

void VulkanOutputTargetPool::InvalidateLease(VulkanOutputTargetLease& lease) noexcept
{
  lease.m_active = false;
  lease.m_pool = nullptr;
}

void VulkanOutputTargetPool::Contain(Target& target) noexcept
{
  if (target.target)
    target.target->Contain();
  target.state = VulkanOutputTargetState::RETIRING;
  target.token = {};
}

void VulkanOutputTargetPool::AdvanceGeneration(Target& target) noexcept
{
  target.handle.slotGeneration = NextGeneration();
  target.handle.targetGeneration = NextGeneration();
  target.view.handle = target.handle;
  target.view.layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

void VulkanOutputTargetPool::AbandonLease(VulkanOutputTargetLease& lease) noexcept
{
  if (auto* target = Find(lease.m_handle))
  {
    if (target->state == VulkanOutputTargetState::ACQUIRED)
    {
      target->state = VulkanOutputTargetState::FREE;
      AdvanceGeneration(*target);
    }
    else if (target->state == VulkanOutputTargetState::PENDING)
      Contain(*target);
  }
  InvalidateLease(lease);
}
} // namespace KODI::RENDERING::VULKAN
