#include "guilib/GUITextureVulkan.h"

#include <gtest/gtest.h>

namespace
{
class ExposedGUITextureVulkan : public CGUITextureVulkan
{
public:
  ExposedGUITextureVulkan() : CGUITextureVulkan(0.0f, 0.0f, 1.0f, 1.0f, CTextureInfo{}) {}
  using CGUITextureVulkan::ConsumeDrawItem;
};

GUITextureDrawItem MakeItem()
{
  GUITextureDrawItem item;
  item.color = 0x80112233;
  item.depth = 0.5f;
  GUITextureDrawQuad quad;
  quad.vertices[0] = {1.0f, 2.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f};
  quad.vertices[1] = {3.0f, 2.0f, 0.5f, 1.0f, 0.0f, 1.0f, 0.0f};
  quad.vertices[2] = {3.0f, 4.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f};
  quad.vertices[3] = {1.0f, 4.0f, 0.5f, 0.0f, 1.0f, 0.0f, 1.0f};
  item.quads.push_back(quad);
  return item;
}
} // namespace

TEST(GUITextureVulkan, ExportsExactBackendNeutralDrawItem)
{
  ExposedGUITextureVulkan texture;
  GUITextureDrawItem received;
  CGUITextureVulkan::SetDrawSink([&received](const GUITextureDrawItem& item) {
    received = item;
  });

  auto item = MakeItem();
  texture.ConsumeDrawItem(item);

  EXPECT_EQ(received.color, item.color);
  EXPECT_EQ(received.sourceColorDomain,
            KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention());
  EXPECT_FLOAT_EQ(received.depth, item.depth);
  ASSERT_EQ(received.quads.size(), 1U);
  EXPECT_EQ(received.quads[0].vertices[2].x, 3.0f);
  EXPECT_EQ(received.quads[0].vertices[2].v, 1.0f);
  CGUITextureVulkan::ClearDrawSink();
}

TEST(GUITextureVulkan, ClonePreservesVulkanAdapterType)
{
  ExposedGUITextureVulkan texture;
  auto clone = texture.Clone();
  ASSERT_NE(clone, nullptr);
  EXPECT_NE(dynamic_cast<CGUITextureVulkan*>(clone), nullptr);
  delete clone;
}

TEST(GUITextureVulkan, SubmissionBorrowsGeometryAndRefreshesProducerMetadata)
{
  struct ScopedCapture
  {
    ~ScopedCapture()
    {
      CGUITextureVulkan::ClearDrawSink();
      static_cast<void>(CGUITextureVulkan::EndDrawDiagnosticCapture());
    }
  } cleanup;

  ExposedGUITextureVulkan texture;
  auto item = MakeItem();
  item.quads.reserve(8);
  const auto* storage = item.quads.data();
  const auto capacity = item.quads.capacity();
  unsigned int calls = 0;

  CGUITextureVulkan::BeginDrawDiagnosticCapture();
  CGUITextureVulkan::SetDrawSink([&](const GUITextureDrawItem& received) {
    ++calls;
    EXPECT_EQ(&received, &item);
    EXPECT_EQ(received.quads.data(), storage);
    EXPECT_EQ(received.quads.capacity(), capacity);
    EXPECT_EQ(received.sourceColorDomain,
              KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention());
    EXPECT_EQ(received.diagnosticWindowId, 10000 + static_cast<int>(calls));
    EXPECT_EQ(received.diagnosticControlId, 20 + static_cast<int>(calls));
    EXPECT_EQ(received.diagnosticParentControlId, 30);
    EXPECT_EQ(received.diagnosticControlType, 40);
    EXPECT_EQ(received.color, 0x80112233U);
    EXPECT_FLOAT_EQ(received.depth, 0.5f);
    EXPECT_FLOAT_EQ(received.quads[0].vertices[2].x, 3.0f);
  });

  {
    GUITextureDrawDiagnosticOriginScope origin(21, 30, 40, 10001);
    texture.ConsumeDrawItem(item);
  }
  EXPECT_EQ(item.quads.data(), storage);
  EXPECT_EQ(item.quads.capacity(), capacity);

  // Font and overlay producers can refill their existing allocation between calls.
  const auto quad = item.quads.front();
  item.quads.clear();
  item.quads.push_back(quad);
  item.quads.push_back(quad);
  {
    GUITextureDrawDiagnosticOriginScope origin(22, 30, 40, 10002);
    CGUITextureVulkan::SubmitDrawItem(item);
  }
  EXPECT_EQ(calls, 2U);
  EXPECT_EQ(item.quads.size(), 2U);
  EXPECT_EQ(item.quads.data(), storage);
  EXPECT_EQ(item.quads.capacity(), capacity);

  const auto diagnostics = CGUITextureVulkan::EndDrawDiagnosticCapture();
  EXPECT_EQ(diagnostics.items, 2U);
  EXPECT_EQ(diagnostics.quads, 3U);
  EXPECT_EQ(diagnostics.vertices, 12U);
  EXPECT_EQ(diagnostics.alphaPartial, 2U);
  EXPECT_TRUE(diagnostics.hasBounds);
  EXPECT_FLOAT_EQ(diagnostics.minX, 1.0f);
  EXPECT_FLOAT_EQ(diagnostics.maxY, 4.0f);
}

TEST(GUITextureVulkan, SubmissionWithoutSinkDoesNotStampMetadata)
{
  CGUITextureVulkan::ClearDrawSink();
  auto item = MakeItem();
  const auto domain = item.sourceColorDomain;
  const auto* storage = item.quads.data();
  GUITextureDrawDiagnosticOriginScope origin(21, 30, 40, 10001);
  CGUITextureVulkan::SubmitDrawItem(item);
  EXPECT_EQ(item.sourceColorDomain, domain);
  EXPECT_EQ(item.diagnosticWindowId, -1);
  EXPECT_EQ(item.diagnosticControlId, -1);
  EXPECT_EQ(item.quads.data(), storage);
}
