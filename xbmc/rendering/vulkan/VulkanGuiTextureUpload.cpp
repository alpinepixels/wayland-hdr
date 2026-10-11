#include "VulkanGuiTextureUpload.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic<uint64_t> g_nextGuiGeneration{1};

uint64_t NextGeneration()
{
  const auto value = g_nextGuiGeneration.fetch_add(1, std::memory_order_relaxed);
  return value == 0 ? g_nextGuiGeneration.fetch_add(1, std::memory_order_relaxed) : value;
}

bool ValidRequest(const VulkanGuiTextureUploadRequest& request)
{
  if (!request.executionContext.IsValid() ||
      request.executionContext.backendType != GraphicsBackendType::VULKAN ||
      request.physicalDevice == VK_NULL_HANDLE || request.device == VK_NULL_HANDLE ||
      request.extent.width == 0 || request.extent.height == 0 || request.pixels == nullptr ||
      request.nonCoherentAtomSize == 0 || request.rowPitch < request.extent.width * 4)
    return false;
  if (request.extent.width > std::numeric_limits<std::size_t>::max() / 4 ||
      request.extent.height > std::numeric_limits<std::size_t>::max() / request.rowPitch)
    return false;
  return request.rowPitch * request.extent.height <= request.pixelBytes;
}

uint32_t SelectMemoryType(const VkPhysicalDeviceMemoryProperties& properties,
                          uint32_t bits,
                          VkMemoryPropertyFlags required,
                          VkMemoryPropertyFlags preferred,
                          VkMemoryPropertyFlags& selectedProperties)
{
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((bits & (uint32_t{1} << i)) &&
        (properties.memoryTypes[i].propertyFlags & required) == required &&
        (properties.memoryTypes[i].propertyFlags & preferred) == preferred)
    {
      selectedProperties = properties.memoryTypes[i].propertyFlags;
      return i;
    }
  }
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
  {
    if ((bits & (uint32_t{1} << i)) &&
        (properties.memoryTypes[i].propertyFlags & required) == required)
    {
      selectedProperties = properties.memoryTypes[i].propertyFlags;
      return i;
    }
  }
  return VK_MAX_MEMORY_TYPES;
}

VkDeviceSize AlignUp(VkDeviceSize value, VkDeviceSize alignment)
{
  const VkDeviceSize remainder = value % alignment;
  return remainder == 0 ? value : value + (alignment - remainder);
}
} // namespace

VulkanGuiTextureUpload::VulkanGuiTextureUpload(
    const VulkanGuiTextureUploadRequest& request,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanGuiTextureUploadNativeApi api)
  : m_request(request), m_commandPool(&commandPool), m_completion(&completion), m_api(api)
{
}

