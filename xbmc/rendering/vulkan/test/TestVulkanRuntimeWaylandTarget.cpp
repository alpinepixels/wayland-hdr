#include "../VulkanRuntimeWaylandTarget.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(TestVulkanRuntimeWaylandTarget, RejectsMissingWaylandHandles)
{
  VulkanRuntimeFoundation foundation;
  VulkanRuntimeWaylandTargetInput input{foundation, nullptr, nullptr, {}, {}, {}, {}, 0, 0,
                                       VK_NULL_HANDLE};

  const auto [status, target] = VulkanRuntimeWaylandTarget::Create(input);

  EXPECT_EQ(status, VulkanRuntimeWaylandTargetStatus::INVALID_INPUT);
  EXPECT_EQ(target, nullptr);
}

TEST(TestVulkanRuntimeWaylandTarget, PreservesDistinctStatusNames)
{
  EXPECT_STREQ(VulkanRuntimeWaylandTargetStatusToString(
                   VulkanRuntimeWaylandTargetStatus::INVALID_INPUT),
               "invalid_input");
  EXPECT_STREQ(VulkanRuntimeWaylandTargetStatusToString(
                   VulkanRuntimeWaylandTargetStatus::SURFACE_FAILED),
               "surface_failed");
  EXPECT_STREQ(VulkanRuntimeWaylandTargetStatusToString(
                   VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED),
               "surface_facts_failed");
}
