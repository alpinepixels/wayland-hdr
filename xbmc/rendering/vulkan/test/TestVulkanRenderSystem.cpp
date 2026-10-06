#include "VulkanGuiTextureTestRenderSystem.h"

#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "utils/TransformMatrix.h"

#include <algorithm>
#include <array>
#include <gtest/gtest.h>
#include <utility>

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

CRect ProjectBounds(CRenderSystemVulkan& renderSystem, const CRect& rect)
{
  std::array<CPoint, 4> corners{{{rect.x1, rect.y1}, {rect.x2, rect.y1},
                                 {rect.x2, rect.y2}, {rect.x1, rect.y2}}};
  for (auto& corner : corners)
  {
    float z{};
    renderSystem.Project(corner.x, corner.y, z);
  }
  return {std::min({corners[0].x, corners[1].x, corners[2].x, corners[3].x}),
          std::min({corners[0].y, corners[1].y, corners[2].y, corners[3].y}),
          std::max({corners[0].x, corners[1].x, corners[2].x, corners[3].x}),
          std::max({corners[0].y, corners[1].y, corners[2].y, corners[3].y})};
}

CRect TransformBounds(const TransformMatrix& transform, const CRect& rect)
{
  std::array<CPoint, 4> corners{{{rect.x1, rect.y1}, {rect.x2, rect.y1},
                                 {rect.x2, rect.y2}, {rect.x1, rect.y2}}};
  for (auto& corner : corners)
  {
    float z{};
    transform.TransformPosition(corner.x, corner.y, z);
  }
  return {std::min({corners[0].x, corners[1].x, corners[2].x, corners[3].x}),
          std::min({corners[0].y, corners[1].y, corners[2].y, corners[3].y}),
          std::max({corners[0].x, corners[1].x, corners[2].x, corners[3].x}),
          std::max({corners[0].y, corners[1].y, corners[2].y, corners[3].y})};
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
  EXPECT_EQ(renderSystem.GetRenderBackend(), RenderBackend::VULKAN);
  EXPECT_TRUE(bundle.IsActive());
  EXPECT_EQ(renderSystem.GetRenderVendor(), "test-vendor");
  EXPECT_EQ(renderSystem.GetRenderRenderer(), "test-renderer");
  EXPECT_EQ(renderSystem.GetRenderVersionString(), "1.3-test");
  EXPECT_EQ(renderSystem.GetMaxTextureSize(), 8192U);
}

TEST(CRenderSystemVulkanTest, PreparedHostActivationIsInvisibleAndCancellationPreservesPredecessor)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle predecessor;
  VulkanRuntimeBundle candidate;
  ASSERT_TRUE(predecessor.MarkReady(Capabilities()));
  ASSERT_TRUE(candidate.MarkReady(Capabilities()));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(predecessor));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(predecessor.BeginQuiesce());
  ASSERT_TRUE(predecessor.ProgressQuiesce());

  const auto ticket = renderSystem.PrepareHostActivation(candidate);
  ASSERT_TRUE(ticket);
  EXPECT_EQ(renderSystem.RuntimeBundle(), &predecessor);
  EXPECT_TRUE(predecessor.IsQuiescent());
  EXPECT_EQ(candidate.State(), VulkanRuntimeState::READY);
  EXPECT_FALSE(candidate.IsActive());

  renderSystem.CancelHostActivation(*ticket);
  EXPECT_EQ(renderSystem.RuntimeBundle(), &predecessor);
  EXPECT_TRUE(predecessor.IsQuiescent());
  EXPECT_EQ(candidate.State(), VulkanRuntimeState::READY);
  EXPECT_FALSE(candidate.IsActive());
}

