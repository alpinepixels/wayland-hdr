#pragma once

#include "VulkanPresentationState.h"
#include "rendering/vulkan/wayland/VulkanWaylandPresentationFormat.h"
#include "rendering/vulkan/wayland/VulkanWaylandSurfaceOwner.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
class VulkanLibplaceboBackend;
class VulkanLibplaceboWsiImage;
struct VulkanWaylandDirectWriteTarget;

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
  bool presentFenceEnabled{};
  bool acquiredImageReleaseEnabled{};
  bool hostObservableAcquire{};
  // An optional physical capability preference, not direct presentation authority.
  // Only the native linear SDR candidate may be upgraded before vkCreateSwapchainKHR.
  bool preferRenderableLinearSdr{};
  VkPhysicalDevice physicalDevice{};
  // Native linear HDR only; never changes the logical PQ colour contract.
  bool preferRenderableLinearHdr{};
  // Native full-range packed PQ only; never the Gamescope WSI route.
  bool preferRenderablePackedPq{};
};

[[nodiscard]] uint32_t ResolveVulkanWaylandSwapchainImageCount(
    const VkSurfaceCapabilitiesKHR& capabilities) noexcept;

struct VulkanWaylandSwapchainNativeApi
{
  PFN_vkCreateSwapchainKHR createSwapchain{vkCreateSwapchainKHR};
  PFN_vkDestroySwapchainKHR destroySwapchain{vkDestroySwapchainKHR};
  PFN_vkGetSwapchainImagesKHR getSwapchainImages{vkGetSwapchainImagesKHR};
  PFN_vkCreateSemaphore createSemaphore{vkCreateSemaphore};
  PFN_vkDestroySemaphore destroySemaphore{vkDestroySemaphore};
  PFN_vkAcquireNextImageKHR acquireNextImage{vkAcquireNextImageKHR};
  PFN_vkQueuePresentKHR queuePresent{vkQueuePresentKHR};
  PFN_vkCreateFence createFence{vkCreateFence};
  PFN_vkDestroyFence destroyFence{vkDestroyFence};
  PFN_vkResetFences resetFences{vkResetFences};
  PFN_vkGetFenceStatus getFenceStatus{vkGetFenceStatus};
  PFN_vkReleaseSwapchainImagesKHR releaseSwapchainImages{};
  PFN_vkWaitForFences waitForFences{vkWaitForFences};
  //! Optional: resolved only on a device that enabled VK_EXT_hdr_metadata.
  PFN_vkSetHdrMetadataEXT setHdrMetadata{};
  PFN_vkGetPhysicalDeviceImageFormatProperties getImageFormatProperties{
      vkGetPhysicalDeviceImageFormatProperties};
  PFN_vkCreateImageView createImageView{vkCreateImageView};
  PFN_vkDestroyImageView destroyImageView{vkDestroyImageView};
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
  OUT_OF_MEMORY,
  FAILED,
};

enum class VulkanWaylandPresentEnqueueDisposition
{
  NOT_ENQUEUED,
  ENQUEUED,
  UNKNOWN,
};

struct VulkanWaylandPresentOperationIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t surfaceGeneration{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
  uint64_t serial{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContext.IsValid() && surfaceGeneration != 0 && swapchainGeneration != 0 &&
           imageGeneration != 0 && serial != 0;
  }
  friend bool operator==(const VulkanWaylandPresentOperationIdentity&,
                         const VulkanWaylandPresentOperationIdentity&) = default;
};

struct VulkanWaylandPresentOperation
{
  VulkanWaylandPresentStatus status{VulkanWaylandPresentStatus::FAILED};
  VulkanWaylandPresentEnqueueDisposition enqueue{
      VulkanWaylandPresentEnqueueDisposition::UNKNOWN};
  VkResult result{VK_NOT_READY};
  VulkanWaylandPresentOperationIdentity identity;
  bool releaseFenceRequired{};
};

//! Owner-lifetime callbacks for a reserved native feedback identity. Unlike a per-call
//! pre-present hook, these survive an accepted asynchronous acquire. The platform owner
//! must capture only immutable transaction facts and its own lifetime, never caller locals.
struct VulkanWaylandNativeFeedbackOwner
{
  std::function<bool(const VulkanWaylandPresentOperationIdentity&, bool& feedbackCreated)> beginIssue;
  std::function<void(const VulkanWaylandPresentOperationIdentity&,
                     const VulkanWaylandPresentOperation&)> finishIssue;
  // Exact attempted native issue receipt, including feedback-less transport. Does not imply
  // feedback creation or physical presentation and does not replace finishIssue cleanup.
  std::function<void(const VulkanWaylandPresentOperationIdentity&,
                     const VulkanWaylandPresentOperation&)> finishAttempt;
};

enum class VulkanWaylandPresentReleaseStatus
{
  RELEASED,
  PENDING,
  UNSUPPORTED,
  STALE_OPERATION,
  QUERY_FAILED,
  RESET_FAILED,
};

