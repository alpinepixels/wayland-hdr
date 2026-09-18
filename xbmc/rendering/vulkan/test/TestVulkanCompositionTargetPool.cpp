#include "rendering/vulkan/VulkanCompositionTargetPool.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
GraphicsExecutionContextIdentity Identity()
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, 19};
}
}

TEST(VulkanCompositionTargetPoolTest, InvalidPoolHasNoAcquirableTarget)
{
  VulkanQueueAuthority queues(Identity(), {{{{2, 0}, reinterpret_cast<VkQueue>(0x41)}}});
  VulkanCompletionAuthority completion(reinterpret_cast<VkDevice>(0x21), queues, Identity(), {2, 0});
  VulkanCompositionTargetPool pool({}, completion, Identity(), {1280, 720},
                                   VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCompositionTargetLease lease;
  EXPECT_EQ(pool.Acquire(lease), VulkanCompositionTargetPoolStatus::NO_SLOT_AVAILABLE);
  EXPECT_FALSE(lease.IsValid());
}

TEST(VulkanCompositionTargetPoolTest, WorkingModesAreExplicit)
{
  VulkanQueueAuthority queues(Identity(), {{{{2, 0}, reinterpret_cast<VkQueue>(0x41)}}});
  VulkanCompletionAuthority completion(reinterpret_cast<VkDevice>(0x21), queues, Identity(), {2, 0});
  VulkanCompositionTargetPool sdr({}, completion, Identity(), {1280, 720},
                                  VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCompositionTargetPool hdr({}, completion, Identity(), {1280, 720},
                                  VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, 2);
  EXPECT_EQ(sdr.Mode(), VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
  EXPECT_EQ(hdr.Mode(), VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  EXPECT_EQ(sdr.Extent().width, 1280U);
  EXPECT_EQ(hdr.Extent().height, 720U);
}
