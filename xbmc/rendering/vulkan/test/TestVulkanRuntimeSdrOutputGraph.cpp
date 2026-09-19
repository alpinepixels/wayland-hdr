#include "../VulkanRuntimeSdrOutputGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeSdrOutputGraphTest, RejectsInvalidRealizationBeforeNativeCreation)
{
  VulkanRuntimeFoundation foundation;
  auto* composition = static_cast<VulkanRuntimeCompositionGraph*>(nullptr);
  VulkanRuntimeSdrOutputGraphInput input{foundation, *composition, {}, {}, 0};
  input.extent = {1, 1};
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeSdrOutputGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
