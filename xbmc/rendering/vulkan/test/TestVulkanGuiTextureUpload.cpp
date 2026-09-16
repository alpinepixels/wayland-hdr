#include "rendering/vulkan/VulkanGuiTextureUpload.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"

#include <array>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
struct State
{
  DrawFixtureState command;
  std::vector<VkImageMemoryBarrier> barriers;
  VkBufferImageCopy copy{};
  VkBufferCreateInfo bufferInfo{};
  VkMappedMemoryRange flush{};
  VkResult bufferCreateResult{VK_SUCCESS};
  VkResult allocationResult{VK_SUCCESS};
  VkResult mapResult{VK_SUCCESS};
  VkResult flushResult{VK_SUCCESS};
  int bufferDestroy{};
  int memoryFree{};
  int flushCalls{};
  int unmapCalls{};
  int copyCalls{};
  std::array<uint8_t, 4096> mapped{};
};

State* g_state{};

VkResult VKAPI_PTR Format(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                          VkImageUsageFlags, VkImageCreateFlags, VkImageFormatProperties* p)
{
  *p = {{640, 360, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  return VK_SUCCESS;
}

void VKAPI_PTR MemoryProps(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p)
{
  p->memoryTypeCount = 2;
  p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  p->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
}

VkResult VKAPI_PTR CreateImage(VkDevice d, const VkImageCreateInfo* i,
                               const VkAllocationCallbacks* a, VkImage* image)
{
  return TEST::CreateImage(d, i, a, image);
}
void VKAPI_PTR DestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks* a)
{
  TEST::DestroyImage(d, i, a);
}
void VKAPI_PTR Requirements(VkDevice d, VkImage i, VkMemoryRequirements* r)
{
  TEST::Requirements(d, i, r);
}
VkResult VKAPI_PTR AllocateMemory(VkDevice d, const VkMemoryAllocateInfo* i,
                                  const VkAllocationCallbacks* a, VkDeviceMemory* memory)
{
  if (i->memoryTypeIndex == 1 && g_state->allocationResult != VK_SUCCESS)
    return g_state->allocationResult;
  return TEST::AllocateMemory(d, i, a, memory);
}
void VKAPI_PTR FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a)
{
  ++g_state->memoryFree;
  TEST::FreeMemory(d, m, a);
}
VkResult VKAPI_PTR BindMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o)
{
  return TEST::BindMemory(d, i, m, o);
}
VkResult VKAPI_PTR CreateView(VkDevice d, const VkImageViewCreateInfo* i,
                              const VkAllocationCallbacks* a, VkImageView* view)
{
  return TEST::CreateView(d, i, a, view);
}
void VKAPI_PTR DestroyView(VkDevice d, VkImageView v, const VkAllocationCallbacks* a)
{
  TEST::DestroyView(d, v, a);
}

