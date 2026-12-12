#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.h"

#include <algorithm>
#include <array>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
constexpr auto Identity = GraphicsExecutionContextIdentity{GraphicsBackendType::VULKAN,
                                                            GraphicsPhysicalDeviceIdentity{9}, 4};
VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
VkDevice Device = reinterpret_cast<VkDevice>(0x21);
VkQueue Queue = reinterpret_cast<VkQueue>(0x31);
VkImage Image = reinterpret_cast<VkImage>(0x41);
VkDeviceMemory ImageMemory = reinterpret_cast<VkDeviceMemory>(0x51);
VkImageView View = reinterpret_cast<VkImageView>(0x61);

struct State
{
  VkPhysicalDeviceMemoryProperties memory{};
  VkImageFormatProperties format{{1024, 1024, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{256, 256, 1};
  unsigned int releaseCalls{};
  unsigned int holdCalls{};
  unsigned int flushCalls{};
  unsigned int markerSubmits{};
  unsigned int semaphoreCreates{};
  uint64_t completionCounter{};
  VkImageLayout heldLayout{};
  std::vector<VkImageLayout> releaseLayouts;
  pl_fmt_t targetFormat{};
  pl_tex_t targetTexture{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL Format(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                       VkImageUsageFlags, VkImageCreateFlags,
                                       VkImageFormatProperties* output)
{
  *output = g_state->format;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetMemory(VkPhysicalDevice,
                                      VkPhysicalDeviceMemoryProperties* output)
{
  *output = g_state->memory;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo*,
                                            const VkAllocationCallbacks*, VkImage* output)
{
  *output = Image;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL Requirements(VkDevice, VkImage, VkMemoryRequirements* output)
{
  *output = g_state->requirements;
}
VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice, const VkMemoryAllocateInfo*,
                                         const VkAllocationCallbacks*, VkDeviceMemory* output)
{
  *output = ImageMemory;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL Bind(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo*,
                                           const VkAllocationCallbacks*, VkImageView* output)
{
  *output = View;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}

VulkanOwnedImageNativeApi ImageApi()
{
  return {Format, GetMemory, CreateImage, DestroyImage, Requirements, Allocate, Free, Bind,
          CreateView, DestroyView};
}

pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params* params)
{
  g_state->targetFormat = {};
  g_state->targetFormat.type = PL_FMT_FLOAT;
  g_state->targetFormat.num_components = 4;
  g_state->targetFormat.num_planes = 0;
  g_state->targetFormat.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE |
                                                         PL_FMT_CAP_SAMPLEABLE);
  std::fill(std::begin(g_state->targetFormat.component_depth),
            std::end(g_state->targetFormat.component_depth), 16);
  const std::array<int, 4> sampleOrder{0, 1, 2, 3};
  std::copy(sampleOrder.begin(), sampleOrder.end(),
            std::begin(g_state->targetFormat.sample_order));
  g_state->targetTexture = {};
  g_state->targetTexture.params.w = params->width;
  g_state->targetTexture.params.h = params->height;
  g_state->targetTexture.params.format = &g_state->targetFormat;
  g_state->targetTexture.params.renderable = true;
  g_state->targetTexture.params.sampleable = true;
  return &g_state->targetTexture;
}
void DestroyTexture(pl_gpu, pl_tex* texture) { *texture = nullptr; }
void Release(pl_gpu, const pl_vulkan_release_params* params)
{
  ++g_state->releaseCalls;
  g_state->releaseLayouts.push_back(params->layout);
}
bool Hold(pl_gpu, const pl_vulkan_hold_params* params)
{
  ++g_state->holdCalls;
  g_state->heldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  *params->out_layout = g_state->heldLayout;
  return true;
}
void Flush(pl_gpu) { ++g_state->flushCalls; }
VkSemaphore CreateSemaphore(pl_gpu, const pl_vulkan_sem_params*)
{
  ++g_state->semaphoreCreates;
  return reinterpret_cast<VkSemaphore>(0x80 + g_state->semaphoreCreates);
}
void DestroySemaphore(pl_gpu, VkSemaphore*) {}

VkResult QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo* submit, VkFence)
{
  ++g_state->markerSubmits;
  const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(submit->pNext);
  if (timeline != nullptr && timeline->signalSemaphoreValueCount != 0)
    g_state->completionCounter = timeline->pSignalSemaphoreValues[0];
  return VK_SUCCESS;
}
VkResult CreateCompletionSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                   const VkAllocationCallbacks*, VkSemaphore* output)
{
  *output = reinterpret_cast<VkSemaphore>(0x90);
  return VK_SUCCESS;
}
void DestroyCompletionSemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
VkResult Counter(VkDevice, VkSemaphore, uint64_t* output)
{
  *output = g_state->completionCounter;
  return VK_SUCCESS;
}

VulkanCompletionApi CompletionApi()
{
  return {CreateCompletionSemaphore, DestroyCompletionSemaphore, QueueSubmit, Counter};
}

std::unique_ptr<VulkanDevice> DeviceFor(VulkanQueueAuthority& authority)
{
  return std::make_unique<VulkanDevice>(nullptr, Physical, Device, nullptr, 2, 2, Queue, Queue,
                                        Identity);
}

LibplaceboBackendSnapshot Backend(pl_gpu gpu)
{
  static pl_log_t log;
  return {&log, gpu, Identity, {}, true,
          {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, 2}};
}

class VulkanLibplaceboRenderExecutionTest : public testing::Test
{
protected:
  State state;

  void SetUp() override
  {
    state.memory.memoryTypeCount = 1;
    state.memory.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    g_state = &state;
  }
  void TearDown() override { g_state = nullptr; }
};
} // namespace

TEST_F(VulkanLibplaceboRenderExecutionTest, ReleaseHoldProducesPostRenderReceipt)
{
  VulkanQueueAuthority authority{Identity, {{{2, 0}, Queue}}};
  auto device = DeviceFor(authority);
  VulkanCompletionAuthority completion{Device, authority, Identity, {2, 0}, UINT64_MAX,
                                       CompletionApi()};
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  pl_gpu_t gpu;
  const auto backend = Backend(&gpu);
  VulkanLibplaceboRenderTargetApi targetApi{ImageApi(), Wrap, DestroyTexture, Release, Hold};
  CVulkanLibplaceboRenderTargetProvider provider{*device, targetApi};
  auto targetResult = provider.Create(
      backend, {Identity, 320, 200, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
  ASSERT_TRUE(targetResult.target);
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetResult.target);
  ASSERT_NE(physical, nullptr);

  CVulkanLibplaceboRenderExecution execution{&gpu, *physical, completion, authority, {2, 0},
                                              Identity,
                                              targetResult.target->Descriptor().identity.targetGeneration,
                                              {Flush, CreateSemaphore, DestroySemaphore}};
  ASSERT_TRUE(execution.Initialize());
  auto hooks = execution.Api();
  void* transaction{};
  ASSERT_TRUE(hooks.prepare(hooks.context, &transaction));
  const RendererWorkIdentity work{{0, 1}, PresentationResourceLease::Primary({0, 1}), 1};
  LibplaceboRenderExecutionRequest request{};
  request.authority.work = work;
  LibplaceboPostRenderReceipt receipt{};
  request.postRenderReceipt = &receipt;
  ASSERT_TRUE(hooks.finalize(hooks.context, transaction, true, request));

  EXPECT_EQ(state.releaseCalls, 1U);
  EXPECT_EQ(state.releaseLayouts, (std::vector<VkImageLayout>{VK_IMAGE_LAYOUT_UNDEFINED}));
  EXPECT_EQ(state.flushCalls, 1U);
  EXPECT_EQ(state.holdCalls, 1U);
  EXPECT_EQ(state.markerSubmits, 0U);
  EXPECT_TRUE(receipt.IsValid());
  EXPECT_EQ(execution.Layout(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  EXPECT_EQ(execution.Ownership(), VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION);

  EXPECT_EQ(execution.Ownership(), VulkanLibplaceboPhysicalOwnership::NATIVE_HELD_PENDING_COMPLETION);
}

TEST_F(VulkanLibplaceboRenderExecutionTest, WrongQueueIsRejectedBeforeSemaphoreCreation)
{
  VulkanQueueAuthority authority{Identity, {{{2, 0}, Queue}}};
  auto device = DeviceFor(authority);
  VulkanCompletionAuthority completion{Device, authority, Identity, {2, 0}, UINT64_MAX,
                                       CompletionApi()};
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  pl_gpu_t gpu;
  CVulkanLibplaceboRenderTargetProvider provider{*device,
                                                 {ImageApi(), Wrap, DestroyTexture, Release, Hold}};
  auto targetResult = provider.Create(
      Backend(&gpu), {Identity, 320, 200, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
  ASSERT_TRUE(targetResult.target);
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetResult.target);
  ASSERT_NE(physical, nullptr);
  CVulkanLibplaceboRenderExecution execution{&gpu, *physical, completion, authority, {3, 0}, Identity,
                                              targetResult.target->Descriptor().identity.targetGeneration,
                                              {Flush, CreateSemaphore, DestroySemaphore}};
  EXPECT_FALSE(execution.Initialize());
  EXPECT_EQ(state.semaphoreCreates, 0U);
  EXPECT_EQ(state.releaseCalls, 0U);
}
