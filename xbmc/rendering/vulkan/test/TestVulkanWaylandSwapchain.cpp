#include "rendering/vulkan/VulkanWaylandSwapchain.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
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
const VkSemaphore Sem0 = reinterpret_cast<VkSemaphore>(0x38);
const VkSemaphore Sem1 = reinterpret_cast<VkSemaphore>(0x39);
const VkSwapchainKHR OldSwapchain = reinterpret_cast<VkSwapchainKHR>(0x3a);
const VkFence Fence0 = reinterpret_cast<VkFence>(0x3b);
const VkFence Fence1 = reinterpret_cast<VkFence>(0x3c);
GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                         GraphicsPhysicalDeviceIdentity{4}, 8};
int destroySwapchainCalls{};
unsigned int createSwapchainCalls{};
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
VkResult queuePresentResult{VK_SUCCESS};
VkResult fenceStatusResult{VK_NOT_READY};
VkResult resetFenceResult{VK_SUCCESS};
VkResult releaseSwapchainImagesResult{VK_SUCCESS};
VkFence observedPresentFence{};
unsigned int fenceCreates{};
unsigned int fenceDestroys{};
unsigned int fenceResets{};
unsigned int releaseCalls{};
unsigned int queuePresentCalls{};
std::vector<std::string> presentOrder;

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice, const VkSwapchainCreateInfoKHR* info,
                                                const VkAllocationCallbacks*, VkSwapchainKHR* out)
{
  ++createSwapchainCalls;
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
VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue, const VkPresentInfoKHR* info)
{
  ++queuePresentCalls;
  presentOrder.emplace_back("queue-present");
  observedPresentFence = VK_NULL_HANDLE;
  if (info->pNext)
  {
    const auto* fenceInfo = static_cast<const VkSwapchainPresentFenceInfoKHR*>(info->pNext);
    if (fenceInfo->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR &&
        fenceInfo->swapchainCount == 1)
      observedPresentFence = fenceInfo->pFences[0];
  }
  return queuePresentResult;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice, const VkFenceCreateInfo*,
                                            const VkAllocationCallbacks*, VkFence* out)
{
  *out = fenceCreates++ % 2 == 0 ? Fence0 : Fence1;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*)
{
  ++fenceDestroys;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetFences(VkDevice, uint32_t, const VkFence*)
{
  ++fenceResets;
  return resetFenceResult;
}
VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence)
{
  return fenceStatusResult;
}
VKAPI_ATTR VkResult VKAPI_CALL ReleaseImages(VkDevice, const VkReleaseSwapchainImagesInfoKHR*)
{
  ++releaseCalls;
  return releaseSwapchainImagesResult;
}

VulkanWaylandSwapchainNativeApi NativeApi(bool withPresentFence = false)
{
  VulkanWaylandSwapchainNativeApi api{CreateSwapchain, DestroySwapchain, GetImages,
                                      CreateSemaphore, DestroySemaphore, Acquire,
                                      Present};
  if (withPresentFence)
  {
    api.createFence = CreateFence;
    api.destroyFence = DestroyFence;
    api.resetFences = ResetFences;
    api.getFenceStatus = GetFenceStatus;
    api.releaseSwapchainImages = ReleaseImages;
  }
  return api;
}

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
  ASSERT_EQ(swapchain.Create(Request(), {CreateSwapchain, DestroySwapchain, GetImages,
                                         CreateSemaphore, DestroySemaphore, Acquire,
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
  EXPECT_EQ(swapchain.ImageGeneration(1), 2U);
  VulkanWaylandAcquiredImage acquired;
  EXPECT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);
  EXPECT_EQ(acquired.index, 1U);
  EXPECT_EQ(acquired.swapchainGeneration, 5U);
  VulkanWaylandPresentOperation operation{};
  EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), acquired.index, Sem1, operation),
            VulkanWaylandPresentStatus::SUCCESS);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  EXPECT_EQ(operation.identity.executionContext, Identity);
  swapchain.Destroy();
  EXPECT_EQ(destroySwapchainCalls, 1);
}