VkResult VKAPI_PTR CreateBuffer(VkDevice, const VkBufferCreateInfo* info,
                                const VkAllocationCallbacks*, VkBuffer* buffer)
{
  g_state->bufferInfo = *info;
  if (g_state->bufferCreateResult != VK_SUCCESS)
    return g_state->bufferCreateResult;
  *buffer = reinterpret_cast<VkBuffer>(0x101);
  return VK_SUCCESS;
}
void VKAPI_PTR DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*)
{
  ++g_state->bufferDestroy;
}
void VKAPI_PTR BufferRequirements(VkDevice, VkBuffer, VkMemoryRequirements* requirements)
{
  *requirements = {4096, 256, 0x3};
}
VkResult VKAPI_PTR BufferAllocate(VkDevice, const VkMemoryAllocateInfo* info,
                                  const VkAllocationCallbacks*, VkDeviceMemory* memory)
{
  if (g_state->allocationResult != VK_SUCCESS && info->memoryTypeIndex == 1)
    return g_state->allocationResult;
  *memory = reinterpret_cast<VkDeviceMemory>(0x111);
  return VK_SUCCESS;
}
void VKAPI_PTR BufferFree(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++g_state->memoryFree;
}
VkResult VKAPI_PTR BindBuffer(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VkResult VKAPI_PTR MapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize,
                             VkMemoryMapFlags, void** data)
{
  if (g_state->mapResult != VK_SUCCESS)
    return g_state->mapResult;
  *data = g_state->mapped.data();
  return VK_SUCCESS;
}
VkResult VKAPI_PTR Flush(VkDevice, uint32_t count, const VkMappedMemoryRange* range)
{
  ++g_state->flushCalls;
  if (count == 1)
    g_state->flush = *range;
  return g_state->flushResult;
}
void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory) { ++g_state->unmapCalls; }
void VKAPI_PTR Copy(VkCommandBuffer, VkBuffer, VkImage image, VkImageLayout layout,
                    uint32_t count, const VkBufferImageCopy* region)
{
  ++g_state->copyCalls;
  g_state->copy = *region;
  g_state->command.events.emplace_back("CopyBufferToImage");
  EXPECT_EQ(image, TEST::Image);
  EXPECT_EQ(layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(count, 1U);
}
void VKAPI_PTR Barrier(VkCommandBuffer, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                       VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                       const VkBufferMemoryBarrier*, uint32_t count,
                       const VkImageMemoryBarrier* barrier)
{
  EXPECT_EQ(src, g_state->barriers.size() == 0 ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                               : VK_PIPELINE_STAGE_TRANSFER_BIT);
  EXPECT_EQ(dst, g_state->barriers.size() == 0 ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                               : (g_state->barriers.size() == 1
                                                      ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                                      : VK_PIPELINE_STAGE_TRANSFER_BIT));
  if (count == 1)
    g_state->barriers.push_back(*barrier);
}

VulkanGuiTextureUploadNativeApi Api()
{
  VulkanGuiTextureUploadNativeApi api;
  api.image = {Format, MemoryProps, CreateImage, DestroyImage, Requirements, AllocateMemory,
               FreeMemory, BindMemory, CreateView, DestroyView};
  api.createBuffer = CreateBuffer;
  api.destroyBuffer = DestroyBuffer;
  api.getBufferMemoryRequirements = BufferRequirements;
  api.allocateMemory = BufferAllocate;
  api.freeMemory = BufferFree;
  api.bindBufferMemory = BindBuffer;
  api.mapMemory = MapMemory;
  api.flushMappedMemoryRanges = Flush;
  api.unmapMemory = Unmap;
  api.cmdCopyBufferToImage = Copy;
  api.cmdPipelineBarrier = Barrier;
  return api;
}

class VulkanGuiTextureUploadTest : public testing::Test
{
protected:
  State state;
  std::unique_ptr<VulkanQueueAuthority> queue;
  std::unique_ptr<VulkanCommandPool> pool;
  std::unique_ptr<VulkanCompletionAuthority> completion;

  void SetUp() override
  {
    g_state = &state;
    TEST::g_state = &state.command;
    queue = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
    pool = std::make_unique<VulkanCommandPool>(Device, *queue, Identity(),
                                               VulkanQueueCoordinate{3, 0}, 1, CommandApi());
    ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queue, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }

  std::unique_ptr<VulkanGuiTextureUpload> MakeUpload(VkDeviceSize atom = 256)
  {
    static const std::array<uint8_t, 16> pixels{0, 1, 2, 3, 4, 5, 6, 7,
                                                8, 9, 10, 11, 12, 13, 14, 15};
    VulkanGuiTextureUploadRequest request{Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device, {2, 2},
                                          pixels.data(), pixels.size(), 8, atom};
    return std::make_unique<VulkanGuiTextureUpload>(request, *pool, *completion, Api());
  }
};
} // namespace

