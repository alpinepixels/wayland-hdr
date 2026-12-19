#include "rendering/vulkan/VulkanWaylandFrameLifecycle.h"
#include "rendering/vulkan/VulkanCommandPool.h"

#include <utility>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x71);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x72);
const VkSwapchainKHR Swapchain = reinterpret_cast<VkSwapchainKHR>(0x73);
const VkImage Image0 = reinterpret_cast<VkImage>(0x74);
const VkSemaphore AcquireSemaphore = reinterpret_cast<VkSemaphore>(0x76);
const VkSemaphore RenderSemaphore = reinterpret_cast<VkSemaphore>(0x77);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x78);
const VkFence PresentFence = reinterpret_cast<VkFence>(0x7a);
const VkFence AcquireFence = reinterpret_cast<VkFence>(0x7b);
const GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                               GraphicsPhysicalDeviceIdentity{6}, 9};
VkResult presentFenceStatus{VK_NOT_READY};
VkResult acquireFenceStatus{VK_SUCCESS};
unsigned int releaseImageCalls{};
unsigned int acquireImageCalls{};
VkSemaphore lastAcquireSemaphore{};
VkFence lastAcquireFence{};
uint64_t lastAcquireTimeout{};
unsigned int acquireFenceStatusCalls{};
unsigned int presentFenceWaitCalls{};
VkSemaphore replacementSemaphore{};
VkSemaphore lastPresentWaitSemaphore{};
unsigned int nativePresentCalls{};
VkResult queuePresentResult{VK_SUCCESS};
VkResult releaseImagesResult{VK_SUCCESS};
unsigned int presentFenceStatusCalls{};
unsigned int presentFenceResetCalls{};
uintptr_t nextSemaphoreHandle{0x1000};
bool rejectDirectTimeline{};
unsigned int directTimelineCreates{};
VkSemaphore observedDirectTimeline{};
unsigned int observedDirectTimelineDestroys{};
const VkImageView NativeColorView = reinterpret_cast<VkImageView>(0x7c);
unsigned int nativeColorViewCreates{};
unsigned int nativeColorViewDestroys{};
VkResult nativeColorViewResult{VK_SUCCESS};

