#include "rendering/vulkan/VulkanCompositionFrameExecutor.h"
#include "rendering/vulkan/test/VulkanCompletedVideoTargetPublicationTestAccess.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"
#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanSdrOutputExecutor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/PresentationResources.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"
#include "utils/FlightRecorder.h"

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
std::vector<float> g_guiClearAlpha;
pl_fmt_t* g_videoTargetFormat{};
pl_tex_t* g_videoTargetTexture{};

class ScopedVideoTargetWrapperState final
{
public:
  ScopedVideoTargetWrapperState(pl_fmt_t& format, pl_tex_t& texture)
  {
    g_videoTargetFormat = &format;
    g_videoTargetTexture = &texture;
  }

  ~ScopedVideoTargetWrapperState()
  {
    g_videoTargetFormat = nullptr;
    g_videoTargetTexture = nullptr;
  }

  ScopedVideoTargetWrapperState(const ScopedVideoTargetWrapperState&) = delete;
  ScopedVideoTargetWrapperState& operator=(const ScopedVideoTargetWrapperState&) = delete;
};

pl_tex WrapVideoTarget(pl_gpu, const pl_vulkan_wrap_params* params)
{
  if (!params || !g_videoTargetFormat || !g_videoTargetTexture)
    return nullptr;

  *g_videoTargetFormat = {};
  g_videoTargetFormat->type = PL_FMT_FLOAT;
  g_videoTargetFormat->num_components = 4;
  g_videoTargetFormat->num_planes = 0;
  g_videoTargetFormat->component_depth[0] = 16;
  g_videoTargetFormat->component_depth[1] = 16;
  g_videoTargetFormat->component_depth[2] = 16;
  g_videoTargetFormat->component_depth[3] = 16;
  g_videoTargetFormat->sample_order[0] = 0;
  g_videoTargetFormat->sample_order[1] = 1;
  g_videoTargetFormat->sample_order[2] = 2;
  g_videoTargetFormat->sample_order[3] = 3;
  g_videoTargetFormat->caps =
      static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);

  *g_videoTargetTexture = {};
  g_videoTargetTexture->params.w = params->width;
  g_videoTargetTexture->params.h = params->height;
  g_videoTargetTexture->params.format = g_videoTargetFormat;
  g_videoTargetTexture->params.renderable = true;
  g_videoTargetTexture->params.sampleable = true;
  return g_videoTargetTexture;
}

void GuiClear(VkCommandBuffer, uint32_t count, const VkClearAttachment* attachments,
              uint32_t, const VkClearRect*)
{
  if (count == 1 && attachments)
    g_guiClearAlpha.push_back(attachments->clearValue.color.float32[3]);
}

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

VkResult VKAPI_PTR AllocateDistinctGuiCommandBuffers(
    VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* buffers)
{
  if (!info || !buffers)
    return VK_ERROR_INITIALIZATION_FAILED;
  for (uint32_t i = 0; i < info->commandBufferCount; ++i)
    buffers[i] = reinterpret_cast<VkCommandBuffer>(0x510 + 0x10 * i);
  return VK_SUCCESS;
}

VulkanCommandNativeApi CompositionCommandApi()
{
  auto api = CommandApi();
  api.allocateCommandBuffers = AllocateDistinctGuiCommandBuffers;
  return api;
}

VkResult VKAPI_PTR CreateDistinctGuiImage(VkDevice, const VkImageCreateInfo*,
                                           const VkAllocationCallbacks*, VkImage* image)
{
  *image = reinterpret_cast<VkImage>(0x710 + 0x10 * g_state->imageCreate++);
  return VK_SUCCESS;
}

VkResult VKAPI_PTR CreateDistinctGuiImageView(VkDevice, const VkImageViewCreateInfo*,
                                               const VkAllocationCallbacks*, VkImageView* view)
{
  *view = reinterpret_cast<VkImageView>(0x910 + 0x10 * g_state->viewCreate++);
  return VK_SUCCESS;
}

VulkanOwnedImageNativeApi CompositionGuiImageApi()
{
  auto api = ImageApi();
  api.createImage = CreateDistinctGuiImage;
  api.createImageView = CreateDistinctGuiImageView;
  return api;
}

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
          GuiDescriptors, GuiPush, GuiDrawIndexed, GuiClear};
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

class TestVideoGraphProvider final : public VulkanRuntimeVideoGraphProvider
{
public:
  TestVideoGraphProvider(VulkanCompletedVideoTargetPublication& publication,
                         GraphicsExecutionContextIdentity context,
                         uint64_t runtimeGeneration)
    : m_publication(publication), m_context(context), m_runtimeGeneration(runtimeGeneration)
  {
  }

  const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept override
  {
    return m_context;
  }
  uint64_t RuntimeGeneration() const noexcept override { return m_runtimeGeneration; }
  VulkanVideoReadLeaseOwnership ObserveReadLeaseOwnership(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      const VulkanCompletedVideoTargetReadLease& lease) const noexcept override
  {
    // Models the graph's nonblocking claim: the next N observations find the producer
    // transaction active on another thread.
    if (m_busyObservations > 0)
    {
      --m_busyObservations;
      return VulkanVideoReadLeaseOwnership::BUSY;
    }
    return snapshot.key.runtimeGeneration == m_runtimeGeneration &&
                   snapshot.key.executionContext == m_context &&
                   m_publication.IsExactReadLease(snapshot, lease)
               ? VulkanVideoReadLeaseOwnership::OWNED
               : VulkanVideoReadLeaseOwnership::NOT_OWNED;
  }
  void SimulateProducerClaimBusy(uint32_t observations) noexcept
  {
    m_busyObservations = observations;
  }
  VulkanCompletedVideoTargetReadStatus PollReadCompletions() noexcept override
  {
    return m_publication.PollReadCompletions();
  }

  std::optional<VulkanCompletedVideoTargetSnapshot> ObserveExact(
      const VideoPictureIdentity& source,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> operation,
      uint64_t rendererExecutionGeneration) const noexcept
  {
    return m_publication.ObserveExact(source, std::move(operation), m_runtimeGeneration,
                                      rendererExecutionGeneration);
  }
  VulkanCompletedVideoTargetReadStatus AcquireExactRead(
      const VulkanCompletedVideoTargetSnapshot& snapshot,
      VulkanCompletionAuthority& completion,
      VulkanCompletedVideoTargetReadLease& lease) noexcept
  {
    if (snapshot.key.runtimeGeneration != m_runtimeGeneration ||
        snapshot.key.executionContext != m_context)
      return VulkanCompletedVideoTargetReadStatus::STALE_CONTEXT;
    return m_publication.AcquireStableRead(snapshot, m_context, completion, lease);
  }

private:
  VulkanCompletedVideoTargetPublication& m_publication;
  GraphicsExecutionContextIdentity m_context;
  uint64_t m_runtimeGeneration{};
  mutable uint32_t m_busyObservations{};
};

KODI::VIDEO::VideoSignalEnvelopePolicyDecision QualifyTestYuvEnvelope(uint64_t targetGeneration)
{
  using namespace KODI::VIDEO;
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto source = BuildUnknownVideoSourceColorState(4, 4, 4, 4, AV_PIX_FMT_YUV420P10LE, encoding);
  source.classification = VideoSourceClassification::SDR;

  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 4};
  request.source = source;
  request.importedLayout.importedTextureCount = source.layout.pixelStructure.planeCount;
  request.importedLayout.libplaceboPlaneCount = source.layout.pixelStructure.planeCount;
  request.importedLayout.packing = source.layout.packing;
  for (uint8_t index = 0; index < source.layout.pixelStructure.planeCount; ++index)
  {
    const auto& plane = source.layout.pixelStructure.planes[index];
    request.importedLayout.planes[index] = {plane.componentCount, plane.widthShift,
                                            plane.heightShift};
  }
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::DIRECT;
  request.rendererGeneration = 1;
  request.rendererExecutionGeneration = 1;
  request.displayGeneration = 1;
  request.settingsGeneration = 1;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.processing.path = ProcessingPath::DIRECT;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::POLICY_FALLBACK;
  environment.displayGeneration = request.displayGeneration;
  environment.settingsGeneration = request.settingsGeneration;
  request.outputEnvironment = environment;

  KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderParamsBuilder paramsBuilder;
  const auto prepared = paramsBuilder.Build(request);
  if (!prepared.IsSuccess())
  {
    ADD_FAILURE() << "Test libplacebo render parameters failed to build: status="
                  << static_cast<int>(prepared.status);
    return {};
  }
  const auto gain = paramsBuilder.QualifyOneToOneSamplerFamily(prepared.prepared->Params());
  const auto decision = ResolveVideoSignalEnvelopePolicy(source, request, gain, 4, 4, true,
                                                         targetGeneration);
  return decision;
}

