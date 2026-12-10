#pragma once

#include "VulkanGuiTextureTestRenderSystem.h"
#include "rendering/vulkan/VulkanGuiTextureResolver.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include "guilib/Texture.h"

#include <array>
#include <memory>
#include <vector>

namespace KODI::RENDERING::VULKAN::TEST::RESOLVER
{
struct State
{
  DrawFixtureState command;
  VkResult imageResult{VK_SUCCESS};
  VkResult bufferResult{VK_SUCCESS};
  VkResult allocationResult{VK_SUCCESS};
  VkResult mapResult{VK_SUCCESS};
  VkResult flushResult{VK_SUCCESS};
  VkResult samplerResult{VK_SUCCESS};
  VkResult descriptorResult{VK_SUCCESS};
  VkDeviceSize imageAllocationBytes{};
  int imageCreates{};
  int imageDestroys{};
  int imageViews{};
  int bufferCreates{};
  int bufferDestroys{};
  int allocations{};
  int memoryFrees{};
  int descriptorAllocations{};
  int descriptorFrees{};
  int invalidDescriptorFrees{};
  int invalidNativeDestructions{};
  bool logicalDeviceValid{true};
  bool descriptorPoolValid{};
  int descriptorUpdates{};
  int samplerCreates{};
  int samplerDestroys{};
  int uploadCopies{};
  int uploadBarriers{};
  std::array<uint8_t, 4096> mapped{};
};

inline State* g_state{};
inline const VkSampler Nearest = reinterpret_cast<VkSampler>(0x201);
inline const VkSampler Linear = reinterpret_cast<VkSampler>(0x202);
inline const VkDescriptorSetLayout SetLayout = reinterpret_cast<VkDescriptorSetLayout>(0x203);
inline const VkDescriptorPool DescriptorPool = reinterpret_cast<VkDescriptorPool>(0x204);
inline const VkDescriptorSet DescriptorSet = reinterpret_cast<VkDescriptorSet>(0x205);

inline VkResult VKAPI_PTR ImageFormat(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                      VkImageUsageFlags, VkImageCreateFlags,
                                      VkImageFormatProperties* p)
{ *p = {{640, 360, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0}; return VK_SUCCESS; }
inline void VKAPI_PTR ImageMemoryProps(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p)
{
  p->memoryTypeCount = 2;
  p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  p->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
}
inline VkResult VKAPI_PTR CreateImage(VkDevice d, const VkImageCreateInfo* i,
                                      const VkAllocationCallbacks* a, VkImage* p)
{
  if (g_state->imageResult != VK_SUCCESS) return g_state->imageResult;
  ++g_state->imageCreates; return TEST::CreateImage(d, i, a, p);
}
inline void VKAPI_PTR DestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks* a)
{ ++g_state->imageDestroys; if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; TEST::DestroyImage(d, i, a); }
inline void VKAPI_PTR ImageRequirements(VkDevice d, VkImage i, VkMemoryRequirements* p)
{ TEST::Requirements(d, i, p); if (g_state->imageAllocationBytes) p->size = g_state->imageAllocationBytes; }
inline VkResult VKAPI_PTR AllocateImageMemory(VkDevice d, const VkMemoryAllocateInfo* i,
                                              const VkAllocationCallbacks* a, VkDeviceMemory* p)
{
  if (i->memoryTypeIndex == 1 && g_state->allocationResult != VK_SUCCESS)
    return g_state->allocationResult;
  ++g_state->allocations; return TEST::AllocateMemory(d, i, a, p);
}
inline void VKAPI_PTR FreeImageMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a)
{ ++g_state->memoryFrees; if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; TEST::FreeMemory(d, m, a); }
inline VkResult VKAPI_PTR BindImageMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o)
{ return TEST::BindMemory(d, i, m, o); }
inline VkResult VKAPI_PTR CreateImageView(VkDevice d, const VkImageViewCreateInfo* i,
                                          const VkAllocationCallbacks* a, VkImageView* p)
{ ++g_state->imageViews; return TEST::CreateView(d, i, a, p); }
inline void VKAPI_PTR DestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks* a)
{ if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; TEST::DestroyView(d, v, a); }