TEST(TestVulkanWaylandSwapchain, PresentFenceIsExactReleaseEvidenceAndReusedOnlyAfterSignal)
{
  fenceCreates = fenceDestroys = fenceResets = 0;
  fenceStatusResult = VK_NOT_READY;
  resetFenceResult = VK_SUCCESS;
  queuePresentResult = VK_SUCCESS;
  auto request = Request();
  request.presentFenceEnabled = true;
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, NativeApi(true)), VulkanWaylandSwapchainStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), acquired.index, Sem1, operation),
            VulkanWaylandPresentStatus::SUCCESS);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  ASSERT_TRUE(operation.identity.IsValid());
  EXPECT_EQ(observedPresentFence, Fence1);
  EXPECT_EQ(swapchain.PollPresentRelease(operation.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  auto stale = operation.identity;
  ++stale.serial;
  EXPECT_EQ(swapchain.PollPresentRelease(stale),
            VulkanWaylandPresentReleaseStatus::STALE_OPERATION);
  fenceStatusResult = VK_SUCCESS;
  EXPECT_EQ(swapchain.PollPresentRelease(operation.identity),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(swapchain.ResetPresentFenceForReuse(operation.identity),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(fenceResets, 1U);
  EXPECT_EQ(fenceDestroys, 0U);
}

TEST(TestVulkanWaylandSwapchain, AcquiredImageReleaseDoesNotRequirePresentFenceTracking)
{
  auto request = Request();
  request.acquiredImageReleaseEnabled = true;
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, NativeApi(true)), VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_FALSE(swapchain.PresentFenceEnabled());

  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);
  EXPECT_EQ(swapchain.ReleaseAcquiredImage(acquired, true, true),
            VulkanWaylandAcquiredReleaseStatus::RELEASED);
}

TEST(TestVulkanWaylandSwapchain, PresentFenceTrackingDoesNotRequireImageReleaseProcedure)
{
  auto request = Request();
  request.presentFenceEnabled = true;
  auto api = NativeApi(true);
  api.releaseSwapchainImages = nullptr;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_TRUE(swapchain.PresentFenceEnabled());
  VulkanWaylandPresentOperation operation;
  EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), 0, Sem1, operation),
            VulkanWaylandPresentStatus::SUCCESS);
  EXPECT_TRUE(operation.releaseFenceRequired);
}

TEST(TestVulkanWaylandSwapchain, PresentResultSeparatesEnqueueFromStatus)
{
  struct Case
  {
    VkResult result;
    VulkanWaylandPresentStatus status;
    VulkanWaylandPresentEnqueueDisposition enqueue;
    bool releaseFenceRequired;
  };
  const Case cases[]{
      {VK_SUCCESS, VulkanWaylandPresentStatus::SUCCESS,
       VulkanWaylandPresentEnqueueDisposition::ENQUEUED, true},
      {VK_SUBOPTIMAL_KHR, VulkanWaylandPresentStatus::SUBOPTIMAL,
       VulkanWaylandPresentEnqueueDisposition::ENQUEUED, true},
      {VK_ERROR_OUT_OF_DATE_KHR, VulkanWaylandPresentStatus::OUT_OF_DATE,
       VulkanWaylandPresentEnqueueDisposition::ENQUEUED, true},
      {VK_ERROR_SURFACE_LOST_KHR, VulkanWaylandPresentStatus::SURFACE_LOST,
       VulkanWaylandPresentEnqueueDisposition::ENQUEUED, true},
      {VK_ERROR_OUT_OF_HOST_MEMORY, VulkanWaylandPresentStatus::OUT_OF_MEMORY,
       VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED, false},
      {VK_ERROR_DEVICE_LOST, VulkanWaylandPresentStatus::DEVICE_LOST,
       VulkanWaylandPresentEnqueueDisposition::UNKNOWN, true},
  };
  for (const auto& test : cases)
  {
    queuePresentResult = test.result;
    auto request = Request();
    request.presentFenceEnabled = true;
    VulkanWaylandSwapchain swapchain;
    ASSERT_EQ(swapchain.Create(request, NativeApi(true)), VulkanWaylandSwapchainStatus::SUCCESS);
    VulkanWaylandPresentOperation operation{};
    EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), 0, Sem1, operation),
              test.status);
    EXPECT_EQ(operation.result, test.result);
    EXPECT_EQ(operation.enqueue, test.enqueue);
    EXPECT_EQ(operation.releaseFenceRequired, test.releaseFenceRequired);
    EXPECT_EQ(operation.identity.IsValid(),
              test.enqueue != VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED);
  }
  queuePresentResult = VK_SUCCESS;
}