struct VulkanWaylandAcquiredImage
{
  uint32_t index{};
  VkSemaphore acquireSemaphore{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
  VkFence acquireFence{};
  uint32_t acquireFenceIndex{};
  // One native acquire operation, distinct from the reusable image identity.
  uint64_t acquireSerial{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return swapchainGeneration != 0 &&
           imageGeneration != 0;
  }
  friend bool operator==(const VulkanWaylandAcquiredImage&,
                         const VulkanWaylandAcquiredImage&) = default;
};

enum class VulkanWaylandAcquiredReleaseStatus
{
  RELEASED,
  UNSUPPORTED,
  STALE_IMAGE,
  FAILED,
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
  [[nodiscard]] uint64_t ImageGeneration(uint32_t index) const noexcept;
  [[nodiscard]] VkSemaphore AcquireSemaphore(uint32_t index) const noexcept;
  [[nodiscard]] VkFence AcquireFence(uint32_t index) const noexcept;
  [[nodiscard]] VkSemaphore RenderFinishedSemaphore(uint32_t index) const noexcept;

  [[nodiscard]] VulkanWaylandAcquireStatus Acquire(
      uint32_t semaphoreIndex,
      VkFence fence,
      uint64_t timeout,
      VulkanWaylandAcquiredImage& acquired,
      uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Nonblocking readiness check for an image acquired with its exact fence.
  [[nodiscard]] VulkanWaylandAcquireStatus PollAcquireReady(
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  [[nodiscard]] VulkanWaylandPresentStatus Present(
      VkQueue presentQueue,
      uint32_t imageIndex,
      VkSemaphore renderFinishedSemaphore,
      VulkanWaylandPresentOperation& operation,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {}) noexcept;
  [[nodiscard]] VulkanWaylandPresentReleaseStatus PollPresentRelease(
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  //! Block only on the exact present fence identified by this operation.
  [[nodiscard]] VulkanWaylandPresentReleaseStatus WaitPresentRelease(
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  [[nodiscard]] VulkanWaylandPresentReleaseStatus ResetPresentFenceForReuse(
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  [[nodiscard]] VulkanWaylandAcquiredReleaseStatus ReleaseAcquiredImage(
      const VulkanWaylandAcquiredImage& acquired,
      bool acquireSemaphoreConsumed,
      bool renderFinishedSemaphoreConsumed) noexcept;
  // Cached wrappers belong to this generation. No GPU drain or polling here.
  [[nodiscard]] bool HasActiveDirectWrappers() const noexcept;
  // Permanent generation retirement only, after owner quiescence. Reap backend
  // host references before WSI destroys native images or return semaphores.
  [[nodiscard]] bool RetireDirectWrappers() noexcept;

  [[nodiscard]] bool PresentFenceEnabled() const noexcept { return m_presentFenceEnabled; }
  [[nodiscard]] bool AcquiredImageReleaseEnabled() const noexcept
  {
    return m_acquiredImageReleaseEnabled && m_api.releaseSwapchainImages != nullptr;
  }
  [[nodiscard]] bool HostObservableAcquireEnabled() const noexcept
  {
    return m_hostObservableAcquire;
  }

private:
  friend class VulkanWaylandFrameLifecycle;
  friend class VulkanLibplaceboBackend;
  [[nodiscard]] bool MatchesDirectReservation(const VulkanWaylandDirectWriteTarget& target) const noexcept;
  [[nodiscard]] bool SettleDirectWrapper(const VulkanWaylandAcquiredImage& acquired) noexcept;
  // One return timeline per exact native image, allocated only on direct admission.
  // The acquisition serial is the signal value; a reservation is never reused.
  [[nodiscard]] VkSemaphore ReserveDirectReturn(
      const VulkanWaylandAcquiredImage& acquired) noexcept;
  //! Called only after the frame lifecycle proves the exact acquired image is ready.
  [[nodiscard]] VkImageView ResolveNativeColorAttachment(uint32_t index) noexcept;
  struct ImageRecord
  {
    VkImage image{};
    VkImageView nativeColorAttachment{};
    VkSemaphore acquireSemaphore{};
    VkSemaphore renderFinishedSemaphore{};
    VkSemaphore directReturnSemaphore{};
    uint64_t directReturnSerial{};
    std::shared_ptr<VulkanLibplaceboWsiImage> directWrapper{};
    VkFence acquireFence{};
    VkFence presentFence{};
    uint64_t generation{};
    uint64_t presentSerial{};
    uint64_t acquireSerial{};
    bool acquireFencePending{};
    bool acquireFenceObserved{};
    bool presentFenceArmed{};
    bool presentReleaseObserved{};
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
  uint64_t m_nextPresentSerial{1};
  uint64_t m_nextAcquireSerial{1};
  bool m_presentFenceEnabled{};
  bool m_acquiredImageReleaseEnabled{};
  bool m_hostObservableAcquire{};
};
} // namespace KODI::RENDERING::VULKAN
