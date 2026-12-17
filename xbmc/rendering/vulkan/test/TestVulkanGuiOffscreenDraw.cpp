#include "VulkanTestFixtureHelpers.h"
#include "guilib/GUITextureVulkan.h"
#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "rendering/vulkan/VulkanGuiConsumer.h"
#include "rendering/vulkan/VulkanGuiFrameExecutor.h"
#include "rendering/vulkan/VulkanGuiLiveTextureAssociation.h"
#include "rendering/vulkan/VulkanGuiOffscreenDraw.h"
#include "rendering/vulkan/VulkanGuiTargetPool.h"
#include "rendering/vulkan/VulkanGuiTextureUpload.h"
#include "rendering/vulkan/VulkanGuiWorkingTargetContract.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanQualificationShaders.h"
#include "rendering/vulkan/test/VulkanGuiTextureTestRenderSystem.h"
#include "utils/MemUtils.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanGuiConsumerTestAccess
{
public:
  static uint64_t SnapshotIdentity(const VulkanGuiConsumer& consumer, const CTexture& texture)
  {
    return consumer.m_association.SnapshotIdentity(texture.SourceIdentity());
  }
  static size_t OverlapHistorySize(const VulkanGuiConsumer& consumer)
  {
    return consumer.m_recordedItems.size();
  }
  static size_t CandidateCount(const VulkanGuiConsumer& consumer)
  {
    return consumer.m_pixelProbeCandidates.size();
  }
  static bool HasSelection(const VulkanGuiConsumer& consumer)
  {
    return consumer.m_pixelProbeSelection.has_value();
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
struct State
{
  struct SubmittedWaits
  {
    std::vector<VkSemaphore> semaphores;
    std::vector<VkPipelineStageFlags> stages;
    std::vector<uint64_t> values;
  };
  DrawFixtureState command;
  std::vector<SubmittedWaits> submittedWaits;
  std::vector<std::byte> mapped = std::vector<std::byte>(16 * 1024 * 1024);
  VkBufferCreateInfo bufferInfo{};
  VkViewport viewport{};
  VkRect2D scissor{};
  VkClearAttachment lastClearAttachment{};
  VkClearRect lastClearRect{};
  unsigned clearCalls{};
  VkBuffer vertexBuffer{};
  VkDeviceSize vertexOffset{};
  VkBuffer indexBuffer{};
  VkDeviceSize indexOffset{};
  VkIndexType indexType{};
  VkPipelineLayout descriptorLayout{};
  VkDescriptorSet descriptorSet{};
  uint32_t descriptorSetCount{};
  VkDescriptorSet secondDescriptorSet{};
  VkPipelineBindPoint descriptorPoint{};
  uint32_t pushStages{};
  uint32_t pushOffset{};
  uint32_t pushSize{};
  std::array<std::byte, 32> push{};
  VulkanGuiPushConstants lastPushConstants{};
  uint32_t draw[5]{};
  VkPipeline opaque{reinterpret_cast<VkPipeline>(0xc1)};
  VkPipeline accumulator{reinterpret_cast<VkPipeline>(0xc2)};
  VkPipeline expectedOpaque{};
  VkPipeline expectedAccumulator{};
  VkPipeline expectedHdrAccumulator{};
  int descriptorFrees{};
  int descriptorAllocates{};
  std::vector<VkImageMemoryBarrier> layoutBarriers;
  std::vector<std::array<VkPipelineStageFlags, 2>> barrierStages;
  VkResult bufferCreate{VK_SUCCESS};
  VkResult allocate{VK_SUCCESS};
  VkResult bind{VK_SUCCESS};
  VkResult map{VK_SUCCESS};
  int bufferDestroy{};
  int bufferCreates{};
  int memoryAllocations{};
  int mapCalls{};
  int memoryFree{};
  VkResult waitResult{VK_SUCCESS};
  int waitCalls{};
  int pixelCopyCalls{};
  VkBufferImageCopy pixelCopy{};
  VkImage pixelCopyImage{};
  VkImageLayout pixelCopyLayout{VK_IMAGE_LAYOUT_UNDEFINED};
};
State* state{};

// Native-held registration only: these fakes deliberately expose no rendering
// or submission interfaces. The real GUI pool and native ownership code run.
struct GuiInteropFixture
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  pl_vulkan_wrap_params wrap{};
  int wraps{};
  int drops{};
  int releases{};
  int holds{};
  int ownershipSemaphoresCreated{};
  int ownershipSemaphoresDestroyed{};
  bool allowWrap{true};
  bool allowHold{true};
  pl_vulkan_release_params release{};
  pl_vulkan_hold_params hold{};
  std::vector<pl_vulkan_release_params> releaseHistory;
  std::vector<pl_vulkan_hold_params> holdHistory;
};
GuiInteropFixture guiInterop;

VulkanLibplaceboApi GuiInteropApi()
{
  return {
      [](int, const pl_log_params*) -> pl_log { return &guiInterop.log; },
      [](pl_log* log) { *log = nullptr; },
      [](pl_log, const pl_vulkan_import_params* params) -> pl_vulkan
      {
        guiInterop.vulkan = {};
        guiInterop.vulkan.gpu = &guiInterop.gpu;
        guiInterop.vulkan.device = params->device;
        guiInterop.vulkan.phys_device = params->phys_device;
        return &guiInterop.vulkan;
      },
      [](pl_vulkan* vk) { *vk = nullptr; },
      [](pl_gpu, const pl_vulkan_wrap_params* params) -> pl_tex
      {
        ++guiInterop.wraps;
        guiInterop.wrap = *params;
        return guiInterop.allowWrap
                   ? reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1234 + guiInterop.wraps))
                   : nullptr;
      },
      [](pl_gpu, pl_tex* tex)
      {
        ++guiInterop.drops;
        *tex = nullptr;
      },
      [](pl_gpu, const pl_vulkan_release_params* params)
      {
        ++guiInterop.releases;
        guiInterop.release = *params;
        guiInterop.releaseHistory.push_back(*params);
      },
      [](pl_gpu, const pl_vulkan_hold_params* params)
      {
        ++guiInterop.holds;
        guiInterop.hold = *params;
        guiInterop.holdHistory.push_back(*params);
        return guiInterop.allowHold;
      },
      [](VkDevice, const VkSemaphoreCreateInfo* createInfo, const VkAllocationCallbacks*,
         VkSemaphore* semaphore)
      {
        const auto* type = static_cast<const VkSemaphoreTypeCreateInfo*>(createInfo->pNext);
        if (!type || type->semaphoreType != VK_SEMAPHORE_TYPE_TIMELINE ||
            type->initialValue != 0)
          return VK_ERROR_INITIALIZATION_FAILED;
        *semaphore = reinterpret_cast<VkSemaphore>(0x5a00 +
                                                   ++guiInterop.ownershipSemaphoresCreated);
        return VK_SUCCESS;
      },
      [](VkDevice, VkSemaphore, const VkAllocationCallbacks*)
      {
        ++guiInterop.ownershipSemaphoresDestroyed;
      },
      [](pl_gpu, pl_tex, uint64_t) { return false; },
      pl_gpu_flush,
      [](pl_gpu) { return false; }};
}

class PendingSourceTexture final : public CTexture
{
public:
  PendingSourceTexture() : CTexture(2, 2, XB_FMT_RGBA8) {}
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
};

VulkanGuiTextureSourceSnapshot MakePendingSourceSnapshot()
{
  ScopedVulkanGuiTextureTestServices services;
  PendingSourceTexture texture;
  const std::array<uint8_t, 16> pixels{1, 2, 3, 255, 4, 5, 6, 255,
                                       7, 8, 9, 255, 10, 11, 12, 255};
  texture.Update(2, 2, 8, XB_FMT_RGBA8, pixels.data(), false);
  return CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
}

VkResult VKAPI_PTR CaptureQueueSubmit(VkQueue queue, uint32_t count,
                                      const VkSubmitInfo* submits, VkFence fence)
{
  if (state && count == 1 && submits)
  {
    State::SubmittedWaits capture;
    if (submits->waitSemaphoreCount)
    {
      capture.semaphores.assign(submits->pWaitSemaphores,
                                submits->pWaitSemaphores + submits->waitSemaphoreCount);
      capture.stages.assign(submits->pWaitDstStageMask,
                            submits->pWaitDstStageMask + submits->waitSemaphoreCount);
    }
    if (const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(submits->pNext);
        timeline && timeline->waitSemaphoreValueCount)
      capture.values.assign(timeline->pWaitSemaphoreValues,
                           timeline->pWaitSemaphoreValues + timeline->waitSemaphoreValueCount);
    state->submittedWaits.emplace_back(std::move(capture));
  }
  return TEST::QueueSubmit(queue, count, submits, fence);
}

VulkanCommandNativeApi CommandApi()
{
  auto api = TEST::CommandApi();
  api.queueSubmit = CaptureQueueSubmit;
  return api;
}

VkResult VKAPI_PTR CreateBuffer(VkDevice,
                                const VkBufferCreateInfo* i,
                                const VkAllocationCallbacks*,
                                VkBuffer* o)
{
  ++state->bufferCreates;
  state->bufferInfo = *i;
  *o = reinterpret_cast<VkBuffer>(0xd1);
  return state->bufferCreate;
}
void VKAPI_PTR DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*)
{
  ++state->bufferDestroy;
}
void VKAPI_PTR BufferRequirements(VkDevice, VkBuffer, VkMemoryRequirements* o)
{
  *o = {std::max<VkDeviceSize>(state->bufferInfo.size, 4096), 256, 3};
}
void VKAPI_PTR MemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* o)
{
  o->memoryTypeCount = 1;
  o->memoryTypes[0].propertyFlags =
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
VkResult VKAPI_PTR Allocate(VkDevice,
                            const VkMemoryAllocateInfo*,
                            const VkAllocationCallbacks*,
                            VkDeviceMemory* o)
{
  ++state->memoryAllocations;
  *o = reinterpret_cast<VkDeviceMemory>(0xd2);
  return state->allocate;
}
void VKAPI_PTR Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++state->memoryFree;
}
VkResult VKAPI_PTR Bind(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize)
{
  return state->bind;
}
VkResult VKAPI_PTR
Map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** o)
{
  ++state->mapCalls;
  *o = state->mapped.data();
  return state->map;
}
VkResult VKAPI_PTR WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo*, uint64_t)
{
  ++state->waitCalls;
  return state->waitResult;
}
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
VkResult VKAPI_PTR Invalidate(VkDevice, uint32_t, const VkMappedMemoryRange*)
{
  return VK_SUCCESS;
}
#endif
void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory);
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
void VKAPI_PTR CopyImageToBufferProbe(VkCommandBuffer,
                                      VkImage image,
                                      VkImageLayout layout,
                                      VkBuffer,
                                      uint32_t count,
                                      const VkBufferImageCopy* regions)
{
  ++state->pixelCopyCalls;
  state->pixelCopyImage = image;
  state->pixelCopyLayout = layout;
  if (count == 1 && regions)
    state->pixelCopy = regions[0];
}
VulkanGuiPixelProbeNativeApi PixelProbeApi()
{
  VulkanGuiPixelProbeNativeApi api;
  api.getMemoryProperties = MemoryProperties;
  api.createBuffer = CreateBuffer;
  api.destroyBuffer = DestroyBuffer;
  api.getBufferMemoryRequirements = BufferRequirements;
  api.allocateMemory = Allocate;
  api.freeMemory = Free;
  api.bindBufferMemory = Bind;
  api.mapMemory = Map;
  api.unmapMemory = Unmap;
  api.invalidateMappedMemoryRanges = Invalidate;
  api.cmdCopyImageToBuffer = CopyImageToBufferProbe;
  return api;
}
#endif
void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory)
{
}
VkResult VKAPI_PTR Flush(VkDevice, uint32_t, const VkMappedMemoryRange*)
{
  return VK_SUCCESS;
}
void VKAPI_PTR GeometryPhysicalProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* properties)
{
  properties->limits.nonCoherentAtomSize = 256;
}
VulkanGuiGeometryNativeApi GeometryApi()
{
  return {MemoryProperties,
          CreateBuffer,
          DestroyBuffer,
          BufferRequirements,
          Allocate,
          Free,
          Bind,
          Map,
          Unmap,
          Flush,
          GeometryPhysicalProperties};
}

VkResult VKAPI_PTR CreateSampler(VkDevice,
                                 const VkSamplerCreateInfo*,
                                 const VkAllocationCallbacks*,
                                 VkSampler* o)
{
  *o = reinterpret_cast<VkSampler>(0xe1);
  return VK_SUCCESS;
}
void VKAPI_PTR DestroySampler(VkDevice, VkSampler, const VkAllocationCallbacks*)
{
}
VkResult VKAPI_PTR CreateSetLayout(VkDevice,
                                   const VkDescriptorSetLayoutCreateInfo*,
                                   const VkAllocationCallbacks*,
                                   VkDescriptorSetLayout* o)
{
  *o = reinterpret_cast<VkDescriptorSetLayout>(0xe2);
  return VK_SUCCESS;
}
void VKAPI_PTR DestroySetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*)
{
}
VkResult VKAPI_PTR CreateDescriptorPool(VkDevice,
                                        const VkDescriptorPoolCreateInfo*,
                                        const VkAllocationCallbacks*,
                                        VkDescriptorPool* o)
{
  *o = reinterpret_cast<VkDescriptorPool>(0xe3);
  return VK_SUCCESS;
}
void VKAPI_PTR DestroyDescriptorPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*)
{
}
VkResult VKAPI_PTR AllocateSet(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* o)
{
  *o = reinterpret_cast<VkDescriptorSet>(0xe4 + state->descriptorAllocates++);
  return VK_SUCCESS;
}
VkResult VKAPI_PTR FreeSet(VkDevice, VkDescriptorPool, uint32_t, const VkDescriptorSet*)
{
  ++state->descriptorFrees;
  return VK_SUCCESS;
}
void VKAPI_PTR
UpdateSet(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*)
{
}
VulkanGuiSamplerNativeApi SamplerApi()
{
  return {CreateSampler, DestroySampler};
}
VulkanGuiDescriptorNativeApi DescriptorApi()
{
  return {
      CreateSetLayout, DestroySetLayout, CreateDescriptorPool, DestroyDescriptorPool, AllocateSet,
      FreeSet,         UpdateSet};
}

void VKAPI_PTR Barrier(VkCommandBuffer,
                       VkPipelineStageFlags srcStage,
                       VkPipelineStageFlags dstStage,
                       VkDependencyFlags,
                       uint32_t,
                       const VkMemoryBarrier*,
                       uint32_t,
                       const VkBufferMemoryBarrier*,
                       uint32_t n,
                       const VkImageMemoryBarrier* barriers)
{
  if (n != 0 && barriers)
    state->layoutBarriers.insert(state->layoutBarriers.end(), barriers, barriers + n);
  if (n != 0)
    state->barrierStages.push_back({srcStage, dstStage});
}

void VKAPI_PTR
Copy(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy*)
{
}
VulkanGuiTextureUploadNativeApi UploadApi()
{
  VulkanGuiTextureUploadNativeApi api;
  api.image = ImageApi();
  api.image.getMemoryProperties = [](VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* o)
  {
    o->memoryTypeCount = 2;
    o->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    o->memoryTypes[1].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  };
  api.createBuffer = CreateBuffer;
  api.destroyBuffer = DestroyBuffer;
  api.getBufferMemoryRequirements = BufferRequirements;
  api.allocateMemory = Allocate;
  api.freeMemory = Free;
  api.bindBufferMemory = Bind;
  api.mapMemory = Map;
  api.flushMappedMemoryRanges = Flush;
  api.unmapMemory = Unmap;
  api.cmdCopyBufferToImage = Copy;
  api.cmdPipelineBarrier = Barrier;
  return api;
}

void VKAPI_PTR BeginGui(VkCommandBuffer, const VkRenderingInfo* i)
{
  state->command.events.emplace_back("BeginRendering");
  state->command.rendering = *i;
  state->command.attachment = *i->pColorAttachments;
}
void VKAPI_PTR EndGui(VkCommandBuffer)
{
  state->command.events.emplace_back("EndRendering");
}
void VKAPI_PTR BindPipelineGui(VkCommandBuffer, VkPipelineBindPoint p, VkPipeline pipeline)
{
  state->command.events.emplace_back("BindPipeline");
  state->command.bindPoint = p;
  state->command.pipeline = pipeline;
}
void VKAPI_PTR SetViewportGui(VkCommandBuffer, uint32_t, uint32_t, const VkViewport* p)
{
  state->command.events.emplace_back("SetViewport");
  state->viewport = *p;
}
void VKAPI_PTR SetScissorGui(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D* p)
{
  state->command.events.emplace_back("SetScissor");
  state->scissor = *p;
}
void VKAPI_PTR
BindVertexGui(VkCommandBuffer, uint32_t, uint32_t, const VkBuffer* b, const VkDeviceSize* o)
{
  state->command.events.emplace_back("BindVertexBuffers");
  state->vertexBuffer = *b;
  state->vertexOffset = *o;
}
void VKAPI_PTR BindIndexGui(VkCommandBuffer, VkBuffer b, VkDeviceSize o, VkIndexType t)
{
  state->command.events.emplace_back("BindIndexBuffer");
  state->indexBuffer = b;
  state->indexOffset = o;
  state->indexType = t;
}
void VKAPI_PTR BindDescriptorGui(VkCommandBuffer,
                                 VkPipelineBindPoint p,
                                 VkPipelineLayout l,
                                 uint32_t,
                                 uint32_t count,
                                 const VkDescriptorSet* s,
                                 uint32_t,
                                 const uint32_t*)
{
  state->command.events.emplace_back("BindDescriptorSets");
  state->descriptorPoint = p;
  state->descriptorLayout = l;
  state->descriptorSet = *s;
  state->descriptorSetCount = count;
  state->secondDescriptorSet = count > 1 ? s[1] : VK_NULL_HANDLE;
}
void VKAPI_PTR PushGui(VkCommandBuffer,
                       VkPipelineLayout,
                       VkShaderStageFlags stages,
                       uint32_t o,
                       uint32_t n,
                       const void* p)
{
  state->command.events.emplace_back("PushConstants");
  state->pushStages = stages;
  state->pushOffset = o;
  state->pushSize = n;
  std::memcpy(state->push.data(), p, n);
  if (n == sizeof(state->lastPushConstants))
    std::memcpy(&state->lastPushConstants, p, n);
}
void VKAPI_PTR
DrawIndexedGui(VkCommandBuffer, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e)
{
  state->command.events.emplace_back("DrawIndexed");
  state->draw[0] = a;
  state->draw[1] = b;
  state->draw[2] = c;
  state->draw[3] = d;
  state->draw[4] = e;
}
void VKAPI_PTR ClearAttachmentsGui(VkCommandBuffer, uint32_t attachments,
                                   const VkClearAttachment* attachment, uint32_t rectCount,
                                   const VkClearRect* rect)
{
  state->command.events.emplace_back("ClearAttachments");
  ++state->clearCalls;
  if (attachments == 1 && attachment)
    state->lastClearAttachment = *attachment;
  if (rectCount == 1 && rect)
    state->lastClearRect = *rect;
}
VulkanGuiOffscreenDrawNativeApi GuiDrawApi()
{
  return {BeginGui,      EndGui,       BindPipelineGui,   SetViewportGui, SetScissorGui,
          BindVertexGui, BindIndexGui, BindDescriptorGui, PushGui,        DrawIndexedGui,
          ClearAttachmentsGui};
}

