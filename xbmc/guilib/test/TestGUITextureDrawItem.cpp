#include "guilib/GUIProgressControl.h"
#include "guilib/GUITexture.h"

#include <gtest/gtest.h>

namespace
{
class TestGUITexture : public CGUITexture
{
public:
  TestGUITexture() : CGUITexture(0.0f, 0.0f, 1.0f, 1.0f, CTextureInfo{}) {}

  CGUITexture* Clone() const override { return nullptr; }
  using CGUITexture::ConsumeDrawItem;

  // Geometry-only resident frame: Process/CalculateSize use the array size and
  // dimensions, not GPU pixels. No texture manager or backend registration needed.
  void LoadStaticFrameForLayout()
  {
    m_texture.Reset();
    m_texture.m_textures.emplace_back();
    m_texture.m_width = m_texture.m_texWidth = 16;
    m_texture.m_height = m_texture.m_texHeight = 8;
    m_frameWidth = 16.0f;
    m_frameHeight = 8.0f;
    m_isAllocated = NORMAL;
    m_lastReadyState.reset();
    m_invalid = true;
  }

  bool VisibleForLayout() const { return m_visible; }

  int beginCount{0};
  int drawCount{0};
  int endCount{0};
  CRect drawnTexture;
  CRect drawnDiffuse;
  int drawnOrientation{-1};

protected:
  void Begin(KODI::UTILS::COLOR::Color) override { ++beginCount; }
  void Draw(float*, float*, float*, const CRect& texture, const CRect& diffuse,
            int orientation) override
  {
    ++drawCount;
    drawnTexture = texture;
    drawnDiffuse = diffuse;
    drawnOrientation = orientation;
  }
  void End() override { ++endCount; }
};

// Expose the exact helper used by both non-reveal progress layout branches,
// without replacing the application's global GUI texture factory.
class ProgressFillLayout : public CGUIProgressControl
{
public:
  using CGUIProgressControl::UpdateFillTextureWidth;
};

GUITextureDrawItem MakeItem()
{
  GUITextureDrawItem item;
  item.color = 0x80112233;
  item.depth = 0.25f;
  item.clip.SetRect(10.0f, 20.0f, 100.0f, 120.0f);
  item.hasClip = true;
  item.blendPolicy = GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER;

  GUITextureDrawQuad quad;
  quad.textureRect.SetRect(0.1f, 0.2f, 0.8f, 0.9f);
  quad.diffuseRect.SetRect(0.3f, 0.4f, 0.7f, 0.8f);
  quad.orientation = 4;
  quad.vertices[0] = {1.0f, 2.0f, 0.3f, 0.1f, 0.2f, 0.3f, 0.4f};
  quad.vertices[1] = {3.0f, 2.0f, 0.3f, 0.1f, 0.9f, 0.3f, 0.8f};
  quad.vertices[2] = {3.0f, 4.0f, 0.3f, 0.8f, 0.9f, 0.7f, 0.8f};
  quad.vertices[3] = {1.0f, 4.0f, 0.3f, 0.8f, 0.2f, 0.7f, 0.4f};
  item.quads.push_back(quad);
  return item;
}
} // namespace

TEST(GUITextureDrawItem, CarriesSemanticInterval)
{
  const auto item = MakeItem();
  ASSERT_EQ(item.quads.size(), 1U);
  EXPECT_FLOAT_EQ(item.quads[0].vertices[2].x, 3.0f);
  EXPECT_FLOAT_EQ(item.quads[0].vertices[2].u, 0.8f);
  EXPECT_FLOAT_EQ(item.quads[0].vertices[2].diffuseV, 0.8f);
  EXPECT_EQ(item.color, 0x80112233U);
  EXPECT_FLOAT_EQ(item.depth, 0.25f);
  EXPECT_EQ(item.blendPolicy, GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER);
  EXPECT_TRUE(item.hasClip);
  EXPECT_EQ(item.clip, CRect(10.0f, 20.0f, 100.0f, 120.0f));
}

TEST(GUITextureDrawItem, DefaultBackendAdapterPreservesBackendInputs)
{
  TestGUITexture texture;
  auto item = MakeItem();
  texture.ConsumeDrawItem(item);

  EXPECT_EQ(texture.beginCount, 1);
  EXPECT_EQ(texture.drawCount, 1);
  EXPECT_EQ(texture.endCount, 1);
  EXPECT_EQ(texture.drawnTexture, item.quads[0].textureRect);
  EXPECT_EQ(texture.drawnDiffuse, item.quads[0].diffuseRect);
  EXPECT_EQ(texture.drawnOrientation, item.quads[0].orientation);
}

TEST(GUITextureDrawItem, BlendPoliciesAreSemanticAndDistinct)
{
  EXPECT_NE(GUITextureBlendPolicy::OPAQUE, GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER);
  EXPECT_NE(GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER, GUITextureBlendPolicy::HDR_SOURCE_OVER);
}

TEST(GUITextureDrawItem, EmptyProgressFillDoesNotReinvalidateAfterLayout)
{
  TestGUITexture texture;
  texture.LoadStaticFrameForLayout();
  texture.Process(1);

  EXPECT_TRUE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.0f));
  texture.Process(2);
  EXPECT_FALSE(texture.VisibleForLayout());
  for (unsigned int time = 3; time < 8; ++time)
  {
    // Before the fix SetWidth(0) and CalculateSize repeatedly disagree.
    EXPECT_FALSE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.0f));
    EXPECT_FALSE(texture.Process(time));
  }
}

TEST(GUITextureDrawItem, ProgressFillTransitionsAndResourceRecreation)
{
  TestGUITexture texture;
  texture.LoadStaticFrameForLayout();
  texture.Process(1);

  EXPECT_TRUE(ProgressFillLayout::UpdateFillTextureWidth(texture, 25.0f));
  EXPECT_TRUE(texture.Process(2));
  EXPECT_TRUE(texture.VisibleForLayout());
  EXPECT_FLOAT_EQ(texture.GetRenderRect().Width(), 25.0f);
  EXPECT_FALSE(ProgressFillLayout::UpdateFillTextureWidth(texture, 25.0f));
  EXPECT_FALSE(texture.Process(3));

  EXPECT_TRUE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.0f));
  texture.Process(4);
  EXPECT_FALSE(texture.VisibleForLayout());

  // Recreate the static frame while empty; one resource invalidation is allowed,
  // but the next identical layout must not start the autosizing loop again.
  texture.LoadStaticFrameForLayout();
  texture.Process(5);
  EXPECT_FALSE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.0f));
  EXPECT_FALSE(texture.Process(6));
  EXPECT_FALSE(texture.VisibleForLayout());

  EXPECT_TRUE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.5f));
  EXPECT_TRUE(texture.Process(7));
  EXPECT_TRUE(texture.VisibleForLayout());
  EXPECT_FLOAT_EQ(texture.GetRenderRect().Width(), 0.5f);
  EXPECT_FALSE(ProgressFillLayout::UpdateFillTextureWidth(texture, 0.5f));
  EXPECT_FALSE(texture.Process(8));

  EXPECT_TRUE(ProgressFillLayout::UpdateFillTextureWidth(texture, -1.0f));
  texture.Process(9);
  EXPECT_FALSE(texture.VisibleForLayout());
  EXPECT_FALSE(ProgressFillLayout::UpdateFillTextureWidth(texture, -1.0f));
  EXPECT_FALSE(texture.Process(10));
}
