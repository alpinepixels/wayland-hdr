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
const VkFence PresentFence = reinterpret_cast<VkFence>(0x7a);
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{6}, 9};
VkResult presentFenceStatus{VK_NOT_READY};
unsigned int releaseImageCalls{};
unsigned int acquireImageCalls{};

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
  ++acquireImageCalls;
  *index = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue, const VkPresentInfoKHR*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice, const VkFenceCreateInfo*,
                                            const VkAllocationCallbacks*, VkFence* out)
{
  *out = PresentFence;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL ResetFence(VkDevice, uint32_t, const VkFence*)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence)
{
  return presentFenceStatus;
}
VKAPI_ATTR VkResult VKAPI_CALL ReleaseImages(VkDevice, const VkReleaseSwapchainImagesInfoKHR*)
{
  ++releaseImageCalls;
  return VK_SUCCESS;
}

VulkanWaylandSwapchain MakeSwapchain(uint64_t generation = 3, bool presentFence = false)
{
  VulkanWaylandSwapchain result;
  VulkanWaylandSwapchainRequest request;
  request.device = Device;
  request.surface = Surface;
  request.executionContext = Identity;
  request.swapchainGeneration = generation;
  request.surfaceGeneration = 4;
  request.extent = {64, 64};
  request.capabilities.minImageCount = 1;
  request.capabilities.currentExtent = {0xffffffffU, 0xffffffffU};
  request.capabilities.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  request.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  request.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  request.presentFenceEnabled = presentFence;
  request.acquiredImageReleaseEnabled = presentFence;
  VulkanWaylandSwapchainNativeApi api{CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                      DestroyView, CreateSemaphore, DestroySemaphore, Acquire,
                                      Present};
  if (presentFence)
  {
    api.createFence = CreateFence;
    api.destroyFence = DestroyFence;
    api.resetFences = ResetFence;
    api.getFenceStatus = GetFenceStatus;
    api.releaseSwapchainImages = ReleaseImages;
  }
  EXPECT_EQ(result.Create(request, api),
            VulkanWaylandSwapchainStatus::SUCCESS);
  return result;
}

TEST(TestVulkanWaylandFrameLifecycle,
     ExactPresentReleaseAllowsDestructiveRetirementWithoutFabricatingFree)
{
  presentFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(31, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x7b);
  token.timelineValue = 31;
  token.presentationGeneration = 31;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(operation.identity.IsValid());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_NE(lifecycle.State(0), VulkanWaylandImageState::FREE);

  presentFenceStatus = VK_SUCCESS;
  EXPECT_TRUE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED)
      << "present-release evidence must not fabricate the ordinary reusable FREE state";
}

TEST(TestVulkanWaylandFrameLifecycle,
     PresentationWithoutMaintenance1WorksButCannotDestructivelyRetireQueuedImage)
{
  auto swapchain = MakeSwapchain(30, false);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x7b);
  token.timelineValue = 30;
  token.presentationGeneration = 30;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  EXPECT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  EXPECT_FALSE(operation.releaseFenceRequired);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
}

TEST(TestVulkanWaylandFrameLifecycle,
     PendingPresentReleaseResumesExactAlreadyAcquiredImageWithoutSecondAcquire)
{
  acquireImageCalls = 0;
  presentFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(311, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x7b);
  token.timelineValue = 311;
  token.presentationGeneration = 311;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(first, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, first, operation),
            VulkanWaylandFrameStatus::SUCCESS);

  VulkanWaylandAcquiredImage reacquired;
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, reacquired),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  EXPECT_EQ(lifecycle.State(first.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(reacquired.index, first.index);
  EXPECT_EQ(reacquired.swapchainGeneration, first.swapchainGeneration);
  EXPECT_EQ(reacquired.imageGeneration, first.imageGeneration);
  ASSERT_EQ(acquireImageCalls, 2U);

  VulkanWaylandAcquiredImage retry;
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, retry),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  EXPECT_EQ(retry.index, reacquired.index);
  EXPECT_EQ(retry.acquireSemaphore, reacquired.acquireSemaphore);
  EXPECT_EQ(acquireImageCalls, 2U)
      << "a fence-pending held acquire must not trigger another native image acquisition";

  presentFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.PollAcquiredPresentRelease(swapchain, retry),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(first.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(acquireImageCalls, 2U);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain))
      << "the image remains application-acquired until its submit/release lifecycle completes";
}

TEST(TestVulkanWaylandFrameLifecycle, UnsubmittedAcquireCannotBeReleasedWithoutAcquireSignalProof)
{
  releaseImageCalls = 0;
  auto swapchain = MakeSwapchain(32, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired),
            VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED);
  EXPECT_EQ(releaseImageCalls, 0U);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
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
  token.presentationGeneration = 3;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  VulkanWaylandAcquiredImage reacquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, reacquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(lifecycle.RetireOnReacquisition(reacquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::ACQUIRED);
}

TEST(TestVulkanWaylandFrameLifecycle, DifferentGenerationCannotRetireOldImage)
{
  auto swapchain = MakeSwapchain();
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired{0, AcquireSemaphore, 99, 1};
  EXPECT_EQ(lifecycle.RetireOnReacquisition(acquired), VulkanWaylandFrameStatus::STALE_GENERATION);
}

TEST(TestVulkanWaylandFrameLifecycle, SameImageIndexAcrossGenerationsIsNotTheSameImage)
{
  auto predecessor = MakeSwapchain(7);
  auto successor = MakeSwapchain(8);
  VulkanWaylandFrameLifecycle predecessorLifecycle(predecessor);
  VulkanWaylandFrameLifecycle successorLifecycle(successor);
  VulkanWaylandAcquiredImage oldImage;
  ASSERT_EQ(predecessorLifecycle.Acquire(predecessor, 0, 0, oldImage),
            VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken oldToken;
  oldToken.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  oldToken.timelineValue = 12;
  oldToken.presentationGeneration = 7;
  oldToken.queue = {0, 0};
  oldToken.executionContext = Identity;
  ASSERT_EQ(predecessorLifecycle.MarkSubmitted(oldImage, oldToken),
            VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation oldOperation{};
  ASSERT_EQ(predecessorLifecycle.Present(predecessor, authority, {0, 0}, oldImage, oldOperation),
            VulkanWaylandFrameStatus::SUCCESS);

  VulkanWaylandAcquiredImage newImage;
  ASSERT_EQ(successorLifecycle.Acquire(successor, 0, 0, newImage),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(oldImage.index, newImage.index);
  EXPECT_NE(oldImage.swapchainGeneration, newImage.swapchainGeneration);
  EXPECT_EQ(oldImage.imageGeneration, newImage.imageGeneration);
  EXPECT_EQ(successorLifecycle.RetireOnReacquisition(oldImage),
            VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(successorLifecycle.MarkSubmitted(newImage, oldToken),
            VulkanWaylandFrameStatus::STALE_GENERATION);
}