class VulkanGuiOffscreenDrawTest : public testing::Test
{
protected:
  std::unique_ptr<VulkanQueueAuthority> queues;
  std::unique_ptr<VulkanCommandPool> pool;
  std::unique_ptr<VulkanCompletionAuthority> completion;
  std::shared_ptr<VulkanGuiTextureBinding> binding;
  std::shared_ptr<VulkanGuiTextureBinding> nearestBinding;
  std::unique_ptr<VulkanGuiSamplerBank> samplers;
  std::unique_ptr<VulkanGuiDescriptorPool> descriptors;
  std::unique_ptr<VulkanGuiPipelineSet> pipelines;
  std::unique_ptr<VulkanGuiOffscreenDraw> draw;
  std::unique_ptr<VulkanGuiFrameExecutor> frame;
  std::unique_ptr<VulkanGuiFrameBridge> bridge;
  std::unique_ptr<VulkanCommandPool> resolverPool;
  std::unique_ptr<VulkanGuiTextureResolver> resolver;
  std::unique_ptr<VulkanGuiConsumer> consumer;
  void SetUp() override
  {
    state = new State{};
    TEST::g_state = &state->command;
    queues = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
    pool = std::make_unique<VulkanCommandPool>(Device, *queues, Identity(),
                                               VulkanQueueCoordinate{3, 0}, 16, CommandApi());
    ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    auto completionApi = CompletionApi();
    completionApi.waitSemaphores = WaitSemaphores;
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queues, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, completionApi);
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    samplers = std::make_unique<VulkanGuiSamplerBank>(Device, Identity(), SamplerApi());
    ASSERT_EQ(samplers->Initialize(), VulkanGuiSamplerBankStatus::SUCCESS);
    descriptors = std::make_unique<VulkanGuiDescriptorPool>(Device, Identity(), 8, DescriptorApi());
    ASSERT_EQ(descriptors->Initialize(), VulkanGuiDescriptorPoolStatus::SUCCESS);
    binding = MakeBinding(VulkanGuiSamplingPolicy::LINEAR_CLAMP);
    nearestBinding = MakeBinding(VulkanGuiSamplingPolicy::NEAREST_CLAMP);
    ASSERT_TRUE(binding && nearestBinding);
    auto image = CreateVulkanOwnedImage(
        ImageApi(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
        {Identity(), VK_FORMAT_R8G8B8A8_UNORM, {64, 32}, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT});
    auto target = std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), *pool, *completion, Identity(), VulkanOffscreenNativeApi{Barrier});
    VulkanOffscreenTransaction transition;
    ASSERT_EQ(target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition),
              VulkanOffscreenTransitionStatus::SUCCESS);
    state->command.counter = UINT64_MAX;
    ASSERT_EQ(target->Poll(transition), VulkanOffscreenPollStatus::COMPLETE);
    VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                        reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                        Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                        {TEST::BeginRendering, TEST::EndRendering});
    static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
    VulkanGuiPipelineSetRequest pr{Identity(),
                                   VK_FORMAT_R8G8B8A8_UNORM,
                                   reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                   words,
                                   words,
                                   PipelineApi()};
    ASSERT_EQ(CreateVulkanGuiPipelineSet(device, pr, pipelines),
              VulkanGuiPipelineSetStatus::SUCCESS);
    state->expectedOpaque = pipelines->Opaque().Pipeline();
    state->expectedAccumulator = pipelines->Accumulator().Pipeline();
    state->expectedHdrAccumulator = pipelines->HdrAccumulator().Pipeline();
    draw = std::make_unique<VulkanGuiOffscreenDraw>(
        std::move(target), std::move(pipelines), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
        *pool, *completion, Identity(), GeometryApi(), GuiDrawApi());
    ASSERT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
    std::unique_ptr<VulkanGuiPipelineSet> framePipelines;
    VulkanDevice frameDevice(reinterpret_cast<VkInstance>(0x10),
                             reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                             Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                             {TEST::BeginRendering, TEST::EndRendering});
    static const std::array<uint32_t, 4> frameWords{0x07230203, 1, 2, 3};
    VulkanGuiPipelineSetRequest frameRequest{Identity(),
                                             VulkanGuiWorkingTargetContract::FORMAT,
                                             reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                             frameWords,
                                             frameWords,
                                             PipelineApi()};
    ASSERT_EQ(CreateVulkanGuiPipelineSet(frameDevice, frameRequest, framePipelines),
              VulkanGuiPipelineSetStatus::SUCCESS);
    frame = std::make_unique<VulkanGuiFrameExecutor>(
        MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT), std::move(framePipelines),
        reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool, *completion, Identity(),
        GeometryApi(), GuiDrawApi());
    ASSERT_EQ(frame->State(), VulkanGuiFrameExecutorState::READY);
    resolverPool = std::make_unique<VulkanCommandPool>(
        Device, *queues, Identity(), VulkanQueueCoordinate{3, 0}, 16, CommandApi());
    ASSERT_EQ(resolverPool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    resolver = std::make_unique<VulkanGuiTextureResolver>(
        Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device, *resolverPool, *completion,
        *samplers, *descriptors, UploadApi());
    std::unique_ptr<VulkanGuiPipelineSet> consumerPipelines;
    VulkanDevice consumerDevice(reinterpret_cast<VkInstance>(0x10),
                                reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3,
                                Queue, Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME},
                                UINT64_MAX, {TEST::BeginRendering, TEST::EndRendering});
    VulkanGuiPipelineSetRequest consumerRequest{Identity(),
                                                VulkanGuiWorkingTargetContract::FORMAT,
                                                reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                                frameWords,
                                                frameWords,
                                                PipelineApi()};
    ASSERT_EQ(CreateVulkanGuiPipelineSet(consumerDevice, consumerRequest, consumerPipelines),
              VulkanGuiPipelineSetStatus::SUCCESS);
    consumer = std::make_unique<VulkanGuiConsumer>(
        *resolver, MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT),
        std::move(consumerPipelines), reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
        *completion, Identity(), GeometryApi(), GuiDrawApi());
    ASSERT_EQ(consumer->State(), VulkanGuiFrameExecutorState::READY);
    bridge = std::make_unique<VulkanGuiFrameBridge>(*consumer);
    state->command.counter = completion->LastAllocatedValue();
    state->command.events.clear();
    state->layoutBarriers.clear();
    state->barrierStages.clear();
  }
  void TearDown() override
  {
    bridge.reset();
    consumer.reset();
    resolver.reset();
    resolverPool.reset();
    frame.reset();
    draw.reset();
    pipelines.reset();
    binding.reset();
    nearestBinding.reset();
    descriptors.reset();
    samplers.reset();
    completion.reset();
    pool.reset();
    queues.reset();
    TEST::g_state = nullptr;
    delete state;
    state = nullptr;
  }
  std::shared_ptr<VulkanGuiTextureBinding> MakeBinding(VulkanGuiSamplingPolicy policy)
  {
    static const std::array<uint8_t, 16> pixels{};
    VulkanGuiTextureUploadRequest ur{Identity(),
                                     reinterpret_cast<VkPhysicalDevice>(0x11),
                                     Device,
                                     {2, 2},
                                     pixels.data(),
                                     pixels.size(),
                                     8,
                                     256};
    VulkanGuiTextureUpload upload(ur, *pool, *completion, UploadApi());
    if (upload.Initialize() != VulkanGuiTextureUploadStatus::SUCCESS)
      return {};
    state->command.counter = completion->LastAllocatedValue();
    if (upload.Begin() != VulkanGuiTextureUploadStatus::SUCCESS)
      return {};
    for (int i = 0; i < 4; ++i)
    {
      state->command.counter = completion->LastAllocatedValue();
      if (upload.Poll() == VulkanGuiTextureUploadStatus::COMPLETE)
        break;
    }
    auto resource = upload.TakePublishedResource();
    if (!resource)
      return {};
    std::unique_ptr<VulkanGuiTextureBinding> result;
    if (CreateVulkanGuiTextureBinding(resource, *samplers, *descriptors, policy, result) !=
        VulkanGuiTextureBindingStatus::SUCCESS)
      return {};
    return std::shared_ptr<VulkanGuiTextureBinding>(std::move(result));
  }
  VulkanGuiTextureBindingLease Lease(const std::shared_ptr<VulkanGuiTextureBinding>& owner)
  {
    return VulkanGuiTextureBindingLease(owner);
  }
  std::unique_ptr<VulkanOffscreenTarget> MakeTarget(
      GraphicsExecutionContextIdentity identity = Identity(),
      VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
      bool doTransition = true,
      bool pixelProbeUsage = false)
  {
    const VkImageUsageFlags guiUsage = pixelProbeUsage
                                           ? VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE
                                           : VulkanGuiWorkingTargetContract::USAGE;
    auto image = CreateVulkanOwnedImage(
        ImageApi(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
        {identity,
         format,
         {64, 32},
         format == VulkanGuiWorkingTargetContract::FORMAT
             ? static_cast<VkImageUsageFlags>(guiUsage)
             : static_cast<VkImageUsageFlags>(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)});
    if (!image.image)
      return {};
    auto target = std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), *pool, *completion, identity, VulkanOffscreenNativeApi{Barrier});
    if (!doTransition)
      return target;
    VulkanOffscreenTransaction transition;
    state->command.counter = completion->LastAllocatedValue();
    if (target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition) !=
        VulkanOffscreenTransitionStatus::SUCCESS)
      return {};
    state->command.counter = UINT64_MAX;
    if (target->Poll(transition) != VulkanOffscreenPollStatus::COMPLETE)
      return {};
    return target;
  }

  std::unique_ptr<VulkanGuiTargetPool> MakeTwoSlotPool(
      uint64_t generation, VulkanDeferredRetirement* retirement = nullptr)
  {
    std::unique_ptr<VulkanOffscreenTarget> firstTarget;
    if (frame->State() == VulkanGuiFrameExecutorState::READY)
    {
      VulkanGuiFrameTransaction transaction;
      state->command.counter = completion->LastAllocatedValue();
      if (frame->BeginFrame() != VulkanGuiFrameStatus::SUCCESS ||
          frame->EndFrame(transaction) != VulkanGuiFrameStatus::SUCCESS)
        return {};
      state->command.counter = UINT64_MAX;
      if (frame->Poll(transaction) != VulkanGuiOffscreenPollStatus::COMPLETE)
        return {};
      auto first = frame->TakeCompletedTarget();
      if (!first || !first->target)
        return {};
      firstTarget = std::move(first->target);
    }
    else
    {
      firstTarget = MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT);
    }
    auto second = MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT);
    if (!firstTarget || !second)
      return {};
    std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
    targets.emplace_back(std::move(firstTarget));
    targets.emplace_back(std::move(second));
    return std::make_unique<VulkanGuiTargetPool>(std::move(targets), *completion, Identity(),
                                                 VkExtent2D{64, 32}, generation, retirement);
  }

  bool ProducePoolSlot(VulkanGuiTargetPool& targetPool,
                       std::optional<VulkanGuiCompletedTargetLease>& lease,
                       VulkanGuiFrameTransaction& transaction,
                       KODI::UTILS::COLOR::Color color = 0xffffffff)
  {
    state->command.counter = completion->LastAllocatedValue();
    const auto acquire = targetPool.AcquireForGui(*frame);
    const auto begin = acquire == VulkanGuiTargetPoolStatus::ACQUIRED
                           ? frame->BeginFrame()
                           : VulkanGuiFrameStatus::INVALID_STATE;
    if (begin == VulkanGuiFrameStatus::SUCCESS)
    {
      VulkanGuiDrawRequest request;
      request.color = color;
      if (frame->RecordDraw(request, Lease(binding)) != VulkanGuiFrameStatus::SUCCESS)
      {
        ADD_FAILURE() << "GUI draw was not recorded for color=" << color;
        return false;
      }
    }
    const auto end = begin == VulkanGuiFrameStatus::SUCCESS ? frame->EndFrame(transaction)
                                                            : VulkanGuiFrameStatus::INVALID_STATE;
    const auto pending = end == VulkanGuiFrameStatus::SUCCESS
                             ? targetPool.MarkGuiPending(transaction)
                             : VulkanGuiTargetPoolStatus::INVALID_LEASE;
    if (acquire != VulkanGuiTargetPoolStatus::ACQUIRED || begin != VulkanGuiFrameStatus::SUCCESS ||
        end != VulkanGuiFrameStatus::SUCCESS || pending != VulkanGuiTargetPoolStatus::ACQUIRED)
    {
      ADD_FAILURE() << "pool producer setup: acquire=" << static_cast<int>(acquire)
                    << " begin=" << static_cast<int>(begin) << " end=" << static_cast<int>(end)
                    << " pending=" << static_cast<int>(pending)
                    << " slots=" << targetPool.SlotCount();
      return false;
    }
    state->command.counter = UINT64_MAX;
    const auto poll = frame->Poll(transaction);
    const auto complete = poll == VulkanGuiOffscreenPollStatus::COMPLETE
                              ? targetPool.CompleteGuiFrame(*frame, transaction, true, lease)
                              : VulkanGuiTargetPoolStatus::INVALID_LEASE;
    if (poll != VulkanGuiOffscreenPollStatus::COMPLETE ||
        complete != VulkanGuiTargetPoolStatus::ACQUIRED)
    {
      ADD_FAILURE() << "pool producer completion: poll=" << static_cast<int>(poll)
                    << " complete=" << static_cast<int>(complete);
      return false;
    }
    return lease.has_value() && lease->IsValid();
  }
};
} // namespace

#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
TEST_F(VulkanGuiOffscreenDrawTest,
       PixelProbePendingKeepsCompletedGuiTargetUnpublishedUntilTransferCompletes)
{
  struct EnvironmentRestore
  {
    std::optional<std::string> previous;
    ~EnvironmentRestore()
    {
      if (previous)
        setenv("KODI_VULKAN_GUI_PIXEL_PROBE", previous->c_str(), 1);
      else
        unsetenv("KODI_VULKAN_GUI_PIXEL_PROBE");
    }
  } restore;
  if (const char* value = std::getenv("KODI_VULKAN_GUI_PIXEL_PROBE"))
    restore.previous = value;
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "1", 1), 0);

  // Give the pool sole target ownership: the fixture's executor starts with a
  // bootstrap target, which must be transferred out before InstallTarget.
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction bootstrap;
  ASSERT_EQ(frame->EndFrame(bootstrap), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(bootstrap), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto bootstrapTarget = frame->TakeCompletedTarget();
  ASSERT_TRUE(bootstrapTarget.has_value());
  bootstrapTarget.reset();

  auto target = MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT, true, true);
  ASSERT_TRUE(target);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 77, nullptr,
                                 PixelProbeApi());
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  const VulkanGuiSubtitleContentStamp stamp{31, 5};
  ASSERT_TRUE(frame->RecordSubtitleContent(stamp));
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(transaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);

  VulkanGuiPixelProbeSelection selection;
  selection.frameSequence = transaction.sequence;
  selection.targetFrameGeneration = transaction.targetGeneration;
  selection.targetGeneration = transaction.targetGeneration;
  selection.itemOrdinal = 3;
  selection.windowId = 12901;
  selection.controlId = 42;
  selection.sourceRgba = {255, 64, 32, 255};
  selection.x = 17;
  selection.y = 11;
  state->waitResult = VK_TIMEOUT;
  state->command.counter = completion->LastAllocatedValue();
  std::optional<VulkanGuiCompletedTargetLease> lease;
  EXPECT_EQ(targetPool.CompleteGuiFrame(*frame, transaction, true, lease, &selection),
            VulkanGuiTargetPoolStatus::PIXEL_PROBE_PENDING);
  EXPECT_FALSE(lease.has_value());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::GUI_PENDING);
  EXPECT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE);
  EXPECT_FALSE(targetPool.AcquireCurrentContentLease().has_value());
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  ASSERT_EQ(state->pixelCopyCalls, 1);
  EXPECT_EQ(state->pixelCopyLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  EXPECT_EQ(state->pixelCopy.imageOffset.x, 17);
  EXPECT_EQ(state->pixelCopy.imageOffset.y, 11);
  EXPECT_EQ(state->pixelCopy.imageExtent.width, 1U);
  EXPECT_EQ(state->pixelCopy.imageExtent.height, 1U);
  ASSERT_GE(state->layoutBarriers.size(), 2U);
  const auto& toTransfer = state->layoutBarriers[state->layoutBarriers.size() - 2];
  const auto& toShader = state->layoutBarriers.back();
  EXPECT_EQ(toTransfer.oldLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(toTransfer.newLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  EXPECT_EQ(toShader.oldLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  EXPECT_EQ(toShader.newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  state->waitResult = VK_SUCCESS;
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(targetPool.CompleteGuiFrame(*frame, transaction, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease.has_value());
  ASSERT_TRUE(lease->View().IsValid());
  EXPECT_EQ(lease->Layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(lease->View().Usage() & VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE,
            VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  const auto published = targetPool.CurrentSubtitlePublication();
  ASSERT_TRUE(published);
  EXPECT_EQ(published->subtitle, stamp);
  EXPECT_EQ(targetPool.CurrentContentIdentity(), published->content);
}

TEST_F(VulkanGuiOffscreenDrawTest, PixelProbeDeviceLossContainsWithoutPublishingTarget)
{
  const char* prior = std::getenv("KODI_VULKAN_GUI_PIXEL_PROBE");
  const std::optional<std::string> previous =
      prior ? std::optional<std::string>(prior) : std::nullopt;
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "1", 1), 0);
  struct Restore
  {
    std::optional<std::string> value;
    ~Restore()
    {
      if (value)
        setenv("KODI_VULKAN_GUI_PIXEL_PROBE", value->c_str(), 1);
      else
        unsetenv("KODI_VULKAN_GUI_PIXEL_PROBE");
    }
  } restore{previous};

  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction bootstrap;
  ASSERT_EQ(frame->EndFrame(bootstrap), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(bootstrap), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto bootstrapTarget = frame->TakeCompletedTarget();
  ASSERT_TRUE(bootstrapTarget.has_value());
  bootstrapTarget.reset();

  auto target = MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT, true, true);
  ASSERT_TRUE(target);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 78, nullptr,
                                 PixelProbeApi());
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(transaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);

  VulkanGuiPixelProbeSelection selection;
  selection.targetGeneration = transaction.targetGeneration;
  selection.frameSequence = transaction.sequence;
  selection.x = 8;
  selection.y = 9;
  state->waitResult = VK_ERROR_DEVICE_LOST;
  state->command.counter = completion->LastAllocatedValue();
  std::optional<VulkanGuiCompletedTargetLease> lease;
  EXPECT_EQ(targetPool.CompleteGuiFrame(*frame, transaction, true, lease, &selection),
            VulkanGuiTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.has_value());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_FALSE(targetPool.AcquireCurrentContentLease().has_value());
}

#endif

TEST_F(VulkanGuiOffscreenDrawTest, TargetPoolProducerConsumerProducerLifecycle)
{
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction producerTransaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(producerTransaction), VulkanGuiFrameStatus::SUCCESS);

  auto completed = [&]()
  {
    state->command.counter = UINT64_MAX;
    ASSERT_EQ(frame->Poll(producerTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  };
  completed();
  auto producerTarget = frame->TakeCompletedTarget();
  ASSERT_TRUE(producerTarget.has_value());
  ASSERT_TRUE(producerTarget->target);

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(producerTarget->target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 41);
  ASSERT_EQ(targetPool.SlotCount(), 1U);
  ASSERT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::FREE);

  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::GUI_OWNED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  VulkanGuiFrameTransaction pooledTransaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(pooledTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(pooledTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE);

  state->command.counter = 0;
  EXPECT_EQ(frame->Poll(pooledTransaction), VulkanGuiOffscreenPollStatus::PENDING);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::GUI_PENDING);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(pooledTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);

  std::optional<VulkanGuiCompletedTargetLease> lease;
  ASSERT_EQ(targetPool.CompleteGuiFrame(*frame, pooledTransaction, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease.has_value());
  ASSERT_TRUE(lease->IsValid());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  const auto view = lease->View();
  ASSERT_TRUE(view.IsValid());
  EXPECT_EQ(view.Image(), Image);
  EXPECT_EQ(view.ImageView(), View);
  EXPECT_EQ(view.Format(), VulkanGuiWorkingTargetContract::FORMAT);
  EXPECT_EQ(view.Extent().width, 64U);
  EXPECT_EQ(view.Extent().height, 32U);
  EXPECT_EQ(view.Layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  VulkanCompletionToken consumerToken;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(consumerToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkConsumerPending(*lease, consumerToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  EXPECT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::FREE);

  state->layoutBarriers.clear();
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_LOAD);
  ASSERT_EQ(state->layoutBarriers.size(), 1U);
  EXPECT_EQ(state->layoutBarriers[0].oldLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(state->layoutBarriers[0].newLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VulkanGuiFrameTransaction recycledTransaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(recycledTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(state->layoutBarriers.size(), 2U);
  EXPECT_EQ(state->layoutBarriers[1].oldLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(state->layoutBarriers[1].newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(recycledTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_TRUE(frame->TakeCompletedTarget().has_value());
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
}

TEST_F(VulkanGuiOffscreenDrawTest, CompletedContentIdentityAdvancesWhenTargetStorageIsReused)
{
  auto targetPool = MakeTwoSlotPool(76);
  ASSERT_TRUE(targetPool);

  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, firstTransaction, 0xffffffff));
  const auto firstIdentity = first->Identity();
  const auto firstView = first->View();
  ASSERT_TRUE(firstView.IsValid());
  const auto firstContentGeneration = firstView.ContentGeneration();
  const auto firstImageGeneration = firstView.ImageGeneration();
  const auto firstRecordedColor = state->lastPushConstants.color[0];
  ASSERT_NE(firstContentGeneration, 0U);
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*first), VulkanGuiTargetPoolStatus::ACQUIRED);

  std::optional<VulkanGuiCompletedTargetLease> second;
  VulkanGuiFrameTransaction secondTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, second, secondTransaction, 0xff0000ff));
  ASSERT_NE(second->Identity().slot, firstIdentity.slot);
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*second), VulkanGuiTargetPoolStatus::ACQUIRED);

  // The third completed GUI draw changes the recorded tint and reuses the first physical target.
  // Storage lineage stays exact while content identity advances independently.
  std::optional<VulkanGuiCompletedTargetLease> changed;
  VulkanGuiFrameTransaction changedTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, changed, changedTransaction, 0xff00ff00));
  const auto changedIdentity = changed->Identity();
  const auto changedView = changed->View();
  ASSERT_TRUE(changedView.IsValid());
  const auto changedRecordedColor = state->lastPushConstants.color[0];
  EXPECT_EQ(changedIdentity.poolGeneration, firstIdentity.poolGeneration);
  EXPECT_EQ(changedIdentity.slot, firstIdentity.slot);
  EXPECT_EQ(changedIdentity.executionContext, firstIdentity.executionContext);
  EXPECT_EQ(changedIdentity.targetGeneration, firstIdentity.targetGeneration);
  EXPECT_NE(changedIdentity.slotGeneration, firstIdentity.slotGeneration);
  EXPECT_EQ(changedView.ImageGeneration(), firstImageGeneration);
  EXPECT_GT(changedView.ContentGeneration(), firstContentGeneration);
  EXPECT_NE(changedRecordedColor, firstRecordedColor);
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*changed), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, EmptyFrameAbortsBeforeSubmission)
{
  const auto submissionsBefore =
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit");
  frame->SetAbortEmptyFrame(true);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);

  VulkanGuiFrameTransaction transaction;
  EXPECT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::NO_WORK);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::READY);
  EXPECT_FALSE(transaction.IsValid());
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit"),
      submissionsBefore);
}