std::unique_ptr<VulkanGraphicsPipeline> MakePipeline(VkFormat format)
{
  const VulkanDevice device(reinterpret_cast<VkInstance>(0x11),
                            reinterpret_cast<VkPhysicalDevice>(0x12), Device, nullptr, 3, 3,
                            Queue, Queue, Context(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                            {BeginRendering, EndRendering});
  const VulkanGraphicsPipelineRequest request{
      Context(), format, QualificationVertexShaderWords,
      QualificationFragmentShaderWords, {}, {}, {}, {}, {}, false};
  auto result = CreateVulkanGraphicsPipeline(device, request, PipelineApi());
  return std::move(result.pipeline);
}

std::unique_ptr<VulkanGraphicsPipeline> MakePipeline()
{
  return MakePipeline(VulkanGuiWorkingTargetContract::FORMAT);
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
  TestVideoGraphProvider videoProvider{videoPublication, Context(), 1};
  VideoPictureIdentity source{1, 2, 3};
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool> videoPool;
  KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* videoTarget{};
  std::optional<VulkanCompletedVideoTargetCandidate> videoCandidate;
  std::unique_ptr<VulkanDevice> device;
  pl_fmt_t videoTargetFormat{};
  pl_tex_t videoTargetTexture{};

  void SetUp() override
  {
    g_state = &state;
    queues = std::make_unique<VulkanQueueAuthority>(Context(),
        std::vector<VulkanQueueAuthority::QueueBinding>{{{{2, 0}, Queue}}});
    commands = std::make_unique<VulkanCommandPool>(Device, *queues, Context(), VulkanQueueCoordinate{2, 0}, 16,
                                                   CompositionCommandApi());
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
    auto image = CreateVulkanOwnedImage(CompositionGuiImageApi(), Physical, Device,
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
    auto successorImage = CreateVulkanOwnedImage(
        CompositionGuiImageApi(), Physical, Device,
        {Context(), VulkanGuiWorkingTargetContract::FORMAT, {4, 4},
         VulkanGuiWorkingTargetContract::USAGE});
    if (!successorImage.image)
      return false;
    auto successorTarget = std::make_unique<VulkanOffscreenTarget>(
        std::move(successorImage.image), *commands, *completion, Context(), OffscreenApi());
    if (successorTarget->State() != VulkanOffscreenTargetState::READY)
      return false;
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    targets.emplace_back(std::move(completed->target));
    targets.emplace_back(std::move(successorTarget));
    guiPool = std::make_unique<VulkanGuiTargetPool>(std::move(targets), *completion, Context(), VkExtent2D{4, 4}, 11);
    return guiPool->SlotCount() == 2;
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

  bool RebuildVideoForPreparation()
  {
    videoPublication.Invalidate();
    videoTarget = nullptr;
    videoPool.reset();
    return BuildVideoFixture(false, true, false);
  }

  bool BuildVideoFixture(
      bool hdr,
      bool qualifyYuvEnvelope = false,
      bool publishCurrent = true,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity fieldRealization = {},
      std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket = std::nullopt,
      std::optional<bool> rpuAttached = std::nullopt)
  {
    static pl_log_t log;
    static pl_gpu_t gpu;
    VulkanLibplaceboRenderTargetApi api{ImageApi(), WrapVideoTarget,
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
    ScopedVideoTargetWrapperState wrapperState{videoTargetFormat, videoTargetTexture};
    const auto reservation = videoPool->Reserve({0, 1}, source, fieldRealization, [&] {
      auto result = provider.Create(
          backend, {Context(), 4, 4,
                    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
      return result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus::SUCCESS
                 ? std::move(result.target) : nullptr;
    });
    if (!reservation.IsAccepted())
    {
      return false;
    }
    const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work{
        {0, 1}, KODI::VIDEO::LIBPLACEBO::PresentationResourceLease::Primary({0, 1}), 1,
        fieldRealization};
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
    const auto colorDomain = KODI::VIDEO::GuiCompositionColorDomain{
      KODI::VIDEO::GuiColorModel::RGB,
      hdr ? KODI::VIDEO::GuiColorPrimaries::BT2020 : KODI::VIDEO::GuiColorPrimaries::BT709,
      KODI::VIDEO::GuiColorTransfer::LINEAR,
      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    const auto envelopePolicy = qualifyYuvEnvelope
                                    ? QualifyTestYuvEnvelope(
                                          videoTarget->Descriptor().identity.targetGeneration)
                                    : KODI::VIDEO::VideoSignalEnvelopePolicyDecision{
                                          KODI::VIDEO::LinearSignalEnvelope::Unknown(
                                              colorDomain,
                                              videoTarget->Descriptor().identity.targetGeneration),
                                          {}, {}};
    if (qualifyYuvEnvelope && !envelopePolicy.IsQualified())
    {
      ADD_FAILURE() << "YUV envelope policy did not qualify: kind="
                    << static_cast<int>(envelopePolicy.identity.kind);
      return false;
    }
    VulkanCompletedVideoTargetCandidate candidate{source, work, content, Context(),
      videoTarget->Descriptor().identity.targetGeneration, physical->ImageGeneration(),
      {Context(), {2, 0}, Semaphore, 1},
      colorDomain, true, true, envelopePolicy.envelope, envelopePolicy.identity, std::nullopt};
    candidate.workTicket = std::move(workTicket);
    candidate.qualifiedRpuRenderInputAttached = rpuAttached;
    videoCandidate = candidate;
    if (!publishCurrent)
      return true;
    const auto publicationStatus = videoPublication.Publish(
        *videoPool, *videoTarget, candidate, VideoSourceLifetimeIdentity::FromPicture(source));
    if (publicationStatus != VulkanCompletedVideoTargetPublicationStatus::SUCCESS)
      ADD_FAILURE() << "Video publication status=" << static_cast<int>(publicationStatus);
    return publicationStatus == VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
  }

  bool AcquirePreparationLease(
      VulkanCompletedVideoTargetPreparationReadLease& lease,
      KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot)
  {
    if (!videoCandidate || !videoPool || !videoTarget)
      return false;
    using namespace KODI::VIDEO;
    const PresentationTargetOutputProjection projection{
        OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
        OutputColorRange::FULL, OutputEncoding::SDR_BT709};
    const auto targetIdentity = BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{1},
        KODI::WINDOWING::PresentationDrawableGeneration{1}, projection,
        {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
         PresentationTargetAlphaRequirement::UNKNOWN});
    if (!targetIdentity)
    {
      ADD_FAILURE() << "preparation target identity was not constructed";
      return false;
    }
    ticket.identity = {1, 1};
    ticket.source = source;
    ticket.handle = {static_cast<int>(videoCandidate->work.slot.index),
                     videoCandidate->work.slot.generation};
    ticket.timelineGeneration = source.timelineGeneration;
    ticket.schedulerLifecycleGeneration = 1;
    ticket.rendererLifecycleGeneration = 1;
    ticket.rendererExecutionGeneration = 1;
    ticket.runtimeOwnerIdentity = 1;
    ticket.runtimeGeneration = 1;
    ticket.executionContextGeneration = Context().contextGeneration;
    ticket.presentationTargetGeneration = 1;
    ticket.presentationTargetIdentity = *targetIdentity;
    ticket.outputPolicyAuthorityIdentity = 1;
    ticket.outputPolicyGeneration = 1;
    ticket.rendererPolicyGeneration = 1;
    ticket.displayPolicyGeneration = 1;
    ticket.settingsPolicyGeneration = 1;
    if (!ticket.IsValid())
    {
      ADD_FAILURE() << "preparation ticket invalid: handle=" << ticket.handle.ToString()
                    << " sourceTimeline=" << source.timelineGeneration
                    << " targetIdentity=" << ticket.presentationTargetIdentity.IsValid();
      return false;
    }

    VideoSourceGeometry sourceGeometry;
    sourceGeometry.frame = source;
    sourceGeometry.layout.kind = VideoSourceLayoutKind::UNKNOWN;
    sourceGeometry.layout.decodedWidth = sourceGeometry.layout.visibleWidth =
        sourceGeometry.layout.codedWidth = 4;
    sourceGeometry.layout.decodedHeight = sourceGeometry.layout.visibleHeight =
        sourceGeometry.layout.codedHeight = 4;
    sourceGeometry.orientationOrigin = VideoSourceFactOrigin::FRAME;
    VideoSemanticGeometrySnapshot semantic;
    semantic.source = {0.0, 0.0, 1.0, 1.0};
    semantic.destination = {0.0, 0.0, 4.0, 4.0};
    semantic.view = semantic.destination;
    semantic.identity = {1};
    const auto geometry = MakeVideoPresentationGeometryPublication(sourceGeometry, semantic);
    if (!geometry)
    {
      ADD_FAILURE() << "preparation geometry publication was not constructed";
      return false;
    }
    snapshot = {ticket, *geometry, std::nullopt};

    auto candidate = *videoCandidate;
    candidate.workTicket = ticket;
    state.counter = completion->LastAllocatedValue();
    VulkanCompletionToken producerCompletion;
    if (completion->IssueMarker(producerCompletion) != VulkanCompletionIssueStatus::SUCCESS)
      return false;
    state.counter = producerCompletion.timelineValue;
    candidate.producerCompletion = producerCompletion;
    const auto retained = videoPublication.RetainForPreparation(
        *videoPool, *videoTarget, candidate, VideoSourceLifetimeIdentity::FromPicture(source));
    if (retained != VulkanCompletedVideoTargetPublicationStatus::SUCCESS)
    {
      ADD_FAILURE() << "RetainForPreparation status=" << static_cast<int>(retained);
      return false;
    }
    const auto acquired = videoPublication.AcquirePreparationRead(
        *videoPool, snapshot, *completion, lease);
    if (acquired != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      ADD_FAILURE() << "AcquirePreparationRead status=" << static_cast<int>(acquired);
    return acquired == VulkanCompletedVideoTargetReadStatus::ACQUIRED;
  }

  bool BuildOutputFixture(bool hdr, std::size_t targetCount = 1)
  {
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    for (std::size_t i = 0; i < targetCount; ++i)
    {
      auto image = CreateVulkanOwnedImage(ImageApi(), Physical, Device,
                                          {Context(), VulkanGuiWorkingTargetContract::FORMAT, {4, 4},
                                           VulkanGuiWorkingTargetContract::USAGE});
      if (!image.image)
        return false;
      auto offscreenApi = OffscreenApi();
      offscreenApi.cmdPipelineBarrier = CompositionOutputBarrier;
      auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), *commands,
                                                            *completion, Context(), offscreenApi);
      if (target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
          target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED)
        return false;
      targets.emplace_back(std::move(target));
    }
    outputPool = std::make_unique<VulkanCompositionTargetPool>(std::move(targets), *completion,
                                                                Context(), VkExtent2D{4, 4},
                                                                hdr ? VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                                                                    : VulkanCompositionWorkingMode::SDR_LINEAR_BT709,
                                                                hdr ? 22 : 21);
    return outputPool->SlotCount() == targetCount;
  }

  bool ProduceGuiLease(std::optional<VulkanGuiCompletedTargetLease>& lease,
                       std::optional<uint32_t> clear = std::nullopt)
  {
    VulkanGuiFrameTransaction transaction;
    state.counter = completion->LastAllocatedValue();
    return guiPool->AcquireForGui(*guiFrame) == VulkanGuiTargetPoolStatus::ACQUIRED &&
           guiFrame->BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
           (!clear || guiFrame->RecordClear(*clear) == VulkanGuiFrameStatus::SUCCESS) &&
           guiFrame->EndFrame(transaction) == VulkanGuiFrameStatus::SUCCESS &&
           guiPool->MarkGuiPending(transaction) == VulkanGuiTargetPoolStatus::ACQUIRED &&
           (state.counter = UINT64_MAX, guiFrame->Poll(transaction)) == VulkanGuiOffscreenPollStatus::COMPLETE &&
           guiPool->CompleteGuiFrame(*guiFrame, transaction, true, lease) ==
               VulkanGuiTargetPoolStatus::ACQUIRED;
  }

  bool AttachExactVideoRead(VulkanCompositionFrameInput& input)
  {
    const auto rendererExecutionGeneration =
        input.workTicket ? input.workTicket->rendererExecutionGeneration
                         : input.fieldOutputOperation
                               ? input.fieldOutputOperation->rendererExecutionGeneration
                               : uint64_t{1};
    const auto snapshot = videoProvider.ObserveExact(
        input.source, input.fieldOutputOperation, rendererExecutionGeneration);
    if (!snapshot)
      return false;
    VulkanCompletedVideoTargetReadLease lease;
    if (videoProvider.AcquireExactRead(*snapshot, *completion, lease) !=
        VulkanCompletedVideoTargetReadStatus::ACQUIRED)
      return false;
    const auto view = lease.View();
    if (!view.IsStructurallyValid())
      return false;
    input.videoTargetSnapshot = *snapshot;
    input.videoLease.emplace(std::move(lease));
    input.descriptors.videoImageView = view.imageView;
    input.descriptors.videoLayout = view.layout;
    return true;
  }

  VulkanCompositionFrameStatus ExecuteVideoInput(VulkanCompositionFrameExecutor& executor,
                                                  VulkanCompositionFrameInput input)
  {
    if (IsVideoCompositionMode(input.compositionMode) && !input.preparationVideoLease &&
        !input.videoLease && input.source.IsPresentationAdmissible())
    {
      // The fixture mirrors the production coordinator: select an immutable exact
      // publication snapshot, acquire its move-only read lease, then submit both.
      const auto rendererExecutionGeneration =
          input.workTicket ? input.workTicket->rendererExecutionGeneration
                           : input.fieldOutputOperation
                                 ? input.fieldOutputOperation->rendererExecutionGeneration
                                 : uint64_t{1};
      if (const auto snapshot = videoProvider.ObserveExact(
              input.source, input.fieldOutputOperation, rendererExecutionGeneration))
      {
        VulkanCompletedVideoTargetReadLease lease;
        if (videoProvider.AcquireExactRead(*snapshot, *completion, lease) ==
            VulkanCompletedVideoTargetReadStatus::ACQUIRED)
        {
          const auto view = lease.View();
          input.videoTargetSnapshot = *snapshot;
          input.videoLease.emplace(std::move(lease));
          input.descriptors.videoImageView = view.imageView;
          input.descriptors.videoLayout = view.layout;
        }
      }
    }
    return executor.Execute(std::move(input));
  }
};
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       CompositionPoolSnapshotEnumeratesOccupiedSlotsWithoutPollingOrAcquiring)
{
  ASSERT_TRUE(BuildOutputFixture(false, 2));
  std::array<VulkanCompositionTargetLease, 2> leases;
  std::array<VulkanCompletionToken, 2> tokens;
  // BuildGuiFixture leaves the fake counter at UINT64_MAX to observe its
  // completion. Restore the actual last-issued value before issuing new work.
  state.counter = completion->LastAllocatedValue();
  for (std::size_t index = 0; index < leases.size(); ++index)
  {
    auto& lease = leases[index];
    ASSERT_EQ(outputPool->Acquire(lease), VulkanCompositionTargetPoolStatus::ACQUIRED);
    ASSERT_EQ(completion->IssueMarker(tokens[index]), VulkanCompletionIssueStatus::SUCCESS);
    ASSERT_EQ(lease.MarkPending(tokens[index]), VulkanCompositionTargetPoolStatus::PENDING);
  }
  const auto beforePolls = state.counterQueries;
  for (std::size_t slot = 0; slot < leases.size(); ++slot)
  {
    const auto observation = outputPool->ObserveSlot(slot);
    ASSERT_TRUE(observation);
    EXPECT_EQ(observation->state, VulkanCompositionTargetSlotState::PENDING);
    EXPECT_EQ(observation->identity, leases[slot].Identity());
    EXPECT_EQ(observation->producerCompletion, tokens[slot]);
    EXPECT_TRUE(observation->targetValid);
  }
  EXPECT_EQ(state.counterQueries, beforePolls);
  VulkanCompositionTargetLease rejected;
  EXPECT_EQ(outputPool->Acquire(rejected), VulkanCompositionTargetPoolStatus::NO_SLOT_AVAILABLE);
  EXPECT_FALSE(rejected.IsValid());
  for (std::size_t slot = 0; slot < leases.size(); ++slot)
    EXPECT_EQ(outputPool->State(slot), VulkanCompositionTargetSlotState::PENDING);

  auto stale = leases[0].Identity();
  ++stale.targetGeneration;
  EXPECT_FALSE(outputPool->DependentReadCount(stale).has_value());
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
  VulkanCompositionFrameExecutor executor(gui, output, commands, completion, *pipeline,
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
  VulkanCompositionFrameExecutor executor(gui, output, commands, completion, *pipeline,
                                          Context());
  VulkanCompositionFrameInput input;
  input.source = {1, 2, 3};
  EXPECT_EQ(executor.Execute(std::move(input)), VulkanCompositionFrameStatus::INVALID_INPUT);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  pipeline.reset();
  g_state = nullptr;
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       RejectsCrossRuntimeGuiReadLeaseEvenInTheSameExecutionContext)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());

  // A shared device/context does not make a predecessor runtime's GUI slot a valid read
  // dependency for this composition graph. The exact pool generation identifies its owner.
  VulkanGuiTargetPool otherRuntimeGuiPool({}, *completion, Context(), {4, 4},
                                           guiPool->PoolGeneration() + 1);
  VulkanCompositionFrameExecutor executor(
      videoProvider, otherRuntimeGuiPool, *outputPool, *commands, *completion, *pipeline,
      Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd1), video->consumerImageView,
                       guiView.ImageView(), video->consumerLayout, guiView.Layout(), Context()};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  EXPECT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::INVALID_INPUT);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::FREE);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       ProducerClaimContentionIsNotStalenessAndTheSameFrameIsAdmittedOnRetry)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSlot = guiLease->Identity().slot;

  VulkanCompositionFrameExecutor executor(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  const auto makeInput = [&](VulkanGuiCompletedTargetLease lease)
  {
    VulkanCompositionFrameInput input;
    input.source = source;
    input.guiLease = std::move(lease);
    input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd1), video->consumerImageView,
                         guiImageView, video->consumerLayout, guiLayout, Context()};
    input.videoPlacement = CanonicalVideoPlacement(
        source, {4, 4}, {4, 4}, video->targetGeneration, video->imageGeneration);
    input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;
    return input;
  };

  // The exact, still-current read is offered while the producer holds the graph claim.
  auto contended = makeInput(std::move(*guiLease));
  ASSERT_TRUE(AttachExactVideoRead(contended));
  videoProvider.SimulateProducerClaimBusy(1);
  EXPECT_EQ(executor.Execute(std::move(contended)), VulkanCompositionFrameStatus::INVALID_INPUT);
  ASSERT_TRUE(executor.LastAdmissionReject());
  EXPECT_EQ(executor.LastAdmissionReject()->failedGate, 22U);
  EXPECT_EQ(executor.LastAdmissionReject()->videoReadPredicate, 0U);
  EXPECT_TRUE(executor.LastAdmissionReject()->ReturnedEveryInputLease());
  EXPECT_EQ(executor.State(), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  EXPECT_NE(guiPool->State(guiSlot), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_TRUE(videoPublication.Current());

  // Contention ended: the identical frame is admitted, and admission asks the provider once.
  auto retryLease = guiPool->AcquireCurrentContentLease();
  ASSERT_TRUE(retryLease);
  auto retry = makeInput(std::move(*retryLease));
  ASSERT_TRUE(AttachExactVideoRead(retry));
  state.counter = 0;
  ASSERT_EQ(executor.Execute(std::move(retry)), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_FALSE(executor.LastAdmissionReject());
  EXPECT_EQ(executor.SubmissionCount(), 1U);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       AdmissionRejectReturnsBothReadLeasesAndTheSameFrameIsAdmittedOnRetry)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSlot = guiLease->Identity().slot;

  VulkanCompositionFrameExecutor executor(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  const auto makeInput = [&](VulkanGuiCompletedTargetLease lease)
  {
    VulkanCompositionFrameInput input;
    input.source = source;
    input.guiLease = std::move(lease);
    input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd1), video->consumerImageView,
                         guiImageView, video->consumerLayout, guiLayout, Context()};
    input.videoPlacement = CanonicalVideoPlacement(
        source, {4, 4}, {4, 4}, video->targetGeneration, video->imageGeneration);
    input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;
    return input;
  };

  // The request's descriptor disagrees with its exact read lease: gate 21 refuses it.
  auto rejected = makeInput(std::move(*guiLease));
  ASSERT_TRUE(AttachExactVideoRead(rejected));
  // Any layout other than the lease's own makes the descriptor disagree with the read.
  rejected.descriptors.videoLayout = video->consumerLayout == VK_IMAGE_LAYOUT_GENERAL
                                         ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_GENERAL;
  ASSERT_NE(rejected.descriptors.videoLayout, video->consumerLayout);
  EXPECT_EQ(executor.Execute(std::move(rejected)), VulkanCompositionFrameStatus::INVALID_INPUT);
  ASSERT_TRUE(executor.LastAdmissionReject());
  EXPECT_EQ(executor.LastAdmissionReject()->failedGate, 21U);
  EXPECT_EQ(executor.LastAdmissionReject()->videoReadPredicate, 13U);
  EXPECT_TRUE(executor.LastAdmissionReject()->ReturnedEveryInputLease());
  EXPECT_EQ(executor.State(), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  EXPECT_FALSE(executor.HasGuiLease());
  EXPECT_FALSE(executor.HasVideoReadLease());

  // Returned, not abandoned: the GUI slot keeps its completed content and the video
  // publication is still current, so the identical frame is admitted on the next attempt.
  EXPECT_NE(guiPool->State(guiSlot), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_TRUE(videoPublication.Current());
  auto retryLease = guiPool->AcquireCurrentContentLease();
  ASSERT_TRUE(retryLease);
  ASSERT_TRUE(retryLease->IsValid());
  EXPECT_EQ(retryLease->Identity().slot, guiSlot);
  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, makeInput(std::move(*retryLease))),
            VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_FALSE(executor.LastAdmissionReject());
  EXPECT_EQ(executor.SubmissionCount(), 1U);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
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
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd1), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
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

TEST_F(VulkanCompositionFrameExecutorFixture,
       BobFieldOperationIdentitySurvivesVideoGuiCompositionAndSdrOutput)
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;

  const auto scan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      scan, MakeVideoExecutionScanStateFromSource(scan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);
  ASSERT_TRUE(requirement.HasCompleteRequiredFieldFacts());
  const auto fieldOperation =
      MakeVideoFieldOutputOperationIdentity(requirement, source, 17, 1, 0);
  ASSERT_TRUE(fieldOperation);
  ASSERT_TRUE(fieldOperation->sample.IsTopField());

  const auto targetIdentity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{1},
      KODI::WINDOWING::PresentationDrawableGeneration{1},
      {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
       OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  ASSERT_TRUE(targetIdentity);
  VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = source;
  ticket.handle = {0, 1};
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = fieldOperation->rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = 1;
  ticket.runtimeGeneration = fieldOperation->runtimeGeneration;
  ticket.executionContextGeneration = Context().contextGeneration;
  ticket.presentationTargetGeneration = 1;
  ticket.presentationTargetIdentity = *targetIdentity;
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP, RendererFieldPass::FIELD0, fieldOperation};
  videoPublication.Invalidate();
  videoTarget = nullptr;
  videoPool.reset();
  ASSERT_TRUE(BuildVideoFixture(false, true, true, realization, ticket, true));
  const auto* video = videoPublication.FindExact(source, *fieldOperation);
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->workTicket, ticket);
  ASSERT_EQ(video->fieldOutputOperation, fieldOperation);
  // A different Bob output from the same decoded picture cannot select field zero's evidence.
  const auto otherField = MakeVideoFieldOutputOperationIdentity(requirement, source, 17, 23, 1);
  ASSERT_TRUE(otherField);
  EXPECT_NE(*otherField, *fieldOperation);
  EXPECT_EQ(videoPublication.FindExact(source, *otherField), nullptr);

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto guiImageView = guiView.ImageView();
  const auto guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();
  ASSERT_TRUE(guiSignalEnvelope.IsKnown());

  VulkanCompositionFrameExecutor composition(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd3), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.guiLease = std::move(*guiLease);
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                 video->targetGeneration,
                                                 video->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                    GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiSignalEnvelope = guiSignalEnvelope;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.fieldOutputOperation = fieldOperation;

  ASSERT_NE(input.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_EQ(input.descriptors.mode, input.compositionMode);
  ASSERT_EQ(input.descriptors.executionContext, Context());
  ASSERT_TRUE(input.source.IsPresentationAdmissible());
  ASSERT_TRUE(input.workTicket->IsValid());
  ASSERT_TRUE(input.fieldOutputOperation->IsValid());
  ASSERT_EQ(input.fieldOutputOperation->source, input.workTicket->source);
  ASSERT_EQ(input.fieldOutputOperation->rendererExecutionGeneration,
            input.workTicket->rendererExecutionGeneration);
  ASSERT_EQ(input.fieldOutputOperation->runtimeGeneration, input.workTicket->runtimeGeneration);
  ASSERT_EQ(input.mode, VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  ASSERT_TRUE(input.videoPlacement.IsStructurallyValid());
  ASSERT_TRUE(input.guiLease.IsValid());
  ASSERT_TRUE(input.descriptors.IsValid(input.compositionMode));

  ASSERT_TRUE(AttachExactVideoRead(input));
  ASSERT_TRUE(input.videoTargetSnapshot->IsStructurallyValid());
  EXPECT_EQ(input.videoTargetSnapshot->key.source, input.source);
  EXPECT_EQ(input.videoTargetSnapshot->key.executionContext, Context());
  EXPECT_EQ(input.videoTargetSnapshot->key.workTicket, input.workTicket);
  EXPECT_EQ(input.videoTargetSnapshot->key.fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.videoLease->View().workTicket, input.workTicket);
  EXPECT_EQ(input.videoLease->View().fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.descriptors.videoImageView, input.videoLease->View().imageView);
  EXPECT_EQ(input.descriptors.videoLayout, input.videoLease->View().layout);
  EXPECT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  EXPECT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  EXPECT_EQ(input.descriptors.mode, input.compositionMode);
  EXPECT_EQ(input.descriptors.executionContext, Context());
  EXPECT_EQ(input.descriptors.videoSampling,
            VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP);
  EXPECT_TRUE(input.descriptors.IsValid(input.compositionMode));
  ASSERT_TRUE(videoProvider.OwnsExactReadLease(*input.videoTargetSnapshot, *input.videoLease));

  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(ExecuteVideoInput(composition, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(composition.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completedComposition = composition.TakeCompleted();
  ASSERT_TRUE(completedComposition);
  EXPECT_EQ(completedComposition->videoSourceIdentity, std::optional{source});
  EXPECT_EQ(completedComposition->workTicket, std::optional{ticket});
  EXPECT_EQ(completedComposition->fieldOutputOperation, fieldOperation);
  EXPECT_EQ(completedComposition->qualifiedRpuRenderInputAttached, std::optional<bool>{true});

  auto outputImage = CreateVulkanOwnedImage(
      ImageApi(), Physical, Device,
      {Context(), VK_FORMAT_R8G8B8A8_UNORM, {4, 4},
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
  ASSERT_TRUE(outputImage.image);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(outputImage.image), *commands, *completion, Context(), OffscreenApi()));
  VulkanOutputTargetPool sdrOutputPool(std::move(outputTargets), *completion, Context(), {4, 4},
                                       VK_FORMAT_R8G8B8A8_UNORM, 92);
  auto sdrPipeline = MakePipeline(VK_FORMAT_R8G8B8A8_UNORM);
  ASSERT_TRUE(sdrPipeline);

  VulkanOutputTransformContract transform;
  transform.inputTarget = completedComposition->view.identity;
  transform.inputExecutionContext = Context();
  transform.inputExtent = completedComposition->view.extent;
  transform.inputFormat = completedComposition->view.format;
  transform.inputLayout = completedComposition->view.layout;
  transform.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  transform.inputReferenceWhiteIsSdr = true;
  transform.inputPremultipliedAlpha = true;
  transform.surfaceEncoding = OutputSurfaceEncoding::SDR;
  transform.primaries = OutputColorPrimaries::BT709;
  transform.transfer = OutputColorTransfer::SDR;
  transform.range = OutputColorRange::FULL;
  transform.channelDepth = 8;
  transform.encoding = OutputEncoding::SDR_BT709;
  transform.outputWidth = 4;
  transform.outputHeight = 4;
  transform.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  transform.sdrReferenceWhiteNits = 203.0F;
  transform.videoProvenance = VideoOutputContractGenerations{
      1, 2, 3, 4, 5, 6, 7, Context().contextGeneration, 8, 9};
  ASSERT_TRUE(transform.IsValid());

  VulkanSdrOutputExecutor sdrOutput(
      *outputPool, sdrOutputPool, *commands, *completion, *sdrPipeline, Context(),
      {BeginRendering, EndRendering, CompositionBind, CompositionViewport, CompositionScissor,
       CompositionDescriptors, CompositionPush, CompositionDraw});
  VulkanSdrOutputRequest outputRequest;
  outputRequest.sourceLease = std::move(completedComposition->lease);
  outputRequest.sourceView = completedComposition->view;
  outputRequest.sourceEnvelope = completedComposition->signalEnvelope;
  outputRequest.transform = transform;
  outputRequest.outputTransformGeneration = 8;
  outputRequest.realizationGeneration = 9;
  outputRequest.descriptorSet = reinterpret_cast<VkDescriptorSet>(0xd4);
  outputRequest.videoSourceIdentity = source;
  outputRequest.workTicket = ticket;
  outputRequest.fieldOutputOperation = fieldOperation;
  ASSERT_EQ(sdrOutput.Execute(std::move(outputRequest)), VulkanSdrOutputExecutorStatus::SUCCESS);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(sdrOutput.Reconcile(), VulkanSdrOutputExecutorStatus::COMPLETE);
  auto completedOutput = sdrOutput.TakeCompleted();
  ASSERT_TRUE(completedOutput);
  ASSERT_TRUE(completedOutput->IsValid());
  EXPECT_EQ(completedOutput->videoSourceIdentity, std::optional{source});
  EXPECT_EQ(completedOutput->workTicket, std::optional{ticket});
  EXPECT_EQ(completedOutput->fieldOutputOperation, fieldOperation);
  EXPECT_EQ(completedOutput->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       StableReadExplicitRpuAbsenceSurvivesCompletedComposition)
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;

  const auto scan = MakeVideoSourceScanStateFromFrame(true, true);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      scan, MakeVideoExecutionScanStateFromSource(scan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);
  ASSERT_TRUE(requirement.HasCompleteRequiredFieldFacts());
  const auto fieldOperation =
      MakeVideoFieldOutputOperationIdentity(requirement, source, 17, 1, 0);
  ASSERT_TRUE(fieldOperation);
  ASSERT_TRUE(fieldOperation->sample.IsTopField());

  const auto targetIdentity = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{1},
      KODI::WINDOWING::PresentationDrawableGeneration{1},
      {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
       OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  ASSERT_TRUE(targetIdentity);
  VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = source;
  ticket.handle = {0, 1};
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = fieldOperation->rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = 1;
  ticket.runtimeGeneration = fieldOperation->runtimeGeneration;
  ticket.executionContextGeneration = Context().contextGeneration;
  ticket.presentationTargetGeneration = 1;
  ticket.presentationTargetIdentity = *targetIdentity;
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = 1;
  ticket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(ticket.IsValid());

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP, RendererFieldPass::FIELD0, fieldOperation};
  videoPublication.Invalidate();
  videoTarget = nullptr;
  videoPool.reset();
  ASSERT_TRUE(BuildVideoFixture(false, true, true, realization, ticket, false));
  const auto* video = videoPublication.FindExact(source, *fieldOperation);
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->workTicket, ticket);
  ASSERT_EQ(video->fieldOutputOperation, fieldOperation);
  // A different Bob output from the same decoded picture cannot select field zero's evidence.
  const auto otherField = MakeVideoFieldOutputOperationIdentity(requirement, source, 17, 1, 1);
  ASSERT_TRUE(otherField);
  EXPECT_NE(*otherField, *fieldOperation);
  EXPECT_EQ(videoPublication.FindExact(source, *otherField), nullptr);

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto guiImageView = guiView.ImageView();
  const auto guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();
  ASSERT_TRUE(guiSignalEnvelope.IsKnown());

  VulkanCompositionFrameExecutor composition(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd3), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.guiLease = std::move(*guiLease);
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                 video->targetGeneration,
                                                 video->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                    GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiSignalEnvelope = guiSignalEnvelope;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.fieldOutputOperation = fieldOperation;

  ASSERT_NE(input.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_EQ(input.descriptors.mode, input.compositionMode);
  ASSERT_EQ(input.descriptors.executionContext, Context());
  ASSERT_TRUE(input.source.IsPresentationAdmissible());
  ASSERT_TRUE(input.workTicket->IsValid());
  ASSERT_TRUE(input.fieldOutputOperation->IsValid());
  ASSERT_EQ(input.fieldOutputOperation->source, input.workTicket->source);
  ASSERT_EQ(input.fieldOutputOperation->rendererExecutionGeneration,
            input.workTicket->rendererExecutionGeneration);
  ASSERT_EQ(input.fieldOutputOperation->runtimeGeneration, input.workTicket->runtimeGeneration);
  ASSERT_EQ(input.mode, VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  ASSERT_TRUE(input.videoPlacement.IsStructurallyValid());
  ASSERT_TRUE(input.guiLease.IsValid());
  ASSERT_TRUE(input.descriptors.IsValid(input.compositionMode));

  // Production requires an exact provider-owned snapshot and read lease.
  // The field operation must identify the same Bob output as the witness.
  ASSERT_TRUE(AttachExactVideoRead(input));
  ASSERT_TRUE(input.videoTargetSnapshot->IsStructurallyValid());
  EXPECT_EQ(input.videoTargetSnapshot->key.source, source);
  EXPECT_EQ(input.videoTargetSnapshot->key.workTicket, std::optional{ticket});
  EXPECT_EQ(input.videoTargetSnapshot->key.fieldOutputOperation, fieldOperation);
  ASSERT_TRUE(
      videoProvider.OwnsExactReadLease(*input.videoTargetSnapshot, *input.videoLease));

  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(composition.Execute(std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(composition.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completedComposition = composition.TakeCompleted();
  ASSERT_TRUE(completedComposition);
  EXPECT_EQ(completedComposition->videoSourceIdentity, std::optional{source});
  EXPECT_EQ(completedComposition->workTicket, std::optional{ticket});
  EXPECT_EQ(completedComposition->fieldOutputOperation, fieldOperation);
  EXPECT_EQ(completedComposition->qualifiedRpuRenderInputAttached, std::optional<bool>{false});

  ASSERT_EQ(completedComposition->lease.ReleaseCompleted(),
            VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(composition.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       VideoGuiReadsPublishedFrontWhileProducerRendersSuccessor)
{
  g_guiClearAlpha.clear();
  std::optional<VulkanGuiCompletedTargetLease> initialGuiLease;
  ASSERT_TRUE(ProduceGuiLease(initialGuiLease, 0x80402010));
  ASSERT_EQ(g_guiClearAlpha.size(), 1U);
  EXPECT_FLOAT_EQ(g_guiClearAlpha[0], 128.0F / 255.0F);
  const auto initialView = initialGuiLease->View();
  ASSERT_TRUE(initialView.IsValid());
  const auto initialImage = initialView.Image();
  const auto initialTargetGeneration = initialView.Identity().targetGeneration;

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  auto makeInput = [&](VulkanGuiCompletedTargetLease lease) {
    const auto gui = lease.View();
    const auto video = videoPublication.Current();
    EXPECT_TRUE(gui.IsValid());
    EXPECT_TRUE(video);
    const auto guiImageView = gui.ImageView();
    const auto guiLayout = gui.Layout();
    VulkanCompositionFrameInput input;
    input.source = source;
    input.guiLease = std::move(lease);
    input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video->consumerImageView,
                         guiImageView, video->consumerLayout, guiLayout, Context(),
                         VulkanCompositionMode::VIDEO_GUI};
    input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                  video->targetGeneration, video->imageGeneration);
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                      KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;
    input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
    return input;
  };

  state.counter = 0;
  auto firstInput = makeInput(std::move(*initialGuiLease));
  ASSERT_TRUE(firstInput.source.IsPresentationAdmissible());
  ASSERT_TRUE(firstInput.guiLease.IsValid());
  ASSERT_EQ(firstInput.compositionMode, VulkanCompositionMode::VIDEO_GUI);
  ASSERT_EQ(firstInput.descriptors.mode, VulkanCompositionMode::VIDEO_GUI);
  ASSERT_NE(firstInput.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_NE(firstInput.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_NE(firstInput.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_TRUE(firstInput.descriptors.executionContext.IsValid());
  ASSERT_EQ(firstInput.descriptors.executionContext, Context());
  ASSERT_TRUE(firstInput.descriptors.IsValid(firstInput.compositionMode));
  ASSERT_TRUE(CompositionApi().beginRendering);
  ASSERT_TRUE(CompositionApi().endRendering);
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(firstInput)), VulkanCompositionFrameStatus::SUCCESS);
  const auto compositionToken = completion->LastAllocatedValue();
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);

  // GUI producer starts G1 in the other slot while composition N still owns
  // the exact read lease for G0.
  ASSERT_EQ(guiPool->AcquireForGui(*guiFrame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(guiPool->ConsumeFullReconstructionRequest());
  VulkanGuiFrameTransaction successorTransaction;
  guiFrame->SetAbortEmptyFrame(true);
  ASSERT_EQ(guiFrame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  // Fullscreen replacement is meaningful work even without geometry draws. Its exact
  // transparent clear must survive publication and become the next VIDEO_GUI input.
  ASSERT_EQ(guiFrame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(g_guiClearAlpha.size(), 2U);
  EXPECT_FLOAT_EQ(g_guiClearAlpha[1], 0.0F);
  ASSERT_EQ(guiFrame->EndFrame(successorTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(guiPool->MarkGuiPending(successorTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto successorToken = successorTransaction.completionToken.timelineValue;
  ASSERT_GT(successorToken, compositionToken);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::GUI_PENDING);
  EXPECT_EQ(guiPool->AcquireForGui(*guiFrame), VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE);
  EXPECT_EQ(guiFrame->Poll(successorTransaction), VulkanGuiOffscreenPollStatus::PENDING);

  // Observe only N's exact completion. G1 is still in flight, while G0 is
  // again eligible for a fresh read because its reader completed.
  state.counter = compositionToken;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(guiFrame->Poll(successorTransaction), VulkanGuiOffscreenPollStatus::PENDING);
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::FREE);
  auto readableFront = guiPool->AcquireCurrentContentLease();
  ASSERT_TRUE(readableFront);
  const auto readableFrontView = readableFront->View();
  ASSERT_TRUE(readableFrontView.IsValid());
  EXPECT_EQ(readableFrontView.Image(), initialImage);
  EXPECT_EQ(readableFrontView.Identity().targetGeneration, initialTargetGeneration);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::GUI_PENDING);
  ASSERT_EQ(guiPool->ReleaseUnconsumed(*readableFront), VulkanGuiTargetPoolStatus::ACQUIRED);
  readableFront.reset();

  auto firstOutput = executor.TakeCompleted();
  ASSERT_TRUE(firstOutput);
  const auto firstOutputImage = firstOutput->view.image;
  ASSERT_EQ(firstOutput->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  firstOutput.reset();
  ASSERT_TRUE(executor.RearmForNextFrame());

  // G1's later exact completion atomically makes slot 1 current. The old G0
  // image becomes a reusable non-current slot only after its read completed.
  state.counter = successorToken;
  ASSERT_EQ(guiFrame->Poll(successorTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> successorLease;
  ASSERT_EQ(guiPool->CompleteGuiFrame(*guiFrame, successorTransaction, true, successorLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(successorLease);
  const auto successorView = successorLease->View();
  ASSERT_TRUE(successorView.IsValid());
  const auto successorImage = successorView.Image();
  const auto successorImageView = successorView.ImageView();
  const auto successorImageGeneration = successorView.ImageGeneration();
  const auto successorTargetGeneration = successorView.Identity().targetGeneration;
  const auto successorSlotGeneration = successorView.Identity().slotGeneration;
  const auto successorContentGeneration = successorView.ContentGeneration();
  EXPECT_NE(successorImage, initialImage);
  EXPECT_EQ(successorView.Identity().slot, 1U);

  // Current GUI content admits independent exact readers. The composition/user
  // lease returned by CompleteGuiFrame remains live while this second reader
  // observes the same published generation.
  auto independentFrontReader = guiPool->AcquireCurrentContentLease();
  ASSERT_TRUE(independentFrontReader);
  const auto independentFrontView = independentFrontReader->View();
  ASSERT_TRUE(independentFrontView.IsValid());
  EXPECT_EQ(independentFrontView.Image(), successorImage);
  EXPECT_EQ(independentFrontView.Identity(), successorLease->Identity());
  EXPECT_EQ(independentFrontView.ContentGeneration(), successorContentGeneration);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  // G0 cannot be overwritten before N's exact completion, but is now the
  // non-current reusable back slot. A producer acquisition must choose G0,
  // request a full reconstruction, and leave leased current G1 untouched.
  ASSERT_EQ(guiPool->AcquireForGui(*guiFrame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(guiPool->ConsumeFullReconstructionRequest());
  ASSERT_EQ(guiPool->CancelGuiFrame(*guiFrame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  ASSERT_EQ(guiPool->ReleaseUnconsumed(*independentFrontReader),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  independentFrontReader.reset();
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::CONSUMER_OWNED)
      << "releasing one exact reader must not retire the other reader's current GUI content";

  // The freshly published target is currently protected by successorLease.
  ASSERT_EQ(guiPool->ReleaseUnconsumed(*successorLease), VulkanGuiTargetPoolStatus::ACQUIRED);
  successorLease.reset();
  auto retainedGuiLease = guiPool->AcquireCurrentContentLease();
  ASSERT_TRUE(retainedGuiLease);
  const auto retainedView = retainedGuiLease->View();
  ASSERT_TRUE(retainedView.IsValid());
  EXPECT_EQ(retainedView.Image(), successorImage);
  EXPECT_EQ(retainedView.ImageView(), successorImageView);
  EXPECT_EQ(retainedView.ImageGeneration(), successorImageGeneration);
  EXPECT_EQ(retainedView.Identity().targetGeneration, successorTargetGeneration);
  EXPECT_EQ(retainedView.Identity().slotGeneration, successorSlotGeneration);
  EXPECT_EQ(retainedView.ContentGeneration(), successorContentGeneration);

  auto secondInput = makeInput(std::move(*retainedGuiLease));
  ASSERT_TRUE(secondInput.source.IsPresentationAdmissible());
  ASSERT_TRUE(secondInput.guiLease.IsValid());
  // Model a GUI publication change (for example, the playback OSD becoming
  // visible): VIDEO_GUI must bind the newly completed G1 image, not the older
  // G0 image that was used by the preceding composition.
  const auto secondGuiView = secondInput.guiLease.View();
  ASSERT_TRUE(secondGuiView.IsValid());
  EXPECT_EQ(secondGuiView.Image(), successorImage);
  EXPECT_EQ(secondGuiView.ImageView(), successorImageView);
  EXPECT_EQ(secondGuiView.Identity().poolGeneration, guiPool->PoolGeneration());
  EXPECT_EQ(secondGuiView.Identity().targetGeneration, successorTargetGeneration);
  EXPECT_EQ(secondGuiView.ImageGeneration(), successorImageGeneration);
  EXPECT_EQ(secondInput.descriptors.guiImageView, successorImageView);
  EXPECT_TRUE(secondInput.guiPremultipliedAlpha);
  EXPECT_EQ(secondGuiView.Extent().width, 4U);
  EXPECT_EQ(secondGuiView.Extent().height, 4U);
  ASSERT_TRUE(secondInput.descriptors.IsValid(secondInput.compositionMode));
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(secondInput)), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_EQ(executor.SubmissionCount(), 2U);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(guiPool->State(1), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto secondOutput = executor.TakeCompleted();
  ASSERT_TRUE(secondOutput);
  EXPECT_EQ(secondOutput->view.image, firstOutputImage);
  ASSERT_EQ(secondOutput->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       PreparationOwnedVideoLeaseIsConsumedThroughCompositionAndCompletedExactly)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  EXPECT_FALSE(videoPublication.Current());

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  state.counter = completion->LastAllocatedValue();
  const auto gui = guiLease->View();
  const auto video = preparationRead.View();
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video.imageView,
                       gui.ImageView(), video.layout, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiSignalEnvelope = gui.SignalEnvelope();
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.guiLease = std::move(*guiLease);
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  const auto executeStatus = ExecuteVideoInput(executor, std::move(input));
  ASSERT_EQ(executeStatus, VulkanCompositionFrameStatus::SUCCESS)
      << "markers=" << executor.MarkerAttachmentCount()
      << " token=" << executor.PendingCompletionValue();
  const auto compositionToken = executor.PendingCompletionValue();
  ASSERT_NE(compositionToken, 0U);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(videoPublication.Current());

  state.counter = compositionToken;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 0U);
  EXPECT_FALSE(videoPublication.Current());
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
  EXPECT_EQ(completed->workTicket, ticket);
  EXPECT_EQ(completed->qualifiedRpuRenderInputAttached, std::nullopt);
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(executor.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       PreparationOwnedVideoLeaseCarriesQualifiedRpuAttachedAfterCompletion)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  ASSERT_TRUE(videoCandidate.has_value());
  videoCandidate->qualifiedRpuRenderInputAttached = true;
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  EXPECT_FALSE(videoPublication.Current());

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  state.counter = completion->LastAllocatedValue();
  const auto gui = guiLease->View();
  const auto video = preparationRead.View();
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video.imageView,
                       gui.ImageView(), video.layout, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiSignalEnvelope = gui.SignalEnvelope();
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.guiLease = std::move(*guiLease);
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  const auto executeStatus = ExecuteVideoInput(executor, std::move(input));
  ASSERT_EQ(executeStatus, VulkanCompositionFrameStatus::SUCCESS)
      << "markers=" << executor.MarkerAttachmentCount()
      << " token=" << executor.PendingCompletionValue();
  const auto compositionToken = executor.PendingCompletionValue();
  ASSERT_NE(compositionToken, 0U);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(videoPublication.Current());

  state.counter = compositionToken;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 0U);
  EXPECT_FALSE(videoPublication.Current());
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
  EXPECT_EQ(completed->workTicket, ticket);
  EXPECT_EQ(completed->qualifiedRpuRenderInputAttached, std::optional<bool>{true});
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(executor.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       PreparationOwnedVideoLeaseCarriesQualifiedRpuAbsentAfterCompletion)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  ASSERT_TRUE(videoCandidate.has_value());
  videoCandidate->qualifiedRpuRenderInputAttached = false;
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  EXPECT_FALSE(videoPublication.Current());

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  state.counter = completion->LastAllocatedValue();
  const auto gui = guiLease->View();
  const auto video = preparationRead.View();
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video.imageView,
                       gui.ImageView(), video.layout, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiSignalEnvelope = gui.SignalEnvelope();
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.guiLease = std::move(*guiLease);
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  const auto executeStatus = executor.Execute(std::move(input));
  ASSERT_EQ(executeStatus, VulkanCompositionFrameStatus::SUCCESS)
      << "markers=" << executor.MarkerAttachmentCount()
      << " token=" << executor.PendingCompletionValue();
  const auto compositionToken = executor.PendingCompletionValue();
  ASSERT_NE(compositionToken, 0U);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(videoPublication.Current());

  state.counter = compositionToken;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 0U);
  EXPECT_FALSE(videoPublication.Current());
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
  EXPECT_EQ(completed->workTicket, ticket);
  EXPECT_EQ(completed->qualifiedRpuRenderInputAttached, std::optional<bool>{false});
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(executor.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       PreparationOwnedRpuEvidenceCannotEscapeContainedCompletion)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  ASSERT_TRUE(videoCandidate.has_value());
  videoCandidate->qualifiedRpuRenderInputAttached = true;
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  EXPECT_FALSE(videoPublication.Current());

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  state.counter = completion->LastAllocatedValue();
  const auto gui = guiLease->View();
  const auto video = preparationRead.View();
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video.imageView,
                       gui.ImageView(), video.layout, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiSignalEnvelope = gui.SignalEnvelope();
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.guiLease = std::move(*guiLease);
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  const auto executeStatus = executor.Execute(std::move(input));
  ASSERT_EQ(executeStatus, VulkanCompositionFrameStatus::SUCCESS)
      << "markers=" << executor.MarkerAttachmentCount()
      << " token=" << executor.PendingCompletionValue();
  const auto compositionToken = executor.PendingCompletionValue();
  ASSERT_NE(compositionToken, 0U);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(videoPublication.Current());

  state.counter = 0;
  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::CONTAINED);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::CONTAINED);
  state.counterResult = VK_SUCCESS;
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       VideoOnlyConsumesExactPreparationReadWithoutGuiLeaseOrPublication)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  ASSERT_FALSE(videoPublication.Current());
  state.counter = completion->LastAllocatedValue();

  const auto video = preparationRead.View();
  ASSERT_TRUE(video.IsStructurallyValid());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd9), video.imageView,
                       VK_NULL_HANDLE, video.layout, VK_IMAGE_LAYOUT_UNDEFINED, Context(),
                       VulkanCompositionMode::VIDEO_ONLY};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_ONLY;
  input.workTicket = ticket;
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  executor.SetVideoOnlyPipeline(pipeline.get());
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  const auto compositionToken = executor.PendingCompletionValue();
  ASSERT_NE(compositionToken, 0U);
  EXPECT_FALSE(executor.HasGuiLease());
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  EXPECT_FALSE(videoPublication.Current());
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::FREE);

  state.counter = compositionToken - 1;
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 1U);
  state.counter = compositionToken;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 0U);
  EXPECT_FALSE(videoPublication.Current());
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, source);
  EXPECT_EQ(completed->workTicket, ticket);
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(executor.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       PreparationLeaseRejectsChangedSemanticGeometryAndReleasesBeforeIssue)
{
  ASSERT_TRUE(RebuildVideoForPreparation());
  VulkanCompletedVideoTargetPreparationReadLease preparationRead;
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  KODI::VIDEO::VideoPresentationPreparationSnapshot snapshot;
  ASSERT_TRUE(AcquirePreparationLease(preparationRead, ticket, snapshot));
  EXPECT_FALSE(videoPublication.Current());
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  state.counter = completion->LastAllocatedValue();
  const auto gui = guiLease->View();
  const auto video = preparationRead.View();
  VulkanCompositionFrameInput input;
  input.source = source;
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video.imageView,
                       gui.ImageView(), video.layout, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(
      source, {video.extent.width, video.extent.height}, {4, 4}, video.targetGeneration,
      video.imageGeneration);
  ASSERT_TRUE(input.videoPlacement.canonicalGeometry);
  input.videoPlacement.canonicalGeometry->targetIdentity = ticket.presentationTargetIdentity;
  input.videoPlacement.canonicalGeometry->targetGeneration =
      {ticket.presentationTargetGeneration};
  ++input.videoPlacement.canonicalGeometry->semanticIdentity.value;
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiSignalEnvelope = gui.SignalEnvelope();
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  input.workTicket = ticket;
  input.guiLease = std::move(*guiLease);
  input.preparationVideoLease.emplace(std::move(preparationRead));

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  EXPECT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::INVALID_INPUT);
  EXPECT_FALSE(executor.HasPendingCompletionToken());
  EXPECT_EQ(videoTarget->PreparationReadUseCount(), 0U);
  EXPECT_FALSE(videoPublication.Current());
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::FREE);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       BindVideoProviderAfterPendingGuiOnlyTransactionUsesTheBoundPublication)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();
  ASSERT_EQ(guiLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  ASSERT_NE(guiImageView, VK_NULL_HANDLE);
  ASSERT_TRUE(guiSignalEnvelope.IsAssociatedWith(guiView.Identity().targetGeneration));

  VulkanCompositionFrameExecutor executor(
      *guiPool, *outputPool, *commands, *completion, *pipeline, pipeline.get(),
      Context(), CompositionApi());

  VulkanCompositionFrameInput guiInput;
  guiInput.guiLease = std::move(*guiLease);
  guiInput.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd9), VK_NULL_HANDLE,
                          guiImageView, VK_IMAGE_LAYOUT_UNDEFINED, guiLayout, Context(),
                          VulkanCompositionMode::GUI_ONLY};
  guiInput.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                       KODI::VIDEO::GuiColorPrimaries::BT709,
                       KODI::VIDEO::GuiColorTransfer::LINEAR,
                       KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  guiInput.guiReferenceWhiteIsSdr = true;
  guiInput.guiPremultipliedAlpha = true;
  guiInput.guiSignalEnvelope = guiSignalEnvelope;
  guiInput.compositionMode = VulkanCompositionMode::GUI_ONLY;
  ASSERT_TRUE(guiInput.guiLease.IsValid());
  ASSERT_TRUE(guiInput.descriptors.IsValid(VulkanCompositionMode::GUI_ONLY));

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(guiInput)), VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_TRUE(executor.BindVideoProvider(videoProvider));
  EXPECT_EQ(executor.State(), VulkanCompositionFrameStatus::PENDING);

  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  completed.reset();
  ASSERT_TRUE(executor.RearmForNextFrame());

  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  const auto nextGuiView = guiLease->View();
  ASSERT_TRUE(nextGuiView.IsValid());
  const VkImageView nextGuiImageView = nextGuiView.ImageView();
  const VkImageLayout nextGuiLayout = nextGuiView.Layout();
  const auto nextGuiSignalEnvelope = nextGuiView.SignalEnvelope();

  VulkanCompositionFrameInput videoInput;
  videoInput.source = source;
  videoInput.guiLease = std::move(*guiLease);
  videoInput.descriptors = {reinterpret_cast<VkDescriptorSet>(0xda),
                            video->consumerImageView, nextGuiImageView, video->consumerLayout,
                            nextGuiLayout, Context(),
                            VulkanCompositionMode::VIDEO_GUI};
  videoInput.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                      video->targetGeneration,
                                                      video->imageGeneration);
  videoInput.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                         KODI::VIDEO::GuiColorPrimaries::BT709,
                         KODI::VIDEO::GuiColorTransfer::LINEAR,
                         KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  videoInput.guiReferenceWhiteIsSdr = true;
  videoInput.guiPremultipliedAlpha = true;
  videoInput.guiSignalEnvelope = nextGuiSignalEnvelope;
  videoInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;

  state.counter = 0;
  EXPECT_EQ(ExecuteVideoInput(executor, std::move(videoInput)), VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_EQ(executor.SubmissionCount(), 2U);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       ProviderBindingRejectsReplacementAndUnbindWaitsForExactCompletion)
{
  TestVideoGraphProvider wrongRuntimeProvider{videoPublication, Context(), 2};
  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  EXPECT_FALSE(executor.BindVideoProvider(wrongRuntimeProvider));

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  const auto gui = input.guiLease.View();
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xdb), VK_NULL_HANDLE,
                       gui.ImageView(), VK_IMAGE_LAYOUT_UNDEFINED, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                 videoPublication.Current()->targetGeneration,
                                                 videoPublication.Current()->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiSignalEnvelope = gui.SignalEnvelope();

  ASSERT_TRUE(AttachExactVideoRead(input));
  ASSERT_TRUE(input.videoTargetSnapshot->IsStructurallyValid());
  EXPECT_EQ(input.videoTargetSnapshot->key.source, input.source);
  EXPECT_EQ(input.videoTargetSnapshot->key.executionContext, Context());
  EXPECT_EQ(input.videoTargetSnapshot->key.workTicket, input.workTicket);
  EXPECT_EQ(input.videoTargetSnapshot->key.fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.videoLease->View().workTicket, input.workTicket);
  EXPECT_EQ(input.videoLease->View().fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.descriptors.videoImageView, input.videoLease->View().imageView);
  EXPECT_EQ(input.descriptors.videoLayout, input.videoLease->View().layout);
  EXPECT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  EXPECT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  EXPECT_EQ(input.descriptors.mode, input.compositionMode);
  EXPECT_EQ(input.descriptors.executionContext, Context());
  EXPECT_EQ(input.descriptors.videoSampling,
            VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP);
  EXPECT_TRUE(input.descriptors.IsValid(input.compositionMode));
  ASSERT_TRUE(videoProvider.OwnsExactReadLease(*input.videoTargetSnapshot, *input.videoLease));

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)),
            VulkanCompositionFrameStatus::SUCCESS);
  EXPECT_FALSE(executor.UnbindVideoProvider(videoProvider));
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  const auto completionValue = executor.PendingCompletionValue();
  ASSERT_NE(completionValue, 0U);
  state.counter = completionValue;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(executor.RearmForNextFrame());
  EXPECT_TRUE(executor.UnbindVideoProvider(videoProvider));
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       SubmittedVideoReadCompletesAfterItsSourcePublicationIsRetired)
{
  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  const auto gui = input.guiLease.View();
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xdc), VK_NULL_HANDLE,
                       gui.ImageView(), VK_IMAGE_LAYOUT_UNDEFINED, gui.Layout(), Context(),
                       VulkanCompositionMode::VIDEO_GUI};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                 videoPublication.Current()->targetGeneration,
                                                 videoPublication.Current()->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiSignalEnvelope = gui.SignalEnvelope();

  ASSERT_TRUE(AttachExactVideoRead(input));
  ASSERT_TRUE(input.videoTargetSnapshot->IsStructurallyValid());
  EXPECT_EQ(input.videoTargetSnapshot->key.source, input.source);
  EXPECT_EQ(input.videoTargetSnapshot->key.executionContext, Context());
  EXPECT_EQ(input.videoTargetSnapshot->key.workTicket, input.workTicket);
  EXPECT_EQ(input.videoTargetSnapshot->key.fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.videoLease->View().workTicket, input.workTicket);
  EXPECT_EQ(input.videoLease->View().fieldOutputOperation, input.fieldOutputOperation);
  EXPECT_EQ(input.descriptors.videoImageView, input.videoLease->View().imageView);
  EXPECT_EQ(input.descriptors.videoLayout, input.videoLease->View().layout);
  EXPECT_TRUE(input.descriptors.IsValid(input.compositionMode));
  ASSERT_TRUE(videoProvider.OwnsExactReadLease(*input.videoTargetSnapshot, *input.videoLease));

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)),
            VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  const auto completionValue = executor.PendingCompletionValue();
  ASSERT_NE(completionValue, 0U);
  ASSERT_TRUE(videoPublication.RetireSource(source));
  EXPECT_FALSE(videoPublication.ObserveExact(source, std::nullopt, 1, 1));

  state.counter = completionValue;
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->videoSourceIdentity, std::optional{source});
  ASSERT_EQ(completed->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership());
  EXPECT_TRUE(executor.RearmForNextFrame());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       KnownYuvProducerEnvelopeFlowsThroughVideoGuiAndAdmitsSdrOutputAcquire)
{
  if (!KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    GTEST_SKIP() << "navigation provenance assertions require the GUI_NAVIGATION profile";

  videoPublication.Invalidate();
  videoTarget = nullptr;
  videoPool.reset();
  ASSERT_TRUE(BuildVideoFixture(false, true));
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  constexpr uint64_t navigationMutationIdentity = 771;
  constexpr uint64_t navigationInputIdentity = 772;
  constexpr uint64_t navigationApplicationIteration = 773;
  KODI::UTILS::SetCurrentFlightGuiNavigationMutationIdentity(
      navigationMutationIdentity, navigationInputIdentity, navigationApplicationIteration);
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  EXPECT_EQ(KODI::UTILS::CurrentFlightGuiNavigationMutationIdentity(), 0U);

  const auto video = videoPublication.Current();
  ASSERT_TRUE(video);
  ASSERT_TRUE(video->signalEnvelope.IsKnown());
  ASSERT_TRUE(video->signalEnvelope.IsAssociatedWith(video->targetGeneration));
  EXPECT_GT(video->signalEnvelope.maximumLinearComponent, 1.0F);

  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const VulkanGuiCurrentContentIdentity guiContentIdentity{
      guiView.Identity(), guiView.ContentGeneration(), guiView.ImageGeneration(),
      guiView.NavigationMutationIdentity(), guiView.InputIdentity(),
      guiView.ApplicationIteration(), guiView.NavigationEventWatermark(),
      guiView.WatermarkInputIdentity(), guiView.WatermarkApplicationIteration()};
  EXPECT_EQ(guiContentIdentity.navigationEventWatermark, navigationMutationIdentity);
  EXPECT_EQ(guiContentIdentity.watermarkInputIdentity, navigationInputIdentity);
  EXPECT_EQ(guiContentIdentity.watermarkApplicationIteration,
            navigationApplicationIteration);
  EXPECT_EQ(guiView.NavigationMutationIdentity(), navigationMutationIdentity);
  EXPECT_EQ(guiView.InputIdentity(), navigationInputIdentity);
  EXPECT_EQ(guiView.ApplicationIteration(), navigationApplicationIteration);
  ASSERT_TRUE(guiView.SignalEnvelope().IsKnown());
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();
  const auto expectedBlend = KODI::VIDEO::LinearSignalBlendContract{
      {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
       KODI::VIDEO::GuiColorTransfer::LINEAR,
       KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      KODI::VIDEO::GuiBlendOperator::SOURCE_OVER, true, true, 0.0F, 1.0F, 99};
  const auto expectedEnvelope = KODI::VIDEO::DeriveCompositionSignalEnvelope(
      video->signalEnvelope, guiSignalEnvelope, expectedBlend);
  ASSERT_EQ(expectedEnvelope.status, KODI::VIDEO::LinearSignalEnvelopeStatus::VALID);
  VulkanCompositionFrameExecutor composition(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput compositionInput;
  compositionInput.source = source;
  compositionInput.guiLease = std::move(*guiLease);
  compositionInput.descriptors = {
      reinterpret_cast<VkDescriptorSet>(0xe1), video->consumerImageView,
      guiImageView, video->consumerLayout, guiLayout, Context(),
      VulkanCompositionMode::VIDEO_GUI};
  compositionInput.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                            video->targetGeneration,
                                                            video->imageGeneration);
  compositionInput.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  compositionInput.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                               KODI::VIDEO::GuiColorPrimaries::BT709,
                               KODI::VIDEO::GuiColorTransfer::LINEAR,
                               KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  compositionInput.guiReferenceWhiteIsSdr = true;
  compositionInput.guiPremultipliedAlpha = true;
  compositionInput.guiSignalEnvelope = guiSignalEnvelope;
  compositionInput.compositionMode = VulkanCompositionMode::VIDEO_GUI;

  ASSERT_TRUE(compositionInput.source.IsPresentationAdmissible());
  ASSERT_TRUE(compositionInput.guiLease.IsValid());
  ASSERT_NE(compositionInput.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_EQ(compositionInput.descriptors.executionContext, Context());
  ASSERT_NE(compositionInput.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_NE(compositionInput.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_EQ(guiPool->ExecutionContext(), Context());
  ASSERT_EQ(outputPool->ExecutionContext(), Context());
  ASSERT_EQ(guiPool->CompletionAuthority(), completion.get());
  ASSERT_EQ(outputPool->CompletionAuthority(), completion.get());
  ASSERT_EQ(commands->QueueAuthority(), completion->QueueAuthority());
  ASSERT_EQ(commands->QueueCoordinate(), completion->QueueCoordinate());
  ASSERT_EQ(composition.State(), VulkanCompositionFrameStatus::SUCCESS);

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(composition, std::move(compositionInput)),
            VulkanCompositionFrameStatus::SUCCESS);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(composition.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completedComposition = composition.TakeCompleted();
  ASSERT_TRUE(completedComposition);
  ASSERT_TRUE(completedComposition->guiContentIdentity);
  EXPECT_EQ(completedComposition->guiContentIdentity->target, guiContentIdentity.target);
  EXPECT_EQ(completedComposition->guiContentIdentity->contentGeneration,
            guiContentIdentity.contentGeneration);
  EXPECT_EQ(completedComposition->guiContentIdentity->navigationMutationIdentity,
            navigationMutationIdentity);
  EXPECT_EQ(*completedComposition->guiContentIdentity, guiContentIdentity)
      << "completed composition must preserve full navigation watermark provenance";
  ASSERT_TRUE(completedComposition->signalEnvelope.IsKnown());
  ASSERT_TRUE(completedComposition->signalEnvelope.IsAssociatedWith(
      completedComposition->view.identity.targetGeneration));
  EXPECT_GT(completedComposition->signalEnvelope.maximumLinearComponent, 1.0F);

  auto outputImage = CreateVulkanOwnedImage(
      ImageApi(), Physical, Device,
      {Context(), VK_FORMAT_R8G8B8A8_UNORM, {4, 4},
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
  ASSERT_TRUE(outputImage.image);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(outputImage.image), *commands, *completion, Context(), OffscreenApi()));
  VulkanOutputTargetPool sdrOutputPool(std::move(outputTargets), *completion, Context(), {4, 4},
                                       VK_FORMAT_R8G8B8A8_UNORM, 91);
  ASSERT_TRUE(sdrOutputPool.IsValid());
  auto sdrPipeline = MakePipeline(VK_FORMAT_R8G8B8A8_UNORM);
  ASSERT_TRUE(sdrPipeline);

  VulkanOutputTransformContract transform;
  transform.inputTarget = completedComposition->view.identity;
  transform.inputExecutionContext = Context();
  transform.inputExtent = completedComposition->view.extent;
  transform.inputFormat = completedComposition->view.format;
  transform.inputLayout = completedComposition->view.layout;
  transform.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  transform.inputReferenceWhiteIsSdr = true;
  transform.inputPremultipliedAlpha = true;
  transform.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  transform.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  transform.transfer = KODI::VIDEO::OutputColorTransfer::SDR;
  transform.range = KODI::VIDEO::OutputColorRange::FULL;
  transform.channelDepth = 8;
  transform.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  transform.outputWidth = 4;
  transform.outputHeight = 4;
  transform.targetFormat = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  transform.sdrReferenceWhiteNits = 203.0F;
  transform.videoProvenance =
      KODI::VIDEO::VideoOutputContractGenerations{1, 2, 3, 4, 5, 6, 7,
                                                 Context().contextGeneration, 8, 9};
  ASSERT_TRUE(transform.IsValid());

  VulkanSdrOutputExecutor sdrOutput(*outputPool, sdrOutputPool, *commands, *completion,
                                    *sdrPipeline, Context(),
                                    {BeginRendering, EndRendering, CompositionBind,
                                     CompositionViewport, CompositionScissor,
                                     CompositionDescriptors, CompositionPush, CompositionDraw});
  const auto compositionEnvelope = completedComposition->signalEnvelope;
  VulkanSdrOutputRequest sdrRequest{std::move(completedComposition->lease),
                                    completedComposition->view,
                                    compositionEnvelope,
                                    transform,
                                    transform.videoProvenance->renderTargetAdapterGeneration,
                                    9,
                                    reinterpret_cast<VkDescriptorSet>(0xe2), {},
                                    completedComposition->guiContentIdentity,
                                    std::nullopt, std::nullopt, std::nullopt};
  ASSERT_EQ(sdrOutput.Execute(std::move(sdrRequest)), VulkanSdrOutputExecutorStatus::SUCCESS);
  EXPECT_TRUE(sdrOutput.HasOutputLease());
  EXPECT_EQ(sdrOutputPool.State(0), VulkanOutputTargetState::PENDING);

  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(sdrOutput.Reconcile(), VulkanSdrOutputExecutorStatus::COMPLETE);
  auto completedOutput = sdrOutput.TakeCompleted();
  ASSERT_TRUE(completedOutput);
  EXPECT_TRUE(completedOutput->IsValid());
  ASSERT_TRUE(completedOutput->guiContentIdentity);
  EXPECT_EQ(completedOutput->guiContentIdentity, completedComposition->guiContentIdentity);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       GuiMutationProvenanceBelongsToSubmittedSnapshotNotCompletionTime)
{
  if (!KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    GTEST_SKIP() << "snapshot provenance assertions require the GUI_NAVIGATION profile";

  constexpr uint64_t coalescedMutation = 870;
  constexpr uint64_t submittedMutation = 881;
  constexpr uint64_t submittedInput = 882;
  constexpr uint64_t submittedIteration = 883;
  constexpr uint64_t laterMutation = 991;
  constexpr uint64_t laterInput = 992;
  constexpr uint64_t laterIteration = 993;

  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  state.counter = completion->LastAllocatedValue();
  KODI::UTILS::ClearCurrentFlightGuiNavigationProvenance();
  KODI::UTILS::SetCurrentFlightGuiNavigationMutationIdentity(
      coalescedMutation, submittedInput - 1, submittedIteration - 1);
  KODI::UTILS::SetCurrentFlightGuiNavigationMutationIdentity(
      submittedMutation, submittedInput, submittedIteration);
  ASSERT_EQ(guiPool->AcquireForGui(*guiFrame), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(guiFrame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(guiFrame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(transaction.navigationMutationIdentity, submittedMutation);
  ASSERT_EQ(transaction.inputIdentity, submittedInput);
  ASSERT_EQ(transaction.applicationIteration, submittedIteration);
  ASSERT_EQ(transaction.navigationEventWatermark, submittedMutation);
  ASSERT_EQ(transaction.watermarkInputIdentity, submittedInput);
  ASSERT_EQ(transaction.watermarkApplicationIteration, submittedIteration);
  ASSERT_EQ(transaction.navigationCoalescedFromMutationIdentity, coalescedMutation);
  ASSERT_EQ(transaction.navigationCoalescedMutationCount, 1U);
  ASSERT_EQ(guiPool->MarkGuiPending(transaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(KODI::UTILS::CurrentFlightGuiNavigationMutationIdentity(), submittedMutation)
      << "submission is not proof that the GUI content was successfully materialized";

  // A later input mutation occurs while the submitted image is still GPU-pending. Completion
  // must retain the provenance captured by this exact command, not sample the later TLS state.
  KODI::UTILS::SetCurrentFlightGuiNavigationMutationIdentity(
      laterMutation, laterInput, laterIteration);
  state.counter = UINT64_MAX;
  ASSERT_EQ(guiFrame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_EQ(guiPool->CompleteGuiFrame(*guiFrame, transaction, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease);
  const auto completedView = lease->View();
  EXPECT_EQ(completedView.NavigationMutationIdentity(), submittedMutation);
  EXPECT_EQ(completedView.InputIdentity(), submittedInput);
  EXPECT_EQ(completedView.ApplicationIteration(), submittedIteration);
  EXPECT_EQ(completedView.NavigationEventWatermark(), submittedMutation);
  EXPECT_EQ(completedView.WatermarkInputIdentity(), submittedInput);
  EXPECT_EQ(completedView.WatermarkApplicationIteration(), submittedIteration);
  EXPECT_EQ(KODI::UTILS::CurrentFlightGuiNavigationMutationIdentity(), laterMutation)
      << "completion of the earlier target must not clear a newer navigation mutation";
  KODI::UTILS::ClearCurrentFlightGuiNavigationProvenanceIfMatches(laterMutation);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       GuiOnlySdrOutputSubmitsAgainstExactPendingCompositionTimeline)
{
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto gui = guiLease->View();
  ASSERT_TRUE(gui.IsValid());
  const auto guiImageView = gui.ImageView();
  const auto guiLayout = gui.Layout();
  const auto guiSignalEnvelope = gui.SignalEnvelope();

  VulkanCompositionFrameExecutor composition(
      *guiPool, *outputPool, *commands, *completion, *pipeline,
      pipeline.get(), Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xe3), VK_NULL_HANDLE,
                       guiImageView, VK_IMAGE_LAYOUT_UNDEFINED, guiLayout, Context(),
                       VulkanCompositionMode::GUI_ONLY};
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiSignalEnvelope = guiSignalEnvelope;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;

  ASSERT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_TRUE(input.descriptors.executionContext.IsValid());
  ASSERT_EQ(input.descriptors.mode, VulkanCompositionMode::GUI_ONLY);
  ASSERT_TRUE(input.guiLease.IsValid());
  ASSERT_TRUE(input.descriptors.IsValid(VulkanCompositionMode::GUI_ONLY));
  ASSERT_TRUE(Context().IsValid());
  ASSERT_EQ(guiPool->ExecutionContext(), Context());
  ASSERT_EQ(outputPool->ExecutionContext(), Context());
  ASSERT_EQ(guiPool->CompletionAuthority(), completion.get());
  ASSERT_EQ(outputPool->CompletionAuthority(), completion.get());
  ASSERT_EQ(commands->QueueAuthority(), completion->QueueAuthority());
  ASSERT_EQ(commands->QueueCoordinate(), completion->QueueCoordinate());

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(composition, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  const auto producerToken = completion->LastAllocatedValue();
  ASSERT_GT(producerToken, state.counter);
  EXPECT_EQ(composition.State(), VulkanCompositionFrameStatus::PENDING);

  auto pending = composition.TakePendingGuiOnly();
  ASSERT_TRUE(pending);
  ASSERT_TRUE(pending->IsValid());
  EXPECT_FALSE(pending->videoSourceIdentity);
  EXPECT_FALSE(pending->workTicket);
  EXPECT_EQ(pending->producerCompletion.timelineValue, producerToken);
  EXPECT_EQ(outputPool->State(pending->view.identity.slot),
            VulkanCompositionTargetSlotState::PENDING);

  VulkanCompositionTargetReadLease pendingRead;
  ASSERT_TRUE(pending->lease.ReserveDependentRead(pending->producerDependency, pendingRead));
  EXPECT_EQ(outputPool->State(pending->view.identity.slot),
            VulkanCompositionTargetSlotState::PENDING);

  auto outputImage = CreateVulkanOwnedImage(
      ImageApi(), Physical, Device,
      {Context(), VK_FORMAT_R8G8B8A8_UNORM, {4, 4},
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
  ASSERT_TRUE(outputImage.image);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(outputImage.image), *commands, *completion, Context(), OffscreenApi()));
  VulkanOutputTargetPool sdrTargets(std::move(outputTargets), *completion, Context(), {4, 4},
                                    VK_FORMAT_R8G8B8A8_UNORM, 93);
  ASSERT_TRUE(sdrTargets.IsValid());
  auto sdrPipeline = MakePipeline(VK_FORMAT_R8G8B8A8_UNORM);
  ASSERT_TRUE(sdrPipeline);

  VulkanOutputTransformContract transform;
  transform.inputTarget = pending->view.identity;
  transform.inputExecutionContext = Context();
  transform.inputExtent = pending->view.extent;
  transform.inputFormat = pending->view.format;
  transform.inputLayout = pending->view.layout;
  transform.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  transform.inputReferenceWhiteIsSdr = true;
  transform.inputPremultipliedAlpha = true;
  transform.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  transform.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  transform.transfer = KODI::VIDEO::OutputColorTransfer::SDR;
  transform.range = KODI::VIDEO::OutputColorRange::FULL;
  transform.channelDepth = 8;
  transform.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  transform.outputWidth = 4;
  transform.outputHeight = 4;
  transform.targetFormat = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  transform.sdrReferenceWhiteNits = 203.0F;
  transform.videoProvenance = KODI::VIDEO::VideoOutputContractGenerations{
      1, 2, 3, 4, 5, 6, 7, Context().contextGeneration, 8, 9};
  ASSERT_TRUE(transform.IsValid());

  VulkanSdrOutputExecutor sdr(*outputPool, sdrTargets, *commands, *completion, *sdrPipeline,
                              Context(), {BeginRendering, EndRendering, CompositionBind,
                                          CompositionViewport, CompositionScissor,
                                          CompositionDescriptors, CompositionPush, CompositionDraw});
  VulkanSdrOutputRequest request{{}, pending->view, pending->signalEnvelope, transform, 8, 9,
                                 reinterpret_cast<VkDescriptorSet>(0xe4),
                                 std::move(pendingRead), pending->guiContentIdentity,
                                 std::nullopt, std::nullopt, std::nullopt};
  ASSERT_EQ(sdr.Execute(std::move(request)), VulkanSdrOutputExecutorStatus::SUCCESS);
  const auto consumerToken = sdr.CompletionToken();
  ASSERT_TRUE(consumerToken.IsValid());
  EXPECT_GT(consumerToken.timelineValue, producerToken);
  EXPECT_TRUE(sdr.HasPendingSourceRead());
  EXPECT_EQ(sdrTargets.State(0), VulkanOutputTargetState::PENDING);
  EXPECT_EQ(outputPool->State(pending->view.identity.slot),
            VulkanCompositionTargetSlotState::PENDING);

  // Neither command has host completion yet. The dependent submission must nevertheless have
  // been accepted with its exact timeline wait; no CPU completion wait is used for admission.
  EXPECT_EQ(sdr.Reconcile(), VulkanSdrOutputExecutorStatus::PENDING);
  EXPECT_EQ(outputPool->State(pending->view.identity.slot),
            VulkanCompositionTargetSlotState::PENDING);
  EXPECT_TRUE(pending->lease.IsValid());

  state.counter = consumerToken.timelineValue;
  ASSERT_EQ(sdr.Reconcile(), VulkanSdrOutputExecutorStatus::COMPLETE);
  EXPECT_FALSE(sdr.HasPendingSourceRead());
  EXPECT_EQ(outputPool->State(pending->view.identity.slot),
            VulkanCompositionTargetSlotState::COMPLETE);
  ASSERT_EQ(composition.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  ASSERT_EQ(pending->lease.ReleaseCompleted(), VulkanCompositionTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(composition.RearmForNextFrame());
  auto completed = sdr.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_TRUE(completed->IsValid());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       InvalidInputWhilePendingPreservesTheExistingTransaction)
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
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd8), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.descriptors.mode = VulkanCompositionMode::VIDEO_GUI;
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_TRUE(input.source.IsPresentationAdmissible());
  ASSERT_TRUE(input.guiLease.IsValid());
  ASSERT_NE(input.descriptors.descriptorSet, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.guiImageView, VK_NULL_HANDLE);
  ASSERT_NE(input.descriptors.videoImageView, VK_NULL_HANDLE);
  ASSERT_TRUE(input.descriptors.executionContext.IsValid());
  ASSERT_TRUE(input.descriptors.IsValid(input.compositionMode));
  ASSERT_EQ(input.compositionMode, VulkanCompositionMode::VIDEO_GUI);

  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  const auto submissions = executor.SubmissionCount();
  const auto markers = executor.MarkerAttachmentCount();

  EXPECT_EQ(executor.Execute({}), VulkanCompositionFrameStatus::INVALID_INPUT);
  EXPECT_EQ(executor.State(), VulkanCompositionFrameStatus::PENDING);
  EXPECT_EQ(executor.SubmissionCount(), submissions);
  EXPECT_EQ(executor.MarkerAttachmentCount(), markers);

  state.counter = completion->LastAllocatedValue();
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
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
  const auto guiSignalEnvelope = guiView.SignalEnvelope();

  VulkanCompositionFrameExecutor executor(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, Context(),
      CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd2), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiReferenceWhiteNits = 250.0F;
  input.guiSignalEnvelope = guiSignalEnvelope;

  ASSERT_TRUE(input.guiSignalEnvelope.IsKnown());
  ASSERT_TRUE(input.guiSignalEnvelope.IsAssociatedWith(guiView.Identity().targetGeneration));
  ASSERT_EQ(input.guiSignalEnvelope.domain.primaries, KODI::VIDEO::GuiColorPrimaries::BT709);
  ASSERT_FLOAT_EQ(input.guiSignalEnvelope.sdrReferenceWhiteNits,
                  KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT);

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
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
  EXPECT_EQ(completed->signalEnvelope.domain.primaries,
            KODI::VIDEO::GuiColorPrimaries::BT2020);
  // This fixture intentionally publishes an UNKNOWN video envelope. The
  // composition envelope must therefore remain UNKNOWN even though the GUI
  // contribution itself was qualified and mapped into the HDR working domain.
  EXPECT_FALSE(completed->signalEnvelope.IsKnown());
  EXPECT_TRUE(completed->IsValid());
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       HdrGuiOnlyTransactionPublishesMappedGuiEnvelope)
{
  outputPool.reset();
  ASSERT_TRUE(BuildOutputFixture(true));
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  ASSERT_TRUE(ProduceGuiLease(guiLease));
  const auto guiView = guiLease->View();
  ASSERT_TRUE(guiView.IsValid());
  const auto guiImageView = guiView.ImageView();
  const auto guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();

  VulkanCompositionFrameExecutor executor(
      videoProvider, *guiPool, *outputPool, *commands, *completion, *pipeline, pipeline.get(),
      Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd3), VK_NULL_HANDLE, guiImageView,
                       VK_IMAGE_LAYOUT_UNDEFINED, guiLayout, Context(),
                       VulkanCompositionMode::GUI_ONLY};
  input.mode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.guiReferenceWhiteNits = 250.0F;
  input.guiSignalEnvelope = guiSignalEnvelope;

  state.counter = 0;
  const auto executeStatus = ExecuteVideoInput(executor, std::move(input));
  ASSERT_EQ(executeStatus, VulkanCompositionFrameStatus::SUCCESS)
      << "compositionRecords=" << executor.CompositionRecordCount()
      << " submissions=" << executor.SubmissionCount()
      << " markers=" << executor.MarkerAttachmentCount();
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counter = completion->LastAllocatedValue();
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::COMPLETE);
  auto completed = executor.TakeCompleted();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->qualifiedRpuRenderInputAttached, std::nullopt);
  EXPECT_EQ(completed->view.mode, VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  ASSERT_TRUE(completed->signalEnvelope.IsKnown());
  EXPECT_EQ(completed->signalEnvelope.domain.primaries,
            KODI::VIDEO::GuiColorPrimaries::BT2020);
  EXPECT_FLOAT_EQ(completed->signalEnvelope.minimumLinearComponent, 0.0F);
  EXPECT_NEAR(completed->signalEnvelope.maximumLinearComponent, 250.0F / 203.0F, 2e-6F);
  EXPECT_FLOAT_EQ(completed->signalEnvelope.sdrReferenceWhiteNits,
                  KODI::VIDEO::HdrLinearWorkingScale::NITS_PER_UNIT);
}

TEST_F(VulkanCompositionFrameExecutorFixture, RepeatedStaticInputsUseIndependentMarkers)
{
  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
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
    input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                  video->targetGeneration, video->imageGeneration);
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;

    state.counter = 0;
    EXPECT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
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
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  auto invalidApi = CompositionApi();
  invalidApi.bindPipeline = nullptr;
  VulkanCompositionFrameExecutor failedExecutor(videoProvider, *guiPool, *outputPool,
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
  EXPECT_EQ(ExecuteVideoInput(failedExecutor, std::move(input)),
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
  retry.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                retryVideo->targetGeneration,
                                                retryVideo->imageGeneration);
  retry.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  retry.guiReferenceWhiteIsSdr = true;
  retry.guiPremultipliedAlpha = true;

  VulkanCompositionFrameExecutor retryExecutor(videoProvider, *guiPool, *outputPool,
                                                *commands, *completion, *pipeline, Context(),
                                                CompositionApi());
  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(retryExecutor, std::move(retry)), VulkanCompositionFrameStatus::SUCCESS);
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
  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd4), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  EXPECT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED);
  EXPECT_EQ(executor.SubmissionCount(), 0U);
  EXPECT_EQ(executor.MarkerAttachmentCount(), 0U);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::FREE);
}

TEST_F(VulkanCompositionFrameExecutorFixture,
       FailedPreIssueReadFinalizationKeepsExactLeaseForRecovery)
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

  {
    VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                            *completion, *pipeline, Context(), CompositionApi());
    VulkanCompositionFrameInput input;
    input.source = source;
    input.guiLease = std::move(*guiLease);
    input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd4), video->consumerImageView,
                         guiImageView, video->consumerLayout, guiLayout, Context()};
    input.videoPlacement = CanonicalVideoPlacement(
        source, {4, 4}, {4, 4}, video->targetGeneration, video->imageGeneration);
    input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    input.guiReferenceWhiteIsSdr = true;
    input.guiPremultipliedAlpha = true;

    KODI::RENDERING::VULKAN::TEST::VulkanCompletedVideoTargetPublicationTestAccess::
        FailNextReadRelease(videoPublication);
    EXPECT_EQ(ExecuteVideoInput(executor, std::move(input)),
              VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED);
    EXPECT_EQ(executor.SubmissionCount(), 0U);
    EXPECT_TRUE(videoPublication.HasOutstandingReadOwnership())
        << "failed cancellation must leave the provider record and executor lease available";
    ASSERT_TRUE(videoTarget->CurrentContent());
    EXPECT_EQ(videoTarget->CurrentContent()->lifecycle,
              KODI::VIDEO::LIBPLACEBO::RenderTargetContentLifecycle::PRESENTATION_RESERVED);
  }

  EXPECT_FALSE(videoPublication.HasOutstandingReadOwnership())
      << "normal lease destruction retries the pre-issue cancellation";
  ASSERT_TRUE(videoTarget->CurrentContent());
  EXPECT_EQ(videoTarget->CurrentContent()->lifecycle,
            KODI::VIDEO::LIBPLACEBO::RenderTargetContentLifecycle::PRESENTABLE);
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

  VulkanCompositionFrameExecutor executor(videoProvider, *guiPool, *outputPool, *commands,
                                          *completion, *pipeline, Context(), CompositionApi());
  VulkanCompositionFrameInput input;
  input.source = source;
  input.guiLease = std::move(*guiLease);
  input.descriptors = {reinterpret_cast<VkDescriptorSet>(0xd5), video->consumerImageView,
                       guiImageView, video->consumerLayout, guiLayout, Context()};
  input.videoPlacement = CanonicalVideoPlacement(source, {4, 4}, {4, 4},
                                                video->targetGeneration, video->imageGeneration);
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB, KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;

  state.counter = 0;
  ASSERT_EQ(ExecuteVideoInput(executor, std::move(input)), VulkanCompositionFrameStatus::SUCCESS);
  ASSERT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::PENDING);
  state.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(executor.Reconcile(), VulkanCompositionFrameStatus::CONTAINED);
  EXPECT_FALSE(executor.TakeCompleted().has_value());
  EXPECT_EQ(outputPool->State(0), VulkanCompositionTargetSlotState::CONTAINED);
  EXPECT_EQ(guiPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state.counterResult = VK_SUCCESS;
}
