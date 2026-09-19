#include "../VulkanRuntimeCompositionGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeCompositionGraphTest, RejectsInvalidExtentBeforeNativeCreation)
{
  VulkanRuntimeFoundation foundation;
  VulkanRuntimeCompositionGraphInput input{foundation};
  input.poolGeneration = 1;

  const auto [status, graph] = VulkanRuntimeCompositionGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeCompositionGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
