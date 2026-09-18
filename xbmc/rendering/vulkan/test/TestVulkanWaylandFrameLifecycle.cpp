#include "rendering/vulkan/VulkanWaylandFrameLifecycle.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x71);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x72);
const VkSwapchainKHR Swapchain = reinterpret_cast<VkSwapchainKHR>(0x73);
const VkImage Image0 = reinterpret_cast<VkImage>(0x74);
const VkImageView View0 = reinterpret_cast<VkImageView>(0x75);
const VkSemaphore AcquireSemaphore = reinterpret_cast<VkSemaphore>(0x76);
const VkSemaphore RenderSemaphore = reinterpret_cast<VkSemaphore>(0x77);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x78);
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{6}, 9};

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice, const VkSwapchainCreateInfoKHR*,
                                                const VkAllocationCallbacks*, VkSwapchainKHR* out)
{
  *out = Swapchain;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySwapchain(VkDevice, VkSwapchainKHR,
                                             const VkAllocationCallbacks*)
{
}
VKAPI_ATTR VkResult VKAPI_CALL GetImages(VkDevice, VkSwapchainKHR, uint32_t* count, VkImage* images)
{
  if (!images)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  images[0] = Image0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo*,
                                          const VkAllocationCallbacks*, VkImageView* out)
{
  *out = View0;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*, VkSemaphore* out)
{
  static bool first = true;
  *out = first ? AcquireSemaphore : RenderSemaphore;
  first = !first;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL Acquire(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence,
                                       uint32_t* index)
{
  *index = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue, const VkPresentInfoKHR*) { return VK_SUCCESS; }

VulkanWaylandSwapchain MakeSwapchain()
{
  VulkanWaylandSwapchain result;
  VulkanWaylandSwapchainRequest request;
  request.device = Device;
  request.surface = Surface;
  request.executionContext = Identity;
  request.swapchainGeneration = 3;
  request.surfaceGeneration = 4;
  request.extent = {64, 64};
  request.capabilities.minImageCount = 1;
  request.capabilities.currentExtent = {0xffffffffU, 0xffffffffU};
  request.capabilities.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  request.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  request.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  EXPECT_EQ(result.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                    DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                    Present}),
            VulkanWaylandSwapchainStatus::SUCCESS);
  return result;
}
} // namespace

TEST(TestVulkanWaylandFrameLifecycle, SameGenerationReacquisitionRetiresPresentedImage)
{
  auto swapchain = MakeSwapchain();
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 1;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENTED);
  VulkanWaylandAcquiredImage reacquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, reacquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENTED);
  EXPECT_EQ(lifecycle.RetireOnReacquisition(reacquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::ACQUIRED);
}

TEST(TestVulkanWaylandFrameLifecycle, DifferentGenerationCannotRetireOldImage)
{
  auto swapchain = MakeSwapchain();
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired{0, AcquireSemaphore, 99, 1};
  EXPECT_EQ(lifecycle.RetireOnReacquisition(acquired), VulkanWaylandFrameStatus::INVALID_STATE);
}