TEST_F(VulkanGuiTextureUploadTest, ExactTransitionsCopyAndAtomicPublication)
{
  auto upload = MakeUpload();
  ASSERT_EQ(upload->Initialize(), VulkanGuiTextureUploadStatus::SUCCESS);
  EXPECT_EQ(upload->StagingMemoryType(), 1U);
  EXPECT_EQ(upload->StagingMemoryProperties(), VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
  state.command.counter = 0;
  EXPECT_EQ(upload->Begin(), VulkanGuiTextureUploadStatus::SUCCESS);

  EXPECT_EQ(upload->Poll(), VulkanGuiTextureUploadStatus::PENDING);
  EXPECT_EQ(upload->PublishedResource(), nullptr);
  state.command.counter = 1;
  EXPECT_EQ(upload->Poll(), VulkanGuiTextureUploadStatus::PENDING);
  state.command.counter = 2;
  EXPECT_EQ(upload->Poll(), VulkanGuiTextureUploadStatus::PENDING);
  state.command.counter = 3;
  EXPECT_EQ(upload->Poll(), VulkanGuiTextureUploadStatus::COMPLETE);

  ASSERT_EQ(state.barriers.size(), 2U);
  EXPECT_EQ(state.barriers[0].oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(state.barriers[0].newLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(state.barriers[1].oldLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  EXPECT_EQ(state.barriers[1].newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(state.copyCalls, 1);
  EXPECT_EQ(state.copy.bufferOffset, 0U);
  EXPECT_EQ(state.copy.bufferRowLength, 0U);
  EXPECT_EQ(state.copy.bufferImageHeight, 0U);
  EXPECT_EQ(state.copy.imageExtent.width, 2U);
  EXPECT_EQ(state.copy.imageExtent.height, 2U);
  EXPECT_EQ(state.copy.imageExtent.depth, 1U);
  ASSERT_NE(upload->PublishedResource(), nullptr);
  EXPECT_TRUE(upload->PublishedResource()->IsValid());
  EXPECT_EQ(upload->PublishedResource()->Layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(upload->PublishedResource()->GuiResourceGeneration(), upload->GuiResourceGeneration());
}

TEST_F(VulkanGuiTextureUploadTest, NonCoherentMemoryFlushesAlignedRange)
{
  auto upload = MakeUpload(256);
  ASSERT_EQ(upload->Initialize(), VulkanGuiTextureUploadStatus::SUCCESS);
  EXPECT_EQ(state.flushCalls, 1);
  EXPECT_EQ(state.flush.offset, 0U);
  EXPECT_EQ(state.flush.size, 256U);
  EXPECT_EQ(upload->FlushSize(), 256U);
}

TEST_F(VulkanGuiTextureUploadTest, CoherentMemoryDoesNotNeedFlush)
{
  auto coherentMemory = [](VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    p->memoryTypeCount = 2;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    p->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  };
  auto api = Api();
  api.image.getMemoryProperties = coherentMemory;
  static const std::array<uint8_t, 16> pixels{};
  VulkanGuiTextureUploadRequest request{Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
                                        {2, 2}, pixels.data(), pixels.size(), 8, 256};
  VulkanGuiTextureUpload upload(request, *pool, *completion, api);
  ASSERT_EQ(upload.Initialize(), VulkanGuiTextureUploadStatus::SUCCESS);
  EXPECT_EQ(state.flushCalls, 0);
}

TEST_F(VulkanGuiTextureUploadTest, InvalidUploadCannotPublish)
{
  static const std::array<uint8_t, 4> pixels{};
  VulkanGuiTextureUploadRequest request{Identity(), reinterpret_cast<VkPhysicalDevice>(0x11), Device,
                                        {2, 2}, pixels.data(), pixels.size(), 8, 256};
  VulkanGuiTextureUpload upload(request, *pool, *completion, Api());
  EXPECT_EQ(upload.Initialize(), VulkanGuiTextureUploadStatus::INVALID_REQUEST);
  EXPECT_EQ(upload.PublishedResource(), nullptr);
}
