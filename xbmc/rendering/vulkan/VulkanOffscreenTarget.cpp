#include "VulkanOffscreenTarget.h"

#include "VulkanImageLayout.h"
#include "VulkanLibplaceboBackend.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "utils/FlightRecorder.h"

#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{

namespace
{
template<typename Handle>
uint64_t HandleValue(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}

void TraceLayoutBarrier(VkCommandBuffer commandBuffer,
                        const VulkanOwnedImage& image,
                        const VulkanCommandOrigin& origin,
                        VkImageLayout oldLayout,
                        VkImageLayout newLayout,
                        VkPipelineStageFlags sourceStage,
                        VkPipelineStageFlags destinationStage) noexcept
{
  if (!KODI::UTILS::FlightRecorderProfileIsEnabled(KODI::UTILS::FlightRecorderProfile::FULL))
    return;
  const auto extent = image.Extent();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_RESOURCE, KODI::UTILS::FlightEvent::STATE, 0,
      static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::LAYOUT_BARRIER),
      {HandleValue(commandBuffer), image.Generation(), static_cast<uint64_t>(oldLayout),
       static_cast<uint64_t>(newLayout), extent.width, extent.height,
       static_cast<uint64_t>(image.Format()), image.Usage(), origin.ownerIdentity,
       origin.runtimeGeneration, image.ExecutionContext().contextGeneration,
       (static_cast<uint64_t>(sourceStage) << 32) | destinationStage});
}
} // namespace

VulkanOffscreenTarget::VulkanOffscreenTarget(
    std::unique_ptr<VulkanOwnedImage> image,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    GraphicsExecutionContextIdentity executionContext,
    VulkanOffscreenNativeApi api)
  : m_nativeImage(std::move(image)),
    m_image(m_nativeImage.get()),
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
  : m_nativeImage(std::move(other.m_nativeImage)),
    m_guiImage(std::move(other.m_guiImage)),
    m_image(std::exchange(other.m_image, nullptr)),
    m_commandPool(std::exchange(other.m_commandPool, nullptr)),
    m_completion(std::exchange(other.m_completion, nullptr)),
    m_executionContext(other.m_executionContext),
    m_commandOrigin(other.m_commandOrigin),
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
    m_nativeImage = std::move(other.m_nativeImage);
    m_guiImage = std::move(other.m_guiImage);
    m_image = std::exchange(other.m_image, nullptr);
    m_commandPool = std::exchange(other.m_commandPool, nullptr);
    m_completion = std::exchange(other.m_completion, nullptr);
    m_executionContext = other.m_executionContext;
    m_commandOrigin = other.m_commandOrigin;
    m_api = other.m_api;
    m_state = std::exchange(other.m_state, VulkanOffscreenTargetState::READY);
    m_sequence = std::exchange(other.m_sequence, 0);
    m_pending = other.m_pending;
    other.m_executionContext = {};
    other.m_pending = {};
  }
  return *this;
}

bool VulkanOffscreenTarget::RegisterLibplaceboGuiImage(VulkanLibplaceboBackend& backend,
                                                       bool allowNewRegistration) noexcept
{
  if (m_state != VulkanOffscreenTargetState::READY || !m_image || !m_image->IsValid() ||
      m_image->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      m_executionContext != backend.ExecutionContext())
    return false;

  const bool promote = !m_guiImage;
  if (promote)
  {
    if (!allowNewRegistration)
      return false;
    m_guiImage = VulkanLibplaceboGuiImage::Create(m_nativeImage);
    if (!m_guiImage)
      return false;
  }
  if (backend.RegisterGuiImage(m_guiImage, allowNewRegistration))
    return true;

  // On first registration failure, restore the original unique owner. The
  // allocation address never changes. Do not disturb an existing association
  // when registration with a different backend is refused.
  if (promote)
    m_nativeImage = VulkanLibplaceboGuiImage::TakeNativeImage(m_guiImage);
  return false;
}

