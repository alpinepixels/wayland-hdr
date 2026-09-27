#pragma once

#include "VulkanPresentationState.h"
#include "VulkanWaylandPresentationFormat.h"
#include "VulkanWaylandSurfaceOwner.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
struct VulkanWaylandSwapchainRequest
{
  VkDevice device{};
  VkSurfaceKHR surface{};
  VkSwapchainKHR oldSwapchain{};
  GraphicsExecutionContextIdentity executionContext;
  uint64_t swapchainGeneration{};
  uint64_t surfaceGeneration{};
  VkFormat format{VK_FORMAT_B8G8R8A8_UNORM};
  VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_PASS_THROUGH_EXT};
  VkExtent2D extent{};
  VkSurfaceCapabilitiesKHR capabilities{};
  uint32_t graphicsFamily{};
  uint32_t presentFamily{};
  VkPresentModeKHR presentMode{VK_PRESENT_MODE_FIFO_KHR};
  VulkanWaylandPresentationFormatContract presentationContract;
  std::optional<VulkanWaylandPresentationRepresentation> presentationRepresentation;
};

[[nodiscard]] uint32_t ResolveVulkanWaylandSwapchainImageCount(
    const VkSurfaceCapabilitiesKHR& capabilities) noexcept;

struct VulkanWaylandSwapchainNativeApi
{
  PFN_vkCreateSwapchainKHR createSwapchain{vkCreateSwapchainKHR};
  PFN_vkDestroySwapchainKHR destroySwapchain{vkDestroySwapchainKHR};
  PFN_vkGetSwapchainImagesKHR getSwapchainImages{vkGetSwapchainImagesKHR};
  PFN_vkCreateImageView createImageView{vkCreateImageView};
  PFN_vkDestroyImageView destroyImageView{vkDestroyImageView};
  PFN_vkCreateSemaphore createSemaphore{vkCreateSemaphore};
  PFN_vkDestroySemaphore destroySemaphore{vkDestroySemaphore};
  PFN_vkAcquireNextImageKHR acquireNextImage{vkAcquireNextImageKHR};
  PFN_vkQueuePresentKHR queuePresent{vkQueuePresentKHR};
};

enum class VulkanWaylandSwapchainStatus
{
  SUCCESS,
  INVALID_REQUEST,
  UNSUPPORTED_FORMAT,
  INVALID_EXTENT,
  TRANSFER_DESTINATION_UNSUPPORTED,
  OPAQUE_COMPOSITE_UNSUPPORTED,
  CREATE_FAILED,
  IMAGE_QUERY_FAILED,
  IMAGE_VIEW_FAILED,
  SYNCHRONIZATION_FAILED,
};

enum class VulkanWaylandAcquireStatus
{
  ACQUIRED,
  NOT_READY,
  TIMEOUT,
  SUBOPTIMAL,
  OUT_OF_DATE,
  SURFACE_LOST,
  DEVICE_LOST,
  FAILED,
};

enum class VulkanWaylandPresentStatus
{
  SUCCESS,
  SUBOPTIMAL,
  OUT_OF_DATE,
  SURFACE_LOST,
  DEVICE_LOST,
  FAILED,
};

struct VulkanWaylandAcquiredImage
{
  uint32_t index{};
  VkSemaphore acquireSemaphore{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
};

class VulkanWaylandSwapchain final
{
public:
  VulkanWaylandSwapchain() = default;
  ~VulkanWaylandSwapchain();

  VulkanWaylandSwapchain(const VulkanWaylandSwapchain&) = delete;
  VulkanWaylandSwapchain& operator=(const VulkanWaylandSwapchain&) = delete;
  VulkanWaylandSwapchain(VulkanWaylandSwapchain&&) noexcept;
  VulkanWaylandSwapchain& operator=(VulkanWaylandSwapchain&&) noexcept;

  [[nodiscard]] VulkanWaylandSwapchainStatus Create(
      const VulkanWaylandSwapchainRequest& request,
      VulkanWaylandSwapchainNativeApi api = {}) noexcept;
  void Destroy() noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_swapchain != VK_NULL_HANDLE; }
  [[nodiscard]] VkDevice Device() const noexcept { return m_device; }
  [[nodiscard]] VkSwapchainKHR Swapchain() const noexcept { return m_swapchain; }
  [[nodiscard]] VkResult LastCreateResult() const noexcept { return m_lastCreateResult; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] VkColorSpaceKHR ColorSpace() const noexcept { return m_colorSpace; }
  [[nodiscard]] VkCompositeAlphaFlagBitsKHR CompositeAlpha() const noexcept
  {
    return m_compositeAlpha;
  }
  [[nodiscard]] const VulkanWaylandPresentationFormatContract& PresentationContract() const noexcept
  {
    return m_presentationContract;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentationRepresentation>&
  PresentationRepresentation() const noexcept
  {
    return m_presentationRepresentation;
  }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_swapchainGeneration; }
  [[nodiscard]] uint64_t SurfaceGeneration() const noexcept { return m_surfaceGeneration; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] std::size_t ImageCount() const noexcept { return m_images.size(); }
  [[nodiscard]] VkImage Image(uint32_t index) const noexcept;
  [[nodiscard]] VkImageView ImageView(uint32_t index) const noexcept;
  [[nodiscard]] uint64_t ImageGeneration(uint32_t index) const noexcept;
  [[nodiscard]] VkSemaphore AcquireSemaphore(uint32_t index) const noexcept;
  [[nodiscard]] VkSemaphore RenderFinishedSemaphore(uint32_t index) const noexcept;

  [[nodiscard]] VulkanWaylandAcquireStatus Acquire(
      uint32_t semaphoreIndex,
      VkFence fence,
      uint64_t timeout,
      VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandPresentStatus Present(
      VkQueue presentQueue,
      uint32_t imageIndex,
      VkSemaphore renderFinishedSemaphore) noexcept;

private:
  struct ImageRecord
  {
    VkImage image{};
    VkImageView view{};
    VkSemaphore acquireSemaphore{};
    VkSemaphore renderFinishedSemaphore{};
    uint64_t generation{};
  };

  VkDevice m_device{};
  VkSwapchainKHR m_swapchain{};
  VkResult m_lastCreateResult{VK_SUCCESS};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  VkColorSpaceKHR m_colorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};
  VkCompositeAlphaFlagBitsKHR m_compositeAlpha{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
  VkExtent2D m_extent{};
  uint64_t m_swapchainGeneration{};
  uint64_t m_surfaceGeneration{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanWaylandPresentationFormatContract m_presentationContract;
  std::optional<VulkanWaylandPresentationRepresentation> m_presentationRepresentation;
  VulkanWaylandSwapchainNativeApi m_api;
  std::vector<ImageRecord> m_images;
};
} // namespace KODI::RENDERING::VULKAN
