#pragma once

#include "rendering/GraphicsExecutionContext.h"

#include <cstdint>
#include <memory>

#include <vulkan/vulkan.h>

namespace KODI::RENDERING::VULKAN
{
class VulkanLibplaceboBackendTestAccess;
class VulkanOffscreenDraw;
class VulkanGuiTextureUpload;
class VulkanGuiTextureResource;
class VulkanGuiTexturePendingBinding;
class VulkanGuiOffscreenDraw;
class VulkanGuiFrameExecutor;
class VulkanCompositionTargetPool;
class VulkanOutputTarget;
class CVulkanLibplaceboRenderTargetPhysicalResource;
class VulkanLibplaceboBackend;

struct VulkanOwnedImageRequest
{
  GraphicsExecutionContextIdentity executionContext;
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageUsageFlags usage{};
};

enum class VulkanOwnedImageCreateStatus
{
  SUCCESS,
  INVALID_EXECUTION_DOMAIN,
  INVALID_REQUEST,
  FORMAT_NOT_SUPPORTED,
  EXTENT_NOT_SUPPORTED,
  SAMPLE_COUNT_NOT_SUPPORTED,
  IMAGE_FORMAT_QUERY_FAILED,
  IMAGE_CREATION_FAILED,
  INVALID_MEMORY_REQUIREMENTS,
  NO_COMPATIBLE_MEMORY_TYPE,
  MEMORY_ALLOCATION_FAILED,
  MEMORY_BIND_FAILED,
  IMAGE_VIEW_CREATION_FAILED,
};

struct VulkanOwnedImageNativeApi
{
  PFN_vkGetPhysicalDeviceImageFormatProperties getImageFormatProperties{
      vkGetPhysicalDeviceImageFormatProperties};
  PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties{vkGetPhysicalDeviceMemoryProperties};
  PFN_vkCreateImage createImage{vkCreateImage};
  PFN_vkDestroyImage destroyImage{vkDestroyImage};
  PFN_vkGetImageMemoryRequirements getImageMemoryRequirements{vkGetImageMemoryRequirements};
  PFN_vkAllocateMemory allocateMemory{vkAllocateMemory};
  PFN_vkFreeMemory freeMemory{vkFreeMemory};
  PFN_vkBindImageMemory bindImageMemory{vkBindImageMemory};
  PFN_vkCreateImageView createImageView{vkCreateImageView};
  PFN_vkDestroyImageView destroyImageView{vkDestroyImageView};
};

struct VulkanOwnedImageResult;

class VulkanOwnedImage
{
public:
  VulkanOwnedImage() = default;
  ~VulkanOwnedImage();

  VulkanOwnedImage(const VulkanOwnedImage&) = delete;
  VulkanOwnedImage& operator=(const VulkanOwnedImage&) = delete;
  VulkanOwnedImage(VulkanOwnedImage&& other) noexcept;
  VulkanOwnedImage& operator=(VulkanOwnedImage&& other) noexcept;

  [[nodiscard]] VkDeviceSize AllocationBytes() const noexcept { return m_allocationBytes; }
  [[nodiscard]] VkImage Image() const noexcept { return m_image; }
  [[nodiscard]] VkDeviceMemory Memory() const noexcept { return m_memory; }
  [[nodiscard]] VkImageView View() const noexcept { return m_view; }
  [[nodiscard]] VkDevice Device() const noexcept { return m_device; }
  [[nodiscard]] VkPhysicalDevice PhysicalDevice() const noexcept { return m_physicalDevice; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VkImageUsageFlags Usage() const noexcept { return m_usage; }
  [[nodiscard]] VkImageLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_image != VK_NULL_HANDLE && m_memory != VK_NULL_HANDLE &&
           m_view != VK_NULL_HANDLE && m_generation != 0 && m_executionContext.IsValid();
  }

private:
  friend class VulkanGuiTargetPool;
  friend class VulkanOffscreenTarget;
  friend class VulkanLibplaceboBackendTestAccess;
  friend class VulkanOffscreenDraw;
  friend class VulkanGuiTextureUpload;
  friend class VulkanGuiTextureResource;
  friend class VulkanGuiTexturePendingBinding;
  friend class VulkanGuiOffscreenDraw;
  friend class VulkanGuiFrameExecutor;
  friend class VulkanCompositionTargetPool;
  friend class VulkanOutputTarget;
  friend class CVulkanLibplaceboRenderTargetPhysicalResource;
  friend class VulkanLibplaceboBackend;
  friend struct VulkanOwnedImageResult;
  friend VulkanOwnedImageResult CreateVulkanOwnedImage(
      const VulkanOwnedImageNativeApi&, VkPhysicalDevice, VkDevice,
      const VulkanOwnedImageRequest&);
  VulkanOwnedImage(VkPhysicalDevice physicalDevice,
                   VkDevice device,
                   GraphicsExecutionContextIdentity executionContext,
                   uint64_t generation,
                   VkFormat format,
                   VkExtent2D extent,
                   VkImageUsageFlags usage,
                   VkImage image,
                   VkDeviceMemory memory,
                   VkImageView view,
                   VkDeviceSize allocationBytes,
                   VulkanOwnedImageNativeApi api) noexcept;
  void Reset() noexcept;
  void CommitCompletedLayout(VkImageLayout expectedOld, VkImageLayout newLayout) noexcept;
  void AbandonForDeviceTeardown() noexcept;

  VkPhysicalDevice m_physicalDevice{};
  VkDevice m_device{};
  GraphicsExecutionContextIdentity m_executionContext;
  uint64_t m_generation{};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  VkExtent2D m_extent{};
  VkImageUsageFlags m_usage{};
  VkImageLayout m_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImage m_image{};
  VkDeviceMemory m_memory{};
  VkImageView m_view{};
  VkDeviceSize m_allocationBytes{};
  VulkanOwnedImageNativeApi m_api;
};

struct VulkanOwnedImageResult
{
  VulkanOwnedImageCreateStatus status{VulkanOwnedImageCreateStatus::INVALID_REQUEST};
  VkResult nativeResult{VK_SUCCESS};
  std::unique_ptr<VulkanOwnedImage> image;
};

[[nodiscard]] VulkanOwnedImageResult CreateVulkanOwnedImage(
    const VulkanOwnedImageNativeApi& api,
    VkPhysicalDevice physicalDevice,
    VkDevice device,
    const VulkanOwnedImageRequest& request);

} // namespace KODI::RENDERING::VULKAN
