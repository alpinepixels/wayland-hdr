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

TEST(VulkanRuntimeVideoGraphTest, PublishesOnlyImporterCapabilitiesThatExist)
{
  EXPECT_EQ(VulkanRuntimeVideoGraph::ResolveSourceImportCapability(false, false, false),
            KODI::VIDEO::SourceImportCapability::UNSUPPORTED);
  EXPECT_EQ(VulkanRuntimeVideoGraph::ResolveSourceImportCapability(true, false, false),
            KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE);
  EXPECT_EQ(VulkanRuntimeVideoGraph::ResolveSourceImportCapability(false, true, false),
            KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE);
  EXPECT_EQ(VulkanRuntimeVideoGraph::ResolveSourceImportCapability(true, true, false),
            KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE);
  EXPECT_EQ(VulkanRuntimeVideoGraph::ResolveSourceImportCapability(true, true, true),
            KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE);
}
