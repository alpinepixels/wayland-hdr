#pragma once

#include "rendering/vulkan/VulkanGraphicsPipeline.h"
#include "rendering/vulkan/VulkanCompositionPrimitive.h"
#include "rendering/vulkan/VulkanOffscreenDraw.h"
#include "rendering/vulkan/VulkanOffscreenTarget.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace KODI::RENDERING::VULKAN::TEST
{
struct DrawFixtureState
{
  std::vector<std::string> events;
  VkRenderingInfo rendering{};
  VkRenderingAttachmentInfo attachment{};
  std::vector<VkAttachmentLoadOp> attachmentLoadOps;
  VkViewport viewport{};
  VkRect2D scissor{};
  VkPipeline pipeline{};
  VkPipelineBindPoint bindPoint{};
  uint32_t draw[4]{};
  uint64_t counter{2};
  VkResult beginResult{VK_SUCCESS};
  VkResult endResult{VK_SUCCESS};
  VkResult submitResult{VK_SUCCESS};
  VkResult markerResult{VK_SUCCESS};
  VkResult counterResult{VK_SUCCESS};
  uint64_t lastCounterValue{};
  int counterQueries{};
  int pipelineDestroy{};
  int pipelineCreate{};
  int layoutDestroy{};
  int imageCreate{};
  int imageDestroy{};
  int viewCreate{};
  int viewDestroy{};
  int memoryAllocate{};
  int memoryFree{};
  VkExtent3D maxImageExtent{640, 360, 1};
};

inline DrawFixtureState* g_state{};
inline std::unordered_map<VkDevice, DrawFixtureState*> g_drawStatesByDevice;
inline std::unordered_map<VkImage, DrawFixtureState*> g_imageOwners;
inline std::unordered_map<VkDeviceMemory, DrawFixtureState*> g_memoryOwners;
inline std::unordered_map<VkImageView, DrawFixtureState*> g_imageViewOwners;
inline std::unordered_map<VkPipeline, DrawFixtureState*> g_pipelineOwners;
inline std::unordered_map<VkPipelineLayout, DrawFixtureState*> g_pipelineLayoutOwners;
inline uint64_t g_nextScopedImageHandle{0x820000};
inline uint64_t g_nextScopedMemoryHandle{0x830000};
inline uint64_t g_nextScopedImageViewHandle{0x840000};
inline uint64_t g_nextScopedPipelineHandle{0x800000};
inline uint64_t g_nextScopedPipelineLayoutHandle{0x810000};

inline void RegisterDrawFixtureStateForDevice(VkDevice device, DrawFixtureState& state)
{
  g_drawStatesByDevice[device] = &state;
}

inline void UnregisterDrawFixtureStateForDevice(VkDevice device)
{
  g_drawStatesByDevice.erase(device);
}

inline DrawFixtureState* DrawFixtureStateForDevice(VkDevice device)
{
  const auto it = g_drawStatesByDevice.find(device);
  return it == g_drawStatesByDevice.end() ? g_state : it->second;
}

inline bool IsNativeGraphDevice(VkDevice device)
{
  return g_drawStatesByDevice.find(device) != g_drawStatesByDevice.end();
}

inline const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
inline const VkQueue Queue = reinterpret_cast<VkQueue>(0x31);
inline const VkCommandPool Pool = reinterpret_cast<VkCommandPool>(0x41);
inline const VkCommandBuffer Buffer = reinterpret_cast<VkCommandBuffer>(0x51);
inline const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x61);
inline const VkImage Image = reinterpret_cast<VkImage>(0x71);
inline const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x81);
inline const VkImageView View = reinterpret_cast<VkImageView>(0x91);
inline const VkShaderModule Vertex = reinterpret_cast<VkShaderModule>(0xa1);
inline const VkShaderModule Fragment = reinterpret_cast<VkShaderModule>(0xa2);
inline const VkPipelineLayout Layout = reinterpret_cast<VkPipelineLayout>(0xb1);
inline const VkPipeline Pipeline = reinterpret_cast<VkPipeline>(0xc1);

inline GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, {7}, 19};
}