TEST_F(VulkanGuiOffscreenDrawTest, ClearOnlyFrameIsSubmittedWithExactArgbAndTargetExtent)
{
  frame->SetAbortEmptyFrame(true);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0x80402010), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(frame->HasRecordedClear());
  EXPECT_EQ(state->clearCalls, 1u);
  EXPECT_EQ(state->lastClearAttachment.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(state->lastClearAttachment.colorAttachment, 0u);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[0], 64.0F / 255.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[1], 32.0F / 255.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[2], 16.0F / 255.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 128.0F / 255.0F);
  EXPECT_EQ(state->lastClearRect.rect.extent.width, 64u);
  EXPECT_EQ(state->lastClearRect.rect.extent.height, 32u);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(transaction.IsValid());
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(),
                       "CommandPool::Submit"), 1);
}

TEST_F(VulkanGuiOffscreenDrawTest, ClearOccursAfterEarlierDrawWithinSameGuiTransaction)
{
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  const auto& events = state->command.events;
  const auto draw = std::find(events.begin(), events.end(), "DrawIndexed");
  const auto clear = std::find(events.begin(), events.end(), "ClearAttachments");
  const auto end = std::find(events.begin(), events.end(), "EndRendering");
  ASSERT_NE(draw, events.end());
  ASSERT_NE(clear, events.end());
  ASSERT_NE(end, events.end());
  EXPECT_LT(draw, clear);
  EXPECT_LT(clear, end);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 0.0F);
}

TEST_F(VulkanGuiOffscreenDrawTest, PendingTextureDrawWaitsOnExactUploadTimelineBeforeSampling)
{
  const auto source = MakePendingSourceSnapshot();
  ASSERT_TRUE(source.IsValid());
  state->submittedWaits.clear();

  auto resolved = resolver->ResolveForDraw(source);
  ASSERT_EQ(resolved.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(resolved.dependencyLease.IsValid());
  const auto uploadDependency = resolved.dependencyLease.Dependency().Token();
  EXPECT_FALSE(resolved.lease.IsValid());
  EXPECT_EQ(resolved.dependencyLease.SourceIdentity(), source.Identity());

  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiDrawRequest request;
  request.vertices = {{{0.0F, 0.0F, 0.0F, 0.0F},
                       {16.0F, 0.0F, 1.0F, 0.0F},
                       {16.0F, 16.0F, 1.0F, 1.0F},
                       {0.0F, 16.0F, 0.0F, 1.0F}}};
  ASSERT_EQ(frame->RecordDraw(request, resolved.dependencyLease.Clone()),
            VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);

  ASSERT_EQ(state->submittedWaits.size(), 2U);
  EXPECT_TRUE(state->submittedWaits[0].semaphores.empty());
  ASSERT_EQ(state->submittedWaits[1].semaphores.size(), 1U);
  ASSERT_EQ(state->submittedWaits[1].values.size(), 1U);
  ASSERT_EQ(state->submittedWaits[1].stages.size(), 1U);
  EXPECT_EQ(state->submittedWaits[1].semaphores[0], uploadDependency.semaphore);
  EXPECT_EQ(state->submittedWaits[1].values[0], uploadDependency.timelineValue);
  EXPECT_EQ(state->submittedWaits[1].stages[0], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_EQ(state->descriptorSet, resolved.dependencyLease.DescriptorSet());
  resolved.dependencyLease = {};

  // Host reconciliation is deliberately independent from GPU dependency
  // ordering. The upload and draw can be submitted, but READY publication waits
  // for exact upload completion and retirement of the dependent frame reader.
  state->command.counter = completion->LastAllocatedValue();
  static_cast<void>(resolver->Poll());
  EXPECT_EQ(resolver->State(source.Identity()),
            VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
  EXPECT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(resolver->Poll(), VulkanGuiTextureResolverPollStatus::READY);
  EXPECT_EQ(resolver->State(source.Identity()), VulkanGuiTextureResolverEntryState::READY);
  EXPECT_EQ(resolver->Resolve(source).status, VulkanGuiTextureResolveStatus::READY);
}

TEST_F(VulkanGuiOffscreenDrawTest, RevokedPendingTextureDrawIsContainedAfterExactGpuCompletion)
{
  const auto source = MakePendingSourceSnapshot();
  ASSERT_TRUE(source.IsValid());
  state->submittedWaits.clear();

  auto resolved = resolver->ResolveForDraw(source);
  ASSERT_EQ(resolved.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(resolved.dependencyLease.IsValid());
  const auto uploadToken = resolved.dependencyLease.Dependency().Token();
  const auto uploadImageView = resolved.dependencyLease.ImageView();

  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiDrawRequest request;
  request.vertices = {{{0.0F, 0.0F, 0.0F, 0.0F},
                       {16.0F, 0.0F, 1.0F, 0.0F},
                       {16.0F, 16.0F, 1.0F, 1.0F},
                       {0.0F, 16.0F, 0.0F, 1.0F}}};
  ASSERT_EQ(frame->RecordDraw(request, resolved.dependencyLease.Clone()),
            VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(state->submittedWaits.size(), 2U);
  ASSERT_EQ(state->submittedWaits[1].values.size(), 1U);
  EXPECT_EQ(state->submittedWaits[1].values[0], uploadToken.timelineValue);

  // Revocation removes semantic eligibility immediately, but the accepted draw
  // remains an exact GPU consumer until its own command completion is observed.
  ASSERT_TRUE(resolver->RetireSource(source.Identity()));
  EXPECT_FALSE(resolved.dependencyLease.IsValid());
  state->command.counter = uploadToken.timelineValue;
  static_cast<void>(resolver->Poll());
  EXPECT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::PENDING);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::FRAME_PENDING);
  EXPECT_EQ(resolved.dependencyLease.ImageView(), uploadImageView);
  EXPECT_EQ(state->command.imageDestroy, 0);
  EXPECT_EQ(state->descriptorFrees, 0);

  state->command.counter = transaction.completionToken.timelineValue;
  EXPECT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::CONTAINED);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::CONTAINED);
  // With no retirement service installed in this isolated executor fixture,
  // containment abandons GPU objects for device teardown after completion.
  EXPECT_EQ(resolved.dependencyLease.ImageView(), VK_NULL_HANDLE);
  EXPECT_EQ(state->command.imageDestroy, 0);
  EXPECT_EQ(state->descriptorFrees, 0);

  resolved.dependencyLease = {};
  EXPECT_EQ(state->command.imageDestroy, 0);
  EXPECT_EQ(state->descriptorFrees, 0);
}

TEST_F(VulkanGuiOffscreenDrawTest, FailedPendingDependencySubmissionContainsWithoutPublishing)
{
  const auto source = MakePendingSourceSnapshot();
  auto resolved = resolver->ResolveForDraw(source);
  ASSERT_EQ(resolved.status, VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY);
  ASSERT_TRUE(resolved.dependencyLease.IsValid());
  const auto uploadToken = resolved.dependencyLease.Dependency().Token();

  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiDrawRequest request;
  request.vertices = {{{0.0F, 0.0F, 0.0F, 0.0F},
                       {16.0F, 0.0F, 1.0F, 0.0F},
                       {16.0F, 16.0F, 1.0F, 1.0F},
                       {0.0F, 16.0F, 0.0F, 1.0F}}};
  ASSERT_EQ(frame->RecordDraw(request, resolved.dependencyLease.Clone()),
            VulkanGuiFrameStatus::SUCCESS);
  state->command.submitResult = VK_ERROR_DEVICE_LOST;
  VulkanGuiFrameTransaction transaction;
  EXPECT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUBMISSION_FAILED);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::CONTAINED);
  EXPECT_FALSE(transaction.IsValid());
  EXPECT_EQ(state->command.imageDestroy, 0);
  EXPECT_EQ(state->descriptorFrees, 0);

  // The queue error is uncertain/device-loss containment: no GPU completion or
  // host READY claim is inferred, and the native image is abandoned rather
  // than destroyed while the earlier upload may still be in flight.
  EXPECT_FALSE(resolved.dependencyLease.IsValid());
  EXPECT_EQ(resolved.dependencyLease.ImageView(), VK_NULL_HANDLE);
  state->command.submitResult = VK_SUCCESS;
  state->command.counter = uploadToken.timelineValue;
  static_cast<void>(resolver->Poll());
  EXPECT_EQ(state->command.imageDestroy, 0);
  EXPECT_EQ(state->descriptorFrees, 0);
  resolved.dependencyLease = {};
}

TEST_F(VulkanGuiOffscreenDrawTest, RenderSystemClearOnlyFrameReachesBridgeSubmission)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(0));
  EXPECT_TRUE(renderSystem.HasRecordedGuiClear());
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_EQ(state->clearCalls, 1u);
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, VideoGuiWindowClearLeavesVideoVisibleThroughUncoveredPixels)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(0xff000000));

  ASSERT_EQ(state->clearCalls, 1u);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[0], 0.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[1], 0.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[2], 0.0F);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 0.0F);
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, GuiOnlyWindowClearRetainsItsOpaqueBackground)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(0xff000000));

  ASSERT_EQ(state->clearCalls, 1u);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 1.0F);
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, DeferredClearUsesCompositionModeWhenRecorded)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(false, std::nullopt));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_TRUE(renderSystem.ClearBuffers(0xff000000));
  EXPECT_EQ(state->clearCalls, 0u);

  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(state->clearCalls, 1u);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 0.0F);
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, TransparentVideoGuiClearReplacesRetainedOpaqueTargetContent)
{
  frame->SetAbortEmptyFrame(true);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0xff000000), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction opaqueFrame;
  ASSERT_EQ(frame->EndFrame(opaqueFrame), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(opaqueFrame), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto opaqueTarget = frame->TakeCompletedTarget();
  ASSERT_TRUE(opaqueTarget.has_value());
  auto retainedTarget = std::move(opaqueTarget->target);
  ASSERT_TRUE(frame->InstallTarget(retainedTarget, true, opaqueTarget->drawSequence));

  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(frame->LoadedExistingContent());
  ASSERT_EQ(frame->RecordClear(0x00000000), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FLOAT_EQ(state->lastClearAttachment.clearValue.color.float32[3], 0.0F);
  EXPECT_EQ(state->lastClearRect.rect.extent.width, 64u);
  EXPECT_EQ(state->lastClearRect.rect.extent.height, 32u);
  VulkanGuiFrameTransaction transparentFrame;
  ASSERT_EQ(frame->EndFrame(transparentFrame), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transparentFrame), VulkanGuiOffscreenPollStatus::COMPLETE);
}

