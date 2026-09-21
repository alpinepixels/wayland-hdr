#include "rendering/vulkan/VulkanCompositionFrameExecutor.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"
#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/PresentationResources.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
VkImageMemoryBarrier g_outputBarrier{};

void GuiBegin(VkCommandBuffer, const VkRenderingInfo*) {}
void GuiEnd(VkCommandBuffer) {}
void GuiBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
void GuiViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) {}
void GuiScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*) {}
void GuiVertex(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer*, const VkDeviceSize*) {}
void GuiIndex(VkCommandBuffer, VkBuffer, VkDeviceSize, VkIndexType) {}
void GuiDescriptors(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
                    const VkDescriptorSet*, uint32_t, const uint32_t*) {}
void GuiPush(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void*) {}
void GuiDrawIndexed(VkCommandBuffer, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {}

void VKAPI_CALL CompositionOutputBarrier(VkCommandBuffer,
                                         VkPipelineStageFlags,
                                         VkPipelineStageFlags,
                                         VkDependencyFlags,
                                         uint32_t,
                                         const VkMemoryBarrier*,
                                         uint32_t,
                                         const VkBufferMemoryBarrier*,
                                         uint32_t imageBarrierCount,
                                         const VkImageMemoryBarrier* imageBarriers)
{
  g_state->events.emplace_back("OutputLayoutBarrier");
  if (imageBarrierCount == 1 && imageBarriers)
    g_outputBarrier = imageBarriers[0];
}

VulkanGuiOffscreenDrawNativeApi GuiApi()
{
  return {GuiBegin, GuiEnd, GuiBindPipeline, GuiViewport, GuiScissor, GuiVertex, GuiIndex,
          GuiDescriptors, GuiPush, GuiDrawIndexed};
}

void CompositionBind(VkCommandBuffer commandBuffer, VkPipelineBindPoint bindPoint,
                     VkPipeline pipeline)
{
  KODI::RENDERING::VULKAN::TEST::BindPipeline(commandBuffer, bindPoint, pipeline);
}
void CompositionViewport(VkCommandBuffer commandBuffer, uint32_t first, uint32_t count,
                         const VkViewport* viewport)
{
  KODI::RENDERING::VULKAN::TEST::SetViewport(commandBuffer, first, count, viewport);
}
void CompositionScissor(VkCommandBuffer commandBuffer, uint32_t first, uint32_t count,
                        const VkRect2D* scissor)
{
  KODI::RENDERING::VULKAN::TEST::SetScissor(commandBuffer, first, count, scissor);
}
void CompositionDescriptors(VkCommandBuffer commandBuffer, VkPipelineBindPoint bindPoint,
                            VkPipelineLayout layout, uint32_t firstSet, uint32_t count,
                            const VkDescriptorSet* sets, uint32_t dynamicCount,
                            const uint32_t* dynamicOffsets)
{
  g_state->events.emplace_back("BindDescriptorSets");
}
void CompositionPush(VkCommandBuffer commandBuffer, VkPipelineLayout layout,
                     VkShaderStageFlags stages, uint32_t offset, uint32_t size,
                     const void* values)
{
  g_state->events.emplace_back("PushConstants");
}
void CompositionDraw(VkCommandBuffer commandBuffer, uint32_t vertexCount, uint32_t instanceCount,
                     uint32_t firstVertex, uint32_t firstInstance)
{
  g_state->events.emplace_back("Draw");
}

VulkanCompositionNativeApi CompositionApi()
{
  return {BeginRendering, EndRendering, CompositionBind, CompositionViewport, CompositionScissor,
          CompositionDescriptors, CompositionPush, CompositionDraw};
}

void ExpectCompositionScope(const DrawFixtureState& state, bool firstUseBarrier)
{
  std::vector<std::string> expected{"CommandPool::Begin"};
  if (firstUseBarrier)
    expected.emplace_back("OutputLayoutBarrier");
  const std::vector<std::string> tail{"BeginRendering", "BindPipeline", "SetViewport",
                                      "SetScissor", "BindDescriptorSets", "PushConstants",
                                      "Draw", "EndRendering", "CommandPool::End",
                                      "CommandPool::Submit"};
  expected.insert(expected.end(), tail.begin(), tail.end());
  ASSERT_GE(state.events.size(), expected.size());
  EXPECT_TRUE(std::equal(expected.rbegin(), expected.rend(), state.events.rbegin()));
  EXPECT_EQ(state.attachment.imageView, View);
  EXPECT_EQ(state.attachment.imageLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(state.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_DONT_CARE);
  EXPECT_EQ(state.attachment.storeOp, VK_ATTACHMENT_STORE_OP_STORE);
  EXPECT_EQ(state.rendering.renderArea.offset.x, 0);
  EXPECT_EQ(state.rendering.renderArea.offset.y, 0);
  EXPECT_EQ(state.rendering.renderArea.extent.width, 4U);
  EXPECT_EQ(state.rendering.renderArea.extent.height, 4U);
  EXPECT_EQ(state.rendering.layerCount, 1U);
  EXPECT_EQ(state.rendering.colorAttachmentCount, 1U);
}

GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 19};
}

