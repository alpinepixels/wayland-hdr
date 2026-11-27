#include "rendering/vulkan/VulkanGuiGeometryArena.h"

#include <array>
#include <cstring>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkBuffer Buffer = reinterpret_cast<VkBuffer>(0x31);
const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x41);
struct State
{
  std::array<std::byte, 4096> memory{};
  VkBufferCreateInfo createInfo{};
  VkDeviceSize requirementsSize{4096};
  VkMemoryPropertyFlags memoryFlags{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT};
  int bufferCreates{};
  int bufferDestroys{};
  int memoryAllocations{};
  int memoryFrees{};
  int maps{};
  int unmaps{};
  int flushes{};
  VkResult allocateResult{VK_SUCCESS};
  VkMappedMemoryRange lastFlush{};
};
State* g_state{};

VkResult VKAPI_PTR CreateBuffer(VkDevice,
                                const VkBufferCreateInfo* info,
                                const VkAllocationCallbacks*,
                                VkBuffer* buffer)
{
  ++g_state->bufferCreates;
  g_state->createInfo = *info;
  *buffer = Buffer;
  return VK_SUCCESS;
}
void VKAPI_PTR DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*)
{
  ++g_state->bufferDestroys;
}
void VKAPI_PTR BufferRequirements(VkDevice, VkBuffer, VkMemoryRequirements* requirements)
{
  *requirements = {g_state->requirementsSize, 64, 1};
}
void VKAPI_PTR MemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* properties)
{
  properties->memoryTypeCount = 1;
  properties->memoryTypes[0].propertyFlags = g_state->memoryFlags;
}
VkResult VKAPI_PTR Allocate(VkDevice,
                            const VkMemoryAllocateInfo*,
                            const VkAllocationCallbacks*,
                            VkDeviceMemory* memory)
{
  ++g_state->memoryAllocations;
  *memory = g_state->allocateResult == VK_SUCCESS ? Memory : VK_NULL_HANDLE;
  return g_state->allocateResult;
}
void VKAPI_PTR Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++g_state->memoryFrees;
}
VkResult VKAPI_PTR Bind(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VkResult VKAPI_PTR Map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** data)
{
  ++g_state->maps;
  *data = g_state->memory.data();
  return VK_SUCCESS;
}
void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory)
{
  ++g_state->unmaps;
}
VkResult VKAPI_PTR Flush(VkDevice, uint32_t count, const VkMappedMemoryRange* ranges)
{
  g_state->flushes += static_cast<int>(count);
  if (count)
    g_state->lastFlush = ranges[0];
  return VK_SUCCESS;
}
void VKAPI_PTR PhysicalProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* properties)
{
  properties->limits.nonCoherentAtomSize = 64;
}
VulkanGuiGeometryNativeApi Api()
{
  return {MemoryProperties, CreateBuffer, DestroyBuffer, BufferRequirements, Allocate,
          Free, Bind, Map, Unmap, Flush, PhysicalProperties};
}
GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, {7}, 19};
}
VulkanCompletionToken Token(uint64_t value)
{
  return {Identity(), {3, 0}, reinterpret_cast<VkSemaphore>(0x51), value, 0};
}
constexpr VkDeviceSize QuadVertexBytes = sizeof(VulkanGuiVertex) * 4;
constexpr VkDeviceSize QuadBytes = QuadVertexBytes + sizeof(uint16_t) * 6;
constexpr VkDeviceSize AlignedQuadBytes =
    (QuadBytes + alignof(VulkanGuiVertex) - 1) & ~(VkDeviceSize{alignof(VulkanGuiVertex)} - 1);
} // namespace

