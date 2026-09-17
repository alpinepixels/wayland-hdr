#include "rendering/vulkan/VulkanGuiTargetPool.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{9}, 23};
}
}

TEST(VulkanGuiTargetPoolTest, EmptyConstructionHasNoAcquirableSlots)
{
  VulkanCompletionAuthority completion;
  VulkanGuiTargetPool pool({}, completion, Identity(), {1280, 720}, 1);
  EXPECT_EQ(pool.SlotCount(), 0U);
  EXPECT_EQ(pool.PoolGeneration(), 1U);
  EXPECT_EQ(pool.ExecutionContext(), Identity());
}

TEST(VulkanGuiTargetPoolTest, InvalidGenerationDoesNotCreateSlots)
{
  VulkanCompletionAuthority completion;
  VulkanGuiTargetPool pool({}, completion, Identity(), {1280, 720}, 0);
  EXPECT_EQ(pool.SlotCount(), 0U);
}

TEST(VulkanGuiTargetPoolTest, EmptyLeaseHasNoNativeReadAccess)
{
  VulkanGuiCompletedTargetLease lease;
  const auto view = lease.View();
  EXPECT_FALSE(view.IsValid());
  EXPECT_EQ(view.Image(), VK_NULL_HANDLE);
  EXPECT_EQ(view.ImageView(), VK_NULL_HANDLE);
  EXPECT_EQ(view.Format(), VK_FORMAT_UNDEFINED);
  EXPECT_EQ(view.Layout(), VK_IMAGE_LAYOUT_UNDEFINED);
}
