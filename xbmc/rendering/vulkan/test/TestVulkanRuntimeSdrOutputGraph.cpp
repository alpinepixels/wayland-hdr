#include "VulkanNativeRuntimeTestSupport.h"
#include "../VulkanRuntimeSdrOutputGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeSdrOutputGraphTest, RejectsInvalidRealizationBeforeNativeCreation)
{
  TEST::NativeGraphState state;
  auto validRuntime = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(validRuntime.Succeeded());
  ASSERT_NE(validRuntime.bundle, nullptr);
  ASSERT_NE(validRuntime.bundle->CompositionGraph(), nullptr);

  VulkanRuntimeFoundation foundation;
  VulkanRuntimeSdrOutputGraphInput input{foundation, *validRuntime.bundle->CompositionGraph(),
                                         {}, {}, 0};
  input.extent = {1, 1};
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeSdrOutputGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