TEST(TestVulkanWaylandSwapchain, PrePresentHookRunsImmediatelyBeforeNativeSubmission)
{
  queuePresentCalls = 0;
  presentOrder.clear();
  auto request = Request();
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, NativeApi()), VulkanWaylandSwapchainStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);

  VulkanWaylandPresentOperation operation{};
  VulkanWaylandPresentOperationIdentity observedAttempt{};
  EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), acquired.index, Sem1, operation,
                              [&](const VulkanWaylandPresentOperationIdentity& attempt)
                              {
                                observedAttempt = attempt;
                                presentOrder.emplace_back("unset");
                                return true;
                              }),
            VulkanWaylandPresentStatus::SUCCESS);
  EXPECT_EQ(presentOrder, (std::vector<std::string>{"unset", "queue-present"}));
  EXPECT_EQ(queuePresentCalls, 1U);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  EXPECT_TRUE(observedAttempt.IsValid());
  EXPECT_EQ(observedAttempt, operation.identity);
}

TEST(TestVulkanWaylandSwapchain, FailedPrePresentHookPreventsNativeSubmission)
{
  queuePresentCalls = 0;
  presentOrder.clear();
  auto request = Request();
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, NativeApi()), VulkanWaylandSwapchainStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(swapchain.Acquire(0, VK_NULL_HANDLE, 0, acquired),
            VulkanWaylandAcquireStatus::ACQUIRED);

  VulkanWaylandPresentOperation operation{};
  VulkanWaylandPresentOperationIdentity observedAttempt{};
  EXPECT_EQ(swapchain.Present(reinterpret_cast<VkQueue>(0x41), acquired.index, Sem1, operation,
                              [&](const VulkanWaylandPresentOperationIdentity& attempt)
                              {
                                observedAttempt = attempt;
                                presentOrder.emplace_back("reservation-failed");
                                return false;
                              }),
            VulkanWaylandPresentStatus::FAILED);
  EXPECT_EQ(presentOrder, (std::vector<std::string>{"reservation-failed"}));
  EXPECT_EQ(queuePresentCalls, 0U);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED);
  EXPECT_TRUE(observedAttempt.IsValid());
  EXPECT_EQ(observedAttempt, operation.identity);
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
  ASSERT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages,
                                       CreateSemaphore, DestroySemaphore, Acquire,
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
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages,
                                       CreateSemaphore, DestroySemaphore, Acquire,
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
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages,
                                       CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::OPAQUE_COMPOSITE_UNSUPPORTED);
}

TEST(TestVulkanWaylandSwapchain, RejectsMissingTransferDestinationUsage)
{
  auto request = Request();
  request.capabilities.supportedUsageFlags = 0;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages,
                                       CreateSemaphore, DestroySemaphore, Acquire,
                                       Present}),
            VulkanWaylandSwapchainStatus::TRANSFER_DESTINATION_UNSUPPORTED);
}

TEST(TestVulkanWaylandSwapchain, PreservesNativeCreateFailureForRollbackDiagnostics)
{
  createSwapchainResult = VK_ERROR_OUT_OF_DATE_KHR;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(Request(), {CreateSwapchain, DestroySwapchain, GetImages,
                                         CreateSemaphore, DestroySemaphore, Acquire,
                                         Present}),
            VulkanWaylandSwapchainStatus::CREATE_FAILED);
  EXPECT_EQ(swapchain.LastCreateResult(), VK_ERROR_OUT_OF_DATE_KHR);
  EXPECT_FALSE(swapchain.IsValid());
  createSwapchainResult = VK_SUCCESS;
}

