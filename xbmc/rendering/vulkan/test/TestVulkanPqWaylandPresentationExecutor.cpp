#include "rendering/vulkan/VulkanPqWaylandPresentationExecutor.h"

#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr VkFormat PqFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x111);
const VkSurfaceKHR Surface = reinterpret_cast<VkSurfaceKHR>(0x112);
const VkSwapchainKHR SwapchainHandle = reinterpret_cast<VkSwapchainKHR>(0x113);
const VkImage SwapchainImage = reinterpret_cast<VkImage>(0x114);
const VkSemaphore AcquireSemaphore = reinterpret_cast<VkSemaphore>(0x116);
const VkSemaphore RenderSemaphore = reinterpret_cast<VkSemaphore>(0x117);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x118);
const VkFence AcquireFence = reinterpret_cast<VkFence>(0x119);
const VkFence PresentFence = reinterpret_cast<VkFence>(0x120);

struct BarrierCall
{
  VkPipelineStageFlags srcStage{};
  VkPipelineStageFlags dstStage{};
  std::vector<VkImageMemoryBarrier> images;
};

std::vector<BarrierCall> g_barriers;
VkImage g_copySource{};
VkImage g_copyDestination{};
VkImageLayout g_copySourceLayout{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageLayout g_copyDestinationLayout{VK_IMAGE_LAYOUT_UNDEFINED};
VkImageCopy g_copyRegion{};
uint32_t g_copyCount{};
uint32_t g_acquireCalls{};
uint32_t g_presentCalls{};
uint32_t g_fenceCreateCalls{};
VkResult g_acquireFenceStatus{VK_SUCCESS};
VkResult g_presentFenceStatus{VK_SUCCESS};
uint32_t g_acquireFenceStatusCalls{};
uint64_t g_lastAcquireTimeout{};
VkSemaphore g_lastAcquireSemaphore{};
VkFence g_lastAcquireFence{};
std::vector<uint32_t> g_submitWaitCounts;
uint32_t g_releaseAcquiredImageCalls{};

struct PermitProbe
{
  bool valid{true};
  bool issueAccepted{true};
  uint32_t cancellations{};
  uint32_t issueAttempts{};
};

bool ValidatePermit(void* context, const KODI::VIDEO::VideoPresentationPermit&) noexcept
{
  return static_cast<PermitProbe*>(context)->valid;
}

void CancelPermit(void* context, const KODI::VIDEO::VideoPresentationPermit&) noexcept
{
  ++static_cast<PermitProbe*>(context)->cancellations;
}

bool BeginPermitIssue(void* context, const KODI::VIDEO::VideoPresentationPermit&) noexcept
{
  auto* probe = static_cast<PermitProbe*>(context);
  ++probe->issueAttempts;
  return probe->issueAccepted;
}

void FinishPermitIssue(void*, const KODI::VIDEO::VideoPresentationPermit&,
                       KODI::VIDEO::VideoPresentationIssueResult,
                       const KODI::VIDEO::VideoPresentationNativeAttemptIdentity&) noexcept
{
}

void CaptureBarriers(VkCommandBuffer,
                     VkPipelineStageFlags srcStage,
                     VkPipelineStageFlags dstStage,
                     VkDependencyFlags,
                     uint32_t,
                     const VkMemoryBarrier*,
                     uint32_t,
                     const VkBufferMemoryBarrier*,
                     uint32_t imageCount,
                     const VkImageMemoryBarrier* images)
{
  BarrierCall call;
  call.srcStage = srcStage;
  call.dstStage = dstStage;
  call.images.assign(images, images + imageCount);
  g_barriers.emplace_back(std::move(call));
}

void CaptureCopy(VkCommandBuffer,
                 VkImage source,
                 VkImageLayout sourceLayout,
                 VkImage destination,
                 VkImageLayout destinationLayout,
                 uint32_t count,
                 const VkImageCopy* region)
{
  g_copySource = source;
  g_copyDestination = destination;
  g_copySourceLayout = sourceLayout;
  g_copyDestinationLayout = destinationLayout;
  g_copyCount = count;
  g_copyRegion = *region;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice,
                                                const VkSwapchainCreateInfoKHR*,
                                                const VkAllocationCallbacks*,
                                                VkSwapchainKHR* out)
{
  *out = SwapchainHandle;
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
  images[0] = SwapchainImage;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice,
                                                const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*,
                                                VkSemaphore* out)
{
  static uint32_t next{};
  *out = (next++ % 2) == 0 ? AcquireSemaphore : RenderSemaphore;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
}
VKAPI_ATTR VkResult VKAPI_CALL AcquireImage(VkDevice,
                                             VkSwapchainKHR,
                                             uint64_t timeout,
                                             VkSemaphore semaphore,
                                             VkFence fence,
                                             uint32_t* index)
{
  ++g_acquireCalls;
  g_lastAcquireTimeout = timeout;
  g_lastAcquireSemaphore = semaphore;
  g_lastAcquireFence = fence;
  *index = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CaptureQueueSubmit(VkQueue queue,
                                                   uint32_t count,
                                                   const VkSubmitInfo* submits,
                                                   VkFence fence)
{
  for (uint32_t i = 0; i < count; ++i)
    g_submitWaitCounts.emplace_back(submits[i].waitSemaphoreCount);
  return TEST::QueueSubmit(queue, count, submits, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL PresentImage(VkQueue, const VkPresentInfoKHR*)
{
  ++g_presentCalls;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice, const VkFenceCreateInfo*,
                                            const VkAllocationCallbacks*, VkFence* out)
{
  *out = (g_fenceCreateCalls++ % 2) == 0 ? AcquireFence : PresentFence;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL ResetFence(VkDevice, uint32_t, const VkFence*)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence fence)
{
  if (fence == PresentFence)
    return g_presentFenceStatus;
  ++g_acquireFenceStatusCalls;
  return g_acquireFenceStatus;
}
VKAPI_ATTR VkResult VKAPI_CALL ReleaseAcquiredImages(
    VkDevice, const VkReleaseSwapchainImagesInfoKHR*)
{
  ++g_releaseAcquiredImageCalls;
  return VK_SUCCESS;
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

VulkanWaylandPresentationRepresentation PqRepresentation(VkExtent2D extent)
{
  return {PqContract(), PqFormat, VK_COLOR_SPACE_PASS_THROUGH_EXT, extent,
          VK_IMAGE_USAGE_TRANSFER_DST_BIT, 2, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
}

VulkanWaylandOutputRealization PqRealization()
{
  VulkanWaylandOutputRealization realization;
  realization.format = PqFormat;
  realization.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  realization.storagePrecision = VulkanWaylandStoragePrecision::PACKED_UNORM10;
  realization.channelDepth = 10;
  realization.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  realization.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  realization.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  realization.range = KODI::VIDEO::OutputColorRange::FULL;
  realization.executionContext = TEST::Identity();
  realization.opaqueAlpha = true;
  return realization;
}

VKAPI_ATTR VkResult VKAPI_CALL RenderableFormatProperties(
    VkPhysicalDevice, VkFormat format, VkImageType, VkImageTiling, VkImageUsageFlags usage,
    VkImageCreateFlags, VkImageFormatProperties* properties)
{
  EXPECT_TRUE(format == VK_FORMAT_R16G16B16A16_SFLOAT || format == PqFormat);
  EXPECT_EQ(usage, VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  *properties = {};
  properties->maxExtent = {4096, 4096, 1};
  properties->maxMipLevels = 1;
  properties->maxArrayLayers = 1;
  properties->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
  return VK_SUCCESS;
}

VulkanWaylandSwapchain MakeSwapchain(bool hostObservableAcquire = false,
                                    bool presentFenceEnabled = false,
                                    bool linearRenderable = false,
                                    bool packedRenderable = false)
{
  g_fenceCreateCalls = 0;
  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest request;
  request.device = TEST::Device;
  request.surface = Surface;
  request.executionContext = TEST::Identity();
  request.swapchainGeneration = 5;
  request.surfaceGeneration = 7;
  request.format = PqFormat;
  request.colorSpace = VK_COLOR_SPACE_PASS_THROUGH_EXT;
  request.extent = {640, 360};
  request.capabilities.minImageCount = 1;
  request.capabilities.currentExtent = {640, 360};
  request.capabilities.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  request.capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  request.capabilities.supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  request.graphicsFamily = 2;
  request.presentFamily = 2;
  request.presentationContract = PqContract();
  request.presentationRepresentation = PqRepresentation(request.extent);
  request.acquiredImageReleaseEnabled = hostObservableAcquire;
  request.hostObservableAcquire = hostObservableAcquire;
  request.presentFenceEnabled = presentFenceEnabled;
  VulkanWaylandSwapchainNativeApi api{CreateSwapchain, DestroySwapchain, GetImages,
                                      CreateSemaphore, DestroySemaphore, AcquireImage,
                                      PresentImage};
  if (hostObservableAcquire)
  {
    api.createFence = CreateFence;
    api.destroyFence = DestroyFence;
    api.resetFences = ResetFence;
    api.getFenceStatus = GetFenceStatus;
    api.releaseSwapchainImages = ReleaseAcquiredImages;
  }
  if (linearRenderable)
  {
    request.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    request.presentationContract.signal = VulkanWaylandPresentationSignal::HDR_LINEAR;
    request.presentationContract.channelDepth = 16;
    request.presentationRepresentation = VulkanWaylandPresentationRepresentation{
        request.presentationContract, request.format, request.colorSpace, request.extent,
        VULKAN_WAYLAND_COPY_IMAGE_USAGE, ResolveVulkanWaylandSwapchainImageCount(request.capabilities),
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR};
  }
  if (linearRenderable || packedRenderable)
  {
    request.capabilities.supportedUsageFlags = VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE;
    request.preferRenderableLinearHdr = linearRenderable;
    request.preferRenderablePackedPq = packedRenderable;
    request.physicalDevice = Physical;
    request.acquiredImageReleaseEnabled = true;
    api.releaseSwapchainImages = ReleaseAcquiredImages;
    api.getImageFormatProperties = RenderableFormatProperties;
  }
  EXPECT_EQ(swapchain.Create(request, api),
            VulkanWaylandSwapchainStatus::SUCCESS);
  return swapchain;
}

std::pair<KODI::VIDEO::VideoPresentationPermit,
          KODI::VIDEO::VideoPresentationWorkTicket>
MakePermitFor(VulkanCompletedPqOutput& output)
{
  using namespace KODI::VIDEO;
  const VideoPictureIdentity source{2, 5, 1};
  PresentationTargetIdentity target;
  target.surface = {7};
  target.drawable = {9};
  target.output = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                   OutputColorTransfer::PQ, OutputColorRange::FULL,
                   OutputEncoding::PQ_BT2020};
  target.formatAlpha.componentModel = PresentationTargetComponentModel::RGB;

  VideoPresentationWorkTicket ticket;
  ticket.identity = {4, 17};
  ticket.source = source;
  ticket.handle = {3, 8};
  ticket.timelineGeneration = 1;
  ticket.schedulerLifecycleGeneration = 2;
  ticket.rendererLifecycleGeneration = 3;
  ticket.rendererExecutionGeneration = 4;
  ticket.runtimeOwnerIdentity = output.candidate.value;
  ticket.runtimeGeneration = output.runtimeGeneration;
  ticket.executionContextGeneration = TEST::Identity().contextGeneration;
  ticket.presentationTargetGeneration = 5;
  ticket.presentationTargetIdentity = target;
  ticket.outputPolicyAuthorityIdentity = 6;
  ticket.outputPolicyGeneration = 7;
  ticket.rendererPolicyGeneration = 8;
  ticket.displayPolicyGeneration = 9;
  ticket.settingsPolicyGeneration = 10;

  output.videoSourceIdentity = source;
  output.workTicket = ticket;
  output.publicationGeneration = 11;

  VideoPresentationPermit permit;
  permit.identity = {12, 13};
  permit.workTicket = ticket;
  permit.workTicketIdentity = ticket.identity;
  permit.source = source;
  permit.handle = ticket.handle;
  permit.timelineGeneration = ticket.timelineGeneration;
  permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
  permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
  permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
  permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
  permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
  permit.runtimeGeneration = ticket.runtimeGeneration;
  permit.executionContextGeneration = ticket.executionContextGeneration;
  permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
  permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
  const auto& handle = output.view.handle;
  permit.output = {ticket.identity,
                   source,
                   output.publicationGeneration,
                   handle.poolGeneration,
                   handle.slot,
                   handle.slotGeneration,
                   handle.targetGeneration,
                   handle.imageGeneration,
                   TEST::Identity().contextGeneration,
                   output.candidate.value,
                   output.runtimeGeneration,
                   output.fieldOutputOperation};
  permit.feedbackId = 14;
  return {permit, ticket};
}
} // namespace

namespace
{
void QualifyPqCopy(bool linearRenderable, bool packedRenderable = false)
{
  const VkFormat storage = linearRenderable ? VK_FORMAT_R16G16B16A16_SFLOAT : PqFormat;
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_barriers.clear();
  g_copySource = VK_NULL_HANDLE;
  g_copyDestination = VK_NULL_HANDLE;
  g_copyCount = 0;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0}, UINT64_MAX,
                                       TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 1,
                             TEST::CommandApi());
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);

  const VkImageUsageFlags outputUsage = VULKAN_OUTPUT_TARGET_REQUIRED_USAGE;
  auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device,
                                      {TEST::Identity(), storage, {640, 360}, outputUsage});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    storage, 12);
  ASSERT_TRUE(outputPool.IsValid());

  VulkanOutputTargetLease outputLease;
  ASSERT_EQ(outputPool.Acquire(outputLease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken sourceCompletion;
  state.counter = 0;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(outputLease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(outputLease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

  auto sourceView = outputLease.View();
  VulkanCompletedPqOutput completed;
  completed.lease = std::move(outputLease);
  completed.view = sourceView;
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(candidate);
  completed.candidate = *candidate;
  completed.runtimeGeneration = 1;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  ASSERT_TRUE(completed.IsValid());

  auto realization = PqRealization();
  if (linearRenderable)
  {
    realization.format = storage;
    realization.channelDepth = 16;
    realization.storagePrecision = VulkanWaylandStoragePrecision::FLOAT16;
    realization.quantisationOwner = VulkanWaylandQuantisationOwner::VULKAN_FLOAT_ATTACHMENT;
    realization.ditherPolicy = VulkanWaylandDitherPolicy::NONE;
    realization.hdrPixelTransfer = VulkanHdrPixelTransfer::LINEAR;
    ASSERT_TRUE(realization.IsLinearHdrStorage());
  }
  auto swapchain = MakeSwapchain(false, false, linearRenderable, packedRenderable);
  ASSERT_EQ(swapchain.PresentationContract().requiredImageUsage,
            (linearRenderable || packedRenderable) ? VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE
                                                   : VULKAN_WAYLAND_COPY_IMAGE_USAGE);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), realization, swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *candidate, 1, {CaptureBarriers, CaptureCopy});

  ASSERT_EQ(executor.Execute(0), VulkanWaylandPresentationStatus::SUCCESS);
  // The source lease remains pending on the exact presentation-copy token;
  // completion of the producer alone must not make its storage reusable.
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::PENDING);
  ASSERT_EQ(g_copyCount, 1U);
  EXPECT_EQ(g_copySource, TEST::Image);
  EXPECT_EQ(g_copyDestination, SwapchainImage);
  EXPECT_EQ(g_copySourceLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  EXPECT_EQ(g_copyDestinationLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(g_copyRegion.srcSubresource.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(g_copyRegion.dstSubresource.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(g_copyRegion.extent.width, 640U);
  EXPECT_EQ(g_copyRegion.extent.height, 360U);
  EXPECT_EQ(swapchain.Format(), storage);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  ASSERT_EQ(g_barriers.size(), 3U);
  EXPECT_EQ(g_barriers[0].images[0].image, TEST::Image);
  EXPECT_EQ(g_barriers[0].images[0].oldLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(g_barriers[0].images[0].newLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  EXPECT_EQ(g_barriers[1].srcStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(g_barriers[1].dstStage, VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(g_barriers[1].images[0].srcAccessMask, 0U);
  EXPECT_EQ(g_barriers[1].images[0].dstAccessMask, VK_ACCESS_TRANSFER_WRITE_BIT);
  EXPECT_EQ(g_barriers[1].images[0].image, SwapchainImage);
  EXPECT_EQ(g_barriers[1].images[0].oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(g_barriers[1].images[0].newLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(g_barriers[2].images[0].image, TEST::Image);
  EXPECT_EQ(g_barriers[2].images[0].newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(g_barriers[2].images[1].image, SwapchainImage);
  EXPECT_EQ(g_barriers[2].images[1].newLayout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::PENDING);
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::PENDING);
  state.counter = executor.CompletionToken().timelineValue;
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::COMPLETE);
  EXPECT_FALSE(executor.HasCompletedSource());
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::FREE);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
}
} // namespace

TEST(VulkanPqWaylandPresentationExecutorTest, CopiesCompletedPqDirectlyToPackedTenBitSwapchain)
{
  QualifyPqCopy(false);
}

TEST(VulkanPqWaylandPresentationExecutorTest, CopiesCompletedLinearHdrToRenderableSwapchain)
{
  QualifyPqCopy(true);
}

TEST(VulkanPqWaylandPresentationExecutorTest, CopiesCompletedPackedPqToRenderableSwapchain)
{
  QualifyPqCopy(false, true);
}

TEST(VulkanPqWaylandPresentationExecutorTest,
     UnreadyAcquireFenceKeepsPresentationCopyOffGraphicsQueue)
{
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_acquireCalls = 0;
  g_acquireFenceStatusCalls = 0;
  g_submitWaitCounts.clear();
  g_copyCount = 0;
  g_acquireFenceStatus = VK_NOT_READY;
  g_lastAcquireTimeout = UINT64_MAX;
  g_lastAcquireSemaphore = RenderSemaphore;
  g_lastAcquireFence = VK_NULL_HANDLE;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0}, UINT64_MAX,
                                       TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto commandApi = TEST::CommandApi();
  commandApi.queueSubmit = CaptureQueueSubmit;
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 2,
                             commandApi);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device,
                                      {TEST::Identity(), PqFormat, {640, 360},
                                       VULKAN_OUTPUT_TARGET_REQUIRED_USAGE});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    PqFormat, 12);
  ASSERT_TRUE(outputPool.IsValid());
  VulkanOutputTargetLease lease;
  ASSERT_EQ(outputPool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken sourceCompletion;
  state.counter = 0;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
  VulkanCompletedPqOutput completed;
  completed.view = lease.View();
  completed.lease = std::move(lease);
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(candidate);
  completed.candidate = *candidate;
  completed.runtimeGeneration = 1;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  ASSERT_TRUE(completed.IsValid());

  auto swapchain = MakeSwapchain(true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *candidate, 1, {CaptureBarriers, CaptureCopy});
  state.events.clear();
  std::optional<VulkanWaylandPresentOperation> operation;
  unsigned initialHookCalls{};
  unsigned feedbackBegins{};
  unsigned feedbackFinishes{};
  VulkanWaylandNativeFeedbackOwner feedbackOwner;
  feedbackOwner.beginIssue = [&](const VulkanWaylandPresentOperationIdentity&, bool& created) {
    ++feedbackBegins;
    created = true;
    return true;
  };
  feedbackOwner.finishIssue = [&](const VulkanWaylandPresentOperationIdentity&,
                                  const VulkanWaylandPresentOperation&) { ++feedbackFinishes; };
  executor.SetNativeFeedbackOwner(feedbackOwner);
  {
    const auto initialHook = [&](const VulkanWaylandPresentOperationIdentity&) {
      ++initialHookCalls;
      return false;
    };
    EXPECT_EQ(executor.Execute(0, 12345, &operation, initialHook),
              VulkanWaylandPresentationStatus::ACQUIRE_PENDING);
  }
  EXPECT_EQ(initialHookCalls, 0U);
  EXPECT_FALSE(operation);
  EXPECT_EQ(g_acquireCalls, 1U);
  EXPECT_EQ(g_lastAcquireTimeout, 0U)
      << "host-observable acquire never waits inside vkAcquireNextImageKHR";
  EXPECT_EQ(g_lastAcquireSemaphore, VK_NULL_HANDLE);
  EXPECT_EQ(g_lastAcquireFence, AcquireFence);
  EXPECT_EQ(g_acquireFenceStatusCalls, 1U);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "CommandPool::Submit"), 0);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::COMPLETE)
      << "the pending acquire retains A's output but does not create a presentation-read command";
  VulkanCompletionToken independentCompletion;
  auto independentCommandApi = TEST::CommandApi();
  independentCommandApi.queueSubmit = CaptureQueueSubmit;
  VulkanCommandPool independentCommands(TEST::Device, queues, TEST::Identity(), {2, 0}, 1,
                                        independentCommandApi);
  ASSERT_EQ(independentCommands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording independentVideoWork;
  ASSERT_EQ(independentCommands.Begin(independentVideoWork, TEST::Identity()),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(independentCommands.End(independentVideoWork, TEST::Identity()),
            VulkanCommandEndStatus::SUCCESS);
  const VulkanCommandSubmitSynchronization noExternalWait{};
  ASSERT_EQ(independentCommands.Submit(independentVideoWork, TEST::Identity(), completion,
                                       noExternalWait, independentCompletion),
            VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_TRUE(independentCompletion.IsValid());
  ASSERT_EQ(g_submitWaitCounts.size(), 1U);
  EXPECT_EQ(g_submitWaitCounts.front(), 0U)
      << "independent same-queue work is accepted while acquire is unresolved";
  EXPECT_TRUE(executor.CompletedSource()->lease.IsValid());
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::COMPLETE);

  EXPECT_EQ(feedbackBegins, 0U);
  EXPECT_EQ(feedbackFinishes, 0U);
  g_acquireFenceStatus = VK_SUCCESS;
  EXPECT_EQ(lifecycle.ResumeAcquiredImage(swapchain, executor.AcquiredImage()),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(g_acquireCalls, 1U);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(feedbackBegins, 0U);
  unsigned resumedHookCalls{};
  VulkanWaylandPresentOperationIdentity witnessed;
  const auto resumedStatus = executor.Reconcile(
      [&](const VulkanWaylandPresentOperationIdentity& identity) {
        ++resumedHookCalls;
        witnessed = identity;
        return true;
      }, &operation);
  EXPECT_EQ(initialHookCalls, 0U);
  EXPECT_EQ(resumedHookCalls, 1U);
  EXPECT_EQ(feedbackBegins, 1U);
  EXPECT_EQ(feedbackFinishes, 1U);
  ASSERT_TRUE(operation);
  EXPECT_EQ(operation->identity, witnessed);
  EXPECT_EQ(operation->enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  EXPECT_EQ(resumedStatus, VulkanWaylandPresentationStatus::PENDING)
      << "invalidInput=" << static_cast<int>(executor.InvalidInputReason())
      << " acquireStatusCalls=" << g_acquireFenceStatusCalls
      << " acquires=" << g_acquireCalls;
  EXPECT_EQ(g_acquireCalls, 1U) << "the exact acquired image is resumed, never reacquired";
  EXPECT_EQ(g_acquireFenceStatusCalls, 2U);
  EXPECT_EQ(g_copyCount, 1U);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "CommandPool::Submit"), 2)
      << "one independent submit and exactly one presentation copy";
  ASSERT_EQ(g_submitWaitCounts.size(), 2U);
  EXPECT_EQ(g_submitWaitCounts[1], 0U)
      << "the presentation-copy submit has no acquire binary wait after its fence was observed";
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(executor.Reconcile({}, &operation), VulkanWaylandPresentationStatus::PENDING);
  EXPECT_FALSE(operation);
  state.counter = executor.CompletionToken().timelineValue;
  EXPECT_EQ(executor.Reconcile({}, &operation), VulkanWaylandPresentationStatus::COMPLETE);
  EXPECT_FALSE(operation);
}

TEST(VulkanPqWaylandPresentationExecutorTest,
     StalePermitCancelsPendingAcquireOnlyAfterExactFenceAndNeverCopies)
{
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_acquireCalls = 0;
  g_acquireFenceStatusCalls = 0;
  g_releaseAcquiredImageCalls = 0;
  g_submitWaitCounts.clear();
  g_copyCount = 0;
  g_acquireFenceStatus = VK_NOT_READY;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0},
                                       UINT64_MAX, TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto commandApi = TEST::CommandApi();
  commandApi.queueSubmit = CaptureQueueSubmit;
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 2, commandApi);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device,
                                      {TEST::Identity(), PqFormat, {640, 360},
                                       VULKAN_OUTPUT_TARGET_REQUIRED_USAGE});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    PqFormat, 12);
  ASSERT_TRUE(outputPool.IsValid());
  VulkanOutputTargetLease lease;
  ASSERT_EQ(outputPool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken sourceCompletion;
  state.counter = 0;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

  VulkanCompletedPqOutput completed;
  completed.view = lease.View();
  completed.lease = std::move(lease);
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(candidate);
  completed.candidate = *candidate;
  completed.runtimeGeneration = 1;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  auto [permit, ticket] = MakePermitFor(completed);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(permit.IsValid());
  ASSERT_TRUE(completed.IsValid());

  auto swapchain = MakeSwapchain(true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  PermitProbe permitProbe;
  const KODI::VIDEO::VideoPresentationPermitCallbacks callbacks{
      &permitProbe, BeginPermitIssue, FinishPermitIssue, ValidatePermit, CancelPermit};
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *candidate, 1, {CaptureBarriers, CaptureCopy}, permit, callbacks);

  EXPECT_EQ(executor.Execute(0, 12345), VulkanWaylandPresentationStatus::ACQUIRE_PENDING);
  ASSERT_EQ(lifecycle.State(executor.AcquiredImage().index), VulkanWaylandImageState::ACQUIRED);
  ASSERT_TRUE(executor.HasCompletedSource());
  EXPECT_EQ(outputPool.State(0), VulkanOutputTargetState::COMPLETE);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(g_acquireCalls, 1U);

  permitProbe.valid = false; // The exact ticket/source loses freshness before acquire readiness.
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING);
  EXPECT_EQ(executor.CancelAcquireRequest(), VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING);
  EXPECT_EQ(permitProbe.cancellations, 1U);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 0U);
  EXPECT_EQ(g_acquireCalls, 1U);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(lifecycle.State(executor.AcquiredImage().index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_TRUE(executor.HasCompletedSource())
      << "the exact PQ source lease stays owned until acquire readiness proves release legal";

  g_acquireFenceStatus = VK_SUCCESS;
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED);
  EXPECT_EQ(permitProbe.cancellations, 1U);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 1U);
  EXPECT_EQ(g_acquireCalls, 1U);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::FREE);
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 1U)
      << "duplicate owner reconciliation cannot release the acquired image twice";
  EXPECT_FALSE(outputPool.HasOutstandingOwnership());
}