TEST_F(VulkanGuiOffscreenDrawTest, ClearQueuedBeforeGuiAdmissionSurvivesBeginRender)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_TRUE(renderSystem.ClearBuffers(0));
  EXPECT_TRUE(renderSystem.RenderState().clearRequested);
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(renderSystem.RenderState().clearRequested);
  EXPECT_TRUE(renderSystem.HasRecordedGuiClear());
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_EQ(state->clearCalls, 1u);
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, EmptyPooledFrameReturnsTargetWithoutSubmission)
{
  auto targetPool = MakeTwoSlotPool(73);
  ASSERT_TRUE(targetPool);
  const auto submissionsBefore =
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit");

  frame->SetAbortEmptyFrame(true);
  ASSERT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(targetPool->CancelGuiFrame(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit"),
      submissionsBefore);
}

TEST_F(VulkanGuiOffscreenDrawTest, TargetPoolExplicitUnconsumedRelease)
{
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = frame->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(completed->target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 43);
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(transaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  ASSERT_EQ(targetPool.CompleteGuiFrame(*frame, transaction, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease->IsValid());
  ASSERT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(lease->IsValid());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, BoundedPoolExhaustsWhileConsumerOwnsTargets)
{
  auto targetPool = MakeTwoSlotPool(51);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, firstTransaction));
  ASSERT_EQ(targetPool->MarkConsumerPending(*first,
                                            [&]
                                            {
                                              state->command.counter =
                                                  completion->LastAllocatedValue();
                                              VulkanCompletionToken token;
                                              EXPECT_EQ(completion->IssueMarker(token),
                                                        VulkanCompletionIssueStatus::SUCCESS);
                                              return token;
                                            }()),
            VulkanGuiTargetPoolStatus::ACQUIRED);

  std::optional<VulkanGuiCompletedTargetLease> second;
  VulkanGuiFrameTransaction secondTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, second, secondTransaction));
  VulkanCompletionToken secondToken;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(secondToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*second, secondToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  const int queries = state->command.counterQueries;
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE);
  EXPECT_EQ(state->command.counterQueries, queries);

  state->command.counter = UINT64_MAX;
  EXPECT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(targetPool->State(1), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, AcquisitionOrderDoesNotDetermineConsumerCompletionOrder)
{
  auto targetPool = MakeTwoSlotPool(52);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, firstTransaction));
  std::optional<VulkanGuiCompletedTargetLease> second;
  VulkanGuiFrameTransaction secondTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, second, secondTransaction));
  ASSERT_TRUE(first && second);

  VulkanCompletionToken secondToken;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(secondToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*second, secondToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  VulkanCompletionToken firstToken;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(firstToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*first, firstToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);

  state->command.counter = secondToken.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  EXPECT_EQ(targetPool->State(1), VulkanGuiTargetSlotState::FREE);
  // The free slot is still the published front, so it cannot be overwritten
  // until a successor is published. The other slot remains read-owned.
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::NO_SLOT_AVAILABLE);
  state->command.counter = firstToken.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ReusedSlotRejectsStaleLifecycleObjects)
{
  auto targetPool = MakeTwoSlotPool(53);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> oldLease;
  VulkanGuiFrameTransaction oldTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, oldLease, oldTransaction));
  const auto oldIdentity = oldLease->Identity();
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*oldLease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*oldLease), VulkanGuiTargetPoolStatus::INVALID_LEASE);

  std::optional<VulkanGuiCompletedTargetLease> newLease;
  VulkanGuiFrameTransaction newTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, newLease, newTransaction));
  EXPECT_NE(newLease->Identity(), oldIdentity);
  if (newLease->Identity().slot == oldIdentity.slot)
  {
    EXPECT_NE(newLease->Identity().slotGeneration, oldIdentity.slotGeneration);
  }
  std::optional<VulkanGuiCompletedTargetLease> staleResult;
  EXPECT_EQ(targetPool->CompleteGuiFrame(*frame, oldTransaction, true, staleResult),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_EQ(targetPool->MarkConsumerPending(*oldLease, VulkanCompletionToken{}),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_TRUE(newLease->IsValid());
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*newLease), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerCompletionTokenProvenanceIsExact)
{
  auto targetPool = MakeTwoSlotPool(54);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken valid;
  ASSERT_EQ(completion->IssueMarker(valid), VulkanCompletionIssueStatus::SUCCESS);
  auto wrongSemaphore = valid;
  wrongSemaphore.semaphore = reinterpret_cast<VkSemaphore>(0x999);
  EXPECT_EQ(targetPool->MarkConsumerPending(*lease, wrongSemaphore),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  auto wrongQueue = valid;
  wrongQueue.queue = {99, 0};
  EXPECT_EQ(targetPool->MarkConsumerPending(*lease, wrongQueue),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  auto wrongExecution = valid;
  wrongExecution.executionContext = {};
  EXPECT_EQ(targetPool->MarkConsumerPending(*lease, wrongExecution),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  auto invalidValue = valid;
  invalidValue.timelineValue = 0;
  EXPECT_EQ(targetPool->MarkConsumerPending(*lease, invalidValue),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_EQ(targetPool->MarkConsumerPending(*lease, valid), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = valid.timelineValue - 1;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = valid.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_FALSE(lease->IsValid());
  // The replacement uses the independent back target; completion does not authorize
  // overwriting the retained front image or resurrecting its consumed read lease.
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, CompletionQueryFailureContainsOnlyAffectedSlot)
{
  auto targetPool = MakeTwoSlotPool(55);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, firstTransaction));
  VulkanCompletionToken firstToken;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(firstToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*first, firstToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
  state->command.counterResult = VK_SUCCESS;
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(1), VulkanGuiTargetSlotState::GUI_OWNED);
}

TEST_F(VulkanGuiOffscreenDrawTest, DeviceLossContainsAffectedSlot)
{
  auto targetPool = MakeTwoSlotPool(56);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  VulkanCompletionToken token;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counterResult = VK_ERROR_DEVICE_LOST;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
  state->command.counterResult = VK_SUCCESS;
  EXPECT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
}

TEST_F(VulkanGuiOffscreenDrawTest, AbandonedLeaseCannotReturnTargetToProducer)
{
  auto targetPool = MakeTwoSlotPool(57);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  lease.reset();
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_EQ(targetPool->State(1), VulkanGuiTargetSlotState::GUI_OWNED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ReplacementPoolRejectsOldPoolProvenance)
{
  auto poolA = MakeTwoSlotPool(58);
  ASSERT_TRUE(poolA);
  std::optional<VulkanGuiCompletedTargetLease> oldLease;
  VulkanGuiFrameTransaction oldTransaction;
  ASSERT_TRUE(ProducePoolSlot(*poolA, oldLease, oldTransaction));
  auto poolB = MakeTwoSlotPool(59);
  ASSERT_TRUE(poolB);
  EXPECT_EQ(poolB->ReleaseUnconsumed(*oldLease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_EQ(poolB->MarkConsumerPending(*oldLease, VulkanCompletionToken{}),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_EQ(poolB->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerReadCanBeFinalized)
{
  auto targetPool = MakeTwoSlotPool(60);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  EXPECT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(lease->IsValid());
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerReadUsesLatestMarker)
{
  auto targetPool = MakeTwoSlotPool(61);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  VulkanCompletionToken tokens[3];
  for (auto& token : tokens)
  {
    state->command.counter = completion->LastAllocatedValue();
    ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
    ASSERT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  }
  ASSERT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = tokens[1].timelineValue;
  EXPECT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = tokens[2].timelineValue;
  EXPECT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
}

TEST_F(VulkanGuiOffscreenDrawTest, RegistersExactGuiAllocationAcrossFourLeasesAndBackendHandover)
{
  guiInterop = {};
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanLibplaceboBackend backend(device, GuiInteropApi());
  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));
  auto targetPool = MakeTwoSlotPool(612);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, transaction));
  ASSERT_TRUE(first);
  const auto handle = first->View().Image();
  const auto view = first->View().ImageView();
  const auto generation = first->View().ImageGeneration();
  const auto content = first->View().ContentGeneration();
  const auto queries = state->command.counterQueries;
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  EXPECT_EQ(guiInterop.wrap.image, handle);
  EXPECT_EQ(guiInterop.wraps, 1);
  std::vector<VulkanGuiCompletedTargetLease> readers;
  for (std::size_t i = 1; i < VulkanGuiTargetPool::MAX_CONCURRENT_CONTENT_READERS; ++i)
  {
    auto reader = targetPool->AcquireCurrentContentLease();
    ASSERT_TRUE(reader);
    EXPECT_TRUE(targetPool->RegisterLibplaceboGuiImage(*reader, backend));
    EXPECT_EQ(reader->View().Image(), handle);
    EXPECT_EQ(reader->View().ImageView(), view);
    EXPECT_EQ(reader->View().ImageGeneration(), generation);
    EXPECT_EQ(reader->View().ContentGeneration(), content);
    readers.emplace_back(std::move(*reader));
  }
  EXPECT_FALSE(targetPool->AcquireCurrentContentLease());
  EXPECT_EQ(guiInterop.wraps, 1);
  EXPECT_EQ(state->command.counterQueries, queries);
  for (auto& reader : readers)
    ASSERT_EQ(targetPool->ReleaseUnconsumed(reader), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(backend.TryShutdown());
  EXPECT_EQ(guiInterop.drops, 1);
  EXPECT_EQ(first->View().ImageGeneration(), generation);
  EXPECT_EQ(first->View().ContentGeneration(), content);
  VulkanLibplaceboBackend successor(device, GuiInteropApi());
  ASSERT_TRUE(successor.Initialize());
  ASSERT_TRUE(successor.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*first, successor));
  EXPECT_EQ(guiInterop.wraps, 2);
  EXPECT_EQ(guiInterop.wrap.image, handle);
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*first), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*first, successor));
  const auto destroyedBefore = state->command.imageDestroy;
  targetPool.reset();
  // The unregistered slot is destroyed immediately; the registered slot's
  // allocation is still pinned by the backend.
  EXPECT_EQ(state->command.imageDestroy, destroyedBefore + 1);
  ASSERT_TRUE(successor.TryShutdown());
  EXPECT_EQ(guiInterop.drops, 2);
  EXPECT_EQ(state->command.imageDestroy, destroyedBefore + 2);
}

TEST_F(VulkanGuiOffscreenDrawTest,
       LibplaceboGuiReadReturnsThroughTheExactPoolCompletionAuthority)
{
  guiInterop = {};
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanLibplaceboBackend backend(device, GuiInteropApi());
  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));

  VulkanCommandPool commandPool(Device, device.QueueAuthority(), Identity(), {3, 0}, 16,
                                TEST::CommandApi());
  ASSERT_EQ(commandPool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto completionApi = CompletionApi();
  completionApi.waitSemaphores = WaitSemaphores;
  VulkanCompletionAuthority exactCompletion(Device, device.QueueAuthority(), Identity(), {3, 0},
                                             UINT64_MAX, completionApi);
  ASSERT_EQ(exactCompletion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);

  const auto makeReadyTarget = [&]() -> std::unique_ptr<VulkanOffscreenTarget>
  {
    auto image = CreateVulkanOwnedImage(
        ImageApi(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
        {Identity(), VulkanGuiWorkingTargetContract::FORMAT, {64, 32},
         VulkanGuiWorkingTargetContract::USAGE});
    if (!image.image)
      return {};
    auto target = std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), commandPool, exactCompletion, Identity(),
        VulkanOffscreenNativeApi{Barrier});
    VulkanOffscreenTransaction transition;
    state->command.counter = exactCompletion.LastAllocatedValue();
    if (target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition) !=
        VulkanOffscreenTransitionStatus::SUCCESS)
      return {};
    state->command.counter = UINT64_MAX;
    if (target->Poll(transition) != VulkanOffscreenPollStatus::COMPLETE)
      return {};
    return target;
  };

  auto bootstrapTarget = makeReadyTarget();
  ASSERT_TRUE(bootstrapTarget);
  std::unique_ptr<VulkanGuiPipelineSet> readPipelines;
  static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
  VulkanGuiPipelineSetRequest request{Identity(),
                                      VulkanGuiWorkingTargetContract::FORMAT,
                                      reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                      words,
                                      words,
                                      PipelineApi()};
  ASSERT_EQ(CreateVulkanGuiPipelineSet(device, request, readPipelines),
            VulkanGuiPipelineSetStatus::SUCCESS);
  VulkanGuiFrameExecutor readExecutor(std::move(bootstrapTarget), std::move(readPipelines),
                                      reinterpret_cast<VkPhysicalDevice>(0x11), Device,
                                      commandPool, exactCompletion, Identity(), GeometryApi(),
                                      GuiDrawApi());

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(makeReadyTarget());
  targets.emplace_back(makeReadyTarget());
  ASSERT_TRUE(targets[0]);
  ASSERT_TRUE(targets[1]);
  VulkanGuiTargetPool targetPool(std::move(targets), exactCompletion, Identity(), {64, 32}, 615);

  // Match the production pool handoff: release the executor's bootstrap target
  // before the pool installs its exact render target.
  state->command.counter = exactCompletion.LastAllocatedValue();
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction bootstrapTransaction;
  ASSERT_EQ(readExecutor.EndFrame(bootstrapTransaction), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(bootstrapTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_TRUE(readExecutor.TakeCompletedTarget());

  ASSERT_EQ(targetPool.AcquireForGui(readExecutor), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = exactCompletion.LastAllocatedValue();
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(readExecutor.RecordClear(0xff000000), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(readExecutor.RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction guiTransaction;
  ASSERT_EQ(readExecutor.EndFrame(guiTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(guiTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(guiTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  ASSERT_EQ(targetPool.CompleteGuiFrame(readExecutor, guiTransaction, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(lease && lease->IsValid());
  const auto exactTarget = lease->Identity();
  const auto exactImage = lease->View().Image();

  std::array<std::optional<VulkanGuiCompletedTargetLease>, 4> readLeases;
  std::array<uint64_t, 4> readerIdentities{};
  readLeases[0] = std::move(*lease);
  readerIdentities[0] = readLeases[0]->ConsumerLeaseIdentity();
  for (std::size_t i = 1; i < readLeases.size(); ++i)
  {
    readLeases[i] = targetPool.AcquireCurrentContentLease();
    ASSERT_TRUE(readLeases[i] && readLeases[i]->IsValid());
    EXPECT_EQ(readLeases[i]->Identity(), exactTarget);
    readerIdentities[i] = readLeases[i]->ConsumerLeaseIdentity();
  }
  EXPECT_FALSE(targetPool.AcquireCurrentContentLease())
      << "the pool's established four-reader cap remains authoritative";

  std::array<std::optional<VulkanGuiLibplaceboReadAccess>, 4> accesses;
  const auto queryCountBeforeAccess = state->command.counterQueries;
  const auto waitCountBeforeAccess = state->waitCalls;
  for (std::size_t i = 0; i < accesses.size(); ++i)
  {
    accesses[i] = targetPool.BeginLibplaceboRead(std::move(*readLeases[i]), backend);
    ASSERT_TRUE(accesses[i] && accesses[i]->IsValid());
    EXPECT_NE(accesses[i]->Texture(), nullptr);
  }
  EXPECT_EQ(state->command.counterQueries, queryCountBeforeAccess);
  EXPECT_EQ(state->waitCalls, waitCountBeforeAccess);
  EXPECT_EQ(guiInterop.releases, 1);
  EXPECT_EQ(guiInterop.wrap.image, exactImage);
  EXPECT_EQ(guiInterop.release.tex, accesses.front()->Texture());
  EXPECT_EQ(guiInterop.release.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(guiInterop.release.qf, VK_QUEUE_FAMILY_IGNORED);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_OWNED);

  // A live libplacebo access keeps the backend object address stable. Moving
  // either the active owner or a replacement owner across it must fail closed.
  const auto activeBackendGpu = backend.Gpu();
  VulkanLibplaceboBackend activeMove(std::move(backend));
  EXPECT_EQ(activeMove.Gpu(), nullptr);
  EXPECT_EQ(backend.Gpu(), activeBackendGpu);
  VulkanLibplaceboBackend activeMoveAssignment(device, GuiInteropApi());
  activeMoveAssignment = std::move(backend);
  EXPECT_EQ(activeMoveAssignment.Gpu(), nullptr);
  EXPECT_EQ(backend.Gpu(), activeBackendGpu);
  VulkanLibplaceboBackend replacementBackend(device, GuiInteropApi());
  backend = std::move(replacementBackend);
  EXPECT_EQ(backend.Gpu(), activeBackendGpu);
  EXPECT_EQ(replacementBackend.Gpu(), nullptr);

  for (auto& access : accesses)
    ASSERT_TRUE(access->ReturnToNative());
  EXPECT_EQ(guiInterop.holds, 1);
  EXPECT_EQ(guiInterop.hold.tex, guiInterop.release.tex);
  EXPECT_EQ(guiInterop.hold.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(guiInterop.hold.qf, VK_QUEUE_FAMILY_IGNORED);
  EXPECT_EQ(guiInterop.release.semaphore.sem, VK_NULL_HANDLE);
  EXPECT_NE(guiInterop.hold.semaphore.sem, VK_NULL_HANDLE);
  EXPECT_EQ(guiInterop.hold.semaphore.value, 1);
  EXPECT_EQ(state->command.counterQueries, queryCountBeforeAccess);
  EXPECT_EQ(state->waitCalls, waitCountBeforeAccess);

  std::array<VulkanGpuCompletionDependency, 4> dependencies;
  for (std::size_t i = 0; i < accesses.size(); ++i)
  {
    state->command.counter = exactCompletion.LastAllocatedValue();
    ASSERT_EQ(exactCompletion.IssueMarkerWithDependency(dependencies[i]),
              VulkanCompletionIssueStatus::SUCCESS);
    ASSERT_TRUE(dependencies[i].IsValid());
    ASSERT_EQ(accesses[i]->BindAcceptedCompletion(dependencies[i].Token(), dependencies[i]),
              VulkanGuiTargetPoolStatus::ACQUIRED);
    EXPECT_FALSE(accesses[i]->IsValid());
  }
  for (std::size_t i = 0; i < dependencies.size(); ++i)
    EXPECT_TRUE(targetPool.HasPendingConsumerUse(exactTarget, readerIdentities[i],
                                                  dependencies[i].Token()));

  EXPECT_FALSE(backend.TryShutdown());
  EXPECT_NE(backend.Gpu(), nullptr);
  EXPECT_EQ(guiInterop.drops, 0);
  EXPECT_EQ(guiInterop.ownershipSemaphoresDestroyed, 0);
  VulkanLibplaceboBackend blockedMove(std::move(backend));
  EXPECT_EQ(blockedMove.Gpu(), nullptr);
  EXPECT_NE(backend.Gpu(), nullptr);
  const auto pendingBackendGpu = backend.Gpu();
  VulkanLibplaceboBackend pendingReplacement(device, GuiInteropApi());
  backend = std::move(pendingReplacement);
  EXPECT_EQ(backend.Gpu(), pendingBackendGpu);
  EXPECT_EQ(pendingReplacement.Gpu(), nullptr);
  VulkanLibplaceboBackend pendingMoveAssignment(device, GuiInteropApi());
  pendingMoveAssignment = std::move(backend);
  EXPECT_EQ(pendingMoveAssignment.Gpu(), nullptr);
  EXPECT_EQ(backend.Gpu(), pendingBackendGpu);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  const auto currentTarget = targetPool.SlotIdentity(exactTarget.slot);
  ASSERT_TRUE(currentTarget);
  EXPECT_EQ(currentTarget->targetGeneration, exactTarget.targetGeneration);

  state->command.counter = dependencies.front().Token().timelineValue;
  ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool.HasPendingConsumerUse(exactTarget, readerIdentities.front(),
                                                dependencies.front().Token()));
  for (std::size_t i = 1; i < dependencies.size(); ++i)
    EXPECT_TRUE(targetPool.HasPendingConsumerUse(exactTarget, readerIdentities[i],
                                                  dependencies[i].Token()));
  VulkanLibplaceboBackend stillBlocked(std::move(backend));
  EXPECT_EQ(stillBlocked.Gpu(), nullptr);
  EXPECT_NE(backend.Gpu(), nullptr);

  auto nextLease = targetPool.AcquireCurrentContentLease();
  ASSERT_TRUE(nextLease && nextLease->IsValid());
  const auto nextReaderIdentity = nextLease->ConsumerLeaseIdentity();
  auto nextAccess = targetPool.BeginLibplaceboRead(std::move(*nextLease), backend);
  ASSERT_TRUE(nextAccess && nextAccess->IsValid());
  ASSERT_TRUE(nextAccess->ReturnToNative());
  ASSERT_EQ(guiInterop.releases, 2);
  ASSERT_EQ(guiInterop.holds, 2);
  EXPECT_EQ(guiInterop.releaseHistory.back().semaphore.sem,
            guiInterop.holdHistory.front().semaphore.sem);
  EXPECT_EQ(guiInterop.releaseHistory.back().semaphore.value, 1);
  EXPECT_EQ(guiInterop.holdHistory.back().semaphore.value, 2);

  state->command.counter = exactCompletion.LastAllocatedValue();
  VulkanGpuCompletionDependency nextDependency;
  ASSERT_EQ(exactCompletion.IssueMarkerWithDependency(nextDependency),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(nextAccess->BindAcceptedCompletion(nextDependency.Token(), nextDependency),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(targetPool.HasPendingConsumerUse(exactTarget, nextReaderIdentity,
                                                nextDependency.Token()));

  for (std::size_t i = 1; i < dependencies.size(); ++i)
  {
    state->command.counter = dependencies[i].Token().timelineValue;
    ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
    EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  }
  state->command.counter = nextDependency.Token().timelineValue - 1;
  ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = nextDependency.Token().timelineValue;
  ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(guiInterop.ownershipSemaphoresCreated, 1);
  ASSERT_TRUE(backend.TryShutdown());
  EXPECT_EQ(guiInterop.ownershipSemaphoresDestroyed, 1);
}

TEST_F(VulkanGuiOffscreenDrawTest,
       UnmarkedLibplaceboReadIsContainedWithoutReusingAnOlderGuiCompletion)
{
  VulkanDeferredRetirement retirement(*completion);
  auto targetPool = MakeTwoSlotPool(616, &retirement);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  const auto target = lease->Identity();
  const auto lastKnownGuiToken = completion->LastAllocatedValue();
  ASSERT_GT(lastKnownGuiToken, 0);

  EXPECT_EQ(targetPool->ContainConsumerAfterIssue(*lease), VulkanGuiTargetPoolStatus::CONTAINED);
  EXPECT_EQ(targetPool->State(target.slot), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_FALSE(lease->IsValid());
  ASSERT_EQ(retirement.PendingCount(), 1u);
  state->command.counter = UINT64_MAX;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 1u)
      << "an earlier GUI marker cannot certify a possibly issued libplacebo read";
}

TEST_F(VulkanGuiOffscreenDrawTest, GuiWrapperRegistrationRejectsPendingAndPreservesFailedOwner)
{
  guiInterop = {};
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanLibplaceboBackend backend(device, GuiInteropApi());
  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));
  auto targetPool = MakeTwoSlotPool(613);
  ASSERT_TRUE(targetPool);
  VulkanGuiCompletedTargetLease invalid;
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(invalid, backend));
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, transaction));
  ASSERT_TRUE(first);
  auto second = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(second);
  VulkanCompletionToken token;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*second, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  EXPECT_EQ(guiInterop.wraps, 0);
  state->command.counter = token.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto handle = first->View().Image();
  const auto generation = first->View().ImageGeneration();
  const auto destroyedBefore = state->command.imageDestroy;
  guiInterop.allowWrap = false;
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  EXPECT_TRUE(first->IsValid());
  EXPECT_EQ(first->View().Image(), handle);
  EXPECT_EQ(first->View().ImageGeneration(), generation);
  EXPECT_EQ(state->command.imageDestroy, destroyedBefore);
  EXPECT_EQ(guiInterop.wraps, 1);
  guiInterop.allowWrap = true;
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  EXPECT_EQ(guiInterop.wraps, 2);
  EXPECT_EQ(guiInterop.wrap.image, handle);
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*first), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(backend.TryShutdown());
  EXPECT_EQ(guiInterop.drops, 1);
}

TEST_F(VulkanGuiOffscreenDrawTest, ReusesRegisteredGuiWrapperWithOutstandingReaders)
{
  guiInterop = {};
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanLibplaceboBackend backend(device, GuiInteropApi());
  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));
  VulkanLibplaceboBackend successor(device, GuiInteropApi());
  ASSERT_TRUE(successor.Initialize());
  ASSERT_TRUE(successor.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));
  auto targetPool = MakeTwoSlotPool(614);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, transaction));
  ASSERT_TRUE(first);
  const auto handle = first->View().Image();
  const auto content = first->View().ContentGeneration();
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  std::array<VulkanCompletionToken, 4> tokens{};
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(completion->IssueMarker(tokens[0]), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*first, tokens[0]),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*first, backend));
  auto second = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(second);
  const auto queries = state->command.counterQueries;
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*second, backend));
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*second, successor));
  EXPECT_EQ(state->command.counterQueries, queries);
  ASSERT_EQ(completion->IssueMarker(tokens[1]), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*second, tokens[1]),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  auto third = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(third);
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*third, backend));
  ASSERT_EQ(completion->IssueMarker(tokens[2]), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*third, tokens[2]), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*third, backend));
  auto fourth = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(fourth);
  EXPECT_EQ(fourth->View().Image(), handle);
  EXPECT_EQ(fourth->View().ContentGeneration(), content);
  const auto fourthQueries = state->command.counterQueries;
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*fourth, backend));
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*fourth, successor));
  EXPECT_EQ(state->command.counterQueries, fourthQueries);
  EXPECT_FALSE(targetPool->AcquireCurrentContentLease());
  EXPECT_EQ(guiInterop.wraps, 1);
  ASSERT_EQ(targetPool->FinishConsumerUse(*third), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(completion->IssueMarker(tokens[3]), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*fourth, tokens[3]),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(targetPool->HasPendingConsumerUse(*first, tokens[0]));
  EXPECT_TRUE(targetPool->HasPendingConsumerUse(*second, tokens[1]));
  EXPECT_TRUE(targetPool->HasPendingConsumerUse(*third, tokens[2]));
  EXPECT_TRUE(targetPool->HasPendingConsumerUse(*fourth, tokens[3]));
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = tokens[3].timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
  ASSERT_TRUE(backend.TryShutdown());
  auto retained = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(retained);
  auto nativeReader = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(nativeReader);
  VulkanCompletionToken nativeToken;
  ASSERT_EQ(completion->IssueMarker(nativeToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkConsumerPending(*nativeReader, nativeToken),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  // A promoted allocation is not evidence of registration in the successor.
  EXPECT_FALSE(targetPool->RegisterLibplaceboGuiImage(*retained, successor));
  EXPECT_EQ(guiInterop.wraps, 1);
  state->command.counter = nativeToken.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(targetPool->RegisterLibplaceboGuiImage(*retained, successor));
  EXPECT_EQ(guiInterop.wraps, 2);
  EXPECT_EQ(retained->View().Image(), handle);
  EXPECT_EQ(retained->View().ContentGeneration(), content);
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*retained), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(successor.TryShutdown());
  EXPECT_EQ(guiInterop.drops, 2);
}

TEST_F(VulkanGuiOffscreenDrawTest,
       NativeWriterUsesAnotherImageUntilEveryLibplaceboReaderCompletes)
{
  guiInterop = {};
  TEST::RegisterDrawFixtureStateForDevice(Device, state->command);
  struct DeviceStateRegistration
  {
    ~DeviceStateRegistration() { TEST::UnregisterDrawFixtureStateForDevice(Device); }
  } deviceStateRegistration;

  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanLibplaceboBackend backend(device, GuiInteropApi());
  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain(
      {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
       Identity().contextGeneration}));

  // The producer and libplacebo must share the same queue authority instance.
  VulkanCommandPool commandPool(Device, device.QueueAuthority(), Identity(), {3, 0}, 16,
                                TEST::CommandApi());
  ASSERT_EQ(commandPool.Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto completionApi = CompletionApi();
  completionApi.waitSemaphores = WaitSemaphores;
  VulkanCompletionAuthority exactCompletion(Device, device.QueueAuthority(), Identity(), {3, 0},
                                             UINT64_MAX, completionApi);
  ASSERT_EQ(exactCompletion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);

  const auto makeReadyTarget = [&]() -> std::unique_ptr<VulkanOffscreenTarget>
  {
    auto image = CreateVulkanOwnedImage(
        ImageApi(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
        {Identity(), VulkanGuiWorkingTargetContract::FORMAT, {64, 32},
         VulkanGuiWorkingTargetContract::USAGE});
    if (!image.image)
      return {};
    auto target = std::make_unique<VulkanOffscreenTarget>(
        std::move(image.image), commandPool, exactCompletion, Identity(),
        VulkanOffscreenNativeApi{Barrier});
    VulkanOffscreenTransaction transition;
    state->command.counter = exactCompletion.LastAllocatedValue();
    if (target->BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition) !=
        VulkanOffscreenTransitionStatus::SUCCESS)
      return {};
    state->command.counter = UINT64_MAX;
    if (target->Poll(transition) != VulkanOffscreenPollStatus::COMPLETE)
      return {};
    return target;
  };

  auto bootstrapTarget = makeReadyTarget();
  ASSERT_TRUE(bootstrapTarget);
  std::unique_ptr<VulkanGuiPipelineSet> readPipelines;
  static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
  VulkanGuiPipelineSetRequest request{Identity(),
                                      VulkanGuiWorkingTargetContract::FORMAT,
                                      reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                      words,
                                      words,
                                      PipelineApi()};
  ASSERT_EQ(CreateVulkanGuiPipelineSet(device, request, readPipelines),
            VulkanGuiPipelineSetStatus::SUCCESS);
  VulkanGuiFrameExecutor readExecutor(std::move(bootstrapTarget), std::move(readPipelines),
                                      reinterpret_cast<VkPhysicalDevice>(0x11), Device,
                                      commandPool, exactCompletion, Identity(), GeometryApi(),
                                      GuiDrawApi());

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(makeReadyTarget());
  targets.emplace_back(makeReadyTarget());
  ASSERT_TRUE(targets[0]);
  ASSERT_TRUE(targets[1]);
  VulkanGuiTargetPool targetPool(std::move(targets), exactCompletion, Identity(), {64, 32}, 618);

  // Build current content through the authentic executor and pool handoff.
  state->command.counter = exactCompletion.LastAllocatedValue();
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction bootstrapTransaction;
  ASSERT_EQ(readExecutor.EndFrame(bootstrapTransaction), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(bootstrapTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_TRUE(readExecutor.TakeCompletedTarget());
  ASSERT_EQ(targetPool.AcquireForGui(readExecutor), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = exactCompletion.LastAllocatedValue();
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(readExecutor.RecordClear(0xff101010), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction initialTransaction;
  ASSERT_EQ(readExecutor.EndFrame(initialTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(initialTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(initialTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);

  std::optional<VulkanGuiCompletedTargetLease> initial;
  ASSERT_EQ(targetPool.CompleteGuiFrame(readExecutor, initialTransaction, true, initial),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(initial);
  const auto exactTarget = initial->Identity();
  const auto exactImage = initial->View().Image();
  const auto exactImageGeneration = initial->View().ImageGeneration();

  auto firstAccess = targetPool.BeginLibplaceboRead(std::move(*initial), backend);
  ASSERT_TRUE(firstAccess && firstAccess->IsValid());
  ASSERT_TRUE(firstAccess->ReturnToNative());
  state->command.counter = exactCompletion.LastAllocatedValue();
  VulkanGpuCompletionDependency firstDependency;
  ASSERT_EQ(exactCompletion.IssueMarkerWithDependency(firstDependency),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(firstAccess->BindAcceptedCompletion(firstDependency.Token(), firstDependency),
            VulkanGuiTargetPoolStatus::ACQUIRED);

  auto secondLease = targetPool.AcquireCurrentContentLease();
  ASSERT_TRUE(secondLease && secondLease->Identity() == exactTarget);
  auto secondAccess = targetPool.BeginLibplaceboRead(std::move(*secondLease), backend);
  ASSERT_TRUE(secondAccess && secondAccess->IsValid());
  ASSERT_TRUE(secondAccess->ReturnToNative());
  state->command.counter = exactCompletion.LastAllocatedValue();
  VulkanGpuCompletionDependency secondDependency;
  ASSERT_EQ(exactCompletion.IssueMarkerWithDependency(secondDependency),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(secondAccess->BindAcceptedCompletion(secondDependency.Token(), secondDependency),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(guiInterop.releaseHistory.size(), 2U);
  EXPECT_EQ(guiInterop.releaseHistory.front().semaphore.sem, VK_NULL_HANDLE);
  ASSERT_NE(guiInterop.holdHistory.front().semaphore.sem, VK_NULL_HANDLE);
  EXPECT_EQ(guiInterop.releaseHistory.back().semaphore.sem,
            guiInterop.holdHistory.front().semaphore.sem);
  EXPECT_EQ(guiInterop.releaseHistory.back().semaphore.value,
            guiInterop.holdHistory.front().semaphore.value);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);

  // Observing only the first reader is insufficient to make the shared image
  // writable; the target pool must select its other native image.
  state->command.counter = firstDependency.Token().timelineValue;
  ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  ASSERT_EQ(targetPool.AcquireForGui(readExecutor), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_NE(readExecutor.TargetGeneration(), exactImageGeneration);
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(readExecutor.RecordClear(0xff101010), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction alternateWrite;
  ASSERT_EQ(readExecutor.EndFrame(alternateWrite), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(alternateWrite), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(alternateWrite), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> alternateContent;
  ASSERT_EQ(targetPool.CompleteGuiFrame(readExecutor, alternateWrite, true, alternateContent),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(alternateContent);
  EXPECT_NE(alternateContent->View().Image(), exactImage);
  ASSERT_EQ(targetPool.ReleaseUnconsumed(*alternateContent), VulkanGuiTargetPoolStatus::ACQUIRED);

  // The second exact dependency is now observed. Only then may the writer
  // reuse the original image, which is no longer the current published slot.
  ASSERT_EQ(targetPool.Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool.State(exactTarget.slot), VulkanGuiTargetSlotState::FREE);
  ASSERT_EQ(targetPool.AcquireForGui(readExecutor), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(readExecutor.TargetGeneration(), exactImageGeneration);
  // A completed fake counter is an observation, not a reusable starting point
  // for a later signal. Reset to the latest allocated value before new work.
  state->command.counter = exactCompletion.LastAllocatedValue();
  ASSERT_EQ(readExecutor.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(readExecutor.RecordClear(0xff202020), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction exactImageWrite;
  ASSERT_EQ(readExecutor.EndFrame(exactImageWrite), VulkanGuiFrameStatus::SUCCESS)
      << "submitResult=" << static_cast<int>(state->command.submitResult)
      << " counterQueries=" << state->command.counterQueries
      << " completionValue=" << exactCompletion.LastAllocatedValue()
      << " queueEvents=" << state->command.events.size();
  ASSERT_EQ(targetPool.MarkGuiPending(exactImageWrite), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(readExecutor.Poll(exactImageWrite), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> rewritten;
  ASSERT_EQ(targetPool.CompleteGuiFrame(readExecutor, exactImageWrite, true, rewritten),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(rewritten);
  EXPECT_EQ(rewritten->View().Image(), exactImage);
  ASSERT_EQ(targetPool.ReleaseUnconsumed(*rewritten), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(backend.TryShutdown());
}

TEST_F(VulkanGuiOffscreenDrawTest, CurrentGuiContentSupportsIndependentExactGpuReaders)
{
  auto targetPool = MakeTwoSlotPool(611);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, transaction));
  const auto firstView = first->View();
  ASSERT_TRUE(firstView.IsValid());
  const auto contentGeneration = firstView.ContentGeneration();
  const auto targetIdentity = firstView.Identity();

  auto second = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(second);
  ASSERT_TRUE(second->IsValid());
  EXPECT_EQ(second->Identity(), targetIdentity);
  EXPECT_EQ(second->View().ContentGeneration(), contentGeneration);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  std::vector<VulkanGuiCompletedTargetLease> boundedReaders;
  for (std::size_t index = 2; index < VulkanGuiTargetPool::MAX_CONCURRENT_CONTENT_READERS; ++index)
  {
    auto reader = targetPool->AcquireCurrentContentLease();
    ASSERT_TRUE(reader);
    boundedReaders.emplace_back(std::move(*reader));
  }
  EXPECT_FALSE(targetPool->AcquireCurrentContentLease())
      << "shared immutable content reader ownership is explicitly bounded";
  for (auto& reader : boundedReaders)
    ASSERT_EQ(targetPool->ReleaseUnconsumed(reader), VulkanGuiTargetPoolStatus::ACQUIRED);

  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken firstCompletion;
  ASSERT_EQ(completion->IssueMarker(firstCompletion), VulkanCompletionIssueStatus::SUCCESS);
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken secondCompletion;
  ASSERT_EQ(completion->IssueMarker(secondCompletion), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_LT(firstCompletion.timelineValue, secondCompletion.timelineValue);
  ASSERT_EQ(targetPool->RecordConsumerUse(*first, firstCompletion),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(targetPool->RecordConsumerUse(*second, secondCompletion),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(targetPool->FinishConsumerUse(*first), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(targetPool->FinishConsumerUse(*second), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING);

  state->command.counter = firstCompletion.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING)
      << "one completed GPU reader cannot release content still read by another submission";
  EXPECT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_PENDING)
      << "GUI writer acquisition uses a different slot while this content is still read";
  ASSERT_EQ(targetPool->CancelGuiFrame(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);

  state->command.counter = secondCompletion.timelineValue;
  ASSERT_EQ(targetPool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);
  auto afterRelease = targetPool->AcquireCurrentContentLease();
  ASSERT_TRUE(afterRelease);
  EXPECT_EQ(afterRelease->View().ContentGeneration(), contentGeneration);
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*afterRelease), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerReadRejectsRegressiveAndWrongTokens)
{
  auto targetPool = MakeTwoSlotPool(62);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken first;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*lease, first), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->RecordConsumerUse(*lease, first), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  auto wrong = first;
  wrong.executionContext = {};
  EXPECT_EQ(targetPool->RecordConsumerUse(*lease, wrong), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken later;
  ASSERT_EQ(completion->IssueMarker(later), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(targetPool->RecordConsumerUse(*lease, later), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerReadRejectsUnconsumedReleaseAndDoubleFinalize)
{
  auto targetPool = MakeTwoSlotPool(63);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  EXPECT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  ASSERT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerReadRejectsUseAfterFinalize)
{
  auto targetPool = MakeTwoSlotPool(64);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(targetPool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::INVALID_LEASE);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerLeaseAbandonmentContainsAfterUse)
{
  auto targetPool = MakeTwoSlotPool(65);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*lease, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  lease.reset();
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerLeaseAbandonmentBeforeUseContains)
{
  auto targetPool = MakeTwoSlotPool(66);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, lease, transaction));
  lease.reset();
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedConsumerHealthySiblingSurvivesContainment)
{
  auto targetPool = MakeTwoSlotPool(67);
  ASSERT_TRUE(targetPool);
  std::optional<VulkanGuiCompletedTargetLease> first;
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, first, firstTransaction));
  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(targetPool->RecordConsumerUse(*first, token), VulkanGuiTargetPoolStatus::ACQUIRED);
  first.reset();
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONTAINED);
  std::optional<VulkanGuiCompletedTargetLease> second;
  VulkanGuiFrameTransaction secondTransaction;
  EXPECT_TRUE(ProducePoolSlot(*targetPool, second, secondTransaction));
  EXPECT_EQ(targetPool->State(1), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*second), VulkanGuiTargetPoolStatus::ACQUIRED);
}

namespace
{
class ConsumerSourceTexture final : public CTexture
{
public:
  explicit ConsumerSourceTexture(bool populated = true, XB_FMT format = XB_FMT_RGBA8)
    : CTexture(populated ? 2 : 0, populated ? 2 : 0, format),
      m_format(format)
  {
    if (populated)
    {
      const std::array<uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
      Update(2, 2, 8, m_format, pixels.data(), false);
    }
    SetScalingMethod(TEXTURE_SCALING::UNKNOWN);
  }
  void MakeCpuPixelsUnavailable()
  {
    ReleasePixels();
  }
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}

private:
  XB_FMT m_format;
};

GUITextureDrawItem ConsumerItem(CTexture& texture, size_t quadCount = 1)
{
  GUITextureDrawItem item;
  item.texture = &texture;
  item.sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
  item.quads.resize(quadCount);
  for (auto& quad : item.quads)
  {
    quad.vertices = {{{0, 0, 0, 0, 0, 0, 0},
                      {64, 0, 0, 1, 0, 0, 0},
                      {64, 32, 0, 1, 1, 0, 0},
                      {0, 32, 0, 0, 1, 0, 0}}};
  }
  return item;
}
} // namespace

TEST_F(VulkanGuiOffscreenDrawTest,
       InitialMaterializationCompletesNormallyAndIsIdempotent)
{
  ScopedVulkanGuiTextureTestServices services;

  // Transfer the consumer's standalone target into a fresh pool. Pool content validity
  // starts false even though the fake target's storage was used to exercise ownership.
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto initialTarget = consumer->TakeCompletedTarget();
  ASSERT_TRUE(initialTarget);
  ASSERT_TRUE(initialTarget->target);

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(initialTarget->target));
  auto targetPool = std::make_unique<VulkanGuiTargetPool>(
      std::move(targets), *completion, Identity(), VkExtent2D{64, 32}, 91);
  ASSERT_EQ(targetPool->SlotCount(), 1U);
  EXPECT_FALSE(targetPool->HasDefinedContent());
  VulkanGuiFrameBridge pooledBridge(*consumer, *targetPool);

  consumer->SetAbortEmptyFrame(true);
  const auto submissionsBefore =
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit");
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(pooledBridge.MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  EXPECT_EQ(consumer->DrawItemCount(), 0U);
  EXPECT_FALSE(pooledBridge.HasDefinedContent());
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(),
                       "CommandPool::Submit"),
            submissionsBefore + 1);

  state->command.counter = UINT64_MAX;
  auto initialPoll = pooledBridge.Poll();
  for (unsigned int attempt = 0;
       attempt < 8 && initialPoll == VulkanGuiConsumerStatus::PENDING; ++attempt)
  {
    state->command.counter = UINT64_MAX;
    initialPoll = pooledBridge.Poll();
  }
  EXPECT_EQ(initialPoll, VulkanGuiConsumerStatus::RECORDED);
  ASSERT_TRUE(pooledBridge.HasDefinedContent());
  auto firstLease = pooledBridge.AcquireCurrentLease();
  ASSERT_TRUE(firstLease);
  ASSERT_TRUE(firstLease->IsValid());
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*firstLease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(pooledBridge.HasCurrentContent());

  const auto submissionsAfterMaterialization =
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit");
  EXPECT_EQ(pooledBridge.MaterializeInitialContent(), VulkanGuiFrameStatus::NO_WORK);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(),
                       "CommandPool::Submit"),
            submissionsAfterMaterialization)
      << "valid initial content must make materialization idempotent";

  EXPECT_TRUE(pooledBridge.HasDefinedContent());
}

TEST_F(VulkanGuiOffscreenDrawTest, DestroyedSourceDoesNotContainAcceptedPooledFrame)
{
  ScopedVulkanGuiTextureTestServices services;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto seed = consumer->TakeCompletedTarget();
  ASSERT_TRUE(seed && seed->target);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(seed->target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 94);
  VulkanGuiFrameBridge pooledBridge(*consumer, targetPool);

  for (const bool uploadAlreadyCompleted : {false, true})
  {
    auto source = std::make_unique<ConsumerSourceTexture>();
    state->command.counter = completion->LastAllocatedValue();
    ASSERT_EQ(pooledBridge.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
    const auto item = ConsumerItem(*source);
    ASSERT_EQ(pooledBridge.ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
    const auto uploadValue = completion->LastAllocatedValue();
    const auto identity = VulkanGuiConsumerTestAccess::SnapshotIdentity(*consumer, *source);
    ASSERT_NE(identity, 0U);
    ASSERT_EQ(pooledBridge.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
    const auto drawToken = consumer->Transaction().completionToken;
    ASSERT_GT(drawToken.timelineValue, uploadValue);
    if (uploadAlreadyCompleted)
    {
      state->command.counter = uploadValue;
      ASSERT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::PENDING);
      ASSERT_EQ(resolver->State(identity), VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING);
    }

    source.reset();
    EXPECT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::PENDING);
    EXPECT_EQ(consumer->AssociationCount(), 0U);
    EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::GUI_PENDING);
    EXPECT_TRUE(targetPool.HasOutstandingOwnership());
    state->command.counter = uploadValue;
    EXPECT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::PENDING);
    EXPECT_EQ(resolver->EntryCount(), 0U);
    EXPECT_TRUE(targetPool.HasOutstandingOwnership());

    state->command.counter = drawToken.timelineValue;
    ASSERT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::RECORDED);
    ASSERT_EQ(consumer->State(), VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
    auto lease = pooledBridge.TakeCompletedLease();
    ASSERT_TRUE(lease && lease->IsValid());
    // This is also the obsolete-runtime drain contract: release without presentation.
    ASSERT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
    EXPECT_FALSE(targetPool.HasOutstandingOwnership());
    EXPECT_FALSE(resolver->HasOutstandingWork());
  }
}

TEST_F(VulkanGuiOffscreenDrawTest, ExplicitlyRevokedPooledFrameSettlesExactContainedReservation)
{
  ScopedVulkanGuiTextureTestServices services;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto seed = consumer->TakeCompletedTarget();
  ASSERT_TRUE(seed && seed->target);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(seed->target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 95);
  VulkanGuiFrameBridge pooledBridge(*consumer, targetPool);

  ConsumerSourceTexture source;
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(pooledBridge.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(pooledBridge.ConsumeDrawItem(ConsumerItem(source)), VulkanGuiConsumerStatus::RECORDED);
  const auto uploadValue = completion->LastAllocatedValue();
  const auto identity = VulkanGuiConsumerTestAccess::SnapshotIdentity(*consumer, source);
  ASSERT_NE(identity, 0U);
  ASSERT_EQ(pooledBridge.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  const auto token = consumer->Transaction().completionToken;
  ASSERT_GT(token.timelineValue, uploadValue);
  ASSERT_TRUE(resolver->RetireSource(identity));
  state->command.counter = uploadValue;
  EXPECT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::PENDING);
  EXPECT_TRUE(targetPool.HasOutstandingOwnership());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::GUI_PENDING);

  state->command.counter = token.timelineValue;
  EXPECT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::CONTAINED);
  EXPECT_EQ(consumer->State(), VulkanGuiFrameExecutorState::CONTAINED);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::CONTAINED);
  EXPECT_FALSE(targetPool.HasOutstandingOwnership());
  EXPECT_FALSE(pooledBridge.HasDefinedContent());
  EXPECT_FALSE(pooledBridge.HasUnconsumedCompletedLease());
  EXPECT_EQ(pooledBridge.Poll(), VulkanGuiConsumerStatus::CONTAINED);
  EXPECT_FALSE(targetPool.HasOutstandingOwnership());
}

TEST_F(VulkanGuiOffscreenDrawTest, OwnerGuiRecordingAndExactCompletionPreservePredecessor)
{
  ScopedVulkanGuiTextureTestServices services;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto first = consumer->TakeCompletedTarget();
  ASSERT_TRUE(first && first->target);
  auto second = MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT);
  ASSERT_TRUE(second);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(first->target));
  targets.emplace_back(std::move(second));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 93);
  VulkanGuiFrameBridge pooledBridge(*consumer, targetPool);

  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));
  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(pooledBridge));

  EXPECT_FALSE(renderSystem.BeginOwnerGuiRecording());
  EXPECT_FALSE(renderSystem.IsFrameOpen());
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(pooledBridge.MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);
  const auto initialToken = consumer->Transaction().completionToken;
  ASSERT_TRUE(initialToken.IsValid());
  auto stale = initialToken;
  ++stale.timelineValue;
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(stale));
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(initialToken));
  EXPECT_FALSE(pooledBridge.HasDefinedContent());
  state->command.counter = UINT64_MAX;
  ASSERT_TRUE(pooledBridge.ReconcileCompletedFrame(initialToken));
  const auto predecessor = pooledBridge.ObserveCurrentContent();
  ASSERT_TRUE(predecessor);
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(initialToken));

  state->command.counter = completion->LastAllocatedValue();
  ASSERT_TRUE(renderSystem.BeginOwnerGuiRecording());
  EXPECT_FALSE(renderSystem.BeginOwnerGuiRecording());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.ClearBuffers(0xff112233));
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(renderSystem.EndRender());
  const auto successorToken = consumer->Transaction().completionToken;
  ASSERT_TRUE(successorToken.IsValid());
  ASSERT_NE(successorToken, initialToken);
  EXPECT_EQ(pooledBridge.ObserveCurrentContent(), predecessor);
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(initialToken));
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(successorToken));
  EXPECT_EQ(pooledBridge.ObserveCurrentContent(), predecessor);
  state->command.counter = UINT64_MAX;
  ASSERT_TRUE(pooledBridge.ReconcileCompletedFrame(successorToken));
  const auto successor = pooledBridge.ObserveCurrentContent();
  ASSERT_TRUE(successor);
  EXPECT_NE(successor, predecessor);
  EXPECT_FALSE(pooledBridge.ReconcileCompletedFrame(successorToken));
  auto lease = pooledBridge.AcquireCurrentLease();
  ASSERT_TRUE(lease);
  EXPECT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest,
       InitialClearMaterializationIsReplacedByNextRealGuiPoolFrame)
{
  auto targetPool = MakeTwoSlotPool(92);
  ASSERT_TRUE(targetPool);
  EXPECT_FALSE(targetPool->HasDefinedContent());

  ASSERT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginInitialMaterializationFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  VulkanGuiFrameTransaction initialTransaction;
  ASSERT_EQ(frame->EndFrame(initialTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkGuiPending(initialTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(initialTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> initialLease;
  ASSERT_EQ(targetPool->CompleteGuiFrame(*frame, initialTransaction, true, initialLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(initialLease);
  ASSERT_TRUE(initialLease->IsValid());
  const auto initialIdentity = initialLease->Identity();
  ASSERT_EQ(targetPool->ReleaseUnconsumed(*initialLease), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(targetPool->HasDefinedContent());
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);

  std::optional<VulkanGuiCompletedTargetLease> nextLease;
  VulkanGuiFrameTransaction nextTransaction;
  ASSERT_TRUE(ProducePoolSlot(*targetPool, nextLease, nextTransaction));
  ASSERT_TRUE(nextLease);
  EXPECT_FALSE(nextLease->Identity() == initialIdentity);
  EXPECT_TRUE(targetPool->HasDefinedContent());
}

TEST_F(VulkanGuiOffscreenDrawTest, FrameExecutorComposesMultipleDrawsInOneSubmission)
{
  const int bufferCreatesBefore = state->bufferCreates;
  const int memoryAllocationsBefore = state->memoryAllocations;
  const int mapCallsBefore = state->mapCalls;
  VulkanGuiDrawRequest request;
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordDraw(request, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  request.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
  request.hasClip = true;
  request.clip = {2.0F, 3.0F, 20.0F, 21.0F};
  ASSERT_EQ(frame->RecordDraw(request, Lease(nearestBinding)), VulkanGuiFrameStatus::SUCCESS);
  request.blendPolicy = GUITextureBlendPolicy::HDR_SOURCE_OVER;
  ASSERT_EQ(frame->RecordDraw(request, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->bufferCreates - bufferCreatesBefore, 1);
  EXPECT_EQ(state->memoryAllocations - memoryAllocationsBefore, 1);
  EXPECT_EQ(state->mapCalls - mapCallsBefore, 1);
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "BeginRendering"), 1);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "EndRendering"),
            1);
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit"),
      1);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            3);
  EXPECT_EQ(frame->State(), VulkanGuiFrameExecutorState::FRAME_PENDING);
  EXPECT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::PENDING);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_TRUE(frame->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, FrameExecutorRejectsIllegalStateTransitions)
{
  VulkanGuiFrameTransaction transaction;
  VulkanGuiDrawRequest request;
  EXPECT_EQ(frame->RecordDraw(request, Lease(binding)), VulkanGuiFrameStatus::INVALID_STATE);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::INVALID_STATE);
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::INVALID_STATE);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerMapsMultiQuadItemAndSharesAssociation)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto item = ConsumerItem(source, 2);
  const auto firstStatus = consumer->ConsumeDrawItem(item);
  ASSERT_EQ(firstStatus, VulkanGuiConsumerStatus::RECORDED);
  state->command.counter = completion->LastAllocatedValue();
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::PENDING);
  const auto submissionsBeforeFrame =
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit");
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(consumer->AssociationCount(), 1U);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "BeginRendering"), 1);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            6);
  EXPECT_EQ(
      std::count(state->command.events.begin(), state->command.events.end(), "CommandPool::Submit"),
      submissionsBeforeFrame + 1);
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::PENDING);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto completed = consumer->TakeCompletedTarget();
  ASSERT_TRUE(completed && completed->target);
  EXPECT_EQ(completed->target->State(), VulkanOffscreenTargetState::READY);
}

