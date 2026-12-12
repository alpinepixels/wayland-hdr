#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"

#include <algorithm>
#include <array>
#include <utility>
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
  VkFormat requestedImageFormat{VK_FORMAT_UNDEFINED};
  VkFormat wrappedFormat{VK_FORMAT_UNDEFINED};
  bool corruptWrappedFormat{};
  pl_fmt_t wrappedPlFormat{};
  pl_tex_t wrappedTexture{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL GetFormat(VkPhysicalDevice, VkFormat format, VkImageType, VkImageTiling,
                                           VkImageUsageFlags, VkImageCreateFlags,
                                           VkImageFormatProperties* properties)
{
  g_state->requestedImageFormat = format;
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

pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params* params)
{
  ++g_state->wrapCalls;
  g_state->wrappedFormat = params->format;
  auto& format = g_state->wrappedPlFormat;
  format = {};
  format.num_components = 4;
  format.num_planes = 0;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
  std::array<int, 4> sampleOrder{0, 1, 2, 3};
  if (!params)
    return nullptr;
  switch (params->format)
  {
    case VK_FORMAT_R16G16B16A16_SFLOAT:
      format.type = PL_FMT_FLOAT;
      std::fill(std::begin(format.component_depth), std::end(format.component_depth), 16);
      break;
    case VK_FORMAT_R16G16B16A16_UNORM:
      format.type = PL_FMT_UNORM;
      std::fill(std::begin(format.component_depth), std::end(format.component_depth), 16);
      break;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      format.type = PL_FMT_UNORM;
      format.component_depth[0] = 10;
      format.component_depth[1] = 10;
      format.component_depth[2] = 10;
      format.component_depth[3] = 2;
      break;
    case VK_FORMAT_R8G8B8A8_UNORM:
      format.type = PL_FMT_UNORM;
      std::fill(std::begin(format.component_depth), std::end(format.component_depth), 8);
      break;
    case VK_FORMAT_B8G8R8A8_UNORM:
      format.type = PL_FMT_UNORM;
      std::fill(std::begin(format.component_depth), std::end(format.component_depth), 8);
      sampleOrder = {2, 1, 0, 3};
      break;
    default:
      return nullptr;
  }
  if (g_state->corruptWrappedFormat)
    format.component_depth[0] = 16;
  std::copy(sampleOrder.begin(), sampleOrder.end(), std::begin(format.sample_order));
  g_state->wrappedTexture = {};
  g_state->wrappedTexture.params.w = params->width;
  g_state->wrappedTexture.params.h = params->height;
  g_state->wrappedTexture.params.format = &format;
  g_state->wrappedTexture.params.renderable = true;
  g_state->wrappedTexture.params.sampleable = true;
  return &g_state->wrappedTexture;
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
  const LibplaceboRenderTargetRequest request{
      Identity(), 1920, 1080, LibplaceboRenderTargetFormat::FLOAT_RGBA_16};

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
  EXPECT_EQ(result.target->Descriptor().format, LibplaceboRenderTargetFormat::FLOAT_RGBA_16);
  EXPECT_EQ(state.requestedImageFormat, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(state.wrappedFormat, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(state.wrapCalls, 1);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, RealizesTheExactRequestedStorageFormat)
{
  const std::vector<std::pair<LibplaceboRenderTargetFormat, VkFormat>> formats{
      {LibplaceboRenderTargetFormat::FLOAT_RGBA_16, VK_FORMAT_R16G16B16A16_SFLOAT},
      {LibplaceboRenderTargetFormat::UNORM_RGBA_16, VK_FORMAT_R16G16B16A16_UNORM},
      {LibplaceboRenderTargetFormat::UNORM_A2B10G10R10,
       VK_FORMAT_A2B10G10R10_UNORM_PACK32},
      {LibplaceboRenderTargetFormat::UNORM_RGBA_8, VK_FORMAT_R8G8B8A8_UNORM},
      {LibplaceboRenderTargetFormat::UNORM_BGRA_8, VK_FORMAT_B8G8R8A8_UNORM},
  };
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  const auto backend = Backend(Identity());

  for (const auto [requested, vkFormat] : formats)
  {
    auto result = provider.Create(backend, {Identity(), 640, 360, requested});
    ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_TRUE(result.target);
    EXPECT_EQ(result.target->Descriptor().format, requested);
    const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*result.target);
    ASSERT_NE(physical, nullptr);
    EXPECT_EQ(physical->Format(), vkFormat);
    EXPECT_EQ(state.requestedImageFormat, vkFormat);
    EXPECT_EQ(state.wrappedFormat, vkFormat);
    ASSERT_EQ(provider.Retire(*result.target, backend), LibplaceboRenderTargetStatus::SUCCESS);
  }
  EXPECT_EQ(state.wrapCalls, static_cast<int>(formats.size()));
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, MissingStorageFormatFailsBeforeNativeAllocation)
{
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  const auto result = provider.Create(Backend(Identity()), {Identity(), 640, 360});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::INVALID_STATE);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(state.wrapCalls, 0);
  EXPECT_EQ(state.imageDestroyCalls, 0);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest,
       RejectsLibplaceboFormatMappingThatDoesNotMatchTheRequestedVulkanFormat)
{
  auto api = Api();
  state.corruptWrappedFormat = true;
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, api);
  const auto result = provider.Create(
      Backend(Identity()),
      {Identity(), 640, 360, LibplaceboRenderTargetFormat::UNORM_RGBA_8});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::UNSUPPORTED);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(state.wrapCalls, 1);
  EXPECT_EQ(state.textureDestroyCalls, 1);
  EXPECT_EQ(state.imageViewDestroyCalls, 1);
  EXPECT_EQ(state.imageDestroyCalls, 1);
  EXPECT_EQ(state.memoryFreeCalls, 1);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, RetireDestroysWrapperBeforeOwnedImage)
{
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, Api());
  auto result = provider.Create(
      Backend(Identity()), {Identity(), 640, 360, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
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
  auto result = provider.Create(Backend(Identity(8)),
                                {Identity(8), 640, 360,
                                 LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::STALE_CONTEXT);
  EXPECT_EQ(state.wrapCalls, 0);
}

TEST_F(VulkanLibplaceboRenderTargetProviderTest, WrapFailureReleasesOwnedImage)
{
  auto api = Api();
  api.wrap = [](pl_gpu, const pl_vulkan_wrap_params*) -> pl_tex { return nullptr; };
  auto device = DeviceFor(Identity());
  CVulkanLibplaceboRenderTargetProvider provider(*device, api);
  auto result = provider.Create(
      Backend(Identity()), {Identity(), 640, 360, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(state.imageViewDestroyCalls, 1);
  EXPECT_EQ(state.imageDestroyCalls, 1);
  EXPECT_EQ(state.memoryFreeCalls, 1);
}
