#include "rendering/vulkan/VulkanOwnedImage.h"

#include <memory>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x11);
const VkDevice Device = reinterpret_cast<VkDevice>(0x21);
const VkImage Image = reinterpret_cast<VkImage>(0x31);
const VkDeviceMemory Memory = reinterpret_cast<VkDeviceMemory>(0x41);
const VkImageView View = reinterpret_cast<VkImageView>(0x51);

GraphicsExecutionContextIdentity Identity(uint64_t generation = 19)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

struct State
{
  VkFormat expectedFormat{VK_FORMAT_R8G8B8A8_UNORM};
  VkImageUsageFlags expectedUsage{VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
  VkImageFormatProperties formatProperties{{1280, 720, 1}, 4, 4, VK_SAMPLE_COUNT_1_BIT, 0};
  VkMemoryRequirements requirements{4096, 256, 0x3};
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  VkImageCreateInfo imageInfo{};
  VkMemoryAllocateInfo allocationInfo{};
  VkImageViewCreateInfo viewInfo{};
  VkResult formatResult{VK_SUCCESS};
  VkResult createImageResult{VK_SUCCESS};
  VkResult allocateResult{VK_SUCCESS};
  VkResult bindResult{VK_SUCCESS};
  VkResult viewResult{VK_SUCCESS};
  int formatCalls{};
  int createImageCalls{};
  int destroyImageCalls{};
  int requirementsCalls{};
  int memoryPropertiesCalls{};
  int allocateCalls{};
  int freeCalls{};
  int bindCalls{};
  int createViewCalls{};
  int destroyViewCalls{};
  uint32_t boundMemoryType{};
  VkDeviceSize boundAllocationSize{};
};

State* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL GetFormatProperties(VkPhysicalDevice, VkFormat format,
                                                     VkImageType type, VkImageTiling tiling,
                                                     VkImageUsageFlags usage, VkImageCreateFlags flags,
                                                     VkImageFormatProperties* properties)
{
  ++g_state->formatCalls;
  EXPECT_EQ(format, g_state->expectedFormat);
  EXPECT_EQ(type, VK_IMAGE_TYPE_2D);
  EXPECT_EQ(tiling, VK_IMAGE_TILING_OPTIMAL);
  EXPECT_EQ(usage, g_state->expectedUsage);
  EXPECT_EQ(flags, 0U);
  *properties = g_state->formatProperties;
  return g_state->formatResult;
}
VKAPI_ATTR void VKAPI_CALL GetMemoryProperties(VkPhysicalDevice,
                                                 VkPhysicalDeviceMemoryProperties* properties)
{
  ++g_state->memoryPropertiesCalls; *properties = g_state->memoryProperties;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo* info,
                                            const VkAllocationCallbacks*, VkImage* image)
{
  ++g_state->createImageCalls; g_state->imageInfo = *info; *image = Image; return g_state->createImageResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*)
{
  ++g_state->destroyImageCalls;
}
VKAPI_ATTR void VKAPI_CALL GetRequirements(VkDevice, VkImage, VkMemoryRequirements* requirements)
{
  ++g_state->requirementsCalls; *requirements = g_state->requirements;
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice, const VkMemoryAllocateInfo* info,
                                                const VkAllocationCallbacks*, VkDeviceMemory* memory)
{
  ++g_state->allocateCalls; g_state->allocationInfo = *info; *memory = Memory; return g_state->allocateResult;
}
VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*)
{
  ++g_state->freeCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL BindMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize offset)
{
  ++g_state->bindCalls; EXPECT_EQ(offset, 0U); return g_state->bindResult;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo* info,
                                           const VkAllocationCallbacks*, VkImageView* view)
{
  ++g_state->createViewCalls; g_state->viewInfo = *info; *view = View; return g_state->viewResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*)
{
  ++g_state->destroyViewCalls;
}

VulkanOwnedImageNativeApi Api()
{
  return {GetFormatProperties, GetMemoryProperties, CreateImage, DestroyImage, GetRequirements,
          AllocateMemory, FreeMemory, BindMemory, CreateView, DestroyView};
}

VulkanOwnedImageRequest Request(GraphicsExecutionContextIdentity identity = Identity(),
                                VkExtent2D extent = {640, 360},
                                VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
                                VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
{
  return {identity, format, extent, usage};
}
} // namespace