inline VkResult VKAPI_PTR CreateBuffer(VkDevice, const VkBufferCreateInfo*, const VkAllocationCallbacks*, VkBuffer* p)
{ if (g_state->bufferResult != VK_SUCCESS) return g_state->bufferResult; ++g_state->bufferCreates; *p = reinterpret_cast<VkBuffer>(0x101); return VK_SUCCESS; }
inline void VKAPI_PTR DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*)
{ ++g_state->bufferDestroys; if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; }
inline void VKAPI_PTR BufferRequirements(VkDevice, VkBuffer, VkMemoryRequirements* p) { *p = {4096, 256, 0x3}; }
inline VkResult VKAPI_PTR AllocateBufferMemory(VkDevice, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks*, VkDeviceMemory* p)
{ if (g_state->allocationResult != VK_SUCCESS && i->memoryTypeIndex == 1) return g_state->allocationResult; ++g_state->allocations; *p = reinterpret_cast<VkDeviceMemory>(0x111); return VK_SUCCESS; }
inline void VKAPI_PTR FreeBufferMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{ ++g_state->memoryFrees; if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; }
inline VkResult VKAPI_PTR BindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
inline VkResult VKAPI_PTR MapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** p)
{ if (g_state->mapResult != VK_SUCCESS) return g_state->mapResult; *p = g_state->mapped.data(); return VK_SUCCESS; }
inline VkResult VKAPI_PTR Flush(VkDevice, uint32_t, const VkMappedMemoryRange*) { return g_state->flushResult; }
inline void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory) {}
inline void VKAPI_PTR Copy(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy*) { ++g_state->uploadCopies; }
inline void VKAPI_PTR Barrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
                              uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*,
                              uint32_t, const VkImageMemoryBarrier*) { ++g_state->uploadBarriers; }
inline VkResult VKAPI_PTR AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo* info,
                                                 VkCommandBuffer* p)
{
  for (uint32_t i = 0; i < info->commandBufferCount; ++i)
    p[i] = reinterpret_cast<VkCommandBuffer>(0x501 + i);
  return VK_SUCCESS;
}
inline VulkanCommandNativeApi CommandApi()
{
  auto api = TEST::CommandApi();
  api.allocateCommandBuffers = AllocateCommandBuffers;
  return api;
}

inline VkResult VKAPI_PTR CreateSampler(VkDevice, const VkSamplerCreateInfo*, const VkAllocationCallbacks*, VkSampler* p)
{ if (g_state->samplerResult != VK_SUCCESS) return g_state->samplerResult; *p = g_state->samplerCreates++ == 0 ? Nearest : Linear; return VK_SUCCESS; }
inline void VKAPI_PTR DestroySampler(VkDevice, VkSampler, const VkAllocationCallbacks*)
{ ++g_state->samplerDestroys; if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; }
inline VkResult VKAPI_PTR CreateSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const VkAllocationCallbacks*, VkDescriptorSetLayout* p)
{ *p = SetLayout; return VK_SUCCESS; }
inline void VKAPI_PTR DestroySetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*)
{ if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; }
inline VkResult VKAPI_PTR CreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo*, const VkAllocationCallbacks*, VkDescriptorPool* p)
{ *p = DescriptorPool; g_state->descriptorPoolValid = true; return VK_SUCCESS; }
inline void VKAPI_PTR DestroyDescriptorPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*)
{ if (!g_state->logicalDeviceValid) ++g_state->invalidNativeDestructions; g_state->descriptorPoolValid = false; }
inline VkResult VKAPI_PTR AllocateSet(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* p)
{ ++g_state->descriptorAllocations; if (g_state->descriptorResult != VK_SUCCESS) return g_state->descriptorResult; *p = DescriptorSet; return VK_SUCCESS; }
inline VkResult VKAPI_PTR FreeSet(VkDevice, VkDescriptorPool, uint32_t, const VkDescriptorSet*)
{
  ++g_state->descriptorFrees;
  if (!g_state->logicalDeviceValid || !g_state->descriptorPoolValid)
    ++g_state->invalidDescriptorFrees;
  return VK_SUCCESS;
}
inline void VKAPI_PTR UpdateSets(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*) { ++g_state->descriptorUpdates; }

inline VulkanGuiTextureUploadNativeApi UploadApi()
{
  VulkanGuiTextureUploadNativeApi api;
  api.image = {ImageFormat, ImageMemoryProps, CreateImage, DestroyImage, ImageRequirements,
               AllocateImageMemory, FreeImageMemory, BindImageMemory, CreateImageView, DestroyImageView};
  api.createBuffer = CreateBuffer; api.destroyBuffer = DestroyBuffer;
  api.getBufferMemoryRequirements = BufferRequirements; api.allocateMemory = AllocateBufferMemory;
  api.freeMemory = FreeBufferMemory; api.bindBufferMemory = BindBufferMemory;
  api.mapMemory = MapMemory; api.flushMappedMemoryRanges = Flush; api.unmapMemory = Unmap;
  api.cmdCopyBufferToImage = Copy; api.cmdPipelineBarrier = Barrier; return api;
}
inline VulkanGuiSamplerNativeApi SamplerApi() { return {CreateSampler, DestroySampler}; }
inline VulkanGuiDescriptorNativeApi DescriptorApi()
{ return {CreateSetLayout, DestroySetLayout, CreateDescriptorPool, DestroyDescriptorPool, AllocateSet, FreeSet, UpdateSets}; }

