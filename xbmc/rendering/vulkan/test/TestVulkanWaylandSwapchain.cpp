#include "rendering/vulkan/VulkanWaylandSwapchain.h"

#include <gtest/gtest.h>

#include <vector>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x31);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x32);
const VkSwapchainKHR Swapchain = reinterpret_cast<VkSwapchainKHR>(0x33);
const VkImage Image0 = reinterpret_cast<VkImage>(0x34);
const VkImage Image1 = reinterpret_cast<VkImage>(0x35);
const VkImageView View0 = reinterpret_cast<VkImageView>(0x36);
const VkImageView View1 = reinterpret_cast<VkImageView>(0x37);
const VkSemaphore Sem0 = reinterpret_cast<VkSemaphore>(0x38);
const VkSemaphore Sem1 = reinterpret_cast<VkSemaphore>(0x39);
const VkSwapchainKHR OldSwapchain = reinterpret_cast<VkSwapchainKHR>(0x3a);
GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                         GraphicsPhysicalDeviceIdentity{4}, 8};
int destroySwapchainCalls{};
VkSwapchainKHR lastOldSwapchain{};
VkResult createSwapchainResult{VK_SUCCESS};
VkFormat lastFormat{VK_FORMAT_UNDEFINED};
VkColorSpaceKHR lastColorSpace{VK_COLOR_SPACE_MAX_ENUM_KHR};
VkExtent2D lastExtent{};
VkImageUsageFlags lastUsage{};
uint32_t lastImageCount{};
VkSharingMode lastSharingMode{VK_SHARING_MODE_EXCLUSIVE};
std::vector<uint32_t> lastQueueFamilies;
VkCompositeAlphaFlagBitsKHR lastCompositeAlpha{};
VkPresentModeKHR lastPresentMode{VK_PRESENT_MODE_MAX_ENUM_KHR};

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice, const VkSwapchainCreateInfoKHR* info,
                                                const VkAllocationCallbacks*, VkSwapchainKHR* out)
{
  lastOldSwapchain = info->oldSwapchain;
  lastFormat = info->imageFormat;
  lastColorSpace = info->imageColorSpace;
  lastExtent = info->imageExtent;
  lastUsage = info->imageUsage;
  lastImageCount = info->minImageCount;
  lastSharingMode = info->imageSharingMode;
  lastQueueFamilies.clear();
  if (info->queueFamilyIndexCount != 0)
    lastQueueFamilies.assign(info->pQueueFamilyIndices,
                             info->pQueueFamilyIndices + info->queueFamilyIndexCount);
  lastCompositeAlpha = info->compositeAlpha;
  lastPresentMode = info->presentMode;
  if (createSwapchainResult != VK_SUCCESS)
    return createSwapchainResult;
  *out = Swapchain;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySwapchain(VkDevice, VkSwapchainKHR,
                                             const VkAllocationCallbacks*)
{
  ++destroySwapchainCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL GetImages(VkDevice, VkSwapchainKHR, uint32_t* count, VkImage* images)
{
  if (!images)
  {
    *count = 2;
    return VK_SUCCESS;
  }
  images[0] = Image0;
  images[1] = Image1;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo* info,
                                          const VkAllocationCallbacks*, VkImageView* out)
{
  *out = info->image == Image0 ? View0 : View1;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*, VkSemaphore* out)
{
  static int next;
  *out = next++ % 2 == 0 ? Sem0 : Sem1;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore,
                                             const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL Acquire(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence,
                                       uint32_t* index)
{
  *index = 1;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue, const VkPresentInfoKHR*) { return VK_SUCCESS; }

VulkanWaylandPresentationFormatContract PqContract()
{
  VulkanWaylandPresentationFormatContract contract;
  contract.signal = VulkanWaylandPresentationSignal::PQ;
  contract.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  contract.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  contract.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  contract.range = KODI::VIDEO::OutputColorRange::FULL;
  contract.channelDepth = 10;
  contract.requiredImageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  contract.alphaOpaque = true;
  contract.requireOpaqueComposite = true;
  return contract;
}

VulkanWaylandPresentationRepresentation PqRepresentation(VkExtent2D extent = {1920, 1080})
{
  return {PqContract(), VK_FORMAT_A2B10G10R10_UNORM_PACK32,
          VK_COLOR_SPACE_PASS_THROUGH_EXT, extent, VK_IMAGE_USAGE_TRANSFER_DST_BIT, 2,
          VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
}
} // namespace

VulkanWaylandSwapchainRequest Request()
{
  VulkanWaylandSwapchainRequest request;
  request.device = Device;
  request.surface = Surface;
  request.oldSwapchain = OldSwapchain;
  request.executionContext = Identity;
  request.swapchainGeneration = 5;
  request.surfaceGeneration = 7;
  request.extent = {1920, 1080};
  request.capabilities.minImageCount = 1;
  request.capabilities.currentExtent = {1920, 1080};
  request.capabilities.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  request.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  request.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  return request;
}

TEST(TestVulkanWaylandSwapchain, CreatesExactGenerationOwnedImagesAndSemaphores)
{
  destroySwapchainCalls = 0;
  lastOldSwapchain = VK_NULL_HANDLE;
  createSwapchainResult = VK_SUCCESS;
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(Request(), {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                         DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                         Present}),
            VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_EQ(lastOldSwapchain, OldSwapchain);
  EXPECT_EQ(lastFormat, VK_FORMAT_B8G8R8A8_UNORM);
  EXPECT_EQ(lastColorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(lastExtent.width, 1920U);
  EXPECT_EQ(lastExtent.height, 1080U);
  EXPECT_EQ(lastUsage, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  EXPECT_EQ(lastImageCount, 2U);
  EXPECT_EQ(lastSharingMode, VK_SHARING_MODE_EXCLUSIVE);
  EXPECT_TRUE(lastQueueFamilies.empty());
  EXPECT_EQ(lastCompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
  EXPECT_EQ(lastPresentMode, VK_PRESENT_MODE_FIFO_KHR);
  EXPECT_EQ(swapchain.ImageCount(), 2U);
  EXPECT_EQ(swapchain.Image(1), Image1);
  EXPECT_EQ(swapchain.ImageView(1), View1);
  EXPECT_EQ(swapchain.ImageGeneration(1), 2U);
  VulkanWaylandAcquiredImage acquired;
  EXPECT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);
  EXPECT_EQ(acquired.index, 1U);
  EXPECT_EQ(acquired.swapchainGeneration, 5U);
  EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), acquired.index, Sem1),
            VulkanWaylandPresentStatus::SUCCESS);
  swapchain.Destroy();
  EXPECT_EQ(destroySwapchainCalls, 1);
}

TEST(TestVulkanWaylandSwapchain, CreatesExactPackedTenBitPqRepresentation)
{
  auto request = Request();
  request.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  request.presentationContract = PqContract();
  request.presentationRepresentation = PqRepresentation(request.extent);
  request.graphicsFamily = 2;
  request.presentFamily = 5;
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                       DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_EQ(lastFormat, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(lastColorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(lastUsage, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  EXPECT_EQ(lastSharingMode, VK_SHARING_MODE_CONCURRENT);
  EXPECT_EQ(lastQueueFamilies, (std::vector<uint32_t>{2, 5}));
  EXPECT_EQ(lastCompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
  EXPECT_EQ(swapchain.PresentationContract(), PqContract());
  ASSERT_TRUE(swapchain.PresentationRepresentation().has_value());
  EXPECT_EQ(*swapchain.PresentationRepresentation(), PqRepresentation(request.extent));
}

TEST(TestVulkanWaylandSwapchain, RejectsAlternatePackedFormatForPqContract)
{
  auto request = Request();
  request.format = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
  request.presentationContract = PqContract();
  request.presentationRepresentation = PqRepresentation(request.extent);
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                       DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::INVALID_REQUEST);
}

TEST(TestVulkanWaylandSwapchain, PqRequiresOpaqueCompositeAlpha)
{
  auto request = Request();
  request.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  request.presentationContract = PqContract();
  request.presentationRepresentation = PqRepresentation(request.extent);
  request.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                       DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::OPAQUE_COMPOSITE_UNSUPPORTED);
}

TEST(TestVulkanWaylandSwapchain, RejectsMissingTransferDestinationUsage)
{
  auto request = Request();
  request.capabilities.supportedUsageFlags = 0;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                       DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::TRANSFER_DESTINATION_UNSUPPORTED);
}

TEST(TestVulkanWaylandSwapchain, PreservesNativeCreateFailureForRollbackDiagnostics)
{
  createSwapchainResult = VK_ERROR_OUT_OF_DATE_KHR;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(Request(), {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                         DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                         Present}),
            VulkanWaylandSwapchainStatus::CREATE_FAILED);
  EXPECT_EQ(swapchain.LastCreateResult(), VK_ERROR_OUT_OF_DATE_KHR);
  EXPECT_FALSE(swapchain.IsValid());
  createSwapchainResult = VK_SUCCESS;
}