TEST(VulkanGuiGeometryArenaTest, MultipleDrawsSuballocateOnePersistentBufferAndMemory)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> arena;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 1, 512, Api(), arena),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  VulkanGuiGeometryRequest request{Identity()};
  request.vertices[0] = {1, 2, 3, 4};
  VulkanGuiGeometryAllocation first;
  VulkanGuiGeometryAllocation second;
  ASSERT_EQ(arena->Reserve(request, first), VulkanGuiGeometryArenaStatus::SUCCESS);
  request.vertices[0] = {5, 6, 7, 8};
  ASSERT_EQ(arena->Reserve(request, second), VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(first.buffer, second.buffer);
  EXPECT_EQ(first.arenaGeneration, second.arenaGeneration);
  EXPECT_EQ(first.vertexOffset, 0U);
  EXPECT_EQ(second.vertexOffset, AlignedQuadBytes);
  EXPECT_EQ(first.indexOffset, QuadVertexBytes);
  EXPECT_EQ(second.indexOffset, AlignedQuadBytes + QuadVertexBytes);
  EXPECT_EQ(local.bufferCreates, 1);
  EXPECT_EQ(local.memoryAllocations, 1);
  EXPECT_EQ(local.maps, 1);
  EXPECT_EQ(local.flushes, 2);
  EXPECT_EQ(local.lastFlush.offset % 64, 0U);
  EXPECT_EQ(local.createInfo.usage,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
  arena.reset();
  EXPECT_EQ(local.bufferDestroys, 1);
  EXPECT_EQ(local.memoryFrees, 1);
  EXPECT_EQ(local.unmaps, 1);
  g_state = nullptr;
}

TEST(VulkanGuiGeometryArenaTest, ExactCompletionIsRequiredBeforeFrameRangesCanBeReused)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> arena;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 4, 256, Api(), arena),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  VulkanGuiGeometryAllocation allocation;
  ASSERT_EQ(arena->Reserve({Identity()}, allocation), VulkanGuiGeometryArenaStatus::SUCCESS);
  arena->CommitSubmission(Token(17));
  EXPECT_TRUE(arena->IsPending());
  VulkanGuiGeometryAllocation blocked;
  EXPECT_EQ(arena->Reserve({Identity()}, blocked), VulkanGuiGeometryArenaStatus::INVALID_STATE);
  EXPECT_FALSE(arena->Complete(Token(16)));
  EXPECT_EQ(arena->Used(), QuadBytes);
  ASSERT_TRUE(arena->Complete(Token(17)));
  EXPECT_FALSE(arena->IsPending());
  EXPECT_EQ(arena->Used(), 0U);
  ASSERT_EQ(arena->Reserve({Identity()}, blocked), VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(blocked.vertexOffset, allocation.vertexOffset);
  EXPECT_EQ(local.bufferCreates, 1);
  EXPECT_EQ(local.memoryAllocations, 1);
  EXPECT_EQ(local.maps, 1);
  arena.reset();
  g_state = nullptr;
}

TEST(VulkanGuiGeometryArenaTest, CapacityExhaustionIsExplicitAndCannotOverwriteLiveRange)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> arena;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 2, 128, Api(), arena),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  VulkanGuiGeometryAllocation first;
  VulkanGuiGeometryAllocation second;
  ASSERT_EQ(arena->Reserve({Identity()}, first), VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(arena->Reserve({Identity()}, second), VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED);
  arena->CommitSubmission(Token(18));
  EXPECT_EQ(arena->Reserve({Identity()}, second), VulkanGuiGeometryArenaStatus::INVALID_STATE);
  EXPECT_FALSE(arena->Complete(Token(19)));
  EXPECT_EQ(arena->Used(), QuadBytes);
  ASSERT_TRUE(arena->Complete(Token(18)));
  ASSERT_EQ(arena->Reserve({Identity()}, second), VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(second.vertexOffset, first.vertexOffset);
  EXPECT_EQ(local.bufferCreates, 1);
  EXPECT_EQ(local.memoryAllocations, 1);
  EXPECT_EQ(local.maps, 1);
  arena.reset();
  g_state = nullptr;
}

TEST(VulkanGuiGeometryArenaTest, SuccessorGenerationDoesNotReplacePendingPredecessor)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> predecessor;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 8, 128, Api(), predecessor),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  VulkanGuiGeometryAllocation allocation;
  ASSERT_EQ(predecessor->Reserve({Identity()}, allocation), VulkanGuiGeometryArenaStatus::SUCCESS);
  predecessor->CommitSubmission(Token(23));
  std::unique_ptr<VulkanGuiGeometryArena> successor;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 9, 256, Api(), successor),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(predecessor->Generation(), 8U);
  EXPECT_TRUE(predecessor->IsPending());
  EXPECT_EQ(local.bufferDestroys, 0);
  EXPECT_FALSE(predecessor->Complete(Token(22)));
  ASSERT_TRUE(predecessor->Complete(Token(23)));
  predecessor.reset();
  EXPECT_EQ(local.bufferDestroys, 1);
  EXPECT_TRUE(successor->Capacity() > allocation.vertexOffset);
  successor.reset();
  EXPECT_EQ(local.bufferDestroys, 2);
  EXPECT_EQ(local.memoryFrees, 2);
  g_state = nullptr;
}