VKAPI_ATTR VkResult VKAPI_CALL CreateNativeColorView(
    VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*,
    VkImageView* view)
{
  ++nativeColorViewCreates;
  EXPECT_EQ(device, Device);
  EXPECT_EQ(info->image, Image0);
  EXPECT_EQ(info->format, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(info->viewType, VK_IMAGE_VIEW_TYPE_2D);
  EXPECT_EQ(info->subresourceRange.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(info->subresourceRange.levelCount, 1U);
  EXPECT_EQ(info->subresourceRange.layerCount, 1U);
  if (nativeColorViewResult == VK_SUCCESS)
    *view = NativeColorView;
  return nativeColorViewResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyNativeColorView(
    VkDevice device, VkImageView view, const VkAllocationCallbacks*)
{
  EXPECT_EQ(device, Device);
  EXPECT_EQ(view, NativeColorView);
  ++nativeColorViewDestroys;
}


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
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo* info,
                                                const VkAllocationCallbacks*, VkSemaphore* out)
{
  if (info->pNext)
  {
    const auto* timeline = static_cast<const VkSemaphoreTypeCreateInfo*>(info->pNext);
    if (timeline->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO &&
        timeline->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE)
    {
      if (rejectDirectTimeline)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      ++directTimelineCreates;
    }
  }
  if (replacementSemaphore != VK_NULL_HANDLE)
  {
    *out = replacementSemaphore;
    replacementSemaphore = VK_NULL_HANDLE;
    return VK_SUCCESS;
  }
  *out = reinterpret_cast<VkSemaphore>(nextSemaphoreHandle++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore semaphore,
                                            const VkAllocationCallbacks*)
{
  if (semaphore == observedDirectTimeline && semaphore != VK_NULL_HANDLE)
    ++observedDirectTimelineDestroys;
}
VKAPI_ATTR VkResult VKAPI_CALL Acquire(VkDevice, VkSwapchainKHR, uint64_t timeout, VkSemaphore semaphore,
                                       VkFence fence,
                                       uint32_t* index)
{
  ++acquireImageCalls;
  lastAcquireTimeout = timeout;
  lastAcquireSemaphore = semaphore;
  lastAcquireFence = fence;
  *index = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL Present(VkQueue, const VkPresentInfoKHR* info)
{
  ++nativePresentCalls;
  lastPresentWaitSemaphore = info->waitSemaphoreCount == 1 ? info->pWaitSemaphores[0]
                                                           : VK_NULL_HANDLE;
  return queuePresentResult;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice, const VkFenceCreateInfo* info,
                                            const VkAllocationCallbacks*, VkFence* out)
{
  *out = info->flags & VK_FENCE_CREATE_SIGNALED_BIT ? AcquireFence : PresentFence;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL ResetFence(VkDevice, uint32_t count, const VkFence* fences)
{
  if (count == 1 && fences && fences[0] == PresentFence)
    ++presentFenceResetCalls;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence fence)
{
  if (fence == AcquireFence)
    ++acquireFenceStatusCalls;
  else if (fence == PresentFence)
    ++presentFenceStatusCalls;
  return fence == AcquireFence ? acquireFenceStatus : presentFenceStatus;
}
VKAPI_ATTR VkResult VKAPI_CALL WaitPresentFence(VkDevice, uint32_t count, const VkFence* fences,
                                                 VkBool32, uint64_t)
{
  ++presentFenceWaitCalls;
  return count == 1 && fences && fences[0] == PresentFence ? VK_SUCCESS : VK_ERROR_UNKNOWN;
}
VKAPI_ATTR VkResult VKAPI_CALL ReleaseImages(VkDevice, const VkReleaseSwapchainImagesInfoKHR*)
{
  ++releaseImageCalls;
  return releaseImagesResult;
}

VKAPI_ATTR VkResult VKAPI_CALL QueryDirectFormat(VkPhysicalDevice, VkFormat, VkImageType,
    VkImageTiling, VkImageUsageFlags, VkImageCreateFlags, VkImageFormatProperties* properties)
{
  *properties = {};
  properties->maxExtent = {4096, 4096, 1};
  properties->maxMipLevels = 1;
  properties->maxArrayLayers = 1;
  properties->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
  return VK_SUCCESS;
}

uint64_t directCompletionCounter{};
VKAPI_ATTR VkResult VKAPI_CALL DirectCompletionCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  *value = directCompletionCounter;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL DirectCompletionSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  return VK_SUCCESS;
}
VulkanCompletionApi DirectCompletionApi()
{
  VulkanCompletionApi api;
  api.createSemaphore = CreateSemaphore;
  api.destroySemaphore = DestroySemaphore;
  api.getSemaphoreCounterValue = DirectCompletionCounter;
  api.queueSubmit = DirectCompletionSubmit;
  return api;
}

VulkanWaylandSwapchain MakeSwapchain(uint64_t generation = 3, bool presentFence = false,
                                     bool hostAcquire = false, bool renderable = false)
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
  if (renderable)
  {
    request.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    request.presentationContract.signal = VulkanWaylandPresentationSignal::SDR_LINEAR;
    request.presentationContract.channelDepth = 16;
    request.presentationContract.requireOpaqueComposite = true;
    request.preferRenderableLinearSdr = true;
    request.physicalDevice = reinterpret_cast<VkPhysicalDevice>(0x51);
    request.capabilities.supportedUsageFlags = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
  }
  request.presentFenceEnabled = presentFence;
  request.acquiredImageReleaseEnabled = hostAcquire;
  request.hostObservableAcquire = hostAcquire;
  VulkanWaylandSwapchainNativeApi api{CreateSwapchain, DestroySwapchain, GetImages,
                                      CreateSemaphore, DestroySemaphore, Acquire,
                                      Present};
  if (presentFence || hostAcquire)
  {
    api.createFence = CreateFence;
    api.destroyFence = DestroyFence;
    api.resetFences = ResetFence;
    api.getFenceStatus = GetFenceStatus;
    api.waitForFences = WaitPresentFence;
    api.releaseSwapchainImages = ReleaseImages;
  }
  if (renderable)
    api.getImageFormatProperties = QueryDirectFormat;
  api.createImageView = CreateNativeColorView;
  api.destroyImageView = DestroyNativeColorView;
  EXPECT_EQ(result.Create(request, api),
            VulkanWaylandSwapchainStatus::SUCCESS);
  return result;
}

TEST(TestVulkanWaylandFrameLifecycle,
     HostObservableAcquireWaitsOutsideQueueAndResumesExactImageWithoutReacquiring)
{
  acquireImageCalls = 0;
  acquireFenceStatusCalls = 0;
  acquireFenceStatus = VK_NOT_READY;
  lastAcquireSemaphore = VK_NULL_HANDLE;
  lastAcquireFence = VK_NULL_HANDLE;
  auto swapchain = MakeSwapchain(33, false, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired{};

  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  ASSERT_TRUE(acquired.IsValid());
  EXPECT_EQ(lastAcquireSemaphore, VK_NULL_HANDLE);
  EXPECT_EQ(lastAcquireFence, AcquireFence);
  EXPECT_EQ(lastAcquireTimeout, 0U);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(acquireImageCalls, 1U);
  EXPECT_EQ(acquireFenceStatusCalls, 1U);

  acquireFenceStatus = VK_SUCCESS;
  VulkanWaylandAcquiredImage resumed{};
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(resumed, acquired);
  EXPECT_EQ(acquireImageCalls, 1U) << "resume polls the acquired image rather than acquiring twice";
  EXPECT_EQ(acquireFenceStatusCalls, 2U)
      << "each distinct owner pass uses the nonblocking status API once";
}

TEST(TestVulkanWaylandFrameLifecycle,
     StalePendingAcquireReleasesOnlyAfterFenceAndTerminalizesOnce)
{
  releaseImageCalls = 0;
  acquireImageCalls = 0;
  acquireFenceStatusCalls = 0;
  acquireFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(34, false, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired{};

  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired),
            VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED)
      << "an unresolved acquire is retained, not freed or returned to the swapchain";
  EXPECT_EQ(releaseImageCalls, 0U);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);

  acquireFenceStatus = VK_SUCCESS;
  ASSERT_EQ(swapchain.PollAcquireReady(acquired), VulkanWaylandAcquireStatus::ACQUIRED);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, 1U);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(releaseImageCalls, 1U) << "duplicate owner cleanup cannot release twice";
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
     FinalShutdownConsumesOnlyTheExactPresentFenceReleaseOnce)
{
  presentFenceWaitCalls = 0;
  presentFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(312, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x7b);
  token.timelineValue = 312;
  token.presentationGeneration = 312;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(operation.releaseFenceRequired);

  EXPECT_EQ(lifecycle.ProgressPresentedReleases(swapchain),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);

  presentFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.WaitForPresentedReleases(swapchain),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(presentFenceWaitCalls, 1U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED)
      << "the wait observes release but does not mutate lifecycle state by itself";
  EXPECT_EQ(lifecycle.ProgressPresentedReleases(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(presentFenceWaitCalls, 1U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
  ASSERT_TRUE(lifecycle.Record(0)->completion.IsValid());
  EXPECT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_FALSE(lifecycle.Record(0)->completion.IsValid());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_EQ(lifecycle.ProgressPresentedReleases(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_RELEASED)
      << "duplicate shutdown progression is idempotent and does not fabricate FREE";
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

TEST(TestVulkanWaylandFrameLifecycle,
     RejectedPrePresentHookReleasesImageAndReacquiresWithReplacementSemaphore)
{
  acquireFenceStatus = VK_SUCCESS;
  presentFenceStatus = VK_NOT_READY;
  releaseImageCalls = 0;
  nativePresentCalls = 0;
  auto swapchain = MakeSwapchain(35, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  const auto oldSemaphore = swapchain.RenderFinishedSemaphore(acquired.index);
  const auto newSemaphore = reinterpret_cast<VkSemaphore>(0x89);
  ASSERT_NE(oldSemaphore, newSemaphore);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 35;
  token.presentationGeneration = 35;
  token.queue = {0, 0};
  token.executionContext = Identity;
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation, 0,
                              [](const auto&) { return false; }),
            VulkanWaylandFrameStatus::PRESENT_FAILED);
  EXPECT_EQ(nativePresentCalls, 0U);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::NOT_ENQUEUED);
  ASSERT_TRUE(lifecycle.Record(0)->presentOperation.has_value());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::SUBMITTED);
  // Model completed GPU copy followed by the executor's exact containment release.
  replacementSemaphore = newSemaphore;
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, 1U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::FREE);
  EXPECT_FALSE(lifecycle.Record(0)->presentOperation.has_value());
  EXPECT_EQ(lifecycle.Record(0)->renderFinishedSemaphore, newSemaphore);
  EXPECT_EQ(swapchain.RenderFinishedSemaphore(0), newSemaphore);
  EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
  VulkanWaylandAcquiredImage reacquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, reacquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(reacquired.imageGeneration, acquired.imageGeneration);
  ++token.timelineValue;
  ASSERT_EQ(lifecycle.MarkSubmitted(reacquired, token), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, reacquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(nativePresentCalls, 1U);
  EXPECT_EQ(lastPresentWaitSemaphore, newSemaphore);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  ASSERT_TRUE(operation.releaseFenceRequired);
  VulkanWaylandAcquiredImage next;
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, next),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  presentFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.PollAcquiredPresentRelease(swapchain, next),
            VulkanWaylandFrameStatus::SUCCESS);
}

TEST(TestVulkanWaylandFrameLifecycle, RejectedPrePresentReleaseFailureRetainsExactOwnership)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImageCalls = 0;
  auto swapchain = MakeSwapchain(36, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 36;
  token.presentationGeneration = 36;
  token.queue = {0, 0};
  token.executionContext = Identity;
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation, 0,
                              [](const auto&) { return false; }),
            VulkanWaylandFrameStatus::PRESENT_FAILED);
  const auto oldSemaphore = swapchain.RenderFinishedSemaphore(0);
  replacementSemaphore = reinterpret_cast<VkSemaphore>(0x8a);
  releaseImagesResult = VK_ERROR_UNKNOWN;
  const auto rejected = lifecycle.CompleteSubmission(swapchain, acquired);
  releaseImagesResult = VK_SUCCESS;
  EXPECT_EQ(rejected, VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::SUBMITTED);
  ASSERT_TRUE(lifecycle.Record(0)->presentOperation);
  EXPECT_EQ(lifecycle.Record(0)->presentOperation->identity, operation.identity);
  EXPECT_EQ(lifecycle.Record(0)->renderFinishedSemaphore, oldSemaphore);
  EXPECT_TRUE(lifecycle.HasOutstandingPresentationOwnership());
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_EQ(releaseImageCalls, 1U);
  replacementSemaphore = reinterpret_cast<VkSemaphore>(0x8b);
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, 2U);
  EXPECT_FALSE(lifecycle.Record(0)->presentOperation);
  EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
}