TEST(TestVulkanWaylandSwapchain, LinearFp16PreservesExactNativeStorageContract)
{
  auto request = Request();
  request.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  request.presentationContract.signal = VulkanWaylandPresentationSignal::SDR_LINEAR;
  request.presentationContract.channelDepth = 16;
  request.presentationContract.requireOpaqueComposite = true;
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, NativeApi()), VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_EQ(lastFormat, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(lastColorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(lastUsage, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  EXPECT_EQ(lastCompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
  EXPECT_EQ(swapchain.PresentationContract(), request.presentationContract);
  auto nonlinear = request;
  nonlinear.presentationContract.signal = VulkanWaylandPresentationSignal::SDR;
  VulkanWaylandSwapchain rejected;
  EXPECT_EQ(rejected.Create(nonlinear, NativeApi()), VulkanWaylandSwapchainStatus::INVALID_REQUEST);
}

namespace
{
const VkPhysicalDevice RenderablePhysicalDevice = reinterpret_cast<VkPhysicalDevice>(0x51);
unsigned int renderableFormatQueries{};
VkResult renderableFormatResult{VK_SUCCESS};
VkFormat expectedRenderableFormat{VK_FORMAT_R16G16B16A16_SFLOAT};
VkImageFormatProperties renderableFormatProperties{};

VKAPI_ATTR VkResult VKAPI_CALL QueryRenderableFormat(
    VkPhysicalDevice device, VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties* properties)
{
  ++renderableFormatQueries;
  EXPECT_EQ(device, RenderablePhysicalDevice);
  EXPECT_EQ(format, expectedRenderableFormat);
  EXPECT_EQ(type, VK_IMAGE_TYPE_2D);
  EXPECT_EQ(tiling, VK_IMAGE_TILING_OPTIMAL);
  EXPECT_EQ(usage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  EXPECT_EQ(flags, 0U);
  *properties = renderableFormatProperties;
  return renderableFormatResult;
}

VulkanWaylandSwapchainRequest RenderableRequest()
{
  auto request = Request();
  request.format = VK_FORMAT_R16G16B16A16_SFLOAT;
  request.presentationContract.signal = VulkanWaylandPresentationSignal::SDR_LINEAR;
  request.presentationContract.channelDepth = 16;
  request.presentationContract.requireOpaqueComposite = true;
  request.capabilities.supportedUsageFlags = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  request.physicalDevice = RenderablePhysicalDevice;
  request.preferRenderableLinearSdr = true;
  return request;
}

VulkanWaylandSwapchainNativeApi RenderableApi()
{
  renderableFormatQueries = 0;
  expectedRenderableFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
  renderableFormatResult = VK_SUCCESS;
  renderableFormatProperties = {};
  renderableFormatProperties.maxExtent = {4096, 4096, 1};
  renderableFormatProperties.maxMipLevels = 1;
  renderableFormatProperties.maxArrayLayers = 1;
  renderableFormatProperties.sampleCounts = VK_SAMPLE_COUNT_1_BIT;
  auto api = NativeApi();
  api.getImageFormatProperties = QueryRenderableFormat;
  return api;
}
} // namespace

TEST(TestVulkanWaylandSwapchain, F15RenderableLinearSdrCreatesExactUsageAndRetainsCopy)
{
  auto request = RenderableRequest();
  const auto api = RenderableApi();
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_EQ(renderableFormatQueries, 1U);
  EXPECT_EQ(lastUsage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  EXPECT_EQ(lastFormat, request.format);
  EXPECT_EQ(lastColorSpace, request.colorSpace);
  EXPECT_EQ(lastSharingMode, VK_SHARING_MODE_EXCLUSIVE);
  EXPECT_EQ(lastCompositeAlpha, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
  auto exact = request.presentationContract;
  exact.requiredImageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  EXPECT_EQ(swapchain.PresentationContract(), exact);
  EXPECT_TRUE(exact.IsValidFor(request.format, request.colorSpace));
  EXPECT_FALSE(swapchain.PresentationRepresentation());
  VulkanWaylandSwapchain moved(std::move(swapchain));
  EXPECT_EQ(moved.PresentationContract(), exact);
  EXPECT_FALSE(swapchain.IsValid());
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(moved.Acquire(0, VK_NULL_HANDLE, 0, acquired), VulkanWaylandAcquireStatus::ACQUIRED);
  EXPECT_EQ(acquired.swapchainGeneration, request.swapchainGeneration);
  EXPECT_EQ(acquired.imageGeneration, moved.ImageGeneration(acquired.index));
  EXPECT_EQ(moved.Image(acquired.index), Image1);
}

TEST(TestVulkanWaylandSwapchain, F15RenderablePreferenceFallsBackBeforeNativeCreate)
{
  for (unsigned int reason = 0; reason < 10; ++reason)
  {
    SCOPED_TRACE(reason);
    auto request = RenderableRequest();
    auto api = RenderableApi();
    switch (reason)
    {
      case 0: request.preferRenderableLinearSdr = false; break;
      case 1: request.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; break;
      case 2: request.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT; break;
      case 3: ++request.presentFamily; break;
      case 4: request.physicalDevice = VK_NULL_HANDLE; break;
      case 5: api.getImageFormatProperties = nullptr; break;
      case 6: renderableFormatResult = VK_ERROR_FORMAT_NOT_SUPPORTED; break;
      case 7: renderableFormatProperties.maxExtent.width = request.extent.width - 1; break;
      case 8: renderableFormatProperties.sampleCounts = VK_SAMPLE_COUNT_4_BIT; break;
      case 9: renderableFormatProperties.maxArrayLayers = 0; break;
    }
    const auto before = createSwapchainCalls;
    VulkanWaylandSwapchain swapchain;
    ASSERT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
    EXPECT_EQ(createSwapchainCalls, before + 1);
    EXPECT_EQ(renderableFormatQueries, reason >= 6 ? 1U : 0U);
    EXPECT_EQ(lastUsage, VULKAN_WAYLAND_COPY_IMAGE_USAGE);
    EXPECT_EQ(swapchain.PresentationContract(), request.presentationContract);
  }
}

TEST(TestVulkanWaylandSwapchain, F15RenderablePreferenceDoesNotChangePackedPqOrNonlinearSdr)
{
  auto request = Request();
  request.preferRenderableLinearSdr = true;
  request.physicalDevice = RenderablePhysicalDevice;
  request.capabilities.supportedUsageFlags = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  auto api = RenderableApi();
  {
    VulkanWaylandSwapchain sdr;
    ASSERT_EQ(sdr.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
    EXPECT_EQ(lastUsage, VULKAN_WAYLAND_COPY_IMAGE_USAGE);
    EXPECT_EQ(renderableFormatQueries, 0U);
  }
  request.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  request.presentationContract = PqContract();
  request.presentationRepresentation = PqRepresentation(request.extent);
  VulkanWaylandSwapchain pq;
  ASSERT_EQ(pq.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
  EXPECT_EQ(lastUsage, VULKAN_WAYLAND_COPY_IMAGE_USAGE);
  EXPECT_EQ(renderableFormatQueries, 0U);
  EXPECT_EQ(pq.PresentationContract(), request.presentationContract);
}

TEST(TestVulkanWaylandSwapchain, F15RenderableContractCannotBypassCapabilityProof)
{
  auto request = RenderableRequest();
  auto api = RenderableApi();
  request.presentationContract.requiredImageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  request.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
  const auto before = createSwapchainCalls;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::INVALID_REQUEST);
  EXPECT_EQ(createSwapchainCalls, before);
  EXPECT_FALSE(swapchain.IsValid());
  EXPECT_EQ(renderableFormatQueries, 0U);
  auto invalid = RenderableRequest();
  invalid.presentationContract.requiredImageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE |
      VK_IMAGE_USAGE_STORAGE_BIT;
  EXPECT_EQ(swapchain.Create(invalid, api), VulkanWaylandSwapchainStatus::INVALID_REQUEST);
  EXPECT_EQ(createSwapchainCalls, before);
}

TEST(TestVulkanWaylandSwapchain, F15RenderableNativeFailureDoesNotRetryRetiredPredecessor)
{
  const auto request = RenderableRequest();
  const auto api = RenderableApi();
  const auto before = createSwapchainCalls;
  createSwapchainResult = VK_ERROR_OUT_OF_DATE_KHR;
  VulkanWaylandSwapchain swapchain;
  EXPECT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::CREATE_FAILED);
  createSwapchainResult = VK_SUCCESS;
  EXPECT_EQ(createSwapchainCalls, before + 1);
  EXPECT_EQ(lastOldSwapchain, OldSwapchain);
  EXPECT_EQ(lastUsage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  EXPECT_EQ(swapchain.LastCreateResult(), VK_ERROR_OUT_OF_DATE_KHR);
  EXPECT_FALSE(swapchain.IsValid());
}

TEST(TestVulkanWaylandSwapchain, F15RenderableLinearHdrKeepsExactLogicalPqRepresentation)
{
  for (unsigned int scenario = 0; scenario < 5; ++scenario)
  {
    SCOPED_TRACE(scenario);
    auto request = RenderableRequest();
    request.preferRenderableLinearSdr = false;
    request.preferRenderableLinearHdr = true;
    request.acquiredImageReleaseEnabled = true;
    request.presentationContract = PqContract();
    request.presentationContract.signal = VulkanWaylandPresentationSignal::HDR_LINEAR;
    request.presentationContract.channelDepth = 16;
    request.presentationRepresentation = VulkanWaylandPresentationRepresentation{
        request.presentationContract, request.format, request.colorSpace, request.extent,
        VULKAN_WAYLAND_COPY_IMAGE_USAGE, ResolveVulkanWaylandSwapchainImageCount(request.capabilities),
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
    auto api = RenderableApi();
    api.releaseSwapchainImages = ReleaseImages;
    switch (scenario)
    {
      case 1: request.preferRenderableLinearHdr = false; break;
      case 2: request.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT; break;
      case 3: renderableFormatResult = VK_ERROR_FORMAT_NOT_SUPPORTED; break;
      case 4: request.acquiredImageReleaseEnabled = false; break;
    }
    VulkanWaylandSwapchain swapchain;
    ASSERT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
    auto exact = *request.presentationRepresentation;
    exact.imageUsage = scenario == 0 ? VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE
                                    : VULKAN_WAYLAND_COPY_IMAGE_USAGE;
    exact.signal.requiredImageUsage = exact.imageUsage;
    EXPECT_EQ(lastUsage, exact.imageUsage);
    EXPECT_EQ(renderableFormatQueries, scenario == 0 || scenario == 3 ? 1U : 0U);
    EXPECT_EQ(swapchain.PresentationContract(), exact.signal);
    ASSERT_TRUE(swapchain.PresentationRepresentation());
    EXPECT_EQ(*swapchain.PresentationRepresentation(), exact);
    EXPECT_TRUE(exact.IsValid());
  }
}

TEST(TestVulkanWaylandSwapchain, F15RenderablePackedPqRequiresNativeFullRangeAndCapabilities)
{
  for (unsigned int scenario = 0; scenario < 7; ++scenario)
  {
    SCOPED_TRACE(scenario);
    auto request = RenderableRequest();
    request.preferRenderableLinearSdr = false;
    request.preferRenderablePackedPq = true;
    request.acquiredImageReleaseEnabled = true;
    request.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    request.presentationContract = PqContract();
    auto api = RenderableApi();
    expectedRenderableFormat = request.format;
    api.releaseSwapchainImages = ReleaseImages;
    switch (scenario)
    {
      case 1: request.preferRenderablePackedPq = false; break;
      case 2: request.capabilities.supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT; break;
      case 3: renderableFormatResult = VK_ERROR_FORMAT_NOT_SUPPORTED; break;
      case 4: request.acquiredImageReleaseEnabled = false; break;
      case 5: request.presentationContract.range = KODI::VIDEO::OutputColorRange::LIMITED; break;
      case 6:
        request.presentationContract.wsiColorAuthority = VulkanWaylandWsiColorAuthority::GAMESCOPE_HDR10_PQ;
        request.colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
        break;
    }
    request.presentationRepresentation = VulkanWaylandPresentationRepresentation{
        request.presentationContract, request.format, request.colorSpace, request.extent,
        VULKAN_WAYLAND_COPY_IMAGE_USAGE, ResolveVulkanWaylandSwapchainImageCount(request.capabilities),
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
    VulkanWaylandSwapchain swapchain;
    ASSERT_EQ(swapchain.Create(request, api), VulkanWaylandSwapchainStatus::SUCCESS);
    auto exact = *request.presentationRepresentation;
    exact.imageUsage = scenario == 0 ? VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE
                                    : VULKAN_WAYLAND_COPY_IMAGE_USAGE;
    exact.signal.requiredImageUsage = exact.imageUsage;
    EXPECT_EQ(lastUsage, exact.imageUsage);
    EXPECT_EQ(renderableFormatQueries, scenario == 0 || scenario == 3 ? 1U : 0U);
    EXPECT_EQ(swapchain.PresentationContract(), exact.signal);
    ASSERT_TRUE(swapchain.PresentationRepresentation());
    EXPECT_EQ(*swapchain.PresentationRepresentation(), exact);
    EXPECT_TRUE(exact.IsValid());
    if (scenario >= 5)
    {
      exact.signal.requiredImageUsage = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
      EXPECT_FALSE(exact.signal.IsValidFor(request.format, request.colorSpace));
    }
  }
}