#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
namespace
{
class ScopedConsumerPixelProbeEnvironment
{
public:
  ScopedConsumerPixelProbeEnvironment()
  {
    if (const char* value = std::getenv("KODI_VULKAN_GUI_PIXEL_PROBE"))
      m_previous = value;
  }
  ~ScopedConsumerPixelProbeEnvironment()
  {
    if (m_previous)
      setenv("KODI_VULKAN_GUI_PIXEL_PROBE", m_previous->c_str(), 1);
    else
      unsetenv("KODI_VULKAN_GUI_PIXEL_PROBE");
  }

private:
  std::optional<std::string> m_previous;
};
} // namespace

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerSkipsPixelProbeGeometryWhenDisabled)
{
  ScopedConsumerPixelProbeEnvironment environment;
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "0", 1), 0);
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto item = ConsumerItem(source, 2);
  item.diagnosticWindowId = 12901;
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(VulkanGuiConsumerTestAccess::OverlapHistorySize(*consumer), 0U);
  EXPECT_EQ(VulkanGuiConsumerTestAccess::CandidateCount(*consumer), 0U);
  EXPECT_EQ(consumer->RecordedItemCount(), 2U);
  EXPECT_TRUE(consumer->MaterializationComplete());
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(VulkanGuiConsumerTestAccess::HasSelection(*consumer));
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            4);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerPreservesPixelProbeOverlapHistoryWhenEnabled)
{
  ScopedConsumerPixelProbeEnvironment environment;
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "1", 1), 0);
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto other = ConsumerItem(source);
  // Non-probe windows also participate in overlap rejection.
  ASSERT_EQ(consumer->ConsumeDrawItem(other), VulkanGuiConsumerStatus::RECORDED);
  state->command.counter = completion->LastAllocatedValue();
  auto candidate = other;
  candidate.diagnosticWindowId = 12901;
  candidate.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
  ASSERT_EQ(consumer->ConsumeDrawItem(candidate), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(consumer->ConsumeDrawItem(other), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(VulkanGuiConsumerTestAccess::OverlapHistorySize(*consumer), 3U);
  ASSERT_EQ(VulkanGuiConsumerTestAccess::CandidateCount(*consumer), 1U);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(VulkanGuiConsumerTestAccess::HasSelection(*consumer));
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            3);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerSelectsUncoveredPixelProbeWithoutSecondGeometryCopy)
{
  ScopedConsumerPixelProbeEnvironment environment;
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "1", 1), 0);
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto candidate = ConsumerItem(source);
  candidate.diagnosticWindowId = 12901;
  candidate.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
  ASSERT_EQ(consumer->ConsumeDrawItem(candidate), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(VulkanGuiConsumerTestAccess::CandidateCount(*consumer), 1U);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(VulkanGuiConsumerTestAccess::HasSelection(*consumer));
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
}
#else
TEST_F(VulkanGuiOffscreenDrawTest, QualificationPixelProbeCannotBeEnabledInDefaultBuild)
{
  ASSERT_EQ(setenv("KODI_VULKAN_GUI_PIXEL_PROBE", "1", 1), 0);
  EXPECT_FALSE(VulkanGuiPixelProbeEnabled());
  ASSERT_EQ(unsetenv("KODI_VULKAN_GUI_PIXEL_PROBE"), 0);
}
#endif

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerBatchesGlyphItemWithoutCombiningSeparateItems)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto item = ConsumerItem(source, 100);
  item.diagnosticPrimitive = GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS;
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(state->draw[0], 600U);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"), 1);
  state->command.counter = completion->LastAllocatedValue();
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::PENDING);
  item.color = 0xff123456;
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(state->draw[0], 600U);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"), 2);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_TRUE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerSplitsLargeGlyphItemAndHonoursEmptyClip)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto item = ConsumerItem(source, MAX_GUI_GLYPH_BATCH_QUADS + 1);
  item.diagnosticPrimitive = GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS;
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(state->draw[0], 6U);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"), 2);
  item.hasClip = true;
  item.clip = CRect(0, 0, 0, 0);
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"), 2);
  EXPECT_TRUE(consumer->MaterializationComplete());
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_TRUE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerRejectsUnknownSourceColorDomainBeforeResolution)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  auto item = ConsumerItem(source);
  item.sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::Unknown();
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::UNSUPPORTED);
  EXPECT_FALSE(consumer->MaterializationComplete());
  EXPECT_EQ(consumer->AssociationCount(), 0U);
  EXPECT_EQ(resolver->EntryCount(), 0U);
}