TEST(VulkanPqWaylandPresentationExecutorTest,
     SupersededPreSubmitAcquireRetainsExactImageUntilPriorPresentRelease)
{
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_acquireCalls = 0;
  g_presentCalls = 0;
  g_fenceCreateCalls = 0;
  g_acquireFenceStatusCalls = 0;
  g_releaseAcquiredImageCalls = 0;
  g_submitWaitCounts.clear();
  g_copyCount = 0;
  g_acquireFenceStatus = VK_SUCCESS;
  g_presentFenceStatus = VK_NOT_READY;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0},
                                       UINT64_MAX, TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto commandApi = TEST::CommandApi();
  commandApi.queueSubmit = CaptureQueueSubmit;
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 2, commandApi);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);

  // Establish a real accepted native present on the single swapchain image. The subsequent
  // executor acquire is therefore the same image and must wait on this operation's release.
  auto swapchain = MakeSwapchain(true, true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandAcquiredImage priorAcquire;
  ASSERT_EQ(lifecycle.Acquire(swapchain, 0, 0, priorAcquire),
            VulkanWaylandFrameStatus::SUCCESS);
  state.counter = 0;
  VulkanCompletionToken priorCompletion;
  ASSERT_EQ(completion.IssueMarker(priorCompletion), VulkanCompletionIssueStatus::SUCCESS);
  priorCompletion.presentationGeneration = swapchain.Generation();
  ASSERT_EQ(lifecycle.MarkSubmitted(priorAcquire, priorCompletion),
            VulkanWaylandFrameStatus::SUCCESS);
  VulkanWaylandPresentOperation priorPresent;
  ASSERT_EQ(lifecycle.Present(swapchain, queues, {2, 0}, priorAcquire, priorPresent),
            VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(priorPresent.identity.IsValid());
  ASSERT_TRUE(priorPresent.releaseFenceRequired);
  EXPECT_EQ(priorPresent.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  ASSERT_EQ(swapchain.PollPresentRelease(priorPresent.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  ASSERT_EQ(g_presentCalls, 1U);

  auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device,
                                      {TEST::Identity(), PqFormat, {640, 360},
                                       VULKAN_OUTPUT_TARGET_REQUIRED_USAGE});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    PqFormat, 12);
  ASSERT_TRUE(outputPool.IsValid());
  VulkanOutputTargetLease lease;
  ASSERT_EQ(outputPool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  state.counter = priorCompletion.timelineValue;
  VulkanCompletionToken sourceCompletion;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

  VulkanCompletedPqOutput completed;
  completed.view = lease.View();
  completed.lease = std::move(lease);
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(candidate);
  completed.candidate = *candidate;
  completed.runtimeGeneration = 1;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  auto [permit, ticket] = MakePermitFor(completed);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(permit.IsValid());
  ASSERT_TRUE(completed.IsValid());

  PermitProbe permitProbe;
  const KODI::VIDEO::VideoPresentationPermitCallbacks callbacks{
      &permitProbe, BeginPermitIssue, FinishPermitIssue, ValidatePermit, CancelPermit};
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *candidate, 1, {CaptureBarriers, CaptureCopy}, permit, callbacks);

  EXPECT_EQ(executor.Execute(0, 0),
            VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING);
  ASSERT_TRUE(executor.IsWaitingForPresentRelease());
  ASSERT_TRUE(executor.AcquiredImage().IsValid());
  EXPECT_EQ(executor.AcquiredImage().index, priorAcquire.index);
  EXPECT_EQ(lifecycle.State(priorAcquire.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_TRUE(executor.HasCompletedSource());
  EXPECT_TRUE(outputPool.HasOutstandingOwnership());
  EXPECT_EQ(g_presentCalls, 1U) << "waiting for the prior release does not submit a new present";
  EXPECT_EQ(g_copyCount, 0U) << "no presentation copy is issued before the acquire is usable";

  // Supersession revokes the exact presentation intent. The acquired image and output remain
  // owned while their previous native presentation is still in use.
  EXPECT_EQ(executor.CancelAcquireRequest(),
            VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING);
  EXPECT_EQ(permitProbe.cancellations, 1U);
  EXPECT_TRUE(executor.HasCompletedSource());
  EXPECT_TRUE(outputPool.HasOutstandingOwnership());
  EXPECT_EQ(lifecycle.State(priorAcquire.index), VulkanWaylandImageState::ACQUIRED);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 0U);
  EXPECT_EQ(g_presentCalls, 1U);

  // The exact prior-present fence is the release event. Owner observation first records that
  // release in the lifecycle; the retained cancellation then abandons only this acquired image.
  g_presentFenceStatus = VK_SUCCESS;
  lifecycle.ProgressAcceptedWsi(swapchain);
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED);
  EXPECT_FALSE(executor.IsWaitingForPresentRelease()) << "TERMINAL_RELEASE_FLAG";
  EXPECT_FALSE(executor.IsPending()) << "TERMINAL_RELEASE_FLAG";
  EXPECT_FALSE(executor.AcquiredImage().IsValid());
  EXPECT_FALSE(executor.HasCompletedSource());
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED);
  EXPECT_EQ(permitProbe.cancellations, 1U);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 1U);
  EXPECT_EQ(g_presentCalls, 1U) << "cancellation never submits a second native present";
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(lifecycle.State(priorAcquire.index), VulkanWaylandImageState::FREE);
  EXPECT_FALSE(outputPool.HasOutstandingOwnership());
}

