#include "../VulkanRuntimePresentationGraph.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimePresentationGraphTest, RejectsInvalidDeviceBeforeCoordinatorCreation)
{
  VulkanRuntimeFoundation foundation;
  auto* wayland = static_cast<VulkanRuntimeWaylandTarget*>(nullptr);
  auto* output = static_cast<VulkanRuntimeSdrOutputGraph*>(nullptr);
  VulkanRuntimePresentationGraphInput input{foundation, *wayland, *output, {UINT32_MAX, 0}};

  const auto [status, graph] = VulkanRuntimePresentationGraph::Create(input);

  EXPECT_EQ(status, VulkanRuntimePresentationGraphStatus::INVALID_INPUT);
  EXPECT_EQ(graph, nullptr);
}