bool VulkanOffscreenTarget::RegisterLibplaceboOutputImage(VulkanLibplaceboBackend& backend) noexcept
{
  if (m_state != VulkanOffscreenTargetState::READY || !m_image || !m_image->IsValid() ||
      m_executionContext != backend.ExecutionContext())
    return false;
  const bool promote = !m_guiImage;
  if (promote)
  {
    m_guiImage = VulkanLibplaceboGuiImage::CreateOutput(m_nativeImage);
    if (!m_guiImage)
      return false;
  }
  if (backend.RegisterOutputImage(
          m_guiImage, KODI::VIDEO::LIBPLACEBO::IsLibplaceboRenderTargetTextureCompatible))
    return true;
  if (promote)
    m_nativeImage = VulkanLibplaceboGuiImage::TakeNativeImage(m_guiImage);
  return false;
}

bool VulkanOffscreenTarget::PrepareForPermanentRetirement(
    const VulkanCompletionToken* completed, bool waitForFinalShutdown) noexcept
{
  if (m_state != VulkanOffscreenTargetState::READY || !m_image || !m_image->IsValid())
    return false;
  if (m_nativeImage)
    return m_nativeImage.get() == m_image;
  if (!m_guiImage)
    return false;

  // The GUI pool may already have transferred this allocation and discarded
  // its consumer records. Only the deferred owner's observed marker can now
  // reconcile the wrapper's outstanding accepted reads.
  if (completed &&
      (!m_completion || !completed->IsValid() ||
       completed->executionContext != m_completion->ExecutionContext() ||
       completed->queue != m_completion->QueueCoordinate() ||
       completed->semaphore != m_completion->Semaphore()))
    return false;
  if (m_guiImage->m_backend &&
      !m_guiImage->m_backend->PrepareGuiImageForPermanentRetirement(
          m_guiImage, completed, waitForFinalShutdown))
    return false;

  // Backend replacement may already have drained this wrapper. In either case,
  // move the allocation back under this exact target before the retirement item
  // is released. Extra shared owners keep the item retryable rather than letting
  // the native allocation outlive its target proof.
  auto native = VulkanLibplaceboGuiImage::TakeNativeImage(m_guiImage);
  if (!native)
    return false;
  m_nativeImage = std::move(native);
  m_image = m_nativeImage.get();
  return true;
}

uint64_t VulkanOffscreenTarget::ImageGeneration() const noexcept
{
  return m_image ? m_image->Generation() : 0;
}

bool VulkanOffscreenTarget::IsSupportedTransition(VkImageLayout oldLayout,
                                                  VkImageLayout newLayout) const noexcept
{
  VulkanImageLayoutBarrierIntent intent{};
  return GetVulkanImageLayoutBarrierIntent(oldLayout, newLayout, intent);
}

bool VulkanOffscreenTarget::RecordLayoutBarrier(VkCommandBuffer commandBuffer,
                                                VkImageLayout oldLayout,
                                                VkImageLayout newLayout) noexcept
{
  if (!m_image || !m_image->IsValid() || m_state != VulkanOffscreenTargetState::READY ||
      commandBuffer == VK_NULL_HANDLE ||
      (m_image->Layout() != oldLayout &&
       !(oldLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
         (m_image->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
          m_image->Layout() == VK_IMAGE_LAYOUT_UNDEFINED)) &&
       !(oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
         m_image->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) &&
       !(oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
       (m_image->Layout() == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
          m_image->Layout() == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))) ||
      m_api.cmdPipelineBarrier == nullptr)
  {
    return false;
  }
  VulkanImageLayoutBarrierIntent intent{};
  if (!GetVulkanImageLayoutBarrierIntent(oldLayout, newLayout, intent))
    return false;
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
  TraceLayoutBarrier(commandBuffer, *m_image, m_commandOrigin, oldLayout, newLayout,
                     intent.srcStage, intent.dstStage);
  m_api.cmdPipelineBarrier(commandBuffer, intent.srcStage, intent.dstStage, 0, 0, nullptr, 0,
                           nullptr, 1, &barrier);
  return true;
}

bool VulkanOffscreenTarget::RecordQueuedLayoutBarrier(VkCommandBuffer commandBuffer,
                                                       VkImageLayout oldLayout,
                                                       VkImageLayout newLayout) noexcept
{
  if (!m_image || !m_image->IsValid() || m_state != VulkanOffscreenTargetState::READY ||
      commandBuffer == VK_NULL_HANDLE || m_api.cmdPipelineBarrier == nullptr)
    return false;
  VulkanImageLayoutBarrierIntent intent{};
  if (!GetVulkanImageLayoutBarrierIntent(oldLayout, newLayout, intent))
    return false;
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
  TraceLayoutBarrier(commandBuffer, *m_image, m_commandOrigin, oldLayout, newLayout,
                     intent.srcStage, intent.dstStage);
  m_api.cmdPipelineBarrier(commandBuffer, intent.srcStage, intent.dstStage, 0, 0, nullptr, 0,
                           nullptr, 1, &barrier);
  return true;
}