std::unique_ptr<VulkanGraphicsPipeline> MakePipeline()
{
  const VulkanDevice device(reinterpret_cast<VkInstance>(0x11),
                            reinterpret_cast<VkPhysicalDevice>(0x12), Device, nullptr, 3, 3,
                            Queue, Queue, Context(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                            {BeginRendering, EndRendering});
  const VulkanGraphicsPipelineRequest request{
      Context(), VulkanGuiWorkingTargetContract::FORMAT, QualificationVertexShaderWords,
      QualificationFragmentShaderWords, {}, {}, {}, {}, {}, false};
  auto result = CreateVulkanGraphicsPipeline(device, request, PipelineApi());
  return std::move(result.pipeline);
}

// This fixture deliberately uses the existing native seams to construct the
// production resource graph. It does not synthesize leases or mutate slot
// state.
class VulkanCompositionFrameExecutorFixture : public testing::Test
{
protected:
  DrawFixtureState state;
  std::unique_ptr<VulkanQueueAuthority> queues;
  std::unique_ptr<VulkanCommandPool> commands;
  std::unique_ptr<VulkanCompletionAuthority> completion;
  std::unique_ptr<VulkanGuiFrameExecutor> guiFrame;
  std::unique_ptr<VulkanGuiTargetPool> guiPool;
  std::unique_ptr<VulkanCompositionTargetPool> outputPool;
  std::unique_ptr<VulkanGraphicsPipeline> pipeline;
  VulkanCompletedVideoTargetPublication videoPublication;
  VideoPictureIdentity source{1, 2, 3};
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool> videoPool;
  KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* videoTarget{};
  std::unique_ptr<VulkanDevice> device;

  void SetUp() override
  {
    g_state = &state;
    queues = std::make_unique<VulkanQueueAuthority>(Context(),
        std::vector<VulkanQueueAuthority::QueueBinding>{{{{2, 0}, Queue}}});
    commands = std::make_unique<VulkanCommandPool>(Device, *queues, Context(), VulkanQueueCoordinate{2, 0}, 16,
                                                   CommandApi());
    ASSERT_EQ(commands->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    completion = std::make_unique<VulkanCompletionAuthority>(Device, *queues, Context(),
                                                               VulkanQueueCoordinate{2, 0}, UINT64_MAX,
                                                               CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    device = std::make_unique<VulkanDevice>(reinterpret_cast<VkInstance>(0x10), Physical, Device,
                                            nullptr, 2, 2, Queue, Queue, Context(),
                                            std::vector<std::string>{VK_KHR_SWAPCHAIN_EXTENSION_NAME},
                                            UINT64_MAX, VulkanDynamicRenderingCommands{BeginRendering, EndRendering});
    pipeline = MakePipeline();
    ASSERT_TRUE(pipeline);
    ASSERT_TRUE(BuildGuiFixture());
    ASSERT_TRUE(BuildVideoFixture());
    ASSERT_TRUE(BuildOutputFixture(false));
  }

  void TearDown() override
  {
    outputPool.reset(); guiPool.reset(); guiFrame.reset(); pipeline.reset();
    videoPublication.Invalidate(); videoTarget = nullptr; videoPool.reset();
    completion.reset(); commands.reset(); queues.reset(); device.reset();
    g_state = nullptr;
  }

  bool BuildGuiFixture()
  {
    std::unique_ptr<VulkanGuiPipelineSet> pipelines;
    const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
    VulkanGuiPipelineSetRequest request{Context(), VulkanGuiWorkingTargetContract::FORMAT,
                                       reinterpret_cast<VkDescriptorSetLayout>(0xe2), words, words,
                                       PipelineApi()};
    if (CreateVulkanGuiPipelineSet(*device, request, pipelines) != VulkanGuiPipelineSetStatus::SUCCESS)
    {
      return false;
    }
    auto image = CreateVulkanOwnedImage(ImageApi(), Physical, Device,
                                        {Context(), VulkanGuiWorkingTargetContract::FORMAT, {4, 4},
                                         VulkanGuiWorkingTargetContract::USAGE});
    if (!image.image)
    {
      return false;
    }
    auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), *commands,
                                                          *completion, Context(), OffscreenApi());
    VulkanOffscreenTransaction transition;
    state.counter = completion->LastAllocatedValue();
    const auto transitionBegin = target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition);
    if (transitionBegin == VulkanOffscreenTransitionStatus::SUCCESS)
      state.counter = UINT64_MAX;
    const auto transitionPoll = transitionBegin == VulkanOffscreenTransitionStatus::SUCCESS
                                    ? target->Poll(transition)
                                    : VulkanOffscreenPollStatus::INVALID_TRANSACTION;
    if (transitionBegin != VulkanOffscreenTransitionStatus::SUCCESS ||
        transitionPoll != VulkanOffscreenPollStatus::COMPLETE)
    {
      return false;
    }
    guiFrame = std::make_unique<VulkanGuiFrameExecutor>(
        std::move(target), std::move(pipelines),
        Physical, Device, *commands, *completion, Context(), VulkanGuiGeometryNativeApi{}, GuiApi());
    if (guiFrame->State() != VulkanGuiFrameExecutorState::READY)
    {
      return false;
    }
    VulkanGuiFrameTransaction transaction;
    state.counter = completion->LastAllocatedValue();
    const auto begin = guiFrame->BeginFrame();
    const auto end = begin == VulkanGuiFrameStatus::SUCCESS ? guiFrame->EndFrame(transaction)
                                                              : VulkanGuiFrameStatus::INVALID_STATE;
    if (end == VulkanGuiFrameStatus::SUCCESS)
      state.counter = UINT64_MAX;
    const auto poll = end == VulkanGuiFrameStatus::SUCCESS ? guiFrame->Poll(transaction)
                                                            : VulkanGuiOffscreenPollStatus::INVALID_TRANSACTION;
    if (begin != VulkanGuiFrameStatus::SUCCESS || end != VulkanGuiFrameStatus::SUCCESS ||
        poll != VulkanGuiOffscreenPollStatus::COMPLETE)
    {
      return false;
    }
    auto completed = guiFrame->TakeCompletedTarget();
    if (!completed || !completed->target)
    {
      return false;
    }
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    targets.emplace_back(std::move(completed->target));
    guiPool = std::make_unique<VulkanGuiTargetPool>(std::move(targets), *completion, Context(), VkExtent2D{4, 4}, 11);
    return guiPool->SlotCount() == 1;
  }

  bool BuildVideoFixture()
  {
    return BuildVideoFixture(false);
  }

  bool RebuildVideo(bool hdr)
  {
    videoPublication.Invalidate();
    videoTarget = nullptr;
    videoPool.reset();
    return BuildVideoFixture(hdr);
  }

  bool BuildVideoFixture(bool hdr)
  {
    static pl_log_t log;
    static pl_gpu_t gpu;
    VulkanLibplaceboRenderTargetApi api{ImageApi(), [](pl_gpu, const pl_vulkan_wrap_params*) { return reinterpret_cast<pl_tex>(0x61); },
                                        [](pl_gpu, pl_tex* texture) { *texture = nullptr; },
                                        [](pl_gpu, const pl_vulkan_release_params*) {},
                                        [](pl_gpu, const pl_vulkan_hold_params* params) {
                                          *params->out_layout = VK_IMAGE_LAYOUT_GENERAL;
                                          return true;
                                        }};
    CVulkanLibplaceboRenderTargetProvider provider(*device, api);
    const auto backend = KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot{
        &log, &gpu, Context(), {}, true,
        {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, 7}};
    videoPool = std::make_unique<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool>(1);
    const auto reservation = videoPool->Reserve({0, 1}, source, {}, [&] {
      auto result = provider.Create(backend, {Context(), 4, 4});
      return result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS
                 ? std::move(result.target) : nullptr;
    });
    if (!reservation.IsAccepted())
    {
      return false;
    }
    const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work{{0, 1},
                                                              KODI::VIDEO::LIBPLACEBO::PresentationResourceLease::Primary({0, 1}),
                                                              1, {}};
    if (!videoPool->Commit(reservation, work))
    {
      return false;
    }
    videoTarget = reservation.target;
    auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*videoTarget);
    if (!physical)
    {
      return false;
    }
    const auto content = KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity{
        videoTarget->Descriptor().identity, work, 4};
    if (videoTarget->ReserveContent(content, source, Context()) !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS ||
        videoTarget->CommitContent(content, Context()) !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS ||
        videoTarget->RegisterWork(work, content, source, Context()) !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS ||
        videoTarget->MarkContentSubmission(content, true, Context()) !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS ||
        videoTarget->ReconcileWork({Context(), work, KODI::VIDEO::LIBPLACEBO::RendererCompletionState::COMPLETE}) !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS)
      return false;
    if (!physical->ReleaseToLibplacebo(Context(), videoTarget->Descriptor().identity.targetGeneration,
                                       physical->ImageGeneration()))
      return false;
    VkImageLayout layout{};
    if (!physical->HoldFromLibplacebo(Context(), videoTarget->Descriptor().identity.targetGeneration,
                                      physical->ImageGeneration(), Semaphore, 1, layout))
      return false;
    physical->MarkCompletion();
    VulkanCompletedVideoTargetCandidate candidate{source, work, content, Context(),
      videoTarget->Descriptor().identity.targetGeneration, physical->ImageGeneration(),
      {Context(), {2, 0}, Semaphore, 1},
      {KODI::VIDEO::GuiColorModel::RGB, hdr ? KODI::VIDEO::GuiColorPrimaries::BT2020
                                           : KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR, KODI::VIDEO::GuiColorDomainQualification::QUALIFIED}, true, true,
      KODI::VIDEO::LinearSignalEnvelope::Unknown(
          {KODI::VIDEO::GuiColorModel::RGB,
           hdr ? KODI::VIDEO::GuiColorPrimaries::BT2020 : KODI::VIDEO::GuiColorPrimaries::BT709,
           KODI::VIDEO::GuiColorTransfer::LINEAR,
           KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
          videoTarget->Descriptor().identity.targetGeneration),
      {}};
    return videoPublication.Publish(*videoPool, *videoTarget, candidate, source) ==
           VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
  }

  bool BuildOutputFixture(bool hdr)
  {
    auto image = CreateVulkanOwnedImage(ImageApi(), Physical, Device,
                                        {Context(), VulkanGuiWorkingTargetContract::FORMAT, {4, 4},
                                         VulkanGuiWorkingTargetContract::USAGE});
    if (!image.image)
      return false;
    auto offscreenApi = OffscreenApi();
    offscreenApi.cmdPipelineBarrier = CompositionOutputBarrier;
    auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), *commands, *completion,
                                                          Context(), offscreenApi);
    if (target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
        target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED)
      return false;
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    targets.emplace_back(std::move(target));
    outputPool = std::make_unique<VulkanCompositionTargetPool>(std::move(targets), *completion,
                                                                Context(), VkExtent2D{4, 4},
                                                                hdr ? VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                                                                    : VulkanCompositionWorkingMode::SDR_LINEAR_BT709,
                                                                hdr ? 22 : 21);
    return outputPool->SlotCount() == 1;
  }

  bool ProduceGuiLease(std::optional<VulkanGuiCompletedTargetLease>& lease)
  {
    VulkanGuiFrameTransaction transaction;
    state.counter = completion->LastAllocatedValue();
    return guiPool->AcquireForGui(*guiFrame) == VulkanGuiTargetPoolStatus::ACQUIRED &&
           guiFrame->BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
           guiFrame->EndFrame(transaction) == VulkanGuiFrameStatus::SUCCESS &&
           guiPool->MarkGuiPending(transaction) == VulkanGuiTargetPoolStatus::ACQUIRED &&
           (state.counter = UINT64_MAX, guiFrame->Poll(transaction)) == VulkanGuiOffscreenPollStatus::COMPLETE &&
           guiPool->CompleteGuiFrame(*guiFrame, transaction, true, lease) ==
               VulkanGuiTargetPoolStatus::ACQUIRED;
  }
};
}

