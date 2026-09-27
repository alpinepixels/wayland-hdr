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

  const auto item = MakeItem();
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
