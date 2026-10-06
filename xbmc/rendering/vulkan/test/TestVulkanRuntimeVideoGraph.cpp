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

TEST(VulkanRuntimeVideoGraphTest, VulkanCarrierWinsOverHardwareLayout)
{
  using KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
  const auto route = KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
      KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES, true);
  ASSERT_TRUE(route);
  EXPECT_EQ(*route, LibplaceboFrameImporterKind::VULKAN_FRAME);
  EXPECT_NE(*route, LibplaceboFrameImporterKind::VAAPI);
}

TEST(VulkanRuntimeVideoGraphTest, OrdinaryVaapiAndSoftwareKeepTheirRoutes)
{
  using KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
  EXPECT_EQ(KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
                KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES, false),
            LibplaceboFrameImporterKind::VAAPI);
  EXPECT_EQ(KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
                KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES, false),
            LibplaceboFrameImporterKind::SOFTWARE);
  EXPECT_FALSE(KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
      KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE, false));
}

TEST(VulkanRuntimeVideoGraphTest, VulkanRouteFailsClosedWithoutNativeRuntime)
{
  using KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
  EXPECT_FALSE(VulkanRuntimeVideoGraph::IsImportRouteRuntimeEligible(
      LibplaceboFrameImporterKind::VULKAN_FRAME, false));
  EXPECT_TRUE(VulkanRuntimeVideoGraph::IsImportRouteRuntimeEligible(
      LibplaceboFrameImporterKind::VULKAN_FRAME, true));
  EXPECT_TRUE(VulkanRuntimeVideoGraph::IsImportRouteRuntimeEligible(
      LibplaceboFrameImporterKind::VAAPI, false));
  EXPECT_TRUE(VulkanRuntimeVideoGraph::IsImportRouteRuntimeEligible(
      LibplaceboFrameImporterKind::SOFTWARE, false));
  EXPECT_FALSE(VulkanRuntimeVideoGraph::IsImportRouteRuntimeEligible(std::nullopt, true));
}