TEST(TestVulkanWaylandFrameLifecycle, UnknownNativePresentResultNeverUsesUnenqueuedRelease)
{
  acquireFenceStatus = VK_SUCCESS;
  presentFenceStatus = VK_NOT_READY;
  releaseImageCalls = 0;
  auto swapchain = MakeSwapchain(37, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 37;
  token.presentationGeneration = 37;
  token.queue = {0, 0};
  token.executionContext = Identity;
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  queuePresentResult = VK_ERROR_UNKNOWN;
  const auto result = lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation);
  queuePresentResult = VK_SUCCESS;
  ASSERT_EQ(result, VulkanWaylandFrameStatus::PRESENT_FAILED);
  EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::UNKNOWN);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN);
  EXPECT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, 0U);
  EXPECT_TRUE(lifecycle.HasOutstandingPresentationOwnership());
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  ASSERT_TRUE(lifecycle.Record(0)->presentOperation);
  EXPECT_EQ(lifecycle.Record(0)->presentOperation->identity, operation.identity);
  presentFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.ProgressPresentedReleases(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_RELEASED);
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

TEST(TestVulkanWaylandFrameLifecycle, OwnerFenceObservationLatchesAcceptedAcquireOnly)
{
  acquireFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(501, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  EXPECT_FALSE(lifecycle.HasOwnerWsiObservationWork());
  VulkanWaylandAcquiredImage acquired{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_TRUE(lifecycle.HasOwnerWsiObservationWork());
  const auto acquires = acquireImageCalls;
  const auto presents = nativePresentCalls;
  const auto releases = releaseImageCalls;
  const auto resets = presentFenceResetCalls;
  const auto queries = acquireFenceStatusCalls;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 1);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  acquireFenceStatus = VK_SUCCESS;
  auto foreign = MakeSwapchain(502, true, true);
  lifecycle.ProgressAcceptedWsi(foreign);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 1);
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 2);
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 2) << "already observed signal is cached";
  EXPECT_FALSE(lifecycle.HasOwnerWsiObservationWork());
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(nativePresentCalls, presents);
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_EQ(presentFenceResetCalls, resets);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  auto stale = acquired;
  ++stale.imageGeneration;
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(swapchain, stale),
            VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(foreign, acquired),
            VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandAcquiredImage resumed{};
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(resumed, acquired);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 2);
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, releases + 1);
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(acquireFenceStatusCalls, queries + 2);
}