TEST_F(VulkanGuiOffscreenDrawTest, DeferredDescriptorPublicationRemainsIncompleteToConsumer)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanGuiLiveTextureAssociation prefill(*resolver);
  std::vector<std::unique_ptr<ConsumerSourceTexture>> readySources;
  std::vector<VulkanGuiTextureBindingLease> leases;
  readySources.reserve(6);
  leases.reserve(6);

  // Two fixture-owned bindings already occupy the eight-set pool. Fill the
  // remaining slots with resolver bindings and keep every returned lease live.
  for (int i = 0; i < 6; ++i)
  {
    readySources.emplace_back(std::make_unique<ConsumerSourceTexture>());
    ASSERT_EQ(prefill.Resolve(*readySources.back()).status, VulkanGuiTextureResolveStatus::PENDING);
    VulkanGuiTextureResolverPollStatus pollStatus = VulkanGuiTextureResolverPollStatus::PENDING;
    for (int poll = 0; poll < 4 && pollStatus != VulkanGuiTextureResolverPollStatus::READY; ++poll)
    {
      state->command.counter = completion->LastAllocatedValue();
      pollStatus = prefill.Poll();
    }
    ASSERT_EQ(pollStatus, VulkanGuiTextureResolverPollStatus::READY);
    auto ready = prefill.Resolve(*readySources.back());
    ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
    ASSERT_TRUE(ready.lease.IsValid());
    leases.emplace_back(std::move(ready.lease));
  }
  ASSERT_EQ(descriptors->Outstanding(), 8U);

  ConsumerSourceTexture deferredSource;
  const auto item = ConsumerItem(deferredSource);
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::PENDING);
  EXPECT_FALSE(consumer->MaterializationComplete());

  for (int poll = 0; poll < 3; ++poll)
  {
    state->command.counter = completion->LastAllocatedValue();
    EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::PENDING);
  }
  EXPECT_FALSE(consumer->MaterializationComplete());
  EXPECT_EQ(consumer->AssociationCount(), 1U);
  EXPECT_EQ(resolver->EntryCount(), 7U);
  EXPECT_EQ(descriptors->Outstanding(), 8U);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            0);
  EXPECT_FALSE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerMapsA8R8G8B8SourceThroughUpload)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source(true, XB_FMT_A8R8G8B8);
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  const auto item = ConsumerItem(source);
  ASSERT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto completed = consumer->TakeCompletedTarget();
  ASSERT_TRUE(completed && completed->target);
  EXPECT_EQ(completed->target->State(), VulkanOffscreenTargetState::READY);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            1);
}

TEST_F(VulkanGuiOffscreenDrawTest, EmptyGeometryIsAnExplicitMaterializationNoOp)
{
  ScopedVulkanGuiTextureTestServices services;
  consumer->SetAbortEmptyFrame(true);
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->ConsumeDrawItem({}), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_TRUE(consumer->MaterializationComplete());
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::NO_WORK);
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_FALSE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, MissingSourceMakesCompletedGpuFrameMaterializationIncomplete)
{
  ScopedVulkanGuiTextureTestServices services;
  consumer->SetAbortEmptyFrame(true);
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  GUITextureDrawItem item;
  item.quads.resize(1);
  EXPECT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE);
  EXPECT_FALSE(consumer->MaterializationComplete());
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::NO_WORK);
  EXPECT_EQ(consumer->State(), VulkanGuiFrameExecutorState::READY);
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::INCOMPLETE);
  EXPECT_FALSE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, ZeroAlphaSourceOverContainsUnavailableTextureWithoutResolver)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture unavailable;
  unavailable.MakeCpuPixelsUnavailable();
  auto item = ConsumerItem(unavailable);
  item.color = 0x00ffffff;
  item.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;

  consumer->SetAbortEmptyFrame(true);
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::CONTAINED);
  EXPECT_TRUE(consumer->MaterializationComplete());
  EXPECT_EQ(consumer->AssociationCount(), 0U);
  EXPECT_EQ(resolver->EntryCount(), 0U);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            0);
  EXPECT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::NO_WORK);
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
}

TEST_F(VulkanGuiOffscreenDrawTest, NonzeroAlphaSourceOverUnavailableTextureRemainsIncomplete)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture unavailable;
  unavailable.MakeCpuPixelsUnavailable();
  consumer->SetAbortEmptyFrame(true);

  for (const uint8_t alpha : {uint8_t{1}, uint8_t{128}, uint8_t{254}, uint8_t{255}})
  {
    ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
    auto item = ConsumerItem(unavailable);
    item.color = (static_cast<uint32_t>(alpha) << 24) | 0x00ffffff;
    item.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
    EXPECT_EQ(consumer->ConsumeDrawItem(item), VulkanGuiConsumerStatus::SOURCE_UNAVAILABLE)
        << "alpha=" << static_cast<unsigned int>(alpha);
    EXPECT_FALSE(consumer->MaterializationComplete());
    EXPECT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::NO_WORK);
    EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::INCOMPLETE);
  }
}

TEST_F(VulkanGuiOffscreenDrawTest, ZeroAlphaUnavailableItemDoesNotBlockPooledGuiPublication)
{
  ScopedVulkanGuiTextureTestServices services;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto seed = consumer->TakeCompletedTarget();
  ASSERT_TRUE(seed && seed->target);
  ASSERT_EQ(seed->target->State(), VulkanOffscreenTargetState::READY);
  ASSERT_TRUE(VulkanGuiWorkingTargetContract::Matches(*seed->target));
  ASSERT_EQ(seed->target->Image()->Extent().width, 64U);
  ASSERT_EQ(seed->target->Image()->Extent().height, 32U);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(seed->target));
  auto targetPool = std::make_unique<VulkanGuiTargetPool>(std::move(targets), *completion,
                                                          Identity(), VkExtent2D{64, 32}, 73);
  ASSERT_EQ(targetPool->SlotCount(), 1U);

  ConsumerSourceTexture visible;
  ConsumerSourceTexture unavailable;
  unavailable.MakeCpuPixelsUnavailable();
  auto visibleItem = ConsumerItem(visible);
  visibleItem.color = 0xffffffff;
  visibleItem.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
  auto noOpItem = ConsumerItem(unavailable);
  noOpItem.color = 0x00ffffff;
  noOpItem.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;

  // The visible item is sampled only after the exact upload timeline dependency;
  // a transparent unavailable item is a materialized no-op in the same frame.
  consumer->SetAbortEmptyFrame(true);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(consumer->BeginFrame(*targetPool), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->ConsumeDrawItem(visibleItem), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(consumer->ConsumeDrawItem(noOpItem), VulkanGuiConsumerStatus::CONTAINED);
  EXPECT_TRUE(consumer->MaterializationComplete());
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            1);

  ASSERT_EQ(consumer->EndFrame(*targetPool), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  std::optional<VulkanGuiCompletedTargetLease> published;
  EXPECT_EQ(consumer->Poll(*targetPool, published), VulkanGuiConsumerStatus::RECORDED);
  ASSERT_TRUE(published.has_value());
  EXPECT_TRUE(published->IsValid());
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::CONSUMER_OWNED);
  EXPECT_TRUE(consumer->MaterializationComplete());
}

