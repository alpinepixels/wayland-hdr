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

TEST(VulkanRuntimeBundleTest, ReportsInvalidStateBeforeRealization)
{
  VulkanRuntimeBundle bundle;
  VulkanRuntimeBundle::OutputRealizationInput input;
  const auto result = bundle.RealizeOutput(input);
  EXPECT_EQ(result.status, VulkanRuntimeOutputRealizationStatus::INVALID_STATE);
  EXPECT_FALSE(result.Succeeded());
}

TEST(VulkanRuntimeBundleTest, NamesRealizationStatuses)
{
  EXPECT_STREQ(VulkanRuntimeOutputRealizationStatusToString(
                   VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE),
               "TARGET_PREPARATION_UNAVAILABLE");
  EXPECT_STREQ(VulkanRuntimeOutputRealizationStatusToString(
                   VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED),
               "PRESENTATION_GRAPH_FAILED");
}

TEST(VulkanRuntimeBundleTest, NewWorkGateClosesBeforeQuiescentRetirement)
{
  VulkanRuntimeBundle bundle;
  EXPECT_FALSE(bundle.CanAcceptNewWork());
  EXPECT_FALSE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.ProgressQuiesce());
  EXPECT_FALSE(bundle.IsQuiescent());

  ASSERT_TRUE(bundle.MarkReady({}));
  ASSERT_TRUE(bundle.Activate());
  EXPECT_TRUE(bundle.CanAcceptNewWork());
  ASSERT_TRUE(bundle.BeginQuiesce());
  EXPECT_FALSE(bundle.CanAcceptNewWork());
  EXPECT_TRUE(bundle.IsQuiescent());
  EXPECT_TRUE(bundle.ObserveOutstandingOwnership().Empty());
}
