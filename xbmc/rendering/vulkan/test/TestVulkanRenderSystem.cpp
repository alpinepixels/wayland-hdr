#include "VulkanGuiTextureTestRenderSystem.h"

#include "rendering/vulkan/CRenderSystemVulkan.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::RENDERING::VULKAN::TEST;

namespace
{
VulkanRuntimeCapabilities Capabilities()
{
  VulkanRuntimeCapabilities result;
  result.vendor = "test-vendor";
  result.renderer = "test-renderer";
  result.version = "1.3-test";
  result.versionMajor = 1;
  result.versionMinor = 3;
  result.maxTextureSize = 8192;
  return result;
}
} // namespace

TEST(CRenderSystemVulkanTest, RequiresAnAdmittedRuntimeBundle)
{
  ScopedVulkanGuiTextureTestServices services;
  CRenderSystemVulkan renderSystem;
  EXPECT_FALSE(renderSystem.InitRenderSystem());
  EXPECT_FALSE(renderSystem.BeginRender());
}

TEST(CRenderSystemVulkanTest, InitializesFromOneReadyBundleAndReportsCapabilities)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  ASSERT_TRUE(bundle.MarkReady(Capabilities()));
  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  EXPECT_TRUE(bundle.IsActive());
  EXPECT_EQ(renderSystem.GetRenderVendor(), "test-vendor");
  EXPECT_EQ(renderSystem.GetRenderRenderer(), "test-renderer");
  EXPECT_EQ(renderSystem.GetRenderVersionString(), "1.3-test");
  EXPECT_EQ(renderSystem.GetMaxTextureSize(), 8192U);
}

TEST(CRenderSystemVulkanTest, CapturesAndRestoresStateWithoutSubmission)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  ASSERT_TRUE(bundle.MarkReady(Capabilities()));
  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());

  renderSystem.SetViewPort({1.0f, 2.0f, 300.0f, 400.0f});
  renderSystem.SetScissors({4.0f, 5.0f, 200.0f, 250.0f});
  renderSystem.SetCameraPosition({7.0f, 8.0f}, 1920, 1080, 0.25f);
  renderSystem.CaptureStateBlock();
  renderSystem.SetViewPort({0.0f, 0.0f, 10.0f, 10.0f});
  renderSystem.ResetScissors();
  renderSystem.ApplyStateBlock();

  CRect viewport;
  renderSystem.GetViewPort(viewport);
  EXPECT_EQ(viewport.x1, 1.0f);
  EXPECT_EQ(viewport.y1, 2.0f);
  EXPECT_EQ(viewport.x2, 300.0f);
  EXPECT_EQ(viewport.y2, 400.0f);
  EXPECT_EQ(renderSystem.RenderState().camera, CPoint(7.0f, 8.0f));
  EXPECT_EQ(renderSystem.RenderState().screenWidth, 1920);
  EXPECT_EQ(renderSystem.RenderState().screenHeight, 1080);
  EXPECT_FLOAT_EQ(renderSystem.RenderState().stereoFactor, 0.25f);
}

TEST(CRenderSystemVulkanTest, FrameLifecycleIsNonblockingAndResetAdvancesGeneration)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle bundle;
  ASSERT_TRUE(bundle.MarkReady(Capabilities()));
  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(bundle));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(renderSystem.BeginRender());
  EXPECT_TRUE(renderSystem.IsFrameOpen());
  ASSERT_TRUE(renderSystem.ClearBuffers(0xff000000));
  ASSERT_TRUE(renderSystem.EndRender());
  EXPECT_FALSE(renderSystem.IsFrameOpen());
  renderSystem.PresentRender(true, false);
  const auto oldGeneration = bundle.Generation();
  ASSERT_TRUE(renderSystem.ResetRenderSystem(1280, 720));
  EXPECT_GT(bundle.Generation(), oldGeneration);
  ASSERT_TRUE(renderSystem.DestroyRenderSystem());
  EXPECT_TRUE(renderSystem.DestroyRenderSystem());
}

TEST(CRenderSystemVulkanTest, ReportsOnlySupportedInitialCapabilities)
{
  ScopedVulkanGuiTextureTestServices services;
  CRenderSystemVulkan renderSystem;
  EXPECT_FALSE(renderSystem.IsExtSupported("GL_ARB_texture_non_power_of_two"));
  EXPECT_TRUE(renderSystem.SupportsNPOT(false));
  EXPECT_FALSE(renderSystem.SupportsNPOT(true));
  EXPECT_TRUE(renderSystem.SupportsStereo(RenderStereoMode::OFF));
  EXPECT_TRUE(renderSystem.SupportsStereo(RenderStereoMode::MONO));
  EXPECT_FALSE(renderSystem.SupportsStereo(RenderStereoMode::CHECKERBOARD));
}