TEST_F(VulkanGuiOffscreenDrawTest, SubtitleStampRequiresExplicitVideoGuiClear)
{
  const VulkanGuiSubtitleContentStamp observed{17, 0};
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  ASSERT_EQ(frame->RecordClear(0, true), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(frame->RecordSubtitleContent({0, 3}));
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(frame->RecordSubtitleContent(observed));
  // A subsequent full clear erases the claimed content.
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(transaction.subtitleContent);
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = frame->TakeCompletedTarget();
  ASSERT_TRUE(completed);
  EXPECT_FALSE(completed->subtitleContent);
}

TEST_F(VulkanGuiOffscreenDrawTest, RepeatedSubtitleRecordingRevokesProvenanceUntilClear)
{
  const VulkanGuiSubtitleContentStamp observed{19, 5};
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(frame->RecordSubtitleContent(observed));
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  EXPECT_FALSE(frame->RecordSubtitleContent(observed));
  VulkanGuiFrameTransaction transaction;
  ASSERT_EQ(frame->EndFrame(transaction), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_FALSE(transaction.subtitleContent);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = frame->TakeCompletedTarget();
  ASSERT_TRUE(completed);
  EXPECT_FALSE(completed->subtitleContent);
}

TEST_F(VulkanGuiOffscreenDrawTest, SubtitlePublicationFollowsExactCompletedContent)
{
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction seed;
  ASSERT_EQ(frame->EndFrame(seed), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(seed), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto seeded = frame->TakeCompletedTarget();
  ASSERT_TRUE(seeded);
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::move(seeded->target));
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 61);
  frame->SetAbortEmptyFrame(true);
  const VulkanGuiSubtitleContentStamp original{17, 0};
  const VulkanGuiSubtitleContentStamp replacement{18, 1};
  std::optional<VulkanGuiCompletedTargetLease> lease;

  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(frame->RecordSubtitleContent(original));
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  VulkanGuiFrameTransaction first;
  ASSERT_EQ(frame->EndFrame(first), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(first.subtitleContent, original);
  ASSERT_EQ(targetPool.MarkGuiPending(first), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(first), VulkanGuiOffscreenPollStatus::COMPLETE);
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  // The executor owns the recorded provenance, not the caller's later copy.
  first.subtitleContent = replacement;
  ASSERT_EQ(targetPool.CompleteGuiFrame(*frame, first, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto published = targetPool.CurrentSubtitlePublication();
  ASSERT_TRUE(published);
  EXPECT_EQ(published->subtitle, original);
  EXPECT_TRUE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent({17, 1}));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent({18, 0}));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent({0, 0}));
  EXPECT_EQ(targetPool.CurrentContentIdentity(), published->content);
  ASSERT_TRUE(lease);
  ASSERT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);

  // A cancelled recording cannot acknowledge the replacement.
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(frame->RecordSubtitleContent(replacement));
  ASSERT_EQ(targetPool.CancelGuiFrame(*frame, true), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));

  // A completed but incomplete materialization must not acknowledge it either.
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(frame->RecordSubtitleContent(replacement));
  VulkanGuiFrameTransaction incomplete;
  ASSERT_EQ(frame->EndFrame(incomplete), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(incomplete), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(incomplete), VulkanGuiOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(targetPool.CompleteGuiFrame(*frame, incomplete, false, lease),
            VulkanGuiTargetPoolStatus::CONTENT_INCOMPLETE);
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));

  // Successful reconstruction of the replacement becomes authoritative.
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_TRUE(frame->RecordSubtitleContent(replacement));
  VulkanGuiFrameTransaction next;
  ASSERT_EQ(frame->EndFrame(next), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(next), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(next), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_EQ(targetPool.CompleteGuiFrame(*frame, next, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto successor = targetPool.CurrentSubtitlePublication();
  ASSERT_TRUE(successor);
  EXPECT_EQ(successor->subtitle, replacement);
  EXPECT_TRUE(targetPool.HasCurrentSubtitleContent(replacement));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_NE(successor->content, published->content);
  ASSERT_TRUE(lease);
  ASSERT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);

  // A later untagged publication cannot inherit an older subtitle stamp.
  ASSERT_EQ(targetPool.AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->RecordClear(0), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction untagged;
  ASSERT_EQ(frame->EndFrame(untagged), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool.MarkGuiPending(untagged), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(untagged), VulkanGuiOffscreenPollStatus::COMPLETE);
  ASSERT_EQ(targetPool.CompleteGuiFrame(*frame, untagged, true, lease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_TRUE(targetPool.CurrentContentIdentity());
  EXPECT_FALSE(targetPool.CurrentSubtitlePublication());
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(original));
  EXPECT_FALSE(targetPool.HasCurrentSubtitleContent(replacement));
  ASSERT_TRUE(lease);
  EXPECT_EQ(targetPool.ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, IncompletePoolFrameInvalidatesRetainedContentAndNextUseClears)
{
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  ASSERT_EQ(frame->State(), VulkanGuiFrameExecutorState::READY);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  VulkanGuiFrameTransaction seedTransaction;
  ASSERT_EQ(frame->EndFrame(seedTransaction), VulkanGuiFrameStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(seedTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto seeded = frame->TakeCompletedTarget();
  ASSERT_TRUE(seeded);
  targets.emplace_back(std::move(seeded->target));
  ASSERT_TRUE(targets.front());
  ASSERT_EQ(targets.front()->State(), VulkanOffscreenTargetState::READY);
  ASSERT_TRUE(VulkanGuiWorkingTargetContract::Matches(*targets.front()));
  ASSERT_EQ(targets.front()->Image()->Extent().width, 64U);
  ASSERT_EQ(targets.front()->Image()->Extent().height, 32U);
  ASSERT_EQ(targets.front()->Image()->Layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  auto targetPool = std::make_unique<VulkanGuiTargetPool>(std::move(targets), *completion,
                                                          Identity(), VkExtent2D{64, 32}, 61);
  ASSERT_TRUE(targetPool);
  frame->SetAbortEmptyFrame(true);

  // First establish authoritative retained content so the incomplete update
  // proves that it invalidates a previously loadable slot.
  ASSERT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  VulkanGuiFrameTransaction firstTransaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(firstTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkGuiPending(firstTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(firstTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> firstLease;
  ASSERT_EQ(targetPool->CompleteGuiFrame(*frame, firstTransaction, true, firstLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(firstLease.has_value());
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*firstLease), VulkanGuiTargetPoolStatus::ACQUIRED);

  ASSERT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_LOAD);
  VulkanGuiFrameTransaction incompleteTransaction;
  ASSERT_EQ(frame->EndFrame(incompleteTransaction), VulkanGuiFrameStatus::NO_WORK);
  ASSERT_EQ(targetPool->CancelGuiFrame(*frame, true), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(targetPool->State(0), VulkanGuiTargetSlotState::FREE);

  ASSERT_EQ(targetPool->AcquireForGui(*frame), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(frame->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(state->command.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
  VulkanGuiFrameTransaction completeTransaction;
  ASSERT_EQ(frame->RecordDraw({}, Lease(binding)), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame->EndFrame(completeTransaction), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(targetPool->MarkGuiPending(completeTransaction), VulkanGuiTargetPoolStatus::ACQUIRED);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(frame->Poll(completeTransaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  std::optional<VulkanGuiCompletedTargetLease> completeLease;
  ASSERT_EQ(targetPool->CompleteGuiFrame(*frame, completeTransaction, true, completeLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  ASSERT_TRUE(completeLease.has_value());
  EXPECT_EQ(targetPool->ReleaseUnconsumed(*completeLease), VulkanGuiTargetPoolStatus::ACQUIRED);
}

TEST_F(VulkanGuiOffscreenDrawTest, RetainedGuiRequiresExactNativePublication)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));
  ASSERT_TRUE(bundle.SetPresentedVideoFrame(true, std::nullopt));

  CRenderSystemVulkan renderSystem;
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());

  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));

  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());
  EXPECT_TRUE(renderSystem.ConsumeGuiReconstructionRequest());
  EXPECT_FALSE(renderSystem.ConsumeGuiReconstructionRequest());

  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());

  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_FALSE(renderSystem.CanReuseCurrentGuiPublication());
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, IncompleteFrameCoalescesReconstructionRequest)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  VulkanRuntimeCapabilities capabilities;
  capabilities.vendor = "test-vendor";
  capabilities.renderer = "test-renderer";
  capabilities.version = "1.3-test";
  capabilities.versionMajor = 1;
  capabilities.versionMinor = 3;
  capabilities.maxTextureSize = 8192;
  ASSERT_TRUE(bundle.MarkReady(capabilities));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.AttachGuiFrameBridge(*bridge));
  EXPECT_TRUE(renderSystem.ConsumeGuiReconstructionRequest());
  EXPECT_FALSE(renderSystem.ConsumeGuiReconstructionRequest());

  renderSystem.SetGuiAdmissionDeferred(true);
  ASSERT_TRUE(renderSystem.BeginRender());
  ASSERT_EQ(renderSystem.BeginGuiFrame(), VulkanGuiFrameStatus::SUCCESS);
  GUITextureDrawItem unavailable;
  unavailable.quads.resize(1);
  CGUITextureVulkan::SubmitDrawItem(unavailable);
  EXPECT_FALSE(consumer->MaterializationComplete());
  ASSERT_EQ(renderSystem.EndGuiFrame(), VulkanGuiFrameStatus::NO_WORK);
  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_TRUE(renderSystem.ConsumeGuiReconstructionRequest());
  EXPECT_FALSE(renderSystem.ConsumeGuiReconstructionRequest());
  EXPECT_EQ(consumer->State(), VulkanGuiFrameExecutorState::READY);
  renderSystem.DetachGuiFrameBridge();
}

TEST_F(VulkanGuiOffscreenDrawTest, PendingDependencyDrawsWhileUnsupportedItemInvalidatesMaterialization)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto pending = ConsumerItem(source);
  const auto pendingStatus = consumer->ConsumeDrawItem(pending);
  EXPECT_EQ(pendingStatus, VulkanGuiConsumerStatus::RECORDED)
      << "association count=" << consumer->AssociationCount();
  auto unsupported = ConsumerItem(source);
  unsupported.diffuse = &source;
  EXPECT_EQ(consumer->ConsumeDrawItem(unsupported), VulkanGuiConsumerStatus::UNSUPPORTED);
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::PENDING);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::INCOMPLETE);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            1);
  EXPECT_FALSE(consumer->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, ClipCoveringNoTargetPixelIsACompleteNoOp)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  // A sub-pixel clip on the bottom edge of the 64x32 target, as a fading label scrolled past
  // the screen edge produces: it rounds to an empty scissor and must draw nothing, not fail.
  auto sliver = ConsumerItem(source);
  sliver.hasClip = true;
  sliver.clip = {0.0F, 31.61F, 64.0F, 32.0F};
  EXPECT_EQ(consumer->ConsumeDrawItem(sliver), VulkanGuiConsumerStatus::RECORDED);
  // A visible item in the same frame still draws.
  ASSERT_EQ(consumer->ConsumeDrawItem(ConsumerItem(source)), VulkanGuiConsumerStatus::RECORDED);
  EXPECT_TRUE(consumer->MaterializationComplete());
  ASSERT_EQ(consumer->EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            1);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(consumer->Poll(), VulkanGuiConsumerStatus::RECORDED);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerRecordsDiffuseItemWithPrimaryAndDiffuseSets)
{
  ScopedVulkanGuiTextureTestServices services;
  std::unique_ptr<VulkanGuiPipelineSet> diffusePipelines;
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3, Queue,
                      Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
  VulkanGuiPipelineSetRequest pipelineRequest{Identity(),
                                               VulkanGuiWorkingTargetContract::FORMAT,
                                               reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                               words,
                                               words,
                                               PipelineApi(),
                                               words,
                                               words};
  ASSERT_EQ(CreateVulkanGuiPipelineSet(device, pipelineRequest, diffusePipelines),
            VulkanGuiPipelineSetStatus::SUCCESS);
  ASSERT_TRUE(diffusePipelines && diffusePipelines->SupportsDiffuse());
  VulkanGuiConsumer diffuseConsumer(
      *resolver, MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT),
      std::move(diffusePipelines), reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
      *completion, Identity(), GeometryApi(), GuiDrawApi());
  ASSERT_EQ(diffuseConsumer.State(), VulkanGuiFrameExecutorState::READY);
  state->command.counter = completion->LastAllocatedValue();
  state->command.events.clear();

  ConsumerSourceTexture source;
  ConsumerSourceTexture mask;
  ASSERT_EQ(diffuseConsumer.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  // Each source on its own first: both become pending upload dependencies of
  // this frame through the ordinary single-texture path.
  ASSERT_EQ(diffuseConsumer.ConsumeDrawItem(ConsumerItem(source)),
            VulkanGuiConsumerStatus::RECORDED)
      << "primary source alone";
  ASSERT_EQ(diffuseConsumer.ConsumeDrawItem(ConsumerItem(mask)),
            VulkanGuiConsumerStatus::RECORDED)
      << "mask source alone (second distinct upload in one frame)";
  auto item = ConsumerItem(source);
  item.diffuse = &mask;
  for (auto& vertex : item.quads[0].vertices)
  {
    vertex.diffuseU = vertex.u * 0.5F;
    vertex.diffuseV = vertex.v * 0.5F;
  }
  ASSERT_EQ(diffuseConsumer.ConsumeDrawItem(item), VulkanGuiConsumerStatus::RECORDED)
      << "diffuse item with both sources pending";
  // The primary texture is bound at set 0 and the mask at set 1 of the diffuse
  // pipeline; both sources are owned by the one live association.
  EXPECT_EQ(state->descriptorSetCount, 2U);
  EXPECT_NE(state->secondDescriptorSet, VK_NULL_HANDLE);
  EXPECT_NE(state->secondDescriptorSet, state->descriptorSet);
  EXPECT_EQ(diffuseConsumer.AssociationCount(), 2U);

  // A plain item in the same frame still binds exactly one set.
  ASSERT_EQ(diffuseConsumer.ConsumeDrawItem(ConsumerItem(source)),
            VulkanGuiConsumerStatus::RECORDED);
  EXPECT_EQ(state->descriptorSetCount, 1U);

  ASSERT_EQ(diffuseConsumer.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            4);
  EXPECT_TRUE(diffuseConsumer.MaterializationComplete());
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(diffuseConsumer.Poll(), VulkanGuiConsumerStatus::RECORDED);
  const auto completed = diffuseConsumer.TakeCompletedTarget();
  ASSERT_TRUE(completed && completed->target);
}

TEST_F(VulkanGuiOffscreenDrawTest,
       RevokedPendingDependencyReturnsTargetAndAllowsFreshSuccessorFrames)
{
  ScopedVulkanGuiTextureTestServices services;

  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT));
  targets.emplace_back(MakeTarget(Identity(), VulkanGuiWorkingTargetContract::FORMAT));
  ASSERT_TRUE(targets[0] && targets[1]);
  VulkanGuiTargetPool targetPool(std::move(targets), *completion, Identity(), {64, 32}, 71);

  std::unique_ptr<VulkanGuiPipelineSet> consumerPipelines;
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10),
                      reinterpret_cast<VkPhysicalDevice>(0x11), Device, nullptr, 3, 3,
                      Queue, Queue, Identity(), {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
  VulkanGuiPipelineSetRequest pipelineRequest{Identity(),
                                               VulkanGuiWorkingTargetContract::FORMAT,
                                               reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                               words,
                                               words,
                                               PipelineApi()};
  ASSERT_EQ(CreateVulkanGuiPipelineSet(device, pipelineRequest, consumerPipelines),
            VulkanGuiPipelineSetStatus::SUCCESS);
  VulkanGuiConsumer joinedConsumer(*resolver, {}, std::move(consumerPipelines),
                                   reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
                                   *completion, Identity(), GeometryApi(), GuiDrawApi());
  VulkanGuiFrameBridge joinedBridge(joinedConsumer, targetPool);

  ConsumerSourceTexture revokedSource;
  // Keep the fake timeline behind this upload so the joined path observes the
  // exact submitted-but-incomplete dependency that is revoked below.
  state->command.counter = 0;

  ASSERT_EQ(joinedBridge.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_EQ(joinedBridge.ConsumeDrawItem(ConsumerItem(revokedSource)),
            VulkanGuiConsumerStatus::RECORDED);
  const auto revokedTokenValue = completion->LastAllocatedValue();
  ASSERT_GT(revokedTokenValue, 0U);
  const auto revokedSourceIdentity = revokedSource.SourceIdentity();
  const std::array<uint8_t, 16> replacementPixels{21, 22, 23, 255, 24, 25, 26, 255,
                                                   27, 28, 29, 255, 30, 31, 32, 255};
  revokedSource.Update(2, 2, 8, XB_FMT_RGBA8, replacementPixels.data(), false);
  ASSERT_NE(revokedSource.SourceIdentity(), revokedSourceIdentity);
  // Resolving the replacement generation through the same live consumer causes
  // its authoritative association to revoke the old pending upload identity.
  static_cast<void>(joinedBridge.ConsumeDrawItem(ConsumerItem(revokedSource)));
  const auto submitsBeforeRejectedFrame = state->submittedWaits.size();
  EXPECT_EQ(joinedBridge.EndFrame(), VulkanGuiFrameStatus::DEPENDENCY_REVOKED);
  EXPECT_EQ(state->submittedWaits.size(), submitsBeforeRejectedFrame);
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(targetPool.State(1), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(joinedConsumer.State(), VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
  EXPECT_FALSE(targetPool.HasCurrentContent());
  const int descriptorFreesBeforeUploadCompletion = state->descriptorFrees;

  // Revoking presentation/materialization eligibility does not cancel the
  // already-issued upload. Its descriptor and image remain owned until the
  // upload's own timeline completion is observed.
  EXPECT_EQ(state->command.counter, 0U);
  EXPECT_EQ(state->descriptorFrees, descriptorFreesBeforeUploadCompletion);
  state->command.counter = UINT64_MAX;
  static_cast<void>(resolver->Poll());
  EXPECT_GT(state->descriptorFrees, descriptorFreesBeforeUploadCompletion);

  auto produceFreshGeneration = [&](ConsumerSourceTexture& source)
  {
    state->command.counter = 0;
    const auto submitsBeforeDraw = state->submittedWaits.size();

    const auto begin = joinedBridge.BeginFrame();
    EXPECT_EQ(begin, VulkanGuiFrameStatus::SUCCESS);
    if (begin != VulkanGuiFrameStatus::SUCCESS)
      return uint64_t{0};
    EXPECT_EQ(joinedBridge.ConsumeDrawItem(ConsumerItem(source)),
              VulkanGuiConsumerStatus::RECORDED);
    const auto uploadTokenValue = completion->LastAllocatedValue();
    const auto uploadSubmissionCount = state->submittedWaits.size();
    const auto end = joinedBridge.EndFrame();
    EXPECT_EQ(end, VulkanGuiFrameStatus::SUCCESS);
    if (end != VulkanGuiFrameStatus::SUCCESS)
      return uint64_t{0};
    EXPECT_EQ(uploadSubmissionCount, submitsBeforeDraw + 1);
    EXPECT_EQ(state->submittedWaits.size(), uploadSubmissionCount + 1);
    if (state->submittedWaits.size() != uploadSubmissionCount + 1)
      return uint64_t{0};
    EXPECT_EQ(state->submittedWaits.back().values.size(), 1U);
    if (state->submittedWaits.back().values.size() != 1U)
      return uint64_t{0};
    EXPECT_EQ(state->submittedWaits.back().values[0], uploadTokenValue);

    state->command.counter = UINT64_MAX;
    EXPECT_EQ(joinedBridge.Poll(), VulkanGuiConsumerStatus::RECORDED);
    EXPECT_TRUE(joinedBridge.HasUnconsumedCompletedLease());
    if (!joinedBridge.HasUnconsumedCompletedLease())
      return uint64_t{0};
    VulkanGuiTargetSlotIdentity releasedIdentity;
    EXPECT_EQ(joinedBridge.ReleaseUnpresentedContentLease(releasedIdentity),
              VulkanGuiTargetPoolStatus::ACQUIRED);
    EXPECT_TRUE(releasedIdentity.IsValid());
    EXPECT_TRUE(targetPool.HasCurrentContent());
    EXPECT_FALSE(targetPool.HasOutstandingOwnership());
    return source.SourceIdentity().instance.value;
  };

  ConsumerSourceTexture generation1;
  const auto generation1Identity = produceFreshGeneration(generation1);
  ConsumerSourceTexture generation2;
  const auto generation2Identity = produceFreshGeneration(generation2);
  EXPECT_NE(generation1Identity, generation2Identity);
  EXPECT_TRUE(targetPool.CurrentContentIdentity().has_value());
  EXPECT_EQ(targetPool.State(0), VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(targetPool.State(1), VulkanGuiTargetSlotState::FREE);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerRejectsInvalidItemBeforeRecording)
{
  ScopedVulkanGuiTextureTestServices services;
  ConsumerSourceTexture source;
  ASSERT_EQ(consumer->BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  auto invalid = ConsumerItem(source, 2);
  invalid.quads[1].vertices[0].x = std::numeric_limits<float>::quiet_NaN();
  state->command.events.clear();
  EXPECT_EQ(consumer->ConsumeDrawItem(invalid), VulkanGuiConsumerStatus::FAILED);
  EXPECT_EQ(std::count(state->command.events.begin(), state->command.events.end(), "DrawIndexed"),
            0);
}

TEST_F(VulkanGuiOffscreenDrawTest, SuccessfulOpaqueDrawRecordsExactNativeContract)
{
  VulkanGuiDrawRequest request;
  request.vertices = {{{0, 0, 0, 0}, {64, 0, 1, 0}, {64, 32, 1, 1}, {0, 32, 0, 1}}};
  request.color = 0x80402010;
  request.depth = .25F;
  VulkanGuiOffscreenDrawTransaction transaction;
  const auto status = draw->Draw(request, Lease(binding), transaction);
  if (status != VulkanGuiOffscreenDrawStatus::SUCCESS)
    ADD_FAILURE() << static_cast<int>(status) << " events=" << state->command.events.size();
  ASSERT_EQ(status, VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->command.events,
            (std::vector<std::string>{
                "CommandPool::Begin", "BeginRendering", "BindPipeline", "SetViewport", "SetScissor",
                "BindVertexBuffers", "BindIndexBuffer", "BindDescriptorSets", "PushConstants",
                "DrawIndexed", "EndRendering", "CommandPool::End", "CommandPool::Submit"}));
  EXPECT_EQ(state->viewport.x, 0);
  EXPECT_EQ(state->viewport.y, 32);
  EXPECT_EQ(state->viewport.width, 64);
  EXPECT_EQ(state->viewport.height, -32);
  EXPECT_EQ(state->viewport.minDepth, 0);
  EXPECT_EQ(state->viewport.maxDepth, 1);
  EXPECT_EQ(state->scissor.offset.x, 0);
  EXPECT_EQ(state->scissor.offset.y, 0);
  EXPECT_EQ(state->scissor.extent.width, 64U);
  EXPECT_EQ(state->scissor.extent.height, 32U);
  EXPECT_EQ(state->indexType, VK_INDEX_TYPE_UINT16);
  EXPECT_EQ(state->draw[0], 6U);
  EXPECT_EQ(state->draw[1], 1U);
  EXPECT_EQ(state->draw[2], 0U);
  EXPECT_EQ(state->draw[3], 0);
  EXPECT_EQ(state->draw[4], 0U);
  VulkanGuiPushConstants push{};
  std::memcpy(&push, state->push.data(), sizeof(push));
  EXPECT_FLOAT_EQ(push.invExtent[0], 1.0F / 64);
  EXPECT_FLOAT_EQ(push.invExtent[1], 1.0F / 32);
  EXPECT_FLOAT_EQ(push.depth, .25F);
  EXPECT_EQ(state->pushOffset, 0U);
  EXPECT_EQ(state->pushSize, 32U);
  EXPECT_EQ(state->pushStages, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
}

TEST_F(VulkanGuiOffscreenDrawTest, ConsumerLayoutIsCommittedOnlyAfterExactCompletion)
{
  state->layoutBarriers.clear();
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  ASSERT_EQ(state->layoutBarriers.size(), 1U);
  EXPECT_EQ(state->layoutBarriers[0].oldLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(state->layoutBarriers[0].newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(state->layoutBarriers[0].srcAccessMask,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  EXPECT_EQ(state->layoutBarriers[0].dstAccessMask, VK_ACCESS_SHADER_READ_BIT);
  ASSERT_EQ(state->barrierStages.size(), 1U);
  EXPECT_EQ(state->barrierStages[0][0], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  EXPECT_EQ(state->barrierStages[0][1], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::PENDING);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  const auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  ASSERT_TRUE(completed->target);
  EXPECT_EQ(completed->target->Image()->Layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

TEST_F(VulkanGuiOffscreenDrawTest, AccumulatorSelectsDistinctPipelineAndBindingsAreAccepted)
{
  VulkanGuiDrawRequest request;
  request.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->command.pipeline, state->expectedAccumulator);
}

TEST_F(VulkanGuiOffscreenDrawTest, HdrSourceOverUsesSupportedHdrAccumulatorPipeline)
{
  VulkanGuiDrawRequest request;
  request.blendPolicy = GUITextureBlendPolicy::HDR_SOURCE_OVER;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->command.pipeline, state->expectedHdrAccumulator);
}

TEST_F(VulkanGuiOffscreenDrawTest, NearestBindingUsesExactDescriptorWithoutPipelineChange)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  const VkDescriptorSet nearestSet = nearestBinding->DescriptorSet();
  static const std::array<uint32_t, 4> words{0x07230203, 1, 2, 3};
  VulkanDevice device(reinterpret_cast<VkInstance>(0x10), reinterpret_cast<VkPhysicalDevice>(0x11),
                      Device, nullptr, 3, 3, Queue, Queue, Identity(),
                      {VK_KHR_SWAPCHAIN_EXTENSION_NAME}, UINT64_MAX,
                      {TEST::BeginRendering, TEST::EndRendering});
  VulkanGuiPipelineSetRequest pr{Identity(),
                                 VK_FORMAT_R8G8B8A8_UNORM,
                                 reinterpret_cast<VkDescriptorSetLayout>(0xe2),
                                 words,
                                 words,
                                 PipelineApi()};
  std::unique_ptr<VulkanGuiPipelineSet> newPipelines;
  ASSERT_EQ(CreateVulkanGuiPipelineSet(device, pr, newPipelines),
            VulkanGuiPipelineSetStatus::SUCCESS);
  auto target = std::move(completed->target);
  VulkanGuiOffscreenDraw nearestDraw(std::move(target), std::move(newPipelines),
                                     reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
                                     *completion, Identity(), GeometryApi(), GuiDrawApi());
  ASSERT_EQ(nearestDraw.State(), VulkanGuiOffscreenDrawState::READY);
  state->command.events.clear();
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(nearestDraw.Draw(request, Lease(nearestBinding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->descriptorSet, nearestSet);
  EXPECT_EQ(state->command.pipeline, state->expectedOpaque);
  EXPECT_EQ(state->indexType, VK_INDEX_TYPE_UINT16);
  EXPECT_EQ(state->draw[0], 6U);
}

TEST_F(VulkanGuiOffscreenDrawTest, EmptyClipIsRejectedAndHdrBlendIsSupported)
{
  state->command.events.clear();
  VulkanGuiDrawRequest empty;
  empty.hasClip = true;
  empty.clip = {1, 1, 1, 4};
  VulkanGuiOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(empty, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::EMPTY_CLIP);
  EXPECT_TRUE(state->command.events.empty());
  VulkanGuiDrawRequest hdr;
  hdr.blendPolicy = GUITextureBlendPolicy::HDR_SOURCE_OVER;
  EXPECT_EQ(draw->Draw(hdr, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->command.pipeline, state->expectedHdrAccumulator);
}

TEST_F(VulkanGuiOffscreenDrawTest, ClipUsesTopLeftRoundedAndClampedScissor)
{
  VulkanGuiDrawRequest request;
  request.hasClip = true;
  request.clip = {-2.4F, 3.4F, 70.6F, 40.4F};
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->scissor.offset.x, 0);
  EXPECT_EQ(state->scissor.offset.y, 3);
  EXPECT_EQ(state->scissor.extent.width, 64U);
  EXPECT_EQ(state->scissor.extent.height, 29U);
}

TEST_F(VulkanGuiOffscreenDrawTest, PendingDrawRetainsResourcesAndBlocksTransitions)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  const int buffersBefore = state->bufferDestroy;
  const int freesBefore = state->descriptorFrees;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::DRAW_PENDING);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
  VulkanGuiOffscreenDrawTransaction rejected;
  EXPECT_EQ(draw->Draw(request, Lease(binding), rejected),
            VulkanGuiOffscreenDrawStatus::TARGET_NOT_READY);
  EXPECT_EQ(state->bufferDestroy, buffersBefore);
  EXPECT_EQ(state->descriptorFrees, freesBefore);
}

TEST_F(VulkanGuiOffscreenDrawTest, ExactCompletionRetiresGeometryAndReturnsReady)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  const int buffersBefore = state->bufferDestroy;
  const int memoryBefore = state->memoryFree;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
  EXPECT_EQ(state->bufferDestroy, buffersBefore + 1);
  EXPECT_EQ(state->memoryFree, memoryBefore + 1);
  EXPECT_EQ(state->descriptorFrees, 0);
  EXPECT_EQ(draw->TakeCompletedTarget().has_value(), true);
}

TEST_F(VulkanGuiOffscreenDrawTest, CompletedTargetCanBeTakenExactlyOnce)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  EXPECT_EQ(completed->executionContext, Identity());
  EXPECT_EQ(completed->targetGeneration, completed->target->ImageGeneration());
  EXPECT_EQ(completed->drawSequence, 1U);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::TARGET_UNAVAILABLE);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
  EXPECT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::INVALID_DRAWER);
}

TEST_F(VulkanGuiOffscreenDrawTest, CompatibleTargetCanBeReinstalledAndDrawn)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  auto replacement = MakeTarget();
  ASSERT_TRUE(replacement);
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_TRUE(draw->InstallTarget(replacement));
  EXPECT_FALSE(replacement);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::DRAW_PENDING);
}

TEST_F(VulkanGuiOffscreenDrawTest, InvalidReinstallPreservesCallerOwnership)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  auto completed = draw->TakeCompletedTarget();
  ASSERT_TRUE(completed.has_value());
  auto invalid = MakeTarget(GraphicsExecutionContextIdentity{GraphicsBackendType::VULKAN, {99}, 20},
                            VK_FORMAT_R8G8B8A8_UNORM, false);
  ASSERT_TRUE(invalid);
  auto* original = invalid.get();
  EXPECT_FALSE(draw->InstallTarget(invalid));
  EXPECT_EQ(invalid.get(), original);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::TARGET_UNAVAILABLE);
}

TEST_F(VulkanGuiOffscreenDrawTest, SubmissionUncertaintyContainsPendingOwnership)
{
  state->command.markerResult = VK_ERROR_DEVICE_LOST;
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUBMISSION_FAILED);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::CONTAINED);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, CompletionUncertaintyContainsPendingOwnership)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  state->command.counterResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::CONTAINED);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::CONTAINED);
  EXPECT_FALSE(draw->TakeCompletedTarget().has_value());
}

