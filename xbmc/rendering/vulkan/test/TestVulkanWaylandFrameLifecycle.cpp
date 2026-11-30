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
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*, VkSemaphore* out)
{
  if (replacementSemaphore != VK_NULL_HANDLE)
  {
    *out = replacementSemaphore;
    replacementSemaphore = VK_NULL_HANDLE;
    return VK_SUCCESS;
  }
  *out = reinterpret_cast<VkSemaphore>(nextSemaphoreHandle++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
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

VulkanWaylandSwapchain MakeSwapchain(uint64_t generation = 3, bool presentFence = false,
                                     bool hostAcquire = false)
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
