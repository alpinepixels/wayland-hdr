#include "VulkanNativeRuntimeTestSupport.h"
#include "../VulkanRuntimePresentationGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimePresentationGraphTest, RejectsInvalidDeviceBeforeCoordinatorCreation)
{
  TEST::NativeGraphState state;
  auto validRuntime = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(validRuntime.Succeeded());
  ASSERT_NE(validRuntime.bundle, nullptr);
  ASSERT_NE(validRuntime.bundle->WaylandTarget(), nullptr);
  ASSERT_NE(validRuntime.bundle->OutputGraph(), nullptr);

  VulkanRuntimeFoundation foundation;
  VulkanRuntimePresentationGraphInput input{foundation, *validRuntime.bundle->WaylandTarget(),
                                            *validRuntime.bundle->OutputGraph()};

  const auto [status, graph] = VulkanRuntimePresentationGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimePresentationGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