TEST(VulkanPqWaylandPresentationExecutorTest,
     PermitRevokedAtIssueReleasesTheCopiedImageAndEndsOwnershipOnlyAfterCopyCompletion)
{
  // A seek can revoke the exact permit between the presentation copy submit and
  // vkQueuePresentKHR. The acquired image then holds a completed-but-unpresented copy. The
  // executor must give that image back to the WSI once the copy completes and then report that
  // it owns nothing, so its graph can drop it. Before this, the executor stayed forever and every
  // later PQ presentation (and runtime quiescence at stop) waited on it.
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_acquireCalls = 0;
  g_acquireFenceStatusCalls = 0;
  g_releaseAcquiredImageCalls = 0;
  g_submitWaitCounts.clear();
  g_copyCount = 0;
  g_acquireFenceStatus = VK_SUCCESS;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0},
                                       UINT64_MAX, TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto commandApi = TEST::CommandApi();
  commandApi.queueSubmit = CaptureQueueSubmit;
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 2, commandApi);
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto image = CreateVulkanOwnedImage(TEST::ImageApi(), Physical, TEST::Device,
                                      {TEST::Identity(), PqFormat, {640, 360},
                                       VULKAN_OUTPUT_TARGET_REQUIRED_USAGE});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    PqFormat, 12);
  ASSERT_TRUE(outputPool.IsValid());
  VulkanOutputTargetLease lease;
  ASSERT_EQ(outputPool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken sourceCompletion;
  state.counter = 0;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(lease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

  VulkanCompletedPqOutput completed;
  completed.view = lease.View();
  completed.lease = std::move(lease);
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(candidate);
  completed.candidate = *candidate;
  completed.runtimeGeneration = 1;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  auto [permit, ticket] = MakePermitFor(completed);
  ASSERT_TRUE(ticket.IsValid());
  ASSERT_TRUE(permit.IsValid());
  ASSERT_TRUE(completed.IsValid());

  auto swapchain = MakeSwapchain(true);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  PermitProbe permitProbe;
  permitProbe.issueAccepted = false; // the render manager revokes the permit at issue
  const KODI::VIDEO::VideoPresentationPermitCallbacks callbacks{
      &permitProbe, BeginPermitIssue, FinishPermitIssue, ValidatePermit, CancelPermit};
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *candidate, 1, {CaptureBarriers, CaptureCopy}, permit, callbacks);

  EXPECT_EQ(executor.Execute(0, 12345), VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED);
  EXPECT_EQ(permitProbe.issueAttempts, 1U);
  EXPECT_EQ(g_copyCount, 1U) << "the copy was already submitted when issue was refused";
  EXPECT_EQ(executor.State(), VulkanWaylandPresentationStatus::CONTAINED);
  EXPECT_TRUE(executor.IsPending()) << "a contained copy is reconciled by its owner";
  EXPECT_FALSE(executor.HasReleasedOwnership());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::SUBMITTED);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 0U);

  // The copy has not completed: the image and source stay owned.
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::CONTAINED);
  EXPECT_FALSE(executor.HasReleasedOwnership());
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::SUBMITTED);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 0U);
  EXPECT_TRUE(outputPool.HasOutstandingOwnership());

  // The exact copy completes: the image goes back to the WSI and ownership ends.
  state.counter = executor.CompletionToken().timelineValue;
  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::COMPLETION_FAILED);
  EXPECT_TRUE(executor.HasReleasedOwnership());
  EXPECT_FALSE(executor.IsPending());
  EXPECT_EQ(g_releaseAcquiredImageCalls, 1U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::FREE);
  EXPECT_FALSE(outputPool.HasOutstandingOwnership());

  EXPECT_EQ(executor.Reconcile(), VulkanWaylandPresentationStatus::COMPLETION_FAILED);
  EXPECT_EQ(g_releaseAcquiredImageCalls, 1U) << "the image is released exactly once";
  EXPECT_EQ(g_copyCount, 1U) << "a revoked frame is never presented or copied again";
}

