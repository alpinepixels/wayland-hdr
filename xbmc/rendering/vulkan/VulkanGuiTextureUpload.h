#pragma once

#include "VulkanCommandPool.h"
#include "VulkanGuiTextureResource.h"
#include "VulkanImageLayout.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace KODI::RENDERING::VULKAN
{
struct VulkanGuiTextureUploadRequest
{
  GraphicsExecutionContextIdentity executionContext;
  VkPhysicalDevice physicalDevice{};
  VkDevice device{};
  VkExtent2D extent{};
  const uint8_t* pixels{};
  std::size_t pixelBytes{};
  std::size_t rowPitch{};
  VkDeviceSize nonCoherentAtomSize{1};
  VkFormat format{VK_FORMAT_R8G8B8A8_UNORM};
  // Optional ownership for a recovered CPU allocation, until the staging copy.
  std::shared_ptr<const uint8_t> recoveredPixels{};
};

enum class VulkanGuiTextureUploadState
{
  READY_TO_BEGIN,
  UPLOAD_PENDING,
  COMPLETE,
  CONTAINED,
};

enum class VulkanGuiTextureUploadStatus
{
  SUCCESS,
  INVALID_REQUEST,
  UNSUPPORTED_FORMAT,
  IMAGE_CREATION_FAILED,
  BUFFER_CREATION_FAILED,
  MEMORY_REQUIREMENTS_INVALID,
  NO_COMPATIBLE_MEMORY_TYPE,
  MEMORY_ALLOCATION_FAILED,
  MEMORY_BIND_FAILED,
  MAP_FAILED,
  FLUSH_FAILED,
  COMMAND_BEGIN_FAILED,
  COMMAND_RECORDING_FAILED,
  COMMAND_END_FAILED,
  SUBMISSION_FAILED,
  INVALID_TRANSACTION,
  PENDING,
  COMPLETE,
  CONTAINED,
};

struct VulkanGuiTextureUploadNativeApi
{
  VulkanOwnedImageNativeApi image;
  PFN_vkCreateBuffer createBuffer{vkCreateBuffer};
  PFN_vkDestroyBuffer destroyBuffer{vkDestroyBuffer};
  PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements{vkGetBufferMemoryRequirements};
  PFN_vkAllocateMemory allocateMemory{vkAllocateMemory};
  PFN_vkFreeMemory freeMemory{vkFreeMemory};
  PFN_vkBindBufferMemory bindBufferMemory{vkBindBufferMemory};
  PFN_vkMapMemory mapMemory{vkMapMemory};
  PFN_vkFlushMappedMemoryRanges flushMappedMemoryRanges{vkFlushMappedMemoryRanges};
  PFN_vkUnmapMemory unmapMemory{vkUnmapMemory};
  PFN_vkCmdCopyBufferToImage cmdCopyBufferToImage{vkCmdCopyBufferToImage};
  PFN_vkCmdPipelineBarrier cmdPipelineBarrier{vkCmdPipelineBarrier};
};

class VulkanGuiTextureUpload
{
public:
  VulkanGuiTextureUpload(const VulkanGuiTextureUploadRequest& request,
                         VulkanCommandPool& commandPool,
                         VulkanCompletionAuthority& completion,
                         VulkanGuiTextureUploadNativeApi api = {});
  ~VulkanGuiTextureUpload();

  VulkanGuiTextureUpload(const VulkanGuiTextureUpload&) = delete;
  VulkanGuiTextureUpload& operator=(const VulkanGuiTextureUpload&) = delete;
  VulkanGuiTextureUpload(VulkanGuiTextureUpload&&) = delete;
  VulkanGuiTextureUpload& operator=(VulkanGuiTextureUpload&&) = delete;

  [[nodiscard]] VulkanGuiTextureUploadStatus Initialize() noexcept;
  [[nodiscard]] VulkanGuiTextureUploadStatus Begin() noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanGuiTextureUploadStatus Poll() noexcept;
  [[nodiscard]] VulkanGuiTextureUploadState State() const noexcept { return m_state; }
  [[nodiscard]] uint64_t PendingRecordingIdentity() const noexcept
  {
    return m_pending.recording.instance.value;
  }
  [[nodiscard]] const VulkanGuiTextureResource* PublishedResource() const noexcept
  {
    return m_resource.get();
  }
  [[nodiscard]] std::unique_ptr<VulkanGuiTextureResource> TakePublishedResource() noexcept;
  [[nodiscard]] uint64_t GuiResourceGeneration() const noexcept { return m_guiGeneration; }
  [[nodiscard]] std::shared_ptr<VulkanOwnedImage> PendingImage() const noexcept
  {
    return m_state == VulkanGuiTextureUploadState::UPLOAD_PENDING ? m_image : nullptr;
  }
  [[nodiscard]] const VulkanGpuCompletionDependency& SubmittedDependency() const noexcept
  {
    return m_submittedDependency;
  }
  [[nodiscard]] uint32_t StagingMemoryType() const noexcept { return m_stagingMemoryType; }
  [[nodiscard]] VkMemoryPropertyFlags StagingMemoryProperties() const noexcept
  {
    return m_stagingMemoryProperties;
  }
  [[nodiscard]] VkDeviceSize FlushSize() const noexcept { return m_flushSize; }
  [[nodiscard]] VkBuffer StagingBuffer() const noexcept { return m_buffer; }

private:
  struct Transaction
  {
    VulkanCommandRecording recording;
    VkImageLayout oldLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout intermediateLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout newLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    uint64_t sequence{};
  };

  [[nodiscard]] VulkanGuiTextureUploadStatus BeginUpload() noexcept;
  [[nodiscard]] VulkanGuiTextureUploadStatus PollTransaction() noexcept;
  void Contain() noexcept;
  void ResetStaging(bool abandon) noexcept;

  VulkanGuiTextureUploadRequest m_request;
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VulkanGuiTextureUploadNativeApi m_api;
  VulkanCommandOrigin m_commandOrigin;
  std::shared_ptr<VulkanOwnedImage> m_image;
  VkBuffer m_buffer{};
  VkDeviceMemory m_memory{};
  VkDeviceSize m_allocationSize{};
  VkDeviceSize m_flushSize{};
  uint32_t m_stagingMemoryType{VK_MAX_MEMORY_TYPES};
  VkMemoryPropertyFlags m_stagingMemoryProperties{};
  uint64_t m_guiGeneration{};
  uint64_t m_sequence{};
  VulkanGuiTextureUploadState m_state{VulkanGuiTextureUploadState::CONTAINED};
  Transaction m_pending;
  VulkanGpuCompletionDependency m_submittedDependency;
  std::unique_ptr<VulkanGuiTextureResource> m_resource;
  bool m_workIssued{false};
};
} // namespace KODI::RENDERING::VULKAN