class VulkanOwnedImageTest : public testing::Test
{
protected:
  State state;
  void SetUp() override
  {
    state.memoryProperties.memoryTypeCount = 3;
    state.memoryProperties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    state.memoryProperties.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    state.memoryProperties.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    g_state = &state;
  }
  void TearDown() override { g_state = nullptr; }
};

TEST_F(VulkanOwnedImageTest, ValidRequestPublishesExactResource)
{
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_EQ(result.status, VulkanOwnedImageCreateStatus::SUCCESS);
  ASSERT_TRUE(result.image);
  EXPECT_TRUE(result.image->IsValid());
  EXPECT_EQ(result.image->ExecutionContext(), Identity());
  EXPECT_EQ(result.image->Format(), VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(result.image->Extent().width, 640U);
  EXPECT_EQ(result.image->Extent().height, 360U);
  EXPECT_EQ(result.image->Usage(), Request().usage);
  EXPECT_EQ(result.image->Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(result.image->Image(), Image);
  EXPECT_EQ(result.image->Memory(), Memory);
  EXPECT_EQ(result.image->View(), View);
  EXPECT_NE(result.image->Generation(), 0U);
  EXPECT_EQ(state.allocationInfo.memoryTypeIndex, 1U);
  EXPECT_EQ(state.allocationInfo.allocationSize, 4096U);
  EXPECT_EQ(result.image->AllocationBytes(), 4096U);
}

TEST_F(VulkanOwnedImageTest, ExactNativeCreateParameters)
{
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_TRUE(result.image);
  EXPECT_EQ(state.imageInfo.imageType, VK_IMAGE_TYPE_2D);
  EXPECT_EQ(state.imageInfo.tiling, VK_IMAGE_TILING_OPTIMAL);
  EXPECT_EQ(state.imageInfo.mipLevels, 1U);
  EXPECT_EQ(state.imageInfo.arrayLayers, 1U);
  EXPECT_EQ(state.imageInfo.samples, VK_SAMPLE_COUNT_1_BIT);
  EXPECT_EQ(state.imageInfo.sharingMode, VK_SHARING_MODE_EXCLUSIVE);
  EXPECT_EQ(state.imageInfo.initialLayout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(state.viewInfo.image, Image);
  EXPECT_EQ(state.viewInfo.viewType, VK_IMAGE_VIEW_TYPE_2D);
  EXPECT_EQ(state.viewInfo.format, VK_FORMAT_R8G8B8A8_UNORM);
  EXPECT_EQ(state.viewInfo.subresourceRange.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
  EXPECT_EQ(state.viewInfo.subresourceRange.levelCount, 1U);
  EXPECT_EQ(state.viewInfo.subresourceRange.layerCount, 1U);
}

TEST_F(VulkanOwnedImageTest, BothPackedTenBitFormatsCreateColorTransferSourceImagesAndViews)
{
  constexpr VkImageUsageFlags outputUsage =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  for (const auto format : {VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                            VK_FORMAT_A2R10G10B10_UNORM_PACK32})
  {
    state.expectedFormat = format;
    state.expectedUsage = outputUsage;
    auto result = CreateVulkanOwnedImage(Api(), Physical, Device,
                                        Request(Identity(), {640, 360}, format, outputUsage));
    ASSERT_EQ(result.status, VulkanOwnedImageCreateStatus::SUCCESS);
    ASSERT_TRUE(result.image);
    EXPECT_EQ(result.image->Format(), format);
    EXPECT_EQ(result.image->Usage(), outputUsage);
    EXPECT_EQ(state.imageInfo.format, format);
    EXPECT_EQ(state.imageInfo.usage, outputUsage);
    EXPECT_EQ(state.viewInfo.format, format);
    EXPECT_EQ(state.viewInfo.components.r, VK_COMPONENT_SWIZZLE_IDENTITY);
    EXPECT_EQ(state.viewInfo.components.g, VK_COMPONENT_SWIZZLE_IDENTITY);
    EXPECT_EQ(state.viewInfo.components.b, VK_COMPONENT_SWIZZLE_IDENTITY);
    EXPECT_EQ(state.viewInfo.components.a, VK_COMPONENT_SWIZZLE_IDENTITY);
  }
}

TEST_F(VulkanOwnedImageTest, PackedTenBitImageCapabilityFailureRejectsBeforeCreation)
{
  state.expectedFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
  state.expectedUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  state.formatResult = VK_ERROR_FORMAT_NOT_SUPPORTED;
  auto result = CreateVulkanOwnedImage(
      Api(), Physical, Device,
      Request(Identity(), {640, 360}, state.expectedFormat, state.expectedUsage));
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::FORMAT_NOT_SUPPORTED);
  EXPECT_FALSE(result.image);
  EXPECT_EQ(state.createImageCalls, 0);
}

TEST_F(VulkanOwnedImageTest, DeviceLocalSelectionIsLowestCompatible)
{
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_TRUE(result.image);
  EXPECT_EQ(state.allocationInfo.memoryTypeIndex, 1U);
}

TEST_F(VulkanOwnedImageTest, NonDeviceLocalFallbackAndMemoryBitsAreHonored)
{
  state.requirements.memoryTypeBits = 0x1;
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_TRUE(result.image);
  EXPECT_EQ(state.allocationInfo.memoryTypeIndex, 0U);
}

TEST_F(VulkanOwnedImageTest, InvalidRequestRejectedBeforeNativeCalls)
{
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request(Identity(0), {0, 360}));
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::INVALID_REQUEST);
  EXPECT_EQ(state.formatCalls, 0); EXPECT_EQ(state.createImageCalls, 0);
}

TEST_F(VulkanOwnedImageTest, FormatUnsupportedBeforeImageCreation)
{
  state.formatResult = VK_ERROR_FORMAT_NOT_SUPPORTED;
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::FORMAT_NOT_SUPPORTED);
  EXPECT_EQ(state.createImageCalls, 0);
}