inline VulkanCompositionVideoPlacement CanonicalVideoPlacement(
    const VideoPictureIdentity& frame,
    VkExtent2D resourceExtent,
    VkExtent2D targetExtent,
    uint64_t resourceTargetGeneration = 1,
    uint64_t resourceImageGeneration = 1)
{
  using namespace KODI::VIDEO;
  const PresentationTargetIdentity target{
      {1}, {1}, {OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
               OutputColorTransfer::SDR, OutputColorRange::FULL, OutputEncoding::SDR_BT709},
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  const ResolvedPresentationGeometry geometry{
      frame,
      {1},
      target,
      {1},
      {resourceTargetGeneration, resourceImageGeneration},
      {resourceExtent.width, resourceExtent.height},
      {targetExtent.width, targetExtent.height},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(resourceExtent.width),
       static_cast<double>(resourceExtent.height)},
      {0, 0, static_cast<double>(targetExtent.width),
       static_cast<double>(targetExtent.height)},
      VideoQuarterTurn::DEG_0,
      VideoSpatialWarp::LINEAR,
      {0, 0, targetExtent.width, targetExtent.height},
      true};
  const auto placement = MakeVulkanCompositionVideoPlacement(geometry, targetExtent);
  return placement.value_or(VulkanCompositionVideoPlacement{});
}
inline VkResult VKAPI_PTR Format(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                 VkImageUsageFlags, VkImageCreateFlags, VkImageFormatProperties* p)
{ *p = {g_state->maxImageExtent, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0}; return VK_SUCCESS; }
inline void VKAPI_PTR MemoryProps(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p)
{ p->memoryTypeCount = 1; p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; }
inline VkResult VKAPI_PTR CreateImage(VkDevice device, const VkImageCreateInfo*,
                                      const VkAllocationCallbacks*, VkImage* p)
{
  if (g_state)
    ++g_state->imageCreate;
  if (IsNativeGraphDevice(device))
  {
    *p = reinterpret_cast<VkImage>(static_cast<uintptr_t>(++g_nextScopedImageHandle));
    if (g_state)
      g_imageOwners[*p] = g_state;
  }
  else
    *p = Image;
  return VK_SUCCESS;
}
inline void VKAPI_PTR DestroyImage(VkDevice, VkImage image, const VkAllocationCallbacks*)
{
  const auto it = g_imageOwners.find(image);
  if (it != g_imageOwners.end())
  {
    ++it->second->imageDestroy;
    g_imageOwners.erase(it);
  }
  else if (g_state)
    ++g_state->imageDestroy;
}
inline void VKAPI_PTR Requirements(VkDevice, VkImage, VkMemoryRequirements* p) { *p = {4096, 256, 1}; }
inline VkResult VKAPI_PTR AllocateMemory(VkDevice device, const VkMemoryAllocateInfo*,
                                         const VkAllocationCallbacks*, VkDeviceMemory* p)
{
  if (g_state)
    ++g_state->memoryAllocate;
  if (IsNativeGraphDevice(device))
  {
    *p = reinterpret_cast<VkDeviceMemory>(static_cast<uintptr_t>(++g_nextScopedMemoryHandle));
    if (g_state)
      g_memoryOwners[*p] = g_state;
  }
  else
    *p = Memory;
  return VK_SUCCESS;
}
inline void VKAPI_PTR FreeMemory(VkDevice, VkDeviceMemory memory,
                                 const VkAllocationCallbacks*)
{
  const auto it = g_memoryOwners.find(memory);
  if (it != g_memoryOwners.end())
  {
    ++it->second->memoryFree;
    g_memoryOwners.erase(it);
  }
  else if (g_state)
    ++g_state->memoryFree;
}
inline VkResult VKAPI_PTR BindMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
inline VkResult VKAPI_PTR CreateView(VkDevice device, const VkImageViewCreateInfo*,
                                     const VkAllocationCallbacks*, VkImageView* p)
{
  if (g_state)
    ++g_state->viewCreate;
  if (IsNativeGraphDevice(device))
  {
    *p = reinterpret_cast<VkImageView>(static_cast<uintptr_t>(++g_nextScopedImageViewHandle));
    if (g_state)
      g_imageViewOwners[*p] = g_state;
  }
  else
    *p = View;
  return VK_SUCCESS;
}
inline void VKAPI_PTR DestroyView(VkDevice, VkImageView view, const VkAllocationCallbacks*)
{
  const auto it = g_imageViewOwners.find(view);
  if (it != g_imageViewOwners.end())
  {
    ++it->second->viewDestroy;
    g_imageViewOwners.erase(it);
  }
  else if (g_state)
    ++g_state->viewDestroy;
}
inline void VKAPI_PTR PipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags,
                                      VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                                      const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {}