TEST(TestVulkanWaylandFrameLifecycle, OwnerFenceObservationDoesNotRetireOrResetQueuedPresent)
{
  presentFenceStatus = VK_NOT_READY;
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(503, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 503;
  token.presentationGeneration = 503;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(operation.releaseFenceRequired);
  EXPECT_TRUE(lifecycle.HasOwnerWsiObservationWork());
  // GPU settlement is independent; neither the fence observation nor reacquisition below
  // is being used as a substitute for completion of the prior copy.
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  const auto queries = presentFenceStatusCalls;
  const auto resets = presentFenceResetCalls;
  const auto waits = presentFenceWaitCalls;
  const auto acquires = acquireImageCalls;
  const auto presents = nativePresentCalls;
  const auto releases = releaseImageCalls;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(presentFenceStatusCalls, queries + 1);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::PRESENT_QUEUED);
  presentFenceStatus = VK_SUCCESS;
  lifecycle.ProgressAcceptedWsi(swapchain);
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(presentFenceStatusCalls, queries + 2);
  EXPECT_FALSE(lifecycle.HasOwnerWsiObservationWork());
  EXPECT_EQ(presentFenceResetCalls, resets);
  EXPECT_EQ(presentFenceWaitCalls, waits);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_TRUE(lifecycle.HasOutstandingPresentationOwnership());
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(nativePresentCalls, presents);
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_EQ(swapchain.WaitPresentRelease(operation.identity),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(presentFenceWaitCalls, waits) << "known exact release needs no additional wait";
  VulkanWaylandAcquiredImage next{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, next), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(next.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(acquireImageCalls, acquires + 1);
  EXPECT_EQ(presentFenceResetCalls, resets + 1);
  EXPECT_EQ(presentFenceStatusCalls, queries + 2);
  EXPECT_EQ(swapchain.PollPresentRelease(operation.identity),
            VulkanWaylandPresentReleaseStatus::STALE_OPERATION);
  EXPECT_EQ(nativePresentCalls, presents);
  EXPECT_EQ(releaseImageCalls, releases);
}

TEST(TestVulkanWaylandFrameLifecycle, OwnerFenceObservationSeparatesReacquireFromPriorRelease)
{
  presentFenceStatus = VK_NOT_READY;
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(504, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 504;
  token.presentationGeneration = 504;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(first, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, first, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  acquireFenceStatus = VK_NOT_READY;
  VulkanWaylandAcquiredImage pending{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, pending), VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_TRUE(lifecycle.HasOwnerWsiObservationWork());
  const auto resets = presentFenceResetCalls;
  const auto acquires = acquireImageCalls;
  const auto presents = nativePresentCalls;
  presentFenceStatus = VK_SUCCESS;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(lifecycle.State(pending.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(presentFenceResetCalls, resets);
  EXPECT_TRUE(lifecycle.HasOwnerWsiObservationWork());
  VulkanWaylandAcquiredImage retry{};
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, retry), VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  acquireFenceStatus = VK_SUCCESS;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(presentFenceResetCalls, resets + 1)
      << "owner settlement consumes the prior release without another render traversal";
  EXPECT_EQ(lifecycle.State(pending.index), VulkanWaylandImageState::ACQUIRED);
  ASSERT_NE(lifecycle.Record(pending.index), nullptr);
  EXPECT_FALSE(lifecycle.Record(pending.index)->presentOperation);
  EXPECT_FALSE(lifecycle.HasOwnerWsiObservationWork());
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(presentFenceResetCalls, resets + 1);
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, retry), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(retry, pending);
  EXPECT_EQ(presentFenceResetCalls, resets + 1);
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(nativePresentCalls, presents);
}

TEST(TestVulkanWaylandFrameLifecycle, ReacquiredCancellationWaitsForExactPriorReleaseAndReusesReplacementSemaphore)
{
  acquireFenceStatus = VK_SUCCESS;
  presentFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(505, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token;
  token.semaphore = reinterpret_cast<VkSemaphore>(0x79);
  token.timelineValue = 505;
  token.presentationGeneration = 505;
  token.queue = {0, 0};
  token.executionContext = Identity;
  ASSERT_EQ(lifecycle.MarkSubmitted(first, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation{};
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, first, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.CompleteSubmission(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  const auto oldSemaphore = swapchain.RenderFinishedSemaphore(first.index);
  const auto releases = releaseImageCalls;
  const auto resets = presentFenceResetCalls;
  VulkanWaylandAcquiredImage acquired{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  const auto acquires = acquireImageCalls;
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_EQ(presentFenceResetCalls, resets);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(swapchain.RenderFinishedSemaphore(acquired.index), oldSemaphore);
  presentFenceStatus = VK_SUCCESS;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(presentFenceResetCalls, resets + 1);
  EXPECT_EQ(releaseImageCalls, releases);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, releases + 1);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(releaseImageCalls, releases + 1);
  const auto replacement = swapchain.RenderFinishedSemaphore(acquired.index);
  ASSERT_NE(replacement, oldSemaphore);
  EXPECT_EQ(lifecycle.Record(acquired.index)->renderFinishedSemaphore, replacement);
  VulkanWaylandAcquiredImage next{};
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, next), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(acquireImageCalls, acquires + 1);
  ++token.timelineValue;
  ASSERT_EQ(lifecycle.MarkSubmitted(next, token), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, next, operation),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lastPresentWaitSemaphore, replacement);
}


TEST(TestVulkanWaylandFrameLifecycle, F15DirectAcquireSerialRejectsPriorUseOfSameImage)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  auto swapchain = MakeSwapchain(601, false, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first, second;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_NE(first.acquireSerial, 0U);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, second), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(first.index, second.index);
  ASSERT_EQ(first.imageGeneration, second.imageGeneration);
  ASSERT_EQ(first.acquireFence, second.acquireFence);
  EXPECT_NE(first.acquireSerial, second.acquireSerial);
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(first));
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(second));
  EXPECT_EQ(swapchain.PollAcquireReady(first), VulkanWaylandAcquireStatus::FAILED);
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(swapchain, first), VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, first), VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(lifecycle.CompleteSubmission(swapchain, first), VulkanWaylandFrameStatus::STALE_GENERATION);
  VulkanCompletionToken token{Identity, {0, 0}, reinterpret_cast<VkSemaphore>(0x79), 601, 601};
  EXPECT_EQ(lifecycle.MarkSubmitted(first, token), VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, second), VulkanWaylandFrameStatus::SUCCESS);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectClaimRequiresRenderableExactReadyAcquire)
{
  acquireFenceStatus = VK_NOT_READY;
  auto swapchain = MakeSwapchain(602, false, true, true);
  ASSERT_EQ(swapchain.PresentationContract().requiredImageUsage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  VulkanWaylandDirectWriteTarget target;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_EQ(target.image, VK_NULL_HANDLE);
  auto stale = acquired;
  ++stale.acquireSerial;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, stale, completion, target),
            VulkanWaylandFrameStatus::STALE_GENERATION);
  acquireFenceStatus = VK_SUCCESS;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(target.acquired, acquired);
  EXPECT_EQ(target.image, swapchain.Image(acquired.index));
  EXPECT_EQ(target.priorLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(target.renderFinishedSemaphore, swapchain.RenderFinishedSemaphore(acquired.index));
  EXPECT_EQ(target.executionContext, Identity);
  EXPECT_EQ(target.usage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.RetireOnReacquisition(acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(swapchain, acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::INVALID_STATE);
  const auto acquires = acquireImageCalls;
  VulkanWaylandAcquiredImage retry;
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, retry), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(retry.IsValid());
  EXPECT_EQ(acquireImageCalls, acquires);
  VulkanCompletionToken token{Identity, {0, 0}, reinterpret_cast<VkSemaphore>(0x79), 602, 602};
  EXPECT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::INVALID_STATE);
  VulkanWaylandPresentOperation operation{};
  EXPECT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation), VulkanWaylandFrameStatus::INVALID_STATE);
  VulkanCommandPool commands;
  VulkanCommandRecording recording;
  VulkanCompletionToken returned;
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, VulkanGpuCompletionDependency{},
      commands, completion, VulkanCommandOrigin{}, recording, returned), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteClaimed);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectCopyOnlyAcquireRemainsAvailableToCopy)
{
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(603, false, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::INVALID_REQUEST);
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteClaimed);
  VulkanCompletionToken token{Identity, {0, 0}, reinterpret_cast<VkSemaphore>(0x79), 603, 603};
  EXPECT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
}


