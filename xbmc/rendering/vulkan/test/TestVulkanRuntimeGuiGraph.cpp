#include "../VulkanRuntimeGuiGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeGuiGraphTest, RejectsInvalidExtentBeforeNativeCreation)
{
  VulkanRuntimeFoundation foundation;
  VulkanRuntimeGuiGraphInput input{foundation};
  input.targetGeneration = 1;
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeGuiGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeGuiGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