class Fixture
{
public:
  State state;
  std::unique_ptr<VulkanQueueAuthority> queue;
  std::unique_ptr<VulkanCommandPool> commandPool;
  std::unique_ptr<VulkanCompletionAuthority> completion;
  std::unique_ptr<VulkanGuiSamplerBank> samplers;
  std::unique_ptr<VulkanGuiDescriptorPool> descriptors;
  std::unique_ptr<VulkanGuiTextureResolver> resolver;
  bool valid{true};

  explicit Fixture(std::size_t descriptorCapacity = 8, VkDeviceSize residentImageBudget = 0)
  {
    state.command.counter = 0;
    g_state = &state; TEST::g_state = &state.command;
    queue = std::make_unique<VulkanQueueAuthority>(Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
    commandPool = std::make_unique<VulkanCommandPool>(Device, *queue, Identity(), VulkanQueueCoordinate{3, 0}, 8, CommandApi());
    completion = std::make_unique<VulkanCompletionAuthority>(Device, *queue, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, CompletionApi());
    valid = commandPool->Initialize() == VulkanCommandPoolCreateStatus::SUCCESS;
    valid = completion->Initialize() == VulkanCompletionCreateStatus::SUCCESS && valid;
    samplers = std::make_unique<VulkanGuiSamplerBank>(Device, Identity(), SamplerApi());
    descriptors = std::make_unique<VulkanGuiDescriptorPool>(Device, Identity(), descriptorCapacity,
                                                            DescriptorApi());
    valid = samplers->Initialize() == VulkanGuiSamplerBankStatus::SUCCESS && valid;
    valid = descriptors->Initialize() == VulkanGuiDescriptorPoolStatus::SUCCESS && valid;
    resolver = std::make_unique<VulkanGuiTextureResolver>(Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
                                                           *commandPool, *completion, *samplers, *descriptors, UploadApi(), residentImageBudget);
  }
  ~Fixture() { resolver.reset(); descriptors.reset(); samplers.reset(); completion.reset(); commandPool.reset(); queue.reset(); TEST::g_state = nullptr; g_state = nullptr; }
  VulkanGuiTextureSourceSnapshot Source(uint32_t width = 2, uint32_t height = 2,
                                        XB_FMT format = XB_FMT_RGBA8)
  {
    ScopedVulkanGuiTextureTestServices services;
    class SourceTexture final : public CTexture
    {
    public:
      SourceTexture(uint32_t w, uint32_t h, XB_FMT format) : CTexture(w, h, format) {}
      void CreateTextureObject() override {} void DestroyTextureObject() override {} void LoadToGPU() override {}
      void BindToUnit(unsigned int) override {}
    } texture(width, height, format);
    std::vector<uint8_t> pixels(static_cast<size_t>(texture.GetTextureWidth()) * texture.GetTextureHeight() * 4, 7);
    texture.Update(width, height, texture.GetTextureWidth() * 4, format, pixels.data(), false);
    return CaptureVulkanGuiTextureSourceSnapshot(texture).snapshot;
  }
  void Complete() { state.command.counter = completion->LastAllocatedValue(); }

  VulkanGuiTextureResolverPollStatus CompleteUpload(const VulkanGuiTextureSourceSnapshot& source)
  {
    const auto resolved = resolver->Resolve(source);
    if (resolved.status != VulkanGuiTextureResolveStatus::PENDING)
      return resolved.status == VulkanGuiTextureResolveStatus::READY
                 ? VulkanGuiTextureResolverPollStatus::READY
                 : VulkanGuiTextureResolverPollStatus::FAILED;
    for (int poll = 0; poll < 4; ++poll)
    {
      state.command.counter = completion->LastAllocatedValue();
      const auto status = resolver->Poll();
      if (resolver->State(source.Identity()) == VulkanGuiTextureResolverEntryState::READY)
        return VulkanGuiTextureResolverPollStatus::READY;
      if (resolver->State(source.Identity()) != VulkanGuiTextureResolverEntryState::UPLOAD_PENDING)
        return status;
    }
    return VulkanGuiTextureResolverPollStatus::PENDING;
  }
};
} // namespace KODI::RENDERING::VULKAN::TEST::RESOLVER
