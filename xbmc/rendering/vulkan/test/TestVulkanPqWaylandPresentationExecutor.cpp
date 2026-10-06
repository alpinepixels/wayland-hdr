#include "rendering/vulkan/VulkanPqWaylandPresentationExecutor.h"

#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <gtest/gtest.h>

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
const VkImageView SwapchainView = reinterpret_cast<VkImageView>(0x115);
const VkSemaphore AcquireSemaphore = reinterpret_cast<VkSemaphore>(0x116);
const VkSemaphore RenderSemaphore = reinterpret_cast<VkSemaphore>(0x117);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x118);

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
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice,
                                          const VkImageViewCreateInfo*,
                                          const VkAllocationCallbacks*,
                                          VkImageView* out)
{
  *out = SwapchainView;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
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
                                             uint64_t,
                                             VkSemaphore,
                                             VkFence,
                                             uint32_t* index)
{
  ++g_acquireCalls;
  *index = 0;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL PresentImage(VkQueue, const VkPresentInfoKHR*)
{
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

VulkanWaylandSwapchain MakeSwapchain()
{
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
  EXPECT_EQ(swapchain.Create(request, {CreateSwapchain, DestroySwapchain, GetImages, CreateView,
                                       DestroyView, CreateSemaphore, DestroySemaphore, AcquireImage,
                                       PresentImage}),
            VulkanWaylandSwapchainStatus::SUCCESS);
  return swapchain;
}
} // namespace

TEST(VulkanPqWaylandPresentationExecutorTest, CopiesCompletedPqDirectlyToPackedTenBitSwapchain)
{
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
                                      {TEST::Identity(), PqFormat, {640, 360}, outputUsage});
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

  auto swapchain = MakeSwapchain();
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanPqWaylandPresentationExecutor executor(
      std::move(completed), PqRealization(), swapchain, lifecycle, commands, completion, queues,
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
  EXPECT_EQ(swapchain.Format(), PqFormat);
  EXPECT_EQ(lifecycle.State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(g_barriers.size(), 3U);
  EXPECT_EQ(g_barriers[0].images[0].image, TEST::Image);
  EXPECT_EQ(g_barriers[0].images[0].oldLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(g_barriers[0].images[0].newLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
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