TEST(VulkanPqWaylandPresentationExecutorTest, PqPathRejectsSdrSwapchainContract)
{
  VulkanWaylandPresentationFormatContract sdr;
  EXPECT_FALSE(sdr.IsValidFor(PqFormat, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_TRUE(PqContract().IsValidFor(PqFormat, VK_COLOR_SPACE_PASS_THROUGH_EXT));
  EXPECT_FALSE(PqContract().IsValidFor(VK_FORMAT_B8G8R8A8_UNORM,
                                      VK_COLOR_SPACE_PASS_THROUGH_EXT));
}

TEST(VulkanPqWaylandPresentationExecutorTest,
     RejectsCompletedOutputFromAnotherCandidateBeforeSwapchainAcquire)
{
  TEST::DrawFixtureState state;
  TEST::g_state = &state;
  struct StateReset
  {
    ~StateReset() { TEST::g_state = nullptr; }
  } resetState;
  g_barriers.clear();
  g_copyCount = 0;
  g_acquireCalls = 0;

  VulkanQueueAuthority queues(TEST::Identity(), {{{2, 0}, TEST::Queue}});
  VulkanCompletionAuthority completion(TEST::Device, queues, TEST::Identity(), {2, 0}, UINT64_MAX,
                                       TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandPool commands(TEST::Device, queues, TEST::Identity(), {2, 0}, 1,
                             TEST::CommandApi());
  ASSERT_EQ(commands.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);

  auto image = CreateVulkanOwnedImage(
      TEST::ImageApi(), Physical, TEST::Device,
      {TEST::Identity(), PqFormat, {640, 360}, VULKAN_OUTPUT_TARGET_REQUIRED_USAGE});
  ASSERT_NE(image.image, nullptr);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, TEST::Identity(),
      VulkanOffscreenNativeApi{CaptureBarriers}));
  VulkanOutputTargetPool outputPool(std::move(targets), completion, TEST::Identity(), {640, 360},
                                    PqFormat, 12);
  ASSERT_TRUE(outputPool.IsValid());

  VulkanOutputTargetLease outputLease;
  ASSERT_EQ(outputPool.Acquire(outputLease), VulkanOutputTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken sourceCompletion;
  state.counter = 0;
  ASSERT_EQ(completion.IssueMarker(sourceCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(outputLease.MarkSubmitted(sourceCompletion), VulkanOutputTargetPoolStatus::PENDING);
  state.counter = sourceCompletion.timelineValue;
  ASSERT_EQ(outputPool.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_TRUE(outputLease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_UNDEFINED,
                                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

  const auto p2 = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  const auto p3 = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  ASSERT_TRUE(p2);
  ASSERT_TRUE(p3);
  VulkanCompletedPqOutput completed;
  completed.lease = std::move(outputLease);
  completed.view = completed.lease.View();
  completed.source = {2, 0, 1, 3, 4, TEST::Identity()};
  completed.executionContext = TEST::Identity();
  completed.candidate = *p2;
  completed.runtimeGeneration = 2;
  completed.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  completed.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  completed.range = KODI::VIDEO::OutputColorRange::FULL;
  completed.alpha = VulkanPqOutputAlphaContract::OPAQUE;
  completed.signalEnvelope = {0.0F, 1.0F, 0.0F, 10000.0F,
                              completed.view.handle.targetGeneration};
  completed.outputTransformGeneration = 15;
  completed.completion = sourceCompletion;
  ASSERT_TRUE(completed.IsValid());

  const auto exactViewHandle = completed.view.handle;
  ++completed.view.handle.targetGeneration;
  EXPECT_FALSE(completed.IsValid());
  completed.view.handle = exactViewHandle;
  ++completed.signalEnvelope.targetGeneration;
  EXPECT_FALSE(completed.IsValid());
  completed.signalEnvelope.targetGeneration = exactViewHandle.targetGeneration;
  ASSERT_TRUE(completed.IsValid());

  auto swapchain = MakeSwapchain();
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
      {2, 0}, TEST::Identity(), *p3, 3, {CaptureBarriers, CaptureCopy});

  EXPECT_EQ(executor.Execute(0), VulkanWaylandPresentationStatus::INVALID_INPUT);
  EXPECT_EQ(executor.InvalidInputReason(), VulkanWaylandPresentationInvalidInput::SOURCE_FORMAT);
  EXPECT_TRUE(executor.HasCompletedSource());
  EXPECT_EQ(g_acquireCalls, 0U);
  EXPECT_EQ(g_copyCount, 0U);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::FREE);
}