TEST_F(VulkanGuiOffscreenDrawTest, CommandRecordingFailuresRemainPreIssue)
{
  state->command.beginResult = VK_ERROR_DEVICE_LOST;
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::COMMAND_BEGIN_FAILED);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
  state->command.beginResult = VK_SUCCESS;
  state->command.endResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::COMMAND_END_FAILED);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
}

TEST_F(VulkanGuiOffscreenDrawTest, SuccessiveDrawsAcceptDifferentBindingLeases)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  const auto linearSet = binding->DescriptorSet();
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->descriptorSet, linearSet);
  state->command.counter = UINT64_MAX;
  ASSERT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);

  const auto nearestSet = nearestBinding->DescriptorSet();
  state->command.events.clear();
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(draw->Draw(request, Lease(nearestBinding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
  EXPECT_EQ(state->descriptorSet, nearestSet);
  EXPECT_EQ(state->command.pipeline, state->expectedOpaque);
}

TEST_F(VulkanGuiOffscreenDrawTest, PendingDrawRetainsExactSelectedBindingLease)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  auto owner = binding;
  ASSERT_EQ(draw->Draw(request, Lease(owner), transaction), VulkanGuiOffscreenDrawStatus::SUCCESS);
  binding.reset();
  owner.reset();
  EXPECT_EQ(state->descriptorFrees, 0);
  EXPECT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::PENDING);
  state->command.counter = UINT64_MAX;
  EXPECT_EQ(draw->Poll(transaction), VulkanGuiOffscreenPollStatus::COMPLETE);
  EXPECT_EQ(state->descriptorFrees, 1);
}

TEST_F(VulkanGuiOffscreenDrawTest, IndependentLeasesRetainOneImmutableBinding)
{
  auto owner = binding;
  auto first = Lease(owner);
  auto second = Lease(owner);
  binding.reset();
  owner.reset();
  EXPECT_EQ(state->descriptorFrees, 0);
  first = {};
  EXPECT_EQ(state->descriptorFrees, 0);
  second = {};
  EXPECT_EQ(state->descriptorFrees, 1);
}

TEST_F(VulkanGuiOffscreenDrawTest, PreIssueRejectionReleasesSuppliedLease)
{
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  EXPECT_EQ(draw->Draw(request, VulkanGuiTextureBindingLease{}, transaction),
            VulkanGuiOffscreenDrawStatus::INVALID_DRAWER);
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::READY);
  ASSERT_EQ(draw->Draw(request, Lease(binding), transaction),
            VulkanGuiOffscreenDrawStatus::SUCCESS);
}

TEST_F(VulkanGuiOffscreenDrawTest, ContainmentRetainsSuppliedBindingLease)
{
  state->command.markerResult = VK_ERROR_DEVICE_LOST;
  VulkanGuiDrawRequest request;
  VulkanGuiOffscreenDrawTransaction transaction;
  auto owner = binding;
  ASSERT_EQ(draw->Draw(request, Lease(owner), transaction),
            VulkanGuiOffscreenDrawStatus::SUBMISSION_FAILED);
  binding.reset();
  owner.reset();
  EXPECT_EQ(draw->State(), VulkanGuiOffscreenDrawState::CONTAINED);
  EXPECT_EQ(state->descriptorFrees, 0);
}

/* G4D.1 snapshot and resolver tests live in focused suites. */
/*
TEST_F(VulkanGuiOffscreenDrawTest, SourceSnapshotCapturesIndependentRGBAAndPolicy)
{
  TestTexture texture;
  const std::array<uint8_t, 16> pixels{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  texture.SetPixels(pixels.data());
  texture.SetScalingMethod(TEXTURE_SCALING::NEAREST);
  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  ASSERT_TRUE(captured.snapshot.IsValid());
  EXPECT_NE(captured.snapshot.Identity(), 0U);
  EXPECT_EQ(captured.snapshot.Extent().width, 2U);
  EXPECT_EQ(captured.snapshot.Extent().height, 2U);
  EXPECT_EQ(captured.snapshot.SamplingPolicy(), VulkanGuiSamplingPolicy::NEAREST_CLAMP);
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), captured.snapshot.Pixels().begin()));

  const std::array<uint8_t, 16> replacement{};
  texture.SetPixels(replacement.data());
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), captured.snapshot.Pixels().begin()));
}
*/

/*
TEST_F(VulkanGuiOffscreenDrawTest, SourceSnapshotsWithIdenticalBytesRemainDistinct)
{
  TestTexture first;
  const std::array<uint8_t, 16> pixels{};
  first.SetPixels(pixels.data());
  const auto one = CaptureVulkanGuiTextureSourceSnapshot(first);
  const auto two = CaptureVulkanGuiTextureSourceSnapshot(first);
  ASSERT_EQ(one.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  ASSERT_EQ(two.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  EXPECT_NE(one.snapshot.Identity(), two.snapshot.Identity());
}
*/

/*
TEST_F(VulkanGuiOffscreenDrawTest, ResolverMissPendingReuseReadyHitAndLeaseRetention)
{
  TestTexture texture;
  const std::array<uint8_t, 16> pixels{};
  texture.SetPixels(pixels.data());
  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  VulkanGuiTextureResolver resolver(Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
                                   *completion, *samplers, *descriptors, UploadApi());
  state->command.counter = completion->LastAllocatedValue();
  auto first = resolver.Resolve(captured.snapshot);
  EXPECT_EQ(first.status, VulkanGuiTextureResolveStatus::PENDING);
  auto repeat = resolver.Resolve(captured.snapshot);
  EXPECT_EQ(repeat.status, VulkanGuiTextureResolveStatus::PENDING);
  EXPECT_EQ(resolver.EntryCount(), 1U);
  state->command.counter = completion->LastAllocatedValue();
  EXPECT_EQ(resolver.Poll(), VulkanGuiTextureResolverPollStatus::PENDING);
  VulkanGuiTextureResolverPollStatus pollStatus{};
  for (int i = 0; i < 4; ++i)
  {
    state->command.counter = completion->LastAllocatedValue();
    pollStatus = resolver.Poll();
    if (pollStatus == VulkanGuiTextureResolverPollStatus::READY)
      break;
  }
  EXPECT_EQ(pollStatus, VulkanGuiTextureResolverPollStatus::READY);
  auto ready = resolver.Resolve(captured.snapshot);
  ASSERT_EQ(ready.status, VulkanGuiTextureResolveStatus::READY);
  ASSERT_TRUE(ready.lease.IsValid());
  auto second = resolver.Resolve(captured.snapshot);
  EXPECT_EQ(second.status, VulkanGuiTextureResolveStatus::READY);
  EXPECT_EQ(ready.lease.DescriptorSet(), second.lease.DescriptorSet());
}
*/

/*
TEST_F(VulkanGuiOffscreenDrawTest, RetireReadySourceLeavesOutstandingLeaseValid)
{
  TestTexture texture;
  const std::array<uint8_t, 16> pixels{};
  texture.SetPixels(pixels.data());
  const auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  ASSERT_EQ(captured.status, VulkanGuiTextureSourceSnapshotStatus::SUCCESS);
  VulkanGuiTextureResolver resolver(Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device, *pool,
                                   *completion, *samplers, *descriptors, UploadApi());
  state->command.counter = completion->LastAllocatedValue();
  ASSERT_EQ(resolver.Resolve(captured.snapshot).status, VulkanGuiTextureResolveStatus::PENDING);
  VulkanGuiTextureResolverPollStatus pollStatus{};
  for (int i = 0; i < 4; ++i)
  {
    state->command.counter = completion->LastAllocatedValue();
    pollStatus = resolver.Poll();
    if (pollStatus == VulkanGuiTextureResolverPollStatus::READY)
      break;
  }
  ASSERT_EQ(pollStatus, VulkanGuiTextureResolverPollStatus::READY);
  auto lease = resolver.Resolve(captured.snapshot).lease;
  ASSERT_TRUE(lease.IsValid());
  ASSERT_TRUE(resolver.RetireSource(captured.snapshot.Identity()));
  EXPECT_EQ(resolver.Resolve(captured.snapshot).status, VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  EXPECT_TRUE(lease.IsValid());
}
*/

TEST_F(VulkanGuiOffscreenDrawTest, UnpresentedDiscardCannotReleaseAnotherGuiOwner)
{
  auto pool = MakeTwoSlotPool(81);
  auto foreignPool = MakeTwoSlotPool(82);
  ASSERT_TRUE(pool);
  ASSERT_TRUE(foreignPool);
  std::optional<VulkanGuiCompletedTargetLease> lease;
  VulkanGuiFrameTransaction transaction;
  ASSERT_TRUE(ProducePoolSlot(*pool, lease, transaction));
  const auto identity = pool->ObserveRetainableCurrentContent(*lease);
  ASSERT_TRUE(identity);
  auto wrongGeneration = *identity;
  ++wrongGeneration.content.target.slotGeneration;
  EXPECT_EQ(pool->ReleaseRetainedCurrentContent(*lease, wrongGeneration),
            VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_EQ(foreignPool->ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  EXPECT_TRUE(lease->IsValid());

  state->command.counter = completion->LastAllocatedValue();
  VulkanCompletionToken consumer;
  ASSERT_EQ(completion->IssueMarker(consumer), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(pool->RecordConsumerUse(*lease, consumer), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(pool->ReleaseUnconsumed(*lease), VulkanGuiTargetPoolStatus::INVALID_LEASE);
  ASSERT_EQ(pool->FinishConsumerUse(*lease), VulkanGuiTargetPoolStatus::ACQUIRED);
  const auto slot = identity->content.target.slot;
  EXPECT_EQ(pool->State(slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  ASSERT_EQ(pool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(pool->State(slot), VulkanGuiTargetSlotState::CONSUMER_PENDING);
  state->command.counter = consumer.timelineValue;
  ASSERT_EQ(pool->Poll(), VulkanGuiTargetPoolStatus::ACQUIRED);
  EXPECT_EQ(pool->State(slot), VulkanGuiTargetSlotState::FREE);
}
