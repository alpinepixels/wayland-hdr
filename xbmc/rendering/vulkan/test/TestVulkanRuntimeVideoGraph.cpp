#include "../VulkanRuntimeVideoGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeVideoGraphTest, RejectsInvalidFoundationBeforeProducerCreation)
{
  VulkanRuntimeFoundation foundation;
  VulkanRuntimeVideoGraphInput input{foundation, {}};

  const auto [status, graph] = VulkanRuntimeVideoGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimeVideoGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