TEST_F(VulkanOwnedImageTest, ExtentAndSampleLimitsRejectBeforeImageCreation)
{
  state.formatProperties.maxExtent = {320, 240, 1};
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::EXTENT_NOT_SUPPORTED);
  EXPECT_EQ(state.createImageCalls, 0);
  state.formatProperties.maxExtent = {1280, 720, 1};
  state.formatProperties.sampleCounts = VK_SAMPLE_COUNT_2_BIT;
  result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::SAMPLE_COUNT_NOT_SUPPORTED);
  EXPECT_EQ(state.createImageCalls, 0);
}

TEST_F(VulkanOwnedImageTest, RollbackAtEachNativeFailure)
{
  state.createImageResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::IMAGE_CREATION_FAILED);
  EXPECT_EQ(state.destroyImageCalls, 0);
  state = {}; state.memoryProperties.memoryTypeCount = 1;
  state.memoryProperties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  state.requirements.memoryTypeBits = 0;
  result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::INVALID_MEMORY_REQUIREMENTS);
  EXPECT_EQ(state.destroyImageCalls, 1);
}

TEST_F(VulkanOwnedImageTest, AllocationBindAndViewFailuresRollbackInReverseOrder)
{
  state.allocateResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  auto result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::MEMORY_ALLOCATION_FAILED);
  EXPECT_EQ(state.destroyImageCalls, 1); EXPECT_EQ(state.freeCalls, 0);
  state.allocateResult = VK_SUCCESS; state.bindResult = VK_ERROR_DEVICE_LOST;
  result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::MEMORY_BIND_FAILED);
  EXPECT_EQ(state.freeCalls, 1); EXPECT_EQ(state.destroyImageCalls, 2);
  state.bindResult = VK_SUCCESS; state.viewResult = VK_ERROR_INITIALIZATION_FAILED;
  result = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  EXPECT_EQ(result.status, VulkanOwnedImageCreateStatus::IMAGE_VIEW_CREATION_FAILED);
  EXPECT_EQ(state.freeCalls, 2); EXPECT_EQ(state.destroyImageCalls, 3);
}

TEST_F(VulkanOwnedImageTest, DestructionOrderAndMovePreserveGeneration)
{
  auto first = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_TRUE(first.image);
  const auto generation = first.image->Generation();
  {
    VulkanOwnedImage moved(std::move(*first.image));
    EXPECT_EQ(moved.Generation(), generation);
    EXPECT_FALSE(first.image->IsValid());
    first.image.reset();
  }
  EXPECT_EQ(state.destroyViewCalls, 1);
  EXPECT_EQ(state.destroyImageCalls, 1);
  EXPECT_EQ(state.freeCalls, 1);
}

TEST_F(VulkanOwnedImageTest, RecreatedImageGetsFreshGeneration)
{
  auto first = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  auto second = CreateVulkanOwnedImage(Api(), Physical, Device, Request());
  ASSERT_TRUE(first.image); ASSERT_TRUE(second.image);
  EXPECT_NE(first.image->Generation(), second.image->Generation());
}
