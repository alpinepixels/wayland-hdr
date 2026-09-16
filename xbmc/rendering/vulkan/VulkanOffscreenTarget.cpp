#include "VulkanOffscreenTarget.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{

namespace
{
struct BarrierIntent
{
  VkPipelineStageFlags srcStage;
  VkAccessFlags srcAccess;
  VkPipelineStageFlags dstStage;
  VkAccessFlags dstAccess;
};

bool GetBarrierIntent(VkImageLayout oldLayout, VkImageLayout newLayout, BarrierIntent& intent)
{
  if (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
      newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
  {
    intent = {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    return true;
  }
  if (oldLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
  {
    intent = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    return true;
  }
  if (oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
      newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
  {
    intent = {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    return true;
  }
  return false;
}
} // namespace

VulkanOffscreenTarget::VulkanOffscreenTarget(
    std::unique_ptr<VulkanOwnedImage> image,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VulkanOffscreenNativeApi api)
  : m_image(std::move(image)),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_executionContext(executionContext),
    m_api(api)
{
  if (m_image && m_image->IsValid() && m_image->ExecutionContext() == m_executionContext &&
      m_commandPool != nullptr && m_completion != nullptr &&
      m_completion->ExecutionContext() == m_executionContext &&
      m_api.cmdPipelineBarrier != nullptr)
    m_state = VulkanOffscreenTargetState::READY;
}

VulkanOffscreenTarget::~VulkanOffscreenTarget()
{
  if (m_state != VulkanOffscreenTargetState::READY && m_image)
    m_image->AbandonForDeviceTeardown();
}

VulkanOffscreenTarget::VulkanOffscreenTarget(VulkanOffscreenTarget&& other) noexcept
  : m_image(std::move(other.m_image)),
    m_commandPool(std::exchange(other.m_commandPool, nullptr)),
    m_completion(std::exchange(other.m_completion, nullptr)),
    m_executionContext(other.m_executionContext),
    m_api(other.m_api),
    m_state(std::exchange(other.m_state, VulkanOffscreenTargetState::READY)),
    m_sequence(std::exchange(other.m_sequence, 0)),
    m_pending(other.m_pending)
{
  other.m_executionContext = {};
  other.m_pending = {};
}

VulkanOffscreenTarget& VulkanOffscreenTarget::operator=(VulkanOffscreenTarget&& other) noexcept
{
  if (this != &other)
  {
    if (m_state != VulkanOffscreenTargetState::READY && m_image)
      m_image->AbandonForDeviceTeardown();
    m_image = std::move(other.m_image);
    m_commandPool = std::exchange(other.m_commandPool, nullptr);
    m_completion = std::exchange(other.m_completion, nullptr);
    m_executionContext = other.m_executionContext;
    m_api = other.m_api;
    m_state = std::exchange(other.m_state, VulkanOffscreenTargetState::READY);
    m_sequence = std::exchange(other.m_sequence, 0);
    m_pending = other.m_pending;
    other.m_executionContext = {};
    other.m_pending = {};
  }
  return *this;
}

uint64_t VulkanOffscreenTarget::ImageGeneration() const noexcept
{
  return m_image ? m_image->Generation() : 0;
}

bool VulkanOffscreenTarget::IsSupportedTransition(VkImageLayout oldLayout,
                                                  VkImageLayout newLayout) const noexcept
{
  BarrierIntent intent{};
  return GetBarrierIntent(oldLayout, newLayout, intent);
}

VulkanOffscreenTransitionStatus VulkanOffscreenTarget::BeginTransition(
    VkImageLayout newLayout, VulkanOffscreenTransaction& transaction) noexcept
{
  transaction = {};
  if (!m_image || !m_image->IsValid())
    return VulkanOffscreenTransitionStatus::INVALID_TARGET;
  if (m_executionContext != m_image->ExecutionContext() || m_completion == nullptr ||
      m_completion->ExecutionContext() != m_executionContext)
    return VulkanOffscreenTransitionStatus::INVALID_EXECUTION_DOMAIN;
  if (m_state != VulkanOffscreenTargetState::READY)
    return VulkanOffscreenTransitionStatus::INVALID_TARGET;

  const VkImageLayout oldLayout = m_image->Layout();
  BarrierIntent intent{};
  if (!GetBarrierIntent(oldLayout, newLayout, intent))
    return VulkanOffscreenTransitionStatus::TRANSITION_NOT_SUPPORTED;

  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_executionContext) != VulkanCommandBeginStatus::SUCCESS)
    return VulkanOffscreenTransitionStatus::COMMAND_BEGIN_FAILED;

  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = intent.srcAccess;
  barrier.dstAccessMask = intent.dstAccess;
  barrier.oldLayout = oldLayout;
  barrier.newLayout = newLayout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = m_image->Image();
  barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  barrier.subresourceRange.baseMipLevel = 0;
  barrier.subresourceRange.levelCount = 1;
  barrier.subresourceRange.baseArrayLayer = 0;
  barrier.subresourceRange.layerCount = 1;
  m_api.cmdPipelineBarrier(recording.commandBuffer, intent.srcStage, intent.dstStage, 0, 0,
                           nullptr, 0, nullptr, 1, &barrier);

  if (m_commandPool->End(recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
    return VulkanOffscreenTransitionStatus::COMMAND_END_FAILED;
  const auto submitStatus = m_commandPool->Submit(recording, m_executionContext, *m_completion);
  if (submitStatus != VulkanCommandSubmitStatus::SUCCESS)
  {
    if (submitStatus == VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED ||
        submitStatus == VulkanCommandSubmitStatus::DEVICE_LOST ||
        submitStatus == VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED)
      Contain();
    return VulkanOffscreenTransitionStatus::SUBMISSION_FAILED;
  }

  ++m_sequence;
  m_pending = {ImageGeneration(), m_sequence, oldLayout, newLayout, recording};
  transaction = m_pending;
  m_state = VulkanOffscreenTargetState::TRANSITION_PENDING;
  return VulkanOffscreenTransitionStatus::SUCCESS;
}

VulkanOffscreenPollStatus VulkanOffscreenTarget::Poll(
    const VulkanOffscreenTransaction& transaction) noexcept
{
  if (m_state != VulkanOffscreenTargetState::TRANSITION_PENDING)
    return VulkanOffscreenPollStatus::INVALID_TRANSACTION;
  if (transaction.targetGeneration != m_pending.targetGeneration ||
      transaction.sequence != m_pending.sequence || transaction.oldLayout != m_pending.oldLayout ||
      transaction.newLayout != m_pending.newLayout ||
      transaction.recording.slot != m_pending.recording.slot ||
      transaction.recording.commandBuffer != m_pending.recording.commandBuffer)
    return VulkanOffscreenPollStatus::INVALID_TRANSACTION;
  if (transaction.recording.executionContext != m_executionContext)
    return VulkanOffscreenPollStatus::WRONG_EXECUTION_DOMAIN;

  const auto status = m_commandPool->Poll(m_pending.recording, m_executionContext);
  if (status == VulkanCommandPollStatus::PENDING)
    return VulkanOffscreenPollStatus::PENDING;
  if (status == VulkanCommandPollStatus::COMPLETE)
  {
    if (!m_image || m_image->Generation() != m_pending.targetGeneration ||
        m_image->Layout() != m_pending.oldLayout)
    {
      Contain();
      return VulkanOffscreenPollStatus::CONTAINED;
    }
    m_image->CommitCompletedLayout(m_pending.oldLayout, m_pending.newLayout);
    m_pending = {};
    m_state = VulkanOffscreenTargetState::READY;
    return VulkanOffscreenPollStatus::COMPLETE;
  }
  Contain();
  return VulkanOffscreenPollStatus::CONTAINED;
}

void VulkanOffscreenTarget::Contain() noexcept
{
  if (m_image)
    m_image->AbandonForDeviceTeardown();
  m_state = VulkanOffscreenTargetState::CONTAINED;
}

} // namespace KODI::RENDERING::VULKAN