TEST(TestVulkanWaylandFrameLifecycle, F15DirectReacquiredImageKeepsPresentLayoutAndPredecessorRelease)
{
  acquireFenceStatus = VK_SUCCESS;
  presentFenceStatus = VK_NOT_READY;
  queuePresentResult = VK_SUCCESS;
  auto swapchain = MakeSwapchain(604, true, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage first, next;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::SUCCESS);
  VulkanCompletionToken token{Identity, {0, 0}, reinterpret_cast<VkSemaphore>(0x79), 604, 604};
  ASSERT_EQ(lifecycle.MarkSubmitted(first, token), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandPresentOperation operation;
  ASSERT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, first, operation), VulkanWaylandFrameStatus::SUCCESS);
  // Model a conventional predecessor whose completion marker was not cleared
  // by its executor. Only exact prior present release may retire it here.
  ASSERT_TRUE(lifecycle.Record(first.index)->completion.IsValid());
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, next), VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  ASSERT_EQ(first.index, next.index);
  ASSERT_NE(first.acquireSerial, next.acquireSerial);
  VulkanWaylandDirectWriteTarget target;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, next, completion, target),
            VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING);
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, first, completion, target),
            VulkanWaylandFrameStatus::STALE_GENERATION);
  EXPECT_TRUE(lifecycle.Record(next.index)->completion.IsValid());
  presentFenceStatus = VK_SUCCESS;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, next, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(target.priorLayout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  EXPECT_EQ(target.acquired, next);
  EXPECT_FALSE(lifecycle.Record(next.index)->presentOperation);
  EXPECT_FALSE(lifecycle.Record(next.index)->completion.IsValid());
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectHandoffRejectsUnrelatedAndPreclaimProducerProof)
{
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(605, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  const VulkanCompletionWait preclaimWait{reinterpret_cast<VkSemaphore>(0x90), 2};
  const VulkanCompletionWait guiWait{reinterpret_cast<VkSemaphore>(0x91), 3};
  VulkanGpuCompletionDependency early;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(early, {{preclaimWait, guiWait}}),
            VulkanCompletionIssueStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto returnWait = target.ownershipReturn;
  VulkanCommandPool commands; // No command may be started by a rejected witness.
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  const auto reject = [&](const VulkanGpuCompletionDependency& proof)
  {
    EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, proof,
        commands, completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
    EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteClaimed);
    EXPECT_FALSE(lifecycle.Record(acquired.index)->directHandoffAttempted);
    EXPECT_FALSE(recording.IsValid());
    EXPECT_FALSE(token.IsValid());
  };
  reject(early);
  VulkanGpuCompletionDependency foreign;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(foreign, {{guiWait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  reject(foreign);
  VulkanGpuCompletionDependency wrongValue;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(wrongValue, {{{returnWait.semaphore, returnWait.value + 1}, guiWait}}),
            VulkanCompletionIssueStatus::SUCCESS);
  reject(wrongValue);
  VulkanCompletionAuthority other(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                  DirectCompletionApi());
  ASSERT_EQ(other.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanGpuCompletionDependency wrongAuthority;
  ASSERT_EQ(other.IssueMarkerAfterWaits(wrongAuthority, {{returnWait, guiWait}}),
            VulkanCompletionIssueStatus::SUCCESS);
  reject(wrongAuthority);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectProducerClaimRejectsForeignIdentityAndContainment)
{
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(606, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  ASSERT_TRUE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion, wait));
  auto foreign = target;
  ++foreign.acquired.acquireSerial;
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, foreign, completion, wait));
  lifecycle.ContainDirectWrite(swapchain, foreign, completion, wait);
  EXPECT_TRUE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion, wait));
  foreign = target;
  ++foreign.extent.width;
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, foreign, completion, wait));
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion,
                                                 {wait.semaphore, wait.value + 1}));
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  VulkanGpuCompletionDependency marker, substitute;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion.IssueMarkerAfterWaits(substitute, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  VulkanCommandPool commands;
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                            wait, marker));
  EXPECT_FALSE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                             wait, substitute));
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, substitute, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteContained);
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(recording.IsValid());
  EXPECT_FALSE(token.IsValid());
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectUnissuedWithdrawalResumesExactAcquire)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  auto swapchain = MakeSwapchain(607, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired, resumed;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  const auto acquires = acquireImageCalls;
  const auto releases = releaseImageCalls;
  auto foreign = target;
  ++foreign.acquired.acquireSerial;
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, foreign, completion, wait));
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion,
                                                    {wait.semaphore, wait.value + 1}));
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  ASSERT_TRUE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion, wait));
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteWithdrawn);
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  EXPECT_EQ(lifecycle.Record(acquired.index)->layout, target.priorLayout);
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(resumed, acquired);
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(releaseImageCalls, releases);
  VulkanWaylandDirectWriteTarget retry;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, resumed, completion, retry),
            VulkanWaylandFrameStatus::INVALID_STATE);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, resumed), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_NE(resumed.acquireSerial, acquired.acquireSerial);
  EXPECT_FALSE(lifecycle.Record(resumed.index)->directWriteWithdrawn);
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, resumed, completion, retry),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_EQ(retry.ownershipReturn.semaphore, wait.semaphore);
  EXPECT_GT(retry.ownershipReturn.value, wait.value);
  EXPECT_EQ(retry.ownershipReturn.value, resumed.acquireSerial);
  EXPECT_TRUE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, retry, completion,
                                                   retry.ownershipReturn));
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, resumed), VulkanWaylandFrameStatus::SUCCESS);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectWithdrawalAndHandoffRequireExactProducerState)
{
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(608, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  VulkanGpuCompletionDependency marker;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  VulkanCommandPool commands;
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  // A syntactically valid marker alone cannot bypass the joined adapter's receipt.
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                             wait, marker));
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteContained);
  EXPECT_FALSE(recording.IsValid());
  EXPECT_FALSE(token.IsValid());
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectCompletedRevocationReleasesOnlyExactSettledWrite)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  struct CounterReset
  {
    ~CounterReset() { directCompletionCounter = 0; releaseImagesResult = VK_SUCCESS; }
  } reset;
  directCompletionCounter = 0;
  auto swapchain = MakeSwapchain(609, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  // A rejection before Prepare cannot contain an unused native claim.
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteContained);
  VulkanGpuCompletionDependency marker, substitute;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  const auto releases = releaseImageCalls;
  const auto presents = nativePresentCalls;
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                              wait, marker));
  ASSERT_EQ(completion.IssueMarkerAfterWaits(substitute, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(lifecycle.Record(acquired.index)->directProducerCompletion, marker.Token());
  VulkanCompletionAuthority foreignCompletion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                              DirectCompletionApi());
  ASSERT_EQ(foreignCompletion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, foreignCompletion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  auto foreign = target;
  ++foreign.acquired.acquireSerial;
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, foreign, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::NOT_READY);
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteClaimed);
  directCompletionCounter = marker.Token().timelineValue;
  releaseImagesResult = VK_ERROR_UNKNOWN;
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::IMAGE_RELEASE_FAILED);
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directWriteClaimed);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::ACQUIRED);
  releaseImagesResult = VK_SUCCESS;
  ASSERT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteClaimed);
  EXPECT_EQ(lifecycle.Record(acquired.index)->layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(nativePresentCalls, presents);
  EXPECT_EQ(releaseImageCalls, releases + 2);
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  VulkanWaylandAcquiredImage next;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, next), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_NE(next.acquireSerial, acquired.acquireSerial);
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, next), VulkanWaylandFrameStatus::SUCCESS);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectFailedReturnedWriteSettlesFromOwnerMarker)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  struct CounterReset
  {
    ~CounterReset() { directCompletionCounter = 0; }
  } reset;
  directCompletionCounter = 0;
  auto swapchain = MakeSwapchain(611, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  VulkanGpuCompletionDependency marker;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                              wait, marker));
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  ASSERT_TRUE(lifecycle.Record(acquired.index)->directWriteContained);
  EXPECT_FALSE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_FALSE(lifecycle.MatchesDirectWriteTarget(swapchain, target, completion, wait));
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  VulkanCommandPool commands;
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  const auto releases = releaseImageCalls;
  const auto presents = nativePresentCalls;
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::NOT_READY);
  EXPECT_EQ(releaseImageCalls, releases);
  directCompletionCounter = marker.Token().timelineValue;
  ASSERT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteContained);
  EXPECT_EQ(releaseImageCalls, releases + 1);
  EXPECT_EQ(nativePresentCalls, presents);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectFailedHandoffEndLeavesExactWriteReleasable)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  struct CounterReset
  {
    ~CounterReset() { directCompletionCounter = 0; }
  } reset;
  directCompletionCounter = 0;
  auto swapchain = MakeSwapchain(612, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  VulkanGpuCompletionDependency marker;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                              wait, marker));
  VulkanCommandNativeApi api{};
  api.createCommandPool = [](VkDevice, const VkCommandPoolCreateInfo*,
                             const VkAllocationCallbacks*, VkCommandPool* pool) -> VkResult
  {
    *pool = reinterpret_cast<VkCommandPool>(0xa0);
    return VK_SUCCESS;
  };
  api.destroyCommandPool = [](VkDevice, VkCommandPool, const VkAllocationCallbacks*) {};
  api.allocateCommandBuffers = [](VkDevice, const VkCommandBufferAllocateInfo*,
                                  VkCommandBuffer* buffer) -> VkResult
  {
    *buffer = reinterpret_cast<VkCommandBuffer>(0xa1);
    return VK_SUCCESS;
  };
  api.beginCommandBuffer = [](VkCommandBuffer, const VkCommandBufferBeginInfo*) -> VkResult
  { return VK_SUCCESS; };
  api.endCommandBuffer = [](VkCommandBuffer) -> VkResult { return VK_ERROR_UNKNOWN; };
  api.resetCommandBuffer = [](VkCommandBuffer, VkCommandBufferResetFlags) -> VkResult
  { return VK_SUCCESS; };
  api.queueSubmit = [](VkQueue, uint32_t, const VkSubmitInfo*, VkFence) -> VkResult
  {
    ADD_FAILURE() << "An unended direct handoff must not submit";
    return VK_ERROR_UNKNOWN;
  };
  api.createQueryPool = nullptr;
  VulkanCommandPool commands(Device, authority, Identity, {0, 0}, 1, api);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  const auto before = completion.LastAllocatedValue();
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(recording.IsValid());
  EXPECT_FALSE(token.IsValid());
  EXPECT_TRUE(commands.IsQuiescent());
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directHandoffAttempted);
  EXPECT_FALSE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_EQ(completion.LastAllocatedValue(), before);
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  directCompletionCounter = marker.Token().timelineValue;
  ASSERT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectUnknownHandoffSubmitRequiresTerminalTeardown)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  struct CounterReset
  {
    ~CounterReset() { directCompletionCounter = 0; }
  } reset;
  directCompletionCounter = 0;
  auto swapchain = MakeSwapchain(616, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  VulkanGpuCompletionDependency marker;
  ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                              wait, marker));
  VulkanCommandNativeApi api{};
  api.createCommandPool = [](VkDevice, const VkCommandPoolCreateInfo*,
                             const VkAllocationCallbacks*, VkCommandPool* pool) -> VkResult
  {
    *pool = reinterpret_cast<VkCommandPool>(0xa0);
    return VK_SUCCESS;
  };
  api.destroyCommandPool = [](VkDevice, VkCommandPool, const VkAllocationCallbacks*) {};
  api.allocateCommandBuffers = [](VkDevice, const VkCommandBufferAllocateInfo*,
                                  VkCommandBuffer* buffer) -> VkResult
  {
    *buffer = reinterpret_cast<VkCommandBuffer>(0xa1);
    return VK_SUCCESS;
  };
  api.beginCommandBuffer = [](VkCommandBuffer, const VkCommandBufferBeginInfo*) -> VkResult
  { return VK_SUCCESS; };
  api.endCommandBuffer = [](VkCommandBuffer) -> VkResult { return VK_SUCCESS; };
  api.resetCommandBuffer = [](VkCommandBuffer, VkCommandBufferResetFlags) -> VkResult
  { return VK_SUCCESS; };
  api.queueSubmit = [](VkQueue, uint32_t, const VkSubmitInfo*, VkFence) -> VkResult
  {
    return VK_ERROR_UNKNOWN;
  };
  api.createQueryPool = nullptr;
  VulkanCommandPool commands(Device, authority, Identity, {0, 0}, 1, api);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  VulkanCompletionToken token;
  EXPECT_EQ(lifecycle.SubmitDirectWriteHandoff(swapchain, acquired, marker, commands,
      completion, VulkanCommandOrigin{}, recording, token), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_TRUE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_TRUE(lifecycle.Record(acquired.index)->directHandoffAttempted);
  EXPECT_TRUE(lifecycle.HasOutstandingPresentationOwnership());
  const auto releases = releaseImageCalls;
  directCompletionCounter = marker.Token().timelineValue;
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(releaseImageCalls, releases);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectUnknownProducerRequiresTerminalTeardown)
{
  acquireFenceStatus = VK_SUCCESS;
  auto swapchain = MakeSwapchain(615, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::SUCCESS);
  const auto wait = target.ownershipReturn;
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  EXPECT_FALSE(lifecycle.RequiresTerminalDirectWriteTeardown());
  ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
  auto foreign = target;
  ++foreign.acquired.acquireSerial;
  lifecycle.ContainDirectWrite(swapchain, foreign, completion, wait);
  EXPECT_FALSE(lifecycle.RequiresTerminalDirectWriteTeardown());
  const auto releases = releaseImageCalls;
  lifecycle.ContainDirectWrite(swapchain, target, completion, wait);
  EXPECT_TRUE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_TRUE(lifecycle.HasOutstandingPresentationOwnership());
  EXPECT_FALSE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, completion, wait));
  EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(releaseImageCalls, releases);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectClaimRequiresUnpresentedImageReleaseCapability)
{
  auto swapchain = MakeSwapchain(610, false, false, true);
  ASSERT_EQ(swapchain.PresentationContract().requiredImageUsage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  EXPECT_FALSE(swapchain.AcquiredImageReleaseEnabled());
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandDirectWriteTarget target;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target), VulkanWaylandFrameStatus::INVALID_REQUEST);
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteClaimed);
  VulkanCompletionToken token{Identity, {0, 0}, reinterpret_cast<VkSemaphore>(0x79), 610, 610};
  EXPECT_EQ(lifecycle.MarkSubmitted(acquired, token), VulkanWaylandFrameStatus::SUCCESS);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectOwnerTimelineReusesImageWithoutReusingSignal)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  directCompletionCounter = 0;
  struct Reset
  {
    ~Reset()
    {
      directCompletionCounter = 0;
      observedDirectTimeline = VK_NULL_HANDLE;
    }
  } reset;
  auto swapchain = MakeSwapchain(611, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  const auto createdBefore = directTimelineCreates;
  const auto destroyedBefore = observedDirectTimelineDestroys;
  VulkanCompletionWait previous{};
  VulkanGpuCompletionDependency previousMarker;
  for (unsigned int i = 0; i < 12; ++i)
  {
    VulkanWaylandAcquiredImage acquired;
    ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
    VulkanWaylandDirectWriteTarget target;
    ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
              VulkanWaylandFrameStatus::SUCCESS);
    const auto wait = target.ownershipReturn;
    ASSERT_NE(wait.semaphore, VK_NULL_HANDLE);
    EXPECT_EQ(wait.value, acquired.acquireSerial);
    EXPECT_NE(wait.semaphore, completion.Semaphore());
    if (i == 0)
      observedDirectTimeline = wait.semaphore;
    else
    {
      EXPECT_EQ(wait.semaphore, previous.semaphore);
      EXPECT_GT(wait.value, previous.value);
    }
    ASSERT_TRUE(lifecycle.BeginDirectWriteProducer(swapchain, target, completion, wait));
    if (i != 0)
    {
      EXPECT_FALSE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                                  wait, previousMarker));
      // Even a newly allocated marker on the already-complete old value is not evidence.
      VulkanGpuCompletionDependency wrongWait;
      ASSERT_EQ(completion.IssueMarkerAfterWaits(wrongWait, {{previous, {}}}),
                VulkanCompletionIssueStatus::SUCCESS);
      EXPECT_FALSE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                                  wait, wrongWait));
    }
    VulkanGpuCompletionDependency marker;
    ASSERT_EQ(completion.IssueMarkerAfterWaits(marker, {{wait, {}}}),
              VulkanCompletionIssueStatus::SUCCESS);
    ASSERT_TRUE(lifecycle.AcceptDirectWriteProducerCompletion(swapchain, target, completion,
                                                               wait, marker));
    directCompletionCounter = marker.Token().timelineValue;
    ASSERT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, target, completion),
              VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_FALSE(lifecycle.HasOutstandingPresentationOwnership());
    EXPECT_EQ(observedDirectTimelineDestroys, destroyedBefore);
    previous = wait;
    previousMarker = marker;
  }
  EXPECT_EQ(directTimelineCreates, createdBefore + 1);
  // The native image record, including its persistent timeline, moves with the swapchain.
  VulkanWaylandSwapchain moved(std::move(swapchain));
  swapchain.Destroy();
  EXPECT_EQ(observedDirectTimelineDestroys, destroyedBefore);
  moved.Destroy();
  EXPECT_EQ(observedDirectTimelineDestroys, destroyedBefore + 1);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectOwnerTimelineAllocationFailureLeavesCopyAcquire)
{
  acquireFenceStatus = VK_SUCCESS;
  struct Reset
  {
    ~Reset() { rejectDirectTimeline = false; }
  } reset;
  auto swapchain = MakeSwapchain(612, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                       DirectCompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  rejectDirectTimeline = true;
  VulkanWaylandDirectWriteTarget target;
  EXPECT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, target),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(target.ownershipReturn.semaphore, VK_NULL_HANDLE);
  EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteClaimed);
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  VulkanWaylandAcquiredImage resumed;
  const auto acquires = acquireImageCalls;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, resumed), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(resumed, acquired);
  EXPECT_EQ(acquireImageCalls, acquires);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, resumed), VulkanWaylandFrameStatus::SUCCESS);
}