TEST(CRenderSystemVulkanTest, PreparedHostCommitPublishesCandidateAndRetainsPredecessor)
{
  ScopedVulkanGuiTextureTestServices services;
  VulkanRuntimeBundle predecessor;
  VulkanRuntimeBundle candidate;
  ASSERT_TRUE(predecessor.MarkReady(Capabilities()));
  ASSERT_TRUE(candidate.MarkReady(Capabilities()));

  CRenderSystemVulkan renderSystem;
  ASSERT_TRUE(renderSystem.AttachRuntimeBundle(predecessor));
  ASSERT_TRUE(renderSystem.InitRenderSystem());
  ASSERT_TRUE(predecessor.BeginQuiesce());
  ASSERT_TRUE(predecessor.ProgressQuiesce());

  const auto ticket = renderSystem.PrepareHostActivation(candidate);
  ASSERT_TRUE(ticket);
  EXPECT_EQ(renderSystem.RuntimeBundle(), &predecessor);
  renderSystem.CommitHostActivation(*ticket);

  EXPECT_EQ(renderSystem.RuntimeBundle(), &candidate);
  EXPECT_TRUE(candidate.IsActive());
  EXPECT_TRUE(predecessor.IsQuiescent());
  EXPECT_EQ(renderSystem.GetRenderVendor(), "test-vendor");
  EXPECT_EQ(renderSystem.GetRenderRenderer(), "test-renderer");
  EXPECT_EQ(renderSystem.GetRenderVersionString(), "1.3-test");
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

TEST(CRenderSystemVulkanTest, LeftAndRightGuiRegionsProjectIntoPixelSpaceScissors)
{
  CRenderSystemVulkan renderSystem;
  renderSystem.SetCameraPosition({1920.0F, 1080.0F}, 3840, 2160);
  const CRect screenScissor{0.0F, 0.0F, 3840.0F, 2160.0F};

  const CRect leftSidebar = ProjectBounds(renderSystem, {0.0F, 240.0F, 462.0F, 1090.0F});
  EXPECT_EQ(leftSidebar, CRect(0.0F, 240.0F, 462.0F, 1090.0F));
  EXPECT_TRUE(leftSidebar.Intersects(screenScissor));

  const CRect rightUtility = ProjectBounds(renderSystem, {3378.0F, 240.0F, 3840.0F, 1090.0F});
  EXPECT_EQ(rightUtility, CRect(3378.0F, 240.0F, 3840.0F, 1090.0F));
  EXPECT_TRUE(rightUtility.Intersects(screenScissor));
}

TEST(CRenderSystemVulkanTest, NestedListOriginsAndAnimatedTranslationsRemainCullVisible)
{
  CRenderSystemVulkan renderSystem;
  renderSystem.SetCameraPosition({1920.0F, 1080.0F}, 3840, 2160);
  const CRect screenScissor{0.0F, 0.0F, 3840.0F, 2160.0F};

  // Model the accumulated GUI transform used by a parent group, fixedlist,
  // item origin, and a directional animation. The children are an image and
  // label in the item's local coordinates.
  const auto nestedTransform = [](float parentX, float parentY, float listX, float listY,
                                  float itemX, float itemY, float animationX,
                                  float animationY) {
    TransformMatrix result = TransformMatrix::CreateScaler(2.0F, 2.0F);
    result *= TransformMatrix::CreateTranslation(parentX, parentY);
    result *= TransformMatrix::CreateTranslation(listX, listY);
    result *= TransformMatrix::CreateTranslation(itemX, itemY);
    result *= TransformMatrix::CreateTranslation(animationX, animationY);
    return result;
  };
  const TransformMatrix guiScale = TransformMatrix::CreateScaler(2.0F, 2.0F);
  const CRect imageLocal{5.0F, 5.0F, 22.5F, 25.0F};
  const CRect labelLocal{26.0F, 5.0F, 75.0F, 25.0F};
  const CRect leftFixedListClip =
      TransformBounds(guiScale, {0.0F, 120.0F, 231.0F, 545.0F});
  const CRect rightFixedListClip =
      TransformBounds(guiScale, {1689.0F, 120.0F, 1920.0F, 545.0F});

  for (const auto& [transform, fixedListClip] :
       std::array<std::pair<TransformMatrix, CRect>, 2>{{
           {nestedTransform(0.0F, 50.0F, 12.5F, 75.0F, 5.0F, 15.0F, -2.5F, 0.0F),
            leftFixedListClip},
           {nestedTransform(1625.0F, 50.0F, 60.0F, 75.0F, 5.0F, 15.0F, 10.0F, 0.0F),
            rightFixedListClip},
       }})
  {
    for (const CRect& localChild : {imageLocal, labelLocal})
    {
      const CRect transformed = TransformBounds(transform, localChild);
      const CRect renderRegion = ProjectBounds(renderSystem, transformed);
      EXPECT_TRUE(renderRegion.Intersects(screenScissor));
      EXPECT_TRUE(renderRegion.Intersects(fixedListClip));
    }
  }
}

TEST(CRenderSystemVulkanTest, RegionsOutsidePhysicalScissorRemainCullRejected)
{
  CRenderSystemVulkan renderSystem;
  renderSystem.SetCameraPosition({1920.0F, 1080.0F}, 3840, 2160);
  const CRect screenScissor{0.0F, 0.0F, 3840.0F, 2160.0F};

  const CRect outside = ProjectBounds(renderSystem, {-200.0F, -100.0F, -20.0F, -10.0F});
  EXPECT_FALSE(outside.Intersects(screenScissor));
}

TEST(CRenderSystemVulkanTest, CameraProjectionRemainsInScreenPixelCoordinates)
{
  CRenderSystemVulkan renderSystem;
  renderSystem.SetCameraPosition({1940.0F, 1070.0F}, 3840, 2160, 3.0F);

  float x = 100.0F;
  float y = 200.0F;
  float z = 2.0F;
  renderSystem.Project(x, y, z);

  EXPECT_FLOAT_EQ(x, 83.0F);
  EXPECT_FLOAT_EQ(y, 210.0F);
  EXPECT_FLOAT_EQ(z, 1.0F);
}
