#include "rendering/vulkan/VulkanGuiGeometryBuffer.h"

#include <cstring>
#include <functional>
#include <vector>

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
  std::vector<std::byte> bytes{256}; VkBufferCreateInfo info{};
  VkMemoryRequirements requirements{128, 2, 2}; VkMappedMemoryRange flush{};
  VkMemoryPropertyFlags flags{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
  VkResult createResult{VK_SUCCESS}, allocateResult{VK_SUCCESS}, bindResult{VK_SUCCESS};
  VkResult mapResult{VK_SUCCESS}, flushResult{VK_SUCCESS}; int destroy{}, free{}, flushCalls{};
};
State* state{};
VkResult VKAPI_PTR CreateBuffer(VkDevice, const VkBufferCreateInfo* i, const VkAllocationCallbacks*, VkBuffer* o)
{ state->info = *i; *o = Buffer; return state->createResult; }
void VKAPI_PTR DestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*) { ++state->destroy; }
void VKAPI_PTR Requirements(VkDevice, VkBuffer, VkMemoryRequirements* o) { *o = state->requirements; }
void VKAPI_PTR MemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* o)
{ o->memoryTypeCount = 2; o->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT; o->memoryTypes[1].propertyFlags = state->flags; }
VkResult VKAPI_PTR Allocate(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* o)
{ *o = Memory; return state->allocateResult; }
void VKAPI_PTR Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) { ++state->free; }
VkResult VKAPI_PTR Bind(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return state->bindResult; }
VkResult VKAPI_PTR Map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void** o)
{ *o = state->bytes.data(); return state->mapResult; }
void VKAPI_PTR Unmap(VkDevice, VkDeviceMemory) {}
VkResult VKAPI_PTR Flush(VkDevice, uint32_t, const VkMappedMemoryRange* r)
{ ++state->flushCalls; state->flush = *r; return state->flushResult; }
VulkanGuiGeometryNativeApi Api()
{ return {MemoryProperties, CreateBuffer, DestroyBuffer, Requirements, Allocate, Free, Bind, Map, Unmap, Flush}; }
GraphicsExecutionContextIdentity Identity() { return {GraphicsBackendType::VULKAN, {7}, 19}; }
}

