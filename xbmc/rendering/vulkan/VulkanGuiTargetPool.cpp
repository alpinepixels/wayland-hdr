#include "VulkanGuiTargetPool.h"

#include "VulkanGuiWorkingTargetContract.h"
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
}
VulkanGuiCompletedTargetLease::VulkanGuiCompletedTargetLease(
    VulkanGuiTargetPool* pool, VulkanGuiTargetSlotIdentity identity, VkExtent2D extent,
    VkFormat format, VkImageLayout layout) noexcept
  : m_pool(pool), m_identity(identity), m_extent(extent), m_format(format), m_layout(layout),
    m_active(true)
{
}

VulkanGuiCompletedTargetLease::~VulkanGuiCompletedTargetLease()
{
  if (m_pool && m_active)
    m_pool->AbandonLease(*this);
}

VulkanGuiCompletedTargetView VulkanGuiCompletedTargetLease::View() const noexcept
{
  return VulkanGuiCompletedTargetView(m_active ? this : nullptr);
}

bool VulkanGuiCompletedTargetView::IsValid() const noexcept
{
  return m_lease && m_lease->m_active && m_lease->m_pool &&
         m_lease->m_pool->Find(m_lease->m_identity) != nullptr &&
         m_lease->m_pool->Find(m_lease->m_identity)->target != nullptr;
}

VkImage VulkanGuiCompletedTargetView::Image() const noexcept
{
  if (!IsValid())
    return VK_NULL_HANDLE;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->Image();
}

VkImageView VulkanGuiCompletedTargetView::ImageView() const noexcept
{
  if (!IsValid())
    return VK_NULL_HANDLE;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->View();
}

VkExtent2D VulkanGuiCompletedTargetView::Extent() const noexcept
{
  return m_lease ? m_lease->m_extent : VkExtent2D{};
}

VkFormat VulkanGuiCompletedTargetView::Format() const noexcept
{
  return m_lease ? m_lease->m_format : VK_FORMAT_UNDEFINED;
}

VkImageLayout VulkanGuiCompletedTargetView::Layout() const noexcept
{
  return m_lease ? m_lease->m_layout : VK_IMAGE_LAYOUT_UNDEFINED;
}

VkImageUsageFlags VulkanGuiCompletedTargetView::Usage() const noexcept
{
  if (!IsValid())
    return 0;
  return m_lease->m_pool->Find(m_lease->m_identity)->target->Image()->Usage();
}

uint64_t VulkanGuiCompletedTargetView::ImageGeneration() const noexcept
{
  if (!IsValid())
    return 0;
  const auto* target = m_lease->m_pool->Find(m_lease->m_identity)->target.get();
  return target->ImageGeneration();
}

KODI::VIDEO::LinearSignalEnvelope VulkanGuiCompletedTargetView::SignalEnvelope() const noexcept
{
  if (!IsValid())
    return KODI::VIDEO::LinearSignalEnvelope::Unknown();
  return VulkanGuiWorkingTargetContract::SignalEnvelope(m_lease->m_identity.targetGeneration);
}

bool VulkanGuiCompletedTargetView::PremultipliedAlpha() const noexcept
{
  return IsValid();
}

VulkanGuiCompletedTargetLease::VulkanGuiCompletedTargetLease(
    VulkanGuiCompletedTargetLease&& other) noexcept
  : m_pool(std::exchange(other.m_pool, nullptr)), m_identity(other.m_identity),
    m_extent(other.m_extent), m_format(other.m_format), m_layout(other.m_layout),
    m_active(std::exchange(other.m_active, false))
{
}

VulkanGuiCompletedTargetLease& VulkanGuiCompletedTargetLease::operator=(
    VulkanGuiCompletedTargetLease&& other) noexcept
{
  if (this != &other)
  {
    if (m_pool && m_active)
      m_pool->AbandonLease(*this);
    m_pool = std::exchange(other.m_pool, nullptr);
    m_identity = other.m_identity;
    m_extent = other.m_extent;
    m_format = other.m_format;
    m_layout = other.m_layout;
    m_active = std::exchange(other.m_active, false);
  }
  return *this;
}