TEST(VulkanCompositionFrameExecutorTest, InvalidInputIsRejectedBeforeAcquisition)
{
  DrawFixtureState state;
  g_state = &state;
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  VulkanQueueAuthority queues(Context(), {{{{2, 0}, reinterpret_cast<VkQueue>(0x41)}}});
  VulkanCompletionAuthority completion(reinterpret_cast<VkDevice>(0x21), queues, Context(),
                                       {2, 0});
  VulkanGuiTargetPool gui({}, completion, Context(), {64, 32}, 1);
  VulkanCompositionTargetPool output({}, completion, Context(), {64, 32},
                                     VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCommandPool commands;
  VulkanCompletedVideoTargetPublication video;
  VulkanCompositionFrameExecutor executor(video, gui, output, commands, completion, *pipeline,
                                          Context());
  EXPECT_EQ(executor.Execute({}), VulkanCompositionFrameStatus::INVALID_INPUT);
  pipeline.reset();
  g_state = nullptr;
}

TEST(VulkanCompositionFrameExecutorTest, EmptyOutputPoolFailsWithoutSubmission)
{
  DrawFixtureState state;
  g_state = &state;
  auto pipeline = MakePipeline();
  ASSERT_TRUE(pipeline);
  VulkanQueueAuthority queues(Context(), {{{{2, 0}, reinterpret_cast<VkQueue>(0x41)}}});
  VulkanCompletionAuthority completion(reinterpret_cast<VkDevice>(0x21), queues, Context(),
                                       {2, 0});
  VulkanGuiTargetPool gui({}, completion, Context(), {64, 32}, 1);
  VulkanCompositionTargetPool output({}, completion, Context(), {64, 32},
                                     VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCommandPool commands;
  VulkanCompletedVideoTargetPublication video;
  VulkanCompositionFrameExecutor executor(video, gui, output, commands, completion, *pipeline,
                                          Context());
  VulkanCompositionFrameInput input;
  input.source = {1, 2, 3};
  EXPECT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::INVALID_INPUT);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  pipeline.reset();
  g_state = nullptr;
}

TEST_F(VulkanCompositionFrameExecutorFixture, SdrTransactionPendingThenCompletesExactlyOnce)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();

  VulkanCompositionFrameExecutor executor(
      videoPublication, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd1), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = {0, 0, 4, 4};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  ExpectCompositionScope(state, true);
  EXPECT_EQ(g_outputBarrier.oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(g_outputBarrier.newLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(executor.CompositionRecordCount(), 1U);
  EXPECT_EQ(executor.SubmissionCount(), 1U);
  EXPECT_EQ(executor.MarkerAttachmentCount(), 3U);
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::PENDING);
  auto preparation = outputPool->ObservePreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(preparation->producedLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_FALSE(preparation->view.IsValid());

  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  preparation = outputPool->ObservePreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->view.format, VulkanGuiWorkingTargetContract::FORMAT);
  EXPECT_EQ(completed->view.extent.width, 4U);
  EXPECT_EQ(completed->view.extent.height, 4U);
  EXPECT_EQ(completed->view.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(completed->view.mode, VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  EXPECT_EQ(completed->executionContext, Context());
  EXPECT_TRUE(completed->IsValid());
  EXPECT_FALSE(completed->signalEnvelope.IsKnown());
  EXPECT_TRUE(completed->signalEnvelope.IsAssociatedWith(completed->view.identity.targetGeneration));
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
}

TEST_F(VulkanCompositionFrameExecutorFixture, HdrTransactionUsesTheRealExecutorPath)
{
  ASSERT_TRUE(RebuildVideo(true));
  outputPool.reset();
  ASSERT_TRUE(BuildOutputFixture(true));
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();

  VulkanCompositionFrameExecutor executor(
      videoPublication, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd2), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = {0, 0, 4, 4};
  input.mode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  ExpectCompositionScope(state, true);
  EXPECT_EQ(g_outputBarrier.oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(g_outputBarrier.newLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(executor.CompositionRecordCount(), 1U);
  EXPECT_EQ(executor.SubmissionCount(), 1U);
  EXPECT_EQ(executor.MarkerAttachmentCount(), 3U);
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->view.mode, VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(completed->view.format, VulkanGuiWorkingTargetContract::FORMAT);
  EXPECT_EQ(completed->view.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_TRUE(completed->IsValid());
}

TEST_F(VulkanCompositionFrameExecutorFixture, RepeatedStaticInputsUseIndependentMarkers)
{
  VulkanCompositionFrameExecutor executor(videoPublication, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  auto run = [&]() {
    const auto submissionsBefore = executor.SubmissionCount();
    const auto markersBefore = executor.MarkerAttachmentCount();
    std::optional<VulkanGuiCompletedTargetLease> guiLease;
    EXPECT_TRUE(ProduceGuiLease(guiLease));
    const auto video = videoPublication.Current();
    EXPECT_TRUE(video);
    const auto guiView = guiLease->View();
    EXPECT_TRUE(guiView.IsValid());
    const auto guiImageView = guiView.ImageView();
    const auto guiLayout = guiView.Layout();

    VulkanCompositionFrameInput input;
    input.source = source;
    input.guiLease = std::move(*guiLease);
    input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd3), video->consumerImageView,
                         guiImageView, video->consumerLayout, guiLayout, Context()};
    input.videoPlacement = {0, 0, 4, 4};
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;

    state.counter = 0;
    EXPECT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
    EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
    state.counter = completion->LastAllocatedValue();
    EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
    EXPECT_FALSE(executor.RearmForNextFrame());
    auto completed = executor.TakeCompleted();
    EXPECT_TRUE(completed.has_value());
    EXPECT_EQ(executor.SubmissionCount(), submissionsBefore + 1);
    EXPECT_EQ(executor.MarkerAttachmentCount(), markersBefore + 3);
    return completed;
  };

  auto first = run();
  ASSERT_TRUE(first);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "OutputLayoutBarrier"), 1);
  const auto firstImage = first->view.image;
  const auto firstGeneration = first->view.identity.targetGeneration;
  ASSERT_EQ(first->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(executor.RearmForNextFrame());

  auto second = run();
  ASSERT_TRUE(second);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "OutputLayoutBarrier"), 1);
  EXPECT_EQ(second->view.image, firstImage);
  EXPECT_EQ(second->view.identity.targetGeneration, firstGeneration);
  EXPECT_NE(second->view.identity.slotGeneration, 0U);
  EXPECT_EQ(second->view.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(second->mode, VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       FirstUseBarrierIsDiscardedOnPreSubmitAbortAndRetried)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto initialFreeSlots = commands->FreeSlots();
  const VkImageView firstGuiImageView = guiView.ImageView();
  const VkImageLayout firstGuiLayout = guiView.Layout();

  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd6), video->consumerImageView,
                       firstGuiImageView, video->consumerLayout, firstGuiLayout, Context()};
  input.videoPlacement = {0, 0, 4, 4};
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  auto invalidApi = CompositionApi();
  invalidApi.bindPipeline = nullptr;
  VulkanCompositionFrameExecutor failedExecutor(videoPublication, *guiPool, *outputPool,
                                                 *commands, *completion, *pipeline, Context(),
                                                 invalidApi);
  ASSERT_TRUE(input.source.IsPresentationAdmissible());
  ASSERT_TRUE(input.guiLease.IsValid());
  ASSERT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_TRUE(input.descriptors.executionContext.IsValid());
  ASSERT_EQ(input.descriptors.mode, input.compositionMode);
  ASSERT_TRUE(input.guiReferenceWhiteIsSdr);
  ASSERT_TRUE(input.guiPremultipliedAlpha);
  state.counter = 0;
  EXPECT_EQ(failedExecutor.Execute(std::move(input)),
            VulkanCompositionFrameStatus::COMPOSITION_RECORD_FAILED);
  EXPECT_EQ(failedExecutor.SubmissionCount(), 0U);
  EXPECT_EQ(commands->FreeSlots(), initialFreeSlots);
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::FREE);
  auto preparation = outputPool->ObservePreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "OutputLayoutBarrier"), 1);

  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto retryVideo = videoPublication.Current();
  ASSERT_TRUE(retryVideo);
  const auto retryGuiView = guiLease->View();
  const VkImageView retryGuiImageView = retryGuiView.ImageView();
  const VkImageLayout retryGuiLayout = retryGuiView.Layout();
  VulkanCompositionFrameInput retry;
  retry.source = source;
  retry.guiLease = std::move(*guiLease);
  retry.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd7), retryVideo->consumerImageView,
                       retryGuiImageView, retryVideo->consumerLayout, retryGuiLayout, Context()};
  retry.videoPlacement = {0, 0, 4, 4};
  retry.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  retry.guiReferenceWhiteIsSdr = true;
  retry.guiPremultipliedAlpha = true;

  VulkanCompositionFrameExecutor retryExecutor(videoPublication, *guiPool, *outputPool,
                                                *commands, *completion, *pipeline, Context(),
                                                CompositionApi());
  state.counter = 0;
  ASSERT_EQ(retryExecutor.Execute(std::move(retry)), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_EQ(std::count(state.events.begin(), state.events.end(), "OutputLayoutBarrier"), 2);
  preparation = outputPool->ObservePreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_UNDEFINED);
  ASSERT_EQ(retryExecutor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(retryExecutor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  preparation = outputPool->ObservePreparation();
  ASSERT_TRUE(preparation);
  EXPECT_EQ(preparation->view.layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  auto completed = retryExecutor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_TRUE(completed->IsValid());
}

TEST_F(VulkanCompositionFrameExecutorFixture, OutputAcquisitionFailureReleasesPreIssueReads)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto guiImageView = guiView.ImageView();
  const auto guiLayout = guiView.Layout();

  outputPool.reset();
  outputPool = std::make_unique<VulkanCompositionTargetPool>(
      std::vector<std::unique_ptr<VulkanOffscreenTarget>>{}, *completion, Context(),
      VkExtent2D{4, 4}, VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 23);
  VulkanCompositionFrameExecutor executor(videoPublication, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd4), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = {0, 0, 4, 4};
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  EXPECT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  EXPECT_EQ(executor.MarkerAttachmentCount(), 0U);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::FREE);
}

TEST_F(VulkanCompositionFrameExecutorFixture, CompletionFailureContainsIssuedTransaction)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto guiImageView = guiView.ImageView();
  const auto guiLayout = guiView.Layout();

  VulkanCompositionFrameExecutor executor(videoPublication, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd5), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = {0, 0, 4, 4};
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::CONTAINED);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::CONTAINED);
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state.counterResult = VK_SUCCESS;
}