TEST(VulkanGuiGeometryBufferTest, PacksExactQuadAndIndexData)
{
  State local; state = &local; VulkanGuiGeometryRequest request{Identity()};
  request.vertices = {{{1, 2, .25F, .75F}, {3, 4, .5F, .25F}, {5, 6, .75F, .5F}, {7, 8, 1.0F, 0.0F}}};
  std::unique_ptr<VulkanGuiGeometryBuffer> result;
  ASSERT_EQ(CreateVulkanGuiGeometryBuffer(Physical, Device, request, Api(), result), VulkanGuiGeometryStatus::SUCCESS);
  constexpr VkDeviceSize vertexBytes = sizeof(VulkanGuiVertex) * 4;
  EXPECT_EQ(local.info.size, vertexBytes + sizeof(uint16_t) * 6);
  EXPECT_EQ(local.info.usage, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
  EXPECT_EQ(std::memcmp(local.bytes.data(), request.vertices.data(), vertexBytes), 0);
  const auto* indices = reinterpret_cast<const uint16_t*>(local.bytes.data() + vertexBytes);
  EXPECT_EQ(std::vector<uint16_t>(indices, indices + 6), (std::vector<uint16_t>{0, 1, 2, 2, 3, 0}));
  EXPECT_EQ(result->IndexOffset(), vertexBytes); EXPECT_EQ(result->IndexOffset() % alignof(uint16_t), 0U);
  result.reset(); EXPECT_EQ(local.destroy, 1); EXPECT_EQ(local.free, 1); state = nullptr;
}

TEST(VulkanGuiGeometryBufferTest, PrefersCoherentMemoryWithoutFlush)
{
  State local; state = &local; std::unique_ptr<VulkanGuiGeometryBuffer> result;
  ASSERT_EQ(CreateVulkanGuiGeometryBuffer(Physical, Device, {Identity()}, Api(), result), VulkanGuiGeometryStatus::SUCCESS);
  EXPECT_EQ(local.flushCalls, 0); result.reset(); state = nullptr;
}

TEST(VulkanGuiGeometryBufferTest, FlushesNonCoherentRangeExactlyOnceAndAtomAligned)
{
  State local; local.flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT; state = &local;
  VulkanGuiGeometryRequest request{Identity()}; request.nonCoherentAtomSize = 64; std::unique_ptr<VulkanGuiGeometryBuffer> result;
  ASSERT_EQ(CreateVulkanGuiGeometryBuffer(Physical, Device, request, Api(), result), VulkanGuiGeometryStatus::SUCCESS);
  constexpr VkDeviceSize bytes = sizeof(VulkanGuiVertex) * 4 + sizeof(uint16_t) * 6;
  EXPECT_EQ(local.flushCalls, 1); EXPECT_EQ(local.flush.offset, 0U); EXPECT_EQ(local.flush.size, ((bytes + 63) / 64) * 64); EXPECT_LE(local.flush.size, local.requirements.size);
  result.reset(); state = nullptr;
}

TEST(VulkanGuiGeometryBufferTest, RejectsIncompatibleMemory)
{
  State local; local.flags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT; state = &local; std::unique_ptr<VulkanGuiGeometryBuffer> result;
  EXPECT_EQ(CreateVulkanGuiGeometryBuffer(Physical, Device, {Identity()}, Api(), result), VulkanGuiGeometryStatus::NO_COMPATIBLE_MEMORY_TYPE);
  EXPECT_FALSE(result); EXPECT_EQ(local.destroy, 1); EXPECT_EQ(local.free, 0); state = nullptr;
}

TEST(VulkanGuiGeometryBufferTest, CreationFailuresRollbackExactly)
{
  const std::array<std::function<void(State&)>, 5> configurations{
      [](State& s) { s.createResult = VK_ERROR_OUT_OF_HOST_MEMORY; },
      [](State& s) { s.allocateResult = VK_ERROR_OUT_OF_HOST_MEMORY; },
      [](State& s) { s.bindResult = VK_ERROR_MEMORY_MAP_FAILED; },
      [](State& s) { s.mapResult = VK_ERROR_MEMORY_MAP_FAILED; },
      [](State& s) { s.flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT; s.flushResult = VK_ERROR_DEVICE_LOST; }};
  for (size_t index = 0; index < configurations.size(); ++index)
  {
    const auto& configure = configurations[index];
    State local; configure(local); state = &local; VulkanGuiGeometryRequest request{Identity()}; request.nonCoherentAtomSize = 64; std::unique_ptr<VulkanGuiGeometryBuffer> result;
    EXPECT_NE(CreateVulkanGuiGeometryBuffer(Physical, Device, request, Api(), result), VulkanGuiGeometryStatus::SUCCESS);
    EXPECT_FALSE(result); EXPECT_EQ(local.destroy, index == 0 ? 0 : 1); state = nullptr;
  }
}

TEST(VulkanGuiGeometryBufferTest, MoveTransfersSingleOwner)
{
  State local; state = &local; std::unique_ptr<VulkanGuiGeometryBuffer> result;
  ASSERT_EQ(CreateVulkanGuiGeometryBuffer(Physical, Device, {Identity()}, Api(), result), VulkanGuiGeometryStatus::SUCCESS);
  auto moved = std::make_unique<VulkanGuiGeometryBuffer>(std::move(*result));
  result.reset(); EXPECT_TRUE(moved->IsValid()); moved.reset();
  EXPECT_EQ(local.destroy, 1); EXPECT_EQ(local.free, 1); state = nullptr;
}
