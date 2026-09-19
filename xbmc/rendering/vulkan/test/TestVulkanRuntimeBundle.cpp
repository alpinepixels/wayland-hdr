#include "../VulkanRuntimeBundle.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(VulkanRuntimeBundleTest, RejectsPartialNativeGraph)
{
  VulkanRuntimeBundle::NativeGraphSet graph;
  const auto [status, bundle] = VulkanRuntimeBundle::CreateNative(std::move(graph));
  EXPECT_EQ(status, VulkanRuntimeBundle::NativeCreateStatus::INVALID_GRAPH);
  EXPECT_EQ(bundle, nullptr);
}