inline VkResult VKAPI_PTR CreatePool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* p)
{ *p = Pool; return VK_SUCCESS; }
inline void VKAPI_PTR DestroyPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) {}
// VulkanCommandPool allocates every slot in one call. Fill all of them: writing only p[0]
// left slots 1..N null, so any second concurrent recording in one pool (for example two
// GUI texture uploads in flight in the same frame) failed at End with an invalid recording.
inline VkResult VKAPI_PTR AllocateBuffers(VkDevice, const VkCommandBufferAllocateInfo* i, VkCommandBuffer* p)
{ for (uint32_t n = 0; n < i->commandBufferCount; ++n) p[n] = Buffer; return VK_SUCCESS; }
inline VkResult VKAPI_PTR ResetBuffer(VkCommandBuffer, VkCommandBufferResetFlags) { return VK_SUCCESS; }
inline VkResult VKAPI_PTR BeginBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*)
{ g_state->events.emplace_back("CommandPool::Begin"); return g_state->beginResult; }
inline VkResult VKAPI_PTR EndBuffer(VkCommandBuffer)
{ g_state->events.emplace_back("CommandPool::End"); return g_state->endResult; }
inline VkResult VKAPI_PTR QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{ g_state->events.emplace_back("CommandPool::Submit"); return g_state->submitResult; }
inline VkResult VKAPI_PTR CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* p)
{ *p = Semaphore; return VK_SUCCESS; }
inline void VKAPI_PTR DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
inline VkResult VKAPI_PTR MarkerSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) { return g_state->markerResult; }
inline VkResult VKAPI_PTR Counter(VkDevice, VkSemaphore, uint64_t* p)
{ ++g_state->counterQueries; g_state->lastCounterValue = g_state->counter; *p = g_state->counter; return g_state->counterResult; }
inline VkResult VKAPI_PTR ShaderCreate(VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule* p)
{ *p = g_state->events.size() % 2 ? Fragment : Vertex; return VK_SUCCESS; }
inline void VKAPI_PTR ShaderDestroy(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}
inline VkResult VKAPI_PTR LayoutCreate(VkDevice device, const VkPipelineLayoutCreateInfo*,
                                       const VkAllocationCallbacks*, VkPipelineLayout* p)
{
  if (IsNativeGraphDevice(device))
  {
    *p = reinterpret_cast<VkPipelineLayout>(
        static_cast<uintptr_t>(++g_nextScopedPipelineLayoutHandle));
    if (g_state)
      g_pipelineLayoutOwners[*p] = g_state;
  }
  else
    *p = Layout;
  return VK_SUCCESS;
}
inline void VKAPI_PTR LayoutDestroy(VkDevice, VkPipelineLayout layout,
                                    const VkAllocationCallbacks*)
{
  const auto it = g_pipelineLayoutOwners.find(layout);
  if (it != g_pipelineLayoutOwners.end())
  {
    ++it->second->layoutDestroy;
    g_pipelineLayoutOwners.erase(it);
  }
  else if (g_state)
    ++g_state->layoutDestroy;
}
inline VkResult VKAPI_PTR PipelineCreate(VkDevice device, VkPipelineCache, uint32_t,
                                         const VkGraphicsPipelineCreateInfo*,
                                         const VkAllocationCallbacks*, VkPipeline* p)
{
  if (g_state)
    ++g_state->pipelineCreate;
  if (IsNativeGraphDevice(device))
  {
    *p = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(++g_nextScopedPipelineHandle));
    if (g_state)
      g_pipelineOwners[*p] = g_state;
  }
  else
    *p = Pipeline;
  return VK_SUCCESS;
}
inline void VKAPI_PTR PipelineDestroy(VkDevice, VkPipeline pipeline,
                                      const VkAllocationCallbacks*)
{
  const auto it = g_pipelineOwners.find(pipeline);
  if (it != g_pipelineOwners.end())
  {
    ++it->second->pipelineDestroy;
    g_pipelineOwners.erase(it);
  }
  else if (g_state)
    ++g_state->pipelineDestroy;
}
inline void VKAPI_PTR BeginRendering(VkCommandBuffer, const VkRenderingInfo* p)
{ g_state->events.emplace_back("BeginRendering"); g_state->rendering = *p; g_state->attachment = *p->pColorAttachments; g_state->attachmentLoadOps.emplace_back(p->pColorAttachments->loadOp); }
inline void VKAPI_PTR EndRendering(VkCommandBuffer) { g_state->events.emplace_back("EndRendering"); }
inline void VKAPI_PTR BindPipeline(VkCommandBuffer, VkPipelineBindPoint p, VkPipeline pipeline)
{ g_state->events.emplace_back("BindPipeline"); g_state->bindPoint = p; g_state->pipeline = pipeline; }
inline void VKAPI_PTR SetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport* p)
{ g_state->events.emplace_back("SetViewport"); g_state->viewport = *p; }
inline void VKAPI_PTR SetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D* p)
{ g_state->events.emplace_back("SetScissor"); g_state->scissor = *p; }
inline void VKAPI_PTR Draw(VkCommandBuffer, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ g_state->events.emplace_back("Draw"); g_state->draw[0]=a; g_state->draw[1]=b; g_state->draw[2]=c; g_state->draw[3]=d; }

inline VulkanOwnedImageNativeApi ImageApi()
{ return {Format, MemoryProps, CreateImage, DestroyImage, Requirements, AllocateMemory, FreeMemory, BindMemory, CreateView, DestroyView}; }
inline VulkanCommandNativeApi CommandApi()
{ return {CreatePool, DestroyPool, AllocateBuffers, ResetBuffer, BeginBuffer, EndBuffer, QueueSubmit}; }
inline VulkanCompletionApi CompletionApi()
{ return {CreateSemaphore, DestroySemaphore, MarkerSubmit, Counter}; }
inline VulkanGraphicsPipelineNativeApi PipelineApi()
{ return {ShaderCreate, ShaderDestroy, LayoutCreate, LayoutDestroy, PipelineCreate, PipelineDestroy}; }
inline VulkanOffscreenNativeApi OffscreenApi()
{ return {PipelineBarrier}; }
inline VulkanOffscreenDrawNativeApi DrawApi()
{ return {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor, Draw}; }
} // namespace KODI::RENDERING::VULKAN::TEST