VulkanGuiTargetPool::VulkanGuiTargetPool(
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
    VulkanCompletionAuthority& completion, GraphicsExecutionContextIdentity executionContext,
    VkExtent2D extent, uint64_t poolGeneration, VulkanDeferredRetirement* retirement)
  : m_completion(&completion),
    m_retirement(retirement),
    m_executionContext(executionContext),
    m_extent(extent),
    m_poolGeneration(poolGeneration)
{
  if (!m_completion || !m_executionContext.IsValid() || m_poolGeneration == 0 ||
      m_extent.width == 0 || m_extent.height == 0 || targets.empty())
    return;

  m_slots.reserve(targets.size());
  for (auto& target : targets)
  {
    if (!target || target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
        target->ExecutionContext() != m_executionContext || target->Image()->Extent().width != m_extent.width ||
        target->Image()->Extent().height != m_extent.height ||
        (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
         target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
         target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
        !VulkanGuiWorkingTargetContract::Matches(*target))
    {
      m_slots.clear();
      return;
    }
    Slot slot;
    slot.identity = {m_poolGeneration, m_slots.size(), 0, m_executionContext,
                     target->ImageGeneration()};
    slot.target = std::move(target);
    slot.consumerToken = {};
    slot.consumerUseRecorded = false;
    m_slots.emplace_back(std::move(slot));
  }
}

VulkanGuiTargetPool::~VulkanGuiTargetPool()
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::FREE &&
        slot.state != VulkanGuiTargetSlotState::CONTAINED)
      Contain(slot);
  }
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::AcquireForGui(
    VulkanGuiFrameExecutor& executor) noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::FREE || !slot.target)
      continue;
    ++slot.generation;
    slot.identity.slotGeneration = slot.generation;
    std::unique_ptr<VulkanOffscreenTarget> target = std::move(slot.target);
    if (!executor.InstallTarget(target, slot.contentValid, slot.generation))
    {
      slot.target = std::move(target);
      return VulkanGuiTargetPoolStatus::INVALID_POOL;
    }
    slot.state = VulkanGuiTargetSlotState::GUI_OWNED;
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  return VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::CompleteGuiFrame(
    VulkanGuiFrameExecutor& executor, const VulkanGuiFrameTransaction& transaction,
    bool materializationComplete,
    std::optional<VulkanGuiCompletedTargetLease>& lease) noexcept
{
  lease.reset();
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::GUI_OWNED &&
        slot.state != VulkanGuiTargetSlotState::GUI_PENDING)
      continue;
    if (slot.identity.executionContext != transaction.executionContext ||
        slot.identity.targetGeneration != transaction.targetGeneration)
      continue;
    auto completed = executor.TakeCompletedTarget();
    if (!completed || !completed->IsValid() || completed->targetGeneration != slot.identity.targetGeneration)
    {
      Contain(slot);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    slot.target = std::move(completed->target);
    slot.guiToken = {};
    if (!materializationComplete)
    {
      slot.contentValid = false;
      slot.consumerToken = {};
      slot.consumerUseRecorded = false;
      slot.state = VulkanGuiTargetSlotState::FREE;
      return VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE;
    }
    slot.contentValid = true;
    slot.state = VulkanGuiTargetSlotState::GUI_COMPLETE;
    lease = VulkanGuiCompletedTargetLease(this, slot.identity, m_extent,
                                          slot.target->Image()->Format(),
                                          slot.target->Image()->Layout());
    slot.state = VulkanGuiTargetSlotState::CONSUMER_OWNED;
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::MarkGuiPending(
    const VulkanGuiFrameTransaction& transaction) noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state == VulkanGuiTargetSlotState::GUI_OWNED &&
        slot.identity.executionContext == transaction.executionContext &&
        slot.identity.targetGeneration == transaction.targetGeneration)
    {
      slot.state = VulkanGuiTargetSlotState::GUI_PENDING;
      slot.guiToken = transaction.completionToken;
      return VulkanGuiTargetPoolStatus::ACQUIRED;
    }
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::CancelGuiFrame(
    VulkanGuiFrameExecutor& executor, bool invalidateContent) noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::GUI_OWNED)
      continue;
    if (!executor.CancelFrame())
    {
      Contain(slot);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    auto target = executor.TakeReadyTarget();
    if (!target)
    {
      Contain(slot);
      return VulkanGuiTargetPoolStatus::CONTAINED;
    }
    slot.target = std::move(target);
    slot.guiToken = {};
    if (invalidateContent)
      slot.contentValid = false;
    slot.state = VulkanGuiTargetSlotState::FREE;
    return VulkanGuiTargetPoolStatus::ACQUIRED;
  }
  return VulkanGuiTargetPoolStatus::INVALID_LEASE;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::ReleaseUnconsumed(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      slot->consumerUseRecorded)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanGuiTargetSlotState::FREE;
  slot->consumerToken = {};
  slot->consumerUseRecorded = false;
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::RecordConsumerUse(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      !token.IsValid() || token.executionContext != m_executionContext ||
      token.executionContext != m_completion->ExecutionContext() ||
      token.queue != m_completion->QueueCoordinate() || token.semaphore != m_completion->Semaphore())
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  if (slot->consumerUseRecorded && token.timelineValue <= slot->consumerToken.timelineValue)
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->consumerToken = token;
  slot->consumerUseRecorded = true;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::FinishConsumerUse(
    VulkanGuiCompletedTargetLease& lease) noexcept
{
  auto* slot = Find(lease.m_identity);
  if (!slot || !lease.m_active || slot->state != VulkanGuiTargetSlotState::CONSUMER_OWNED ||
      !slot->consumerUseRecorded || !slot->consumerToken.IsValid())
    return VulkanGuiTargetPoolStatus::INVALID_LEASE;
  slot->state = VulkanGuiTargetSlotState::CONSUMER_PENDING;
  lease.m_active = false;
  lease.m_pool = nullptr;
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::MarkConsumerPending(
    VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept
{
  const auto recorded = RecordConsumerUse(lease, token);
  return recorded == VulkanGuiTargetPoolStatus::ACQUIRED ? FinishConsumerUse(lease) : recorded;
}

VulkanGuiTargetPoolStatus VulkanGuiTargetPool::Poll() noexcept
{
  for (auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::CONSUMER_PENDING)
      continue;
    const auto status = m_completion->Poll(slot.consumerToken);
    if (status == VulkanCompletionPollStatus::COMPLETE)
    {
      slot.consumerToken = {};
      slot.consumerUseRecorded = false;
      slot.state = VulkanGuiTargetSlotState::FREE;
    }
    else if (status == VulkanCompletionPollStatus::QUERY_FAILED ||
             status == VulkanCompletionPollStatus::DEVICE_LOST)
      Contain(slot);
  }
  return VulkanGuiTargetPoolStatus::ACQUIRED;
}

bool VulkanGuiTargetPool::HasOutstandingOwnership() const noexcept
{
  for (const auto& slot : m_slots)
  {
    if (slot.state != VulkanGuiTargetSlotState::FREE &&
        slot.state != VulkanGuiTargetSlotState::CONTAINED)
      return true;
  }
  return false;
}

VulkanGuiTargetPool::Slot* VulkanGuiTargetPool::Find(
    const VulkanGuiTargetSlotIdentity& identity) noexcept
{
  if (identity.slot >= m_slots.size())
    return nullptr;
  auto& slot = m_slots[identity.slot];
  return slot.identity == identity ? &slot : nullptr;
}

void VulkanGuiTargetPool::Contain(Slot& slot) noexcept
{
  const bool noSubmission =
      slot.state == VulkanGuiTargetSlotState::FREE ||
      slot.state == VulkanGuiTargetSlotState::GUI_OWNED ||
      (slot.state == VulkanGuiTargetSlotState::CONSUMER_OWNED && !slot.consumerUseRecorded);
  auto target = std::move(slot.target);
  const auto token = slot.consumerToken.IsValid() ? slot.consumerToken : slot.guiToken;
  if (target && noSubmission)
  {
    target.reset();
  }
  else if (target)
  {
    auto retirement = MakeVulkanOffscreenTargetRetirement(std::move(target));
    bool retained = false;
    if (retirement && m_retirement)
    {
      if (token.IsValid())
        retained = m_retirement->Retire(token, std::move(retirement));
      else
        retained = m_retirement->RetainWithoutCompletion(std::move(retirement));
    }
    if (!retained && retirement)
      retirement->AbandonForDeviceTeardown();
  }
  slot.state = VulkanGuiTargetSlotState::CONTAINED;
  slot.consumerToken = {};
  slot.guiToken = {};
  slot.consumerUseRecorded = false;
}

void VulkanGuiTargetPool::AbandonLease(VulkanGuiCompletedTargetLease& lease) noexcept
{
  if (auto* slot = Find(lease.m_identity))
    Contain(*slot);
  lease.m_active = false;
  lease.m_pool = nullptr;
}

VulkanGuiTargetSlotState VulkanGuiTargetPool::State(std::size_t slot) const noexcept
{
  return slot < m_slots.size() ? m_slots[slot].state : VulkanGuiTargetSlotState::CONTAINED;
}
} // namespace KODI::RENDERING::VULKAN
