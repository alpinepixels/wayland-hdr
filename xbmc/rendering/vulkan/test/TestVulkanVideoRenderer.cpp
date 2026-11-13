#include "../VulkanVideoRenderer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "VulkanGuiTextureTestRenderSystem.h"
#include "windowing/GraphicContext.h"

#include <atomic>
#include <memory>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
void MakeConfiguredPicture(VideoPicture& picture)
{
  picture.iWidth = 16;
  picture.iHeight = 8;
  picture.iDisplayWidth = 16;
  picture.iDisplayHeight = 8;
  auto& layout = picture.sourceColorState.layout;
  layout.kind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 16;
  layout.decodedHeight = 8;
  layout.visibleWidth = 16;
  layout.visibleHeight = 8;
  layout.codedWidth = 16;
  layout.codedHeight = 8;
  layout.pixelFormat = AV_PIX_FMT_GRAY8;
  layout.planeCount = 1;
  layout.sampleDepth = 8;
  layout.storageDepth = 8;
  layout.packing = {8, 8, 0, KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED};
  picture.executionScanState =
      KODI::VIDEO::MakeProducerProgressiveVideoExecutionScanState();
}
} // unnamed namespace

TEST(VulkanVideoRendererTest, RequiresAnExplicitRuntimeContext)
{
  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, {}), nullptr);
}

TEST(VulkanVideoRendererTest, UsesTheNonGuiSinglePlaneRenderRoute)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);

  EXPECT_FALSE(renderer.IsGuiLayer());
  EXPECT_FALSE(renderer.VideoBypassesFramebuffer());
}

TEST(VulkanVideoRendererTest, ReportsSeparatelyComposedVideoSoTheGuiCanSkipCleanFrames)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);

  // Video is composed with the retained GUI target, so the GUI need not redraw per video
  // frame; capture still reads the framebuffer.
  EXPECT_TRUE(renderer.HasVideoPlane());
  EXPECT_FALSE(renderer.VideoBypassesFramebuffer());
}

TEST(VulkanVideoRendererTest, MapsProducerCapacityToRenderManagerCapacity)
{
  // RenderManager reserves index zero; the producer capacity supplies the
  // usable presentation slots and is not enlarged by this mapping.
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(2), 3U);
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(1), 2U);
  EXPECT_EQ(VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(0), 0U);
}

TEST(VulkanVideoRendererTest, RejectsAnInvalidatedBorrowedRuntime)
{
  auto token = std::make_shared<std::atomic_bool>(false);
  VIDEOPLAYER::RendererCreationContext context{
      reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1)), token};

  EXPECT_EQ(VulkanVideoRenderer::Create(nullptr, context), nullptr);
}

TEST(VulkanVideoRendererTest, ConfigurationKeyIgnoresFrameIdentityAndTiming)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture next;
  next.SetParams(configured);
  next.identity = {7, 99, 11};
  next.pts = 12.0;
  next.dts = 11.0;
  next.iFrameType = FRAME_TYPE_P;
  EXPECT_FALSE(renderer.ConfigChanged(next));
}

TEST(VulkanVideoRendererTest, ConfigurePopulatesSharedPresentationGeometry)
{
  TEST::ScopedVulkanGuiTextureTestServices services;
  CServiceBroker::GetWinSystem()->GetGfxContext().SetViewWindow(0.0F, 0.0F, 3840.0F, 2160.0F);

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);

  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  CRect source;
  CRect destination;
  CRect view;
  renderer.GetVideoRect(source, destination, view);
  EXPECT_EQ(source.Width(), static_cast<float>(configured.iWidth));
  EXPECT_EQ(source.Height(), static_cast<float>(configured.iHeight));
  EXPECT_GT(destination.Width(), 0.0F);
  EXPECT_GT(destination.Height(), 0.0F);
  EXPECT_GT(view.Width(), 0.0F);
  EXPECT_GT(view.Height(), 0.0F);
}

TEST(VulkanVideoRendererTest, ConfigurationKeyRejectsSourceLayoutChanges)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture changed;
  changed.SetParams(configured);
  changed.sourceColorState.layout.pixelFormat = AV_PIX_FMT_YUV420P;
  EXPECT_TRUE(renderer.ConfigChanged(changed));
}

TEST(VulkanVideoRendererTest, ConfigurationKeyRejectsExecutionScanChanges)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture configured;
  MakeConfiguredPicture(configured);
  ASSERT_TRUE(renderer.Configure(configured, 24.0F, 0));

  VideoPicture changed;
  changed.SetParams(configured);
  changed.executionScanState.scan = KODI::VIDEO::VideoSourceScanType::INTERLACED;
  changed.executionScanState.fieldOrder = KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST;
  changed.executionScanState.scanOrigin = KODI::VIDEO::VideoSourceFactOrigin::FRAME;
  changed.executionScanState.fieldOrderOrigin = KODI::VIDEO::VideoSourceFactOrigin::FRAME;
  EXPECT_TRUE(renderer.ConfigChanged(changed));
}

TEST(VulkanVideoRendererTest, FailedConfigureDoesNotPublishComparisonState)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture invalid;
  MakeConfiguredPicture(invalid);
  invalid.sourceColorState.layout.codedWidth = 0;
  EXPECT_FALSE(renderer.Configure(invalid, 24.0F, 0));
  VideoPicture valid;
  MakeConfiguredPicture(valid);
  EXPECT_TRUE(renderer.ConfigChanged(valid));
}

TEST(VulkanVideoRendererTest, RejectsUnboundRendererExecutionBeforeBorrowedGraphUse)
{
  auto token = std::make_shared<std::atomic_bool>(true);
  auto* graph = reinterpret_cast<VulkanRuntimeVideoGraph*>(static_cast<uintptr_t>(1));
  VulkanVideoRenderer renderer(*graph, token);
  VideoPicture picture;
  MakeConfiguredPicture(picture);
  picture.identity = {1, 2, 3};
  ASSERT_TRUE(renderer.Configure(picture, 24.0F, 0));

  KODI::VIDEO::DirectVideoExecutionAuthorization direct;
  direct.identity = picture.identity;
  direct.handle = {0, 4};
  direct.source = picture.sourceColorState;
  direct.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  direct.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  direct.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  direct.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  direct.reason = KODI::VIDEO::PolicyReason::NONE;
  direct.rendererGeneration = 1;
  direct.rendererExecutionGeneration = 1;
  direct.displayGeneration = 1;
  direct.settingsGeneration = 1;

  const auto result = renderer.SubmitVideoPicture(
      picture, direct.handle,
      KODI::VIDEO::QualifiedVideoExecution::Direct(std::move(direct)));
  EXPECT_EQ(result.status, RendererSubmissionStatus::STALE_HANDLE);
  EXPECT_EQ(result.disposition, RendererSubmissionDisposition::CALLER_RETAINED);
}