TEST(TestVulkanWaylandFrameLifecycle, F15DirectEarlyAcquireDrainsOnlyAfterHostReadiness)
{
  acquireFenceStatus = VK_NOT_READY;
  releaseImagesResult = VK_SUCCESS;
  auto swapchain = MakeSwapchain(701, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  const auto releases = releaseImageCalls;
  VulkanWaylandAcquiredImage acquired;
  ASSERT_EQ(lifecycle.AcquireForDirectPreparation(swapchain, acquired),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  ASSERT_TRUE(acquired.IsValid());
  EXPECT_EQ(lifecycle.RetireUnissuedDirectPreparation(swapchain),
            VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_EQ(releaseImageCalls, releases);
  acquireFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.RetireUnissuedDirectPreparation(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, releases + 1);
  EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
  EXPECT_EQ(lifecycle.RetireUnissuedDirectPreparation(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, releases + 1);
}

TEST(TestVulkanWaylandFrameLifecycle, F15DirectEarlyAcquireNeverRetiresReplacementAcquire)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  auto swapchain = MakeSwapchain(702, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first, replacement;
  ASSERT_EQ(lifecycle.AcquireForDirectPreparation(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, replacement), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_NE(first.acquireSerial, replacement.acquireSerial);
  const auto releases = releaseImageCalls;
  EXPECT_EQ(lifecycle.RetireUnissuedDirectPreparation(swapchain), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_EQ(lifecycle.State(replacement.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, replacement), VulkanWaylandFrameStatus::SUCCESS);
}


TEST(TestVulkanWaylandFrameLifecycle, F15GuiNativeAttachmentRequiresReadyExactAcquisition)
{
  acquireFenceStatus = VK_NOT_READY;
  releaseImagesResult = VK_SUCCESS;
  nativeColorViewResult = VK_SUCCESS;
  const auto created = nativeColorViewCreates;
  const auto destroyed = nativeColorViewDestroys;
  auto swapchain = MakeSwapchain(703, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage first, second;
  EXPECT_EQ(nativeColorViewCreates, created); // Lazy, never created on copy-only activity.
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, first), VulkanWaylandFrameStatus::ACQUIRE_PENDING);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), VK_NULL_HANDLE);
  EXPECT_EQ(nativeColorViewCreates, created);
  acquireFenceStatus = VK_SUCCESS;
  auto stale = first;
  ++stale.acquireSerial;
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, stale), VK_NULL_HANDLE);
  nativeColorViewResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), VK_NULL_HANDLE);
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(first));
  nativeColorViewResult = VK_SUCCESS;
  ASSERT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), NativeColorView);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), NativeColorView);
  EXPECT_EQ(nativeColorViewCreates, created + 2); // One failed creation and one cached view.
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, first), VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), VK_NULL_HANDLE);
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, second), VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_NE(first.acquireSerial, second.acquireSerial);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, first), VK_NULL_HANDLE);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, second), NativeColorView);
  EXPECT_EQ(nativeColorViewCreates, created + 2);
  ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, second), VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandSwapchain moved(std::move(swapchain));
  EXPECT_EQ(nativeColorViewDestroys, destroyed);
  moved.Destroy();
  EXPECT_EQ(nativeColorViewDestroys, destroyed + 1);
}