VulkanGuiTextureUpload::~VulkanGuiTextureUpload()
{
  if (m_state == VulkanGuiTextureUploadState::UPLOAD_PENDING)
    Contain();
  ResetStaging(m_workIssued);
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::Initialize() noexcept
{
  if (!ValidRequest(m_request) || m_request.extent.width > std::numeric_limits<uint32_t>::max() ||
      m_request.extent.height > std::numeric_limits<uint32_t>::max() ||
      m_request.rowPitch != static_cast<std::size_t>(m_request.extent.width) * 4 ||
      m_request.pixelBytes < m_request.rowPitch * m_request.extent.height ||
      m_commandPool == nullptr || m_completion == nullptr ||
      m_commandPool->Capacity() == 0 || m_completion->ExecutionContext() != m_request.executionContext ||
      m_api.createBuffer == nullptr || m_api.destroyBuffer == nullptr ||
      m_api.getBufferMemoryRequirements == nullptr || m_api.allocateMemory == nullptr ||
      m_api.freeMemory == nullptr || m_api.bindBufferMemory == nullptr || m_api.mapMemory == nullptr ||
      m_api.flushMappedMemoryRanges == nullptr || m_api.unmapMemory == nullptr ||
      m_api.cmdCopyBufferToImage == nullptr || m_api.cmdPipelineBarrier == nullptr)
    return VulkanGuiTextureUploadStatus::INVALID_REQUEST;

  VulkanOwnedImageRequest imageRequest{m_request.executionContext,
                                       VK_FORMAT_R8G8B8A8_UNORM,
                                       m_request.extent,
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
  auto image = CreateVulkanOwnedImage(m_api.image, m_request.physicalDevice, m_request.device,
                                      imageRequest);
  if (image.status != VulkanOwnedImageCreateStatus::SUCCESS)
    return VulkanGuiTextureUploadStatus::IMAGE_CREATION_FAILED;
  m_image = std::move(image.image);

  const auto bytes = static_cast<VkDeviceSize>(m_request.pixelBytes);
  VkBufferCreateInfo bufferInfo{};
  bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufferInfo.size = bytes;
  bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (m_api.createBuffer(m_request.device, &bufferInfo, nullptr, &m_buffer) != VK_SUCCESS)
    return VulkanGuiTextureUploadStatus::BUFFER_CREATION_FAILED;

  VkMemoryRequirements requirements{};
  m_api.getBufferMemoryRequirements(m_request.device, m_buffer, &requirements);
  if (requirements.size == 0 || requirements.memoryTypeBits == 0)
    return VulkanGuiTextureUploadStatus::MEMORY_REQUIREMENTS_INVALID;
  m_allocationSize = requirements.size;
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  m_api.image.getMemoryProperties(m_request.physicalDevice, &memoryProperties);
  m_stagingMemoryType = SelectMemoryType(memoryProperties, requirements.memoryTypeBits,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                         m_stagingMemoryProperties);
  if (m_stagingMemoryType == VK_MAX_MEMORY_TYPES)
    return VulkanGuiTextureUploadStatus::NO_COMPATIBLE_MEMORY_TYPE;

  VkMemoryAllocateInfo allocationInfo{};
  allocationInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocationInfo.allocationSize = requirements.size;
  allocationInfo.memoryTypeIndex = m_stagingMemoryType;
  if (m_api.allocateMemory(m_request.device, &allocationInfo, nullptr, &m_memory) != VK_SUCCESS)
    return VulkanGuiTextureUploadStatus::MEMORY_ALLOCATION_FAILED;
  if (m_api.bindBufferMemory(m_request.device, m_buffer, m_memory, 0) != VK_SUCCESS)
    return VulkanGuiTextureUploadStatus::MEMORY_BIND_FAILED;

  void* mapped{};
  if (m_api.mapMemory(m_request.device, m_memory, 0, bytes, 0, &mapped) != VK_SUCCESS || mapped == nullptr)
    return VulkanGuiTextureUploadStatus::MAP_FAILED;
  std::copy(m_request.pixels, m_request.pixels + m_request.pixelBytes,
            static_cast<uint8_t*>(mapped));
  if ((m_stagingMemoryProperties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
  {
    m_flushSize = AlignUp(bytes, m_request.nonCoherentAtomSize);
    if (m_flushSize > m_allocationSize)
      m_flushSize = m_allocationSize;
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = m_memory;
    range.offset = 0;
    range.size = m_flushSize;
    if (m_api.flushMappedMemoryRanges(m_request.device, 1, &range) != VK_SUCCESS)
    {
      m_api.unmapMemory(m_request.device, m_memory);
      return VulkanGuiTextureUploadStatus::FLUSH_FAILED;
    }
  }
  m_api.unmapMemory(m_request.device, m_memory);
  m_guiGeneration = NextGeneration();
  m_state = VulkanGuiTextureUploadState::READY_TO_BEGIN;
  return VulkanGuiTextureUploadStatus::SUCCESS;
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::Begin() noexcept
{
  if (m_state != VulkanGuiTextureUploadState::READY_TO_BEGIN || !m_image)
    return VulkanGuiTextureUploadStatus::INVALID_REQUEST;
  return BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::BeginTransition(VkImageLayout newLayout) noexcept
{
  VulkanImageLayoutBarrierIntent intent{};
  if (!GetVulkanImageLayoutBarrierIntent(m_image->Layout(), newLayout, intent))
    return VulkanGuiTextureUploadStatus::INVALID_REQUEST;
  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_request.executionContext, m_commandOrigin) !=
      VulkanCommandBeginStatus::SUCCESS)
    return VulkanGuiTextureUploadStatus::COMMAND_BEGIN_FAILED;
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = intent.srcAccess;
  barrier.dstAccessMask = intent.dstAccess;
  barrier.oldLayout = m_image->Layout();
  barrier.newLayout = newLayout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = m_image->Image();
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  m_api.cmdPipelineBarrier(recording.commandBuffer, intent.srcStage, intent.dstStage, 0, 0,
                           nullptr, 0, nullptr, 1, &barrier);
  if (m_commandPool->End(recording, m_request.executionContext) != VulkanCommandEndStatus::SUCCESS)
    return VulkanGuiTextureUploadStatus::COMMAND_END_FAILED;
  if (m_commandPool->Submit(recording, m_request.executionContext, *m_completion) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain();
    return VulkanGuiTextureUploadStatus::SUBMISSION_FAILED;
  }
  m_workIssued = true;
  m_pending = {recording, m_image->Layout(), newLayout, ++m_sequence};
  m_state = VulkanGuiTextureUploadState::UPLOAD_PENDING;
  return VulkanGuiTextureUploadStatus::SUCCESS;
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::BeginCopy() noexcept
{
  VulkanCommandRecording recording;
  if (m_commandPool->Begin(recording, m_request.executionContext, m_commandOrigin) !=
      VulkanCommandBeginStatus::SUCCESS)
    return VulkanGuiTextureUploadStatus::COMMAND_BEGIN_FAILED;
  VkBufferImageCopy region{};
  region.bufferOffset = 0;
  region.bufferRowLength = 0;
  region.bufferImageHeight = 0;
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageOffset = {0, 0, 0};
  region.imageExtent = {m_request.extent.width, m_request.extent.height, 1};
  m_api.cmdCopyBufferToImage(recording.commandBuffer, m_buffer, m_image->Image(),
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  if (m_commandPool->End(recording, m_request.executionContext) != VulkanCommandEndStatus::SUCCESS)
    return VulkanGuiTextureUploadStatus::COMMAND_END_FAILED;
  if (m_commandPool->Submit(recording, m_request.executionContext, *m_completion) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain();
    return VulkanGuiTextureUploadStatus::SUBMISSION_FAILED;
  }
  m_workIssued = true;
  m_pending = {recording, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ++m_sequence};
  return VulkanGuiTextureUploadStatus::SUCCESS;
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::PollTransaction() noexcept
{
  const auto status = m_commandPool->Poll(m_pending.recording, m_request.executionContext);
  if (status == VulkanCommandPollStatus::PENDING)
    return VulkanGuiTextureUploadStatus::PENDING;
  if (status != VulkanCommandPollStatus::COMPLETE)
  {
    Contain();
    return VulkanGuiTextureUploadStatus::CONTAINED;
  }
  if (!m_image || m_image->Layout() != m_pending.oldLayout)
  {
    Contain();
    return VulkanGuiTextureUploadStatus::CONTAINED;
  }
  m_image->CommitCompletedLayout(m_pending.oldLayout, m_pending.newLayout);
  m_pending = {};
  return VulkanGuiTextureUploadStatus::SUCCESS;
}

VulkanGuiTextureUploadStatus VulkanGuiTextureUpload::Poll() noexcept
{
  if (m_state != VulkanGuiTextureUploadState::UPLOAD_PENDING)
    return m_state == VulkanGuiTextureUploadState::COMPLETE
               ? VulkanGuiTextureUploadStatus::COMPLETE
               : VulkanGuiTextureUploadStatus::CONTAINED;
  const auto transitionStatus = PollTransaction();
  if (transitionStatus != VulkanGuiTextureUploadStatus::SUCCESS)
    return transitionStatus;

  if (m_image->Layout() == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && m_sequence == 1)
  {
    const auto copyStatus = BeginCopy();
    if (copyStatus != VulkanGuiTextureUploadStatus::SUCCESS)
      return copyStatus;
    return VulkanGuiTextureUploadStatus::PENDING;
  }
  if (m_image->Layout() == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
  {
    ResetStaging(false);
    const auto finalStatus = BeginTransition(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const auto status = finalStatus == VulkanGuiTextureUploadStatus::SUCCESS
                            ? VulkanGuiTextureUploadStatus::PENDING
                            : finalStatus;
    return status;
  }
  if (m_image->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
  {
    m_resource = std::unique_ptr<VulkanGuiTextureResource>(
        new VulkanGuiTextureResource(std::move(m_image), m_request.executionContext, m_guiGeneration));
    m_state = VulkanGuiTextureUploadState::COMPLETE;
    return VulkanGuiTextureUploadStatus::COMPLETE;
  }
  Contain();
  return VulkanGuiTextureUploadStatus::CONTAINED;
}

void VulkanGuiTextureUpload::Contain() noexcept
{
  if (m_image)
    m_image->AbandonForDeviceTeardown();
  m_state = VulkanGuiTextureUploadState::CONTAINED;
}

void VulkanGuiTextureUpload::ResetStaging(bool abandon) noexcept
{
  if (m_buffer == VK_NULL_HANDLE && m_memory == VK_NULL_HANDLE)
    return;
  if (abandon)
  {
    m_buffer = VK_NULL_HANDLE;
    m_memory = VK_NULL_HANDLE;
    return;
  }
  if (m_buffer != VK_NULL_HANDLE && m_api.destroyBuffer)
    m_api.destroyBuffer(m_request.device, m_buffer, nullptr);
  if (m_memory != VK_NULL_HANDLE && m_api.freeMemory)
    m_api.freeMemory(m_request.device, m_memory, nullptr);
  m_buffer = VK_NULL_HANDLE;
  m_memory = VK_NULL_HANDLE;
}

std::unique_ptr<VulkanGuiTextureResource> VulkanGuiTextureUpload::TakePublishedResource() noexcept
{
  if (m_state != VulkanGuiTextureUploadState::COMPLETE || !m_resource || !m_resource->IsValid())
    return {};
  return std::move(m_resource);
}
} // namespace KODI::RENDERING::VULKAN