TEST(VulkanGuiGeometryArenaTest, FailedSuccessorAllocationPreservesPendingPredecessor)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> predecessor;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 10, 128, Api(), predecessor),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  VulkanGuiGeometryAllocation allocation;
  ASSERT_EQ(predecessor->Reserve({Identity()}, allocation), VulkanGuiGeometryArenaStatus::SUCCESS);
  predecessor->CommitSubmission(Token(24));

  local.allocateResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  std::unique_ptr<VulkanGuiGeometryArena> successor;
  EXPECT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 11, 256, Api(), successor),
            VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED);
  EXPECT_FALSE(successor);
  EXPECT_TRUE(predecessor->IsPending());
  EXPECT_EQ(predecessor->Buffer(), allocation.buffer);
  EXPECT_EQ(local.bufferDestroys, 1);
  EXPECT_EQ(local.memoryFrees, 0);

  ASSERT_TRUE(predecessor->Complete(Token(24)));
  predecessor.reset();
  EXPECT_EQ(local.bufferDestroys, 2);
  g_state = nullptr;
}

TEST(VulkanGuiGeometryArenaTest, GlyphBatchPreservesVertexAndTriangleOrderAndCompletion)
{
  State local;
  g_state = &local;
  std::unique_ptr<VulkanGuiGeometryArena> arena;
  ASSERT_EQ(VulkanGuiGeometryArena::Create(Physical, Device, Identity(), 1, 512, Api(), arena),
            VulkanGuiGeometryArenaStatus::SUCCESS);
  std::array<VulkanGuiVertex, 12> vertices{};
  for (std::size_t i = 0; i < vertices.size(); ++i)
    vertices[i] = {static_cast<float>(i), 2, 3, 4, 5, 6};
  VulkanGuiGeometryRequest request{Identity()};
  request.batchVertices = vertices;
  VulkanGuiGeometryAllocation allocation;
  ASSERT_EQ(arena->Reserve(request, allocation), VulkanGuiGeometryArenaStatus::SUCCESS);
  EXPECT_EQ(allocation.indexCount, 18U);
  EXPECT_EQ(allocation.indexOffset, sizeof(vertices));
  EXPECT_EQ(std::memcmp(local.memory.data(), vertices.data(), sizeof(vertices)), 0);
  const std::array<uint16_t, 18> expected{0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4,
                                          8, 9, 10, 10, 11, 8};
  EXPECT_EQ(std::memcmp(local.memory.data() + allocation.indexOffset, expected.data(),
                        sizeof(expected)), 0);
  EXPECT_EQ(local.flushes, 1);
  const auto used = arena->Used();
  VulkanGuiGeometryAllocation rejected;
  EXPECT_EQ(arena->Reserve(request, rejected), VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED);
  EXPECT_EQ(arena->Used(), used);
  EXPECT_FALSE(rejected.IsValid());
  arena->CommitSubmission(Token(31));
  EXPECT_EQ(arena->Reserve(request, rejected), VulkanGuiGeometryArenaStatus::INVALID_STATE);
  EXPECT_FALSE(arena->Complete(Token(30)));
  ASSERT_TRUE(arena->Complete(Token(31)));
  EXPECT_EQ(arena->Used(), 0U);
  request.batchVertices = std::span<const VulkanGuiVertex>{vertices.data(), 11};
  EXPECT_EQ(arena->Reserve(request, rejected), VulkanGuiGeometryArenaStatus::INVALID_REQUEST);
  EXPECT_EQ(arena->Used(), 0U);
  arena.reset();
  g_state = nullptr;
}
