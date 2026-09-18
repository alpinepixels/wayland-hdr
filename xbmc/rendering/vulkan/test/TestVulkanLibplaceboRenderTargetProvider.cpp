#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"

#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkImage Image = reinterpret_cast<VkImage>(0x31);
const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x41);
const VkImageView View = reinterpret_cast<VkImageView>(0x51);
const pl_tex Texture = reinterpret_cast<pl_tex>(0x61);

GraphicsExecutionContextIdentity Identity(uint64_t generation = 7)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{13}, generation};
}

struct State
{
  VkPhysicalDeviceMemoryProperties memory{};
  VkImageFormatProperties format{{4096, 4096, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{4096, 256, 1};
  std::vector<char> order;
  int wrapCalls{};
  int textureDestroyCalls{};
  int imageDestroyCalls{};
  int imageViewDestroyCalls{};
  int memoryFreeCalls{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL GetFormat(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                           VkImageUsageFlags, VkImageCreateFlags,
                                           VkImageFormatProperties* properties)
{
  *properties = g_state->format;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetMemory(VkPhysicalDevice,
                                      VkPhysicalDeviceMemoryProperties* properties)
{
  *properties = g_state->memory;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo*,
                                            const VkAllocationCallbacks*, VkImage* image)
{
  *image = Image;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*)
{
  ++g_state->imageDestroyCalls;
  g_state->order.push_back('I');
}
VKAPI_ATTR void VKAPI_CALL GetRequirements(VkDevice, VkImage, VkMemoryRequirements* requirements)
{
  *requirements = g_state->requirements;
}
VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice, const VkMemoryAllocateInfo*,
                                          const VkAllocationCallbacks*, VkDeviceMemory* memory)
{
  *memory = Memory;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++g_state->memoryFreeCalls;
  g_state->order.push_back('M');
}
VKAPI_ATTR VkResult VKAPI_CALL Bind(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo*,
                                           const VkAllocationCallbacks*, VkImageView* view)
{
  *view = View;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*)
{
  ++g_state->imageViewDestroyCalls;
  g_state->order.push_back('V');
}

VulkanOwnedImageNativeApi ImageApi()
{
  return {GetFormat, GetMemory, CreateImage, DestroyImage, GetRequirements, Allocate, Free,
          Bind, CreateView, DestroyView};
}

pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params*)
{
  ++g_state->wrapCalls;
  return Texture;
}
void DestroyTexture(pl_gpu, pl_tex* texture)
{
  ++g_state->textureDestroyCalls;
  g_state->order.push_back('T');
  *texture = nullptr;
}

LibplaceboBackendSnapshot Backend(const GraphicsExecutionContextIdentity& identity)
{
  static pl_log_t log;
  static pl_gpu_t gpu;
  return {&log, &gpu, identity, {}, true,
          {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, 3}};
}

std::unique_ptr<VulkanDevice> DeviceFor(const GraphicsExecutionContextIdentity& identity)
{
  return std::make_unique<VulkanDevice>(nullptr, Physical, Device, nullptr, 2, 2,
                                        reinterpret_cast<VkQueue>(0x71),
                                        reinterpret_cast<VkQueue>(0x71), identity);
}

VulkanLibplaceboRenderTargetApi Api()
{
  return {ImageApi(), Wrap, DestroyTexture};
}
} // namespace

class VulkanLibplaceboRenderTargetProviderTest : public testing::Test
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

TEST_F(VulkanLibplaceboRenderTargetProviderTest, CreatesExactPhysicalResource)
{
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  const auto backend = Backend(Identity());
  const LibplaceboRenderTargetRequest request{Identity(), 1920, 1080};

  auto result = provider.Create(backend, request);
  ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(result.target);
  EXPECT_EQ(result.target->Descriptor().width, 1920U);
  EXPECT_EQ(result.target->Descriptor().height, 1080U);
  EXPECT_EQ(result.target->Descriptor().identity.executionContext, Identity());
  EXPECT_EQ(result.target->Descriptor().identity.targetGeneration, 1U);
  const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*result.target);
  ASSERT_NE(physical, nullptr);
  EXPECT_EQ(physical->ImageHandle(), Image);
  EXPECT_EQ(physical->ImageView(), View);
  EXPECT_EQ(physical->Format(), VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(physical->Extent().width, 1920U);
  EXPECT_EQ(physical->Extent().height, 1080U);
  EXPECT_EQ(physical->ImageGeneration() != 0, true);
  EXPECT_EQ(state.wrapCalls, 1);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, RetireDestroysWrapperBeforeOwnedImage)
{
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  auto result = provider.Create(Backend(Identity()), {Identity(), 640, 360});
  ASSERT_TRUE(result.target);

  EXPECT_EQ(provider.Retire(*result.target, Backend(Identity())),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(state.order, (std::vector<char>{'T', 'V', 'I', 'M'}));
  EXPECT_EQ(state.textureDestroyCalls, 1);
  result.target.reset();
  EXPECT_EQ(state.textureDestroyCalls, 1);
  EXPECT_EQ(state.imageDestroyCalls, 1);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, RejectsStaleExecutionContextBeforeNativeCreate)
{
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  auto result = provider.Create(Backend(Identity(8)), {Identity(8), 640, 360});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::STALE_CONTEXT);
  EXPECT_EQ(state.wrapCalls, 0);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, WrapFailureReleasesOwnedImage)
{
  auto api = Api();
  api.wrap = [](pl_gpu, const pl_vulkan_wrap_params*) -> pl_tex { return nullptr; };
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, api);
  auto result = provider.Create(Backend(Identity()), {Identity(), 640, 360});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(state.imageViewDestroyCalls, 1);
  EXPECT_EQ(state.imageDestroyCalls, 1);
  EXPECT_EQ(state.memoryFreeCalls, 1);
}
