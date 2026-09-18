#include "rendering/vulkan/VulkanRuntimeFoundation.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeFoundationTest, RejectsMissingWaylandDisplayBeforeNativeCreation)
{
  VulkanRuntimeFoundationInput input;
  input.commandCapacity = 32;

  const auto [status, foundation] = VulkanRuntimeFoundation::Create(input);

  EXPECT_EQ(status, VulkanRuntimeFoundationStatus::INVALID_INPUT);
  EXPECT_EQ(foundation, nullptr);
}