TEST(TestVulkanWaylandFrameLifecycle, F15GuiNativeAttachmentRejectsCopyOnlyAndVideoClaim)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  const auto created = nativeColorViewCreates;
  {
    auto swapchain = MakeSwapchain(704, false, true, false);
    VulkanWaylandFrameLifecycle lifecycle(swapchain);
    VulkanWaylandAcquiredImage acquired;
    ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, acquired), VK_NULL_HANDLE);
    ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  }
  {
    auto swapchain = MakeSwapchain(705, false, true, true);
    VulkanWaylandFrameLifecycle lifecycle(swapchain);
    VulkanWaylandAcquiredImage acquired;
    ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
    VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
    VulkanCompletionAuthority completion(Device, authority, Identity, {0, 0}, UINT64_MAX,
                                         DirectCompletionApi());
    ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    VulkanWaylandDirectWriteTarget write;
    ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, completion, write),
              VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, acquired), VK_NULL_HANDLE);
    ASSERT_TRUE(lifecycle.WithdrawUnissuedDirectWrite(swapchain, write, completion,
                                                     write.ownershipReturn));
    EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, acquired), VK_NULL_HANDLE);
    ASSERT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::SUCCESS);
  }
  EXPECT_EQ(nativeColorViewCreates, created);
}

TEST(TestVulkanWaylandFrameLifecycle, F15GuiUncertainSubmissionCannotPresentOrRelease)
{
  acquireFenceStatus = VK_SUCCESS;
  releaseImagesResult = VK_SUCCESS;
  const auto releases = releaseImageCalls;
  const auto presents = nativePresentCalls;
  auto swapchain = MakeSwapchain(706, false, true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage acquired, other;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, acquired), VulkanWaylandFrameStatus::SUCCESS);
  auto stale = acquired;
  ++stale.acquireSerial;
  lifecycle.ContainUncertainNativeGuiSubmission(stale);
  EXPECT_FALSE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_TRUE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  lifecycle.ContainUncertainNativeGuiSubmission(acquired);
  EXPECT_TRUE(lifecycle.RequiresTerminalDirectWriteTeardown());
  EXPECT_FALSE(lifecycle.CanCancelExactUnsubmittedAcquire(acquired));
  EXPECT_EQ(lifecycle.AbandonAcquired(swapchain, acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.CompleteSubmission(swapchain, acquired), VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_EQ(lifecycle.Acquire(swapchain, 0, 0, other), VulkanWaylandFrameStatus::INVALID_STATE);
  VulkanQueueAuthority authority(Identity, {{{0, 0}, Queue}});
  VulkanWaylandPresentOperation operation;
  EXPECT_EQ(lifecycle.Present(swapchain, authority, {0, 0}, acquired, operation),
            VulkanWaylandFrameStatus::INVALID_STATE);
  EXPECT_FALSE(lifecycle.CanDestroyForDestructiveActivation(swapchain));
  EXPECT_EQ(releaseImageCalls, releases);
  EXPECT_EQ(nativePresentCalls, presents);
}