bool VulkanOffscreenTarget::CommitRecordedLayout(VkImageLayout expectedOld,
                                                 VkImageLayout newLayout) noexcept
{
  if (!m_image || !m_image->IsValid() || m_state != VulkanOffscreenTargetState::READY ||
      m_image->Layout() != expectedOld)
    return false;
  m_image->CommitCompletedLayout(expectedOld, newLayout);
  return m_image->Layout() == newLayout;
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
  VulkanImageLayoutBarrierIntent intent{};
  if (!GetVulkanImageLayoutBarrierIntent(oldLayout, newLayout, intent))
    return VulkanOffscreenTransitionStatus::TRANSITION_NOT_SUPPORTED;

  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_executionContext, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::OFFSCREEN_TARGET) !=
      VulkanCommandBeginStatus::SUCCESS)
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
  VulkanOffscreenPollStatus failureStatus{};
  if (!ValidatePendingTransaction(transaction, failureStatus))
    return failureStatus;
  return ApplyCompletion(m_commandPool->Poll(m_pending.recording, m_executionContext));
}

VulkanOffscreenWaitStatus VulkanOffscreenTarget::Wait(
    const VulkanOffscreenTransaction& transaction, uint64_t timeoutNanoseconds) noexcept
{
  VulkanOffscreenPollStatus failureStatus{};
  if (!ValidatePendingTransaction(transaction, failureStatus))
    return failureStatus == VulkanOffscreenPollStatus::WRONG_EXECUTION_DOMAIN
               ? VulkanOffscreenWaitStatus::WRONG_EXECUTION_DOMAIN
               : VulkanOffscreenWaitStatus::INVALID_TRANSACTION;

  const auto commandStatus =
      m_commandPool->Wait(m_pending.recording, m_executionContext, timeoutNanoseconds);
  const auto finalizationStatus = ApplyCompletion(commandStatus);
  if (finalizationStatus == VulkanOffscreenPollStatus::PENDING)
    return VulkanOffscreenWaitStatus::PENDING;
  if (finalizationStatus == VulkanOffscreenPollStatus::COMPLETE)
    return VulkanOffscreenWaitStatus::COMPLETE;
  if (commandStatus == VulkanCommandPollStatus::DEVICE_LOST)
    return VulkanOffscreenWaitStatus::DEVICE_LOST;
  if (commandStatus == VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN)
    return VulkanOffscreenWaitStatus::WRONG_EXECUTION_DOMAIN;
  if (commandStatus == VulkanCommandPollStatus::WAIT_FAILED)
    return VulkanOffscreenWaitStatus::WAIT_FAILED;
  return VulkanOffscreenWaitStatus::CONTAINED;
}

bool VulkanOffscreenTarget::ValidatePendingTransaction(
    const VulkanOffscreenTransaction& transaction,
    VulkanOffscreenPollStatus& failureStatus) const noexcept
{
  if (m_state != VulkanOffscreenTargetState::TRANSITION_PENDING ||
      transaction.targetGeneration != m_pending.targetGeneration ||
      transaction.sequence != m_pending.sequence || transaction.oldLayout != m_pending.oldLayout ||
      transaction.newLayout != m_pending.newLayout ||
      transaction.recording.slot != m_pending.recording.slot ||
      transaction.recording.commandBuffer != m_pending.recording.commandBuffer)
  {
    failureStatus = VulkanOffscreenPollStatus::INVALID_TRANSACTION;
    return false;
  }
  if (transaction.recording.executionContext != m_executionContext)
  {
    failureStatus = VulkanOffscreenPollStatus::WRONG_EXECUTION_DOMAIN;
    return false;
  }
  return true;
}

VulkanOffscreenPollStatus VulkanOffscreenTarget::ApplyCompletion(
    VulkanCommandPollStatus status) noexcept
{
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

void VulkanOffscreenTarget::AbandonForDeviceTeardown() noexcept
{
  Contain();
}

} // namespace KODI::RENDERING::VULKAN
