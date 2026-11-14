#pragma once

#include "GUIFontTTF.h"
#include "GUITexture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace GUIFontTTFVulkanGeometry
{
// RenderCharacter() stores GL/GLES strip vertices as TL, BL, TR, BR. The
// Vulkan GUI geometry buffer uses indexed-quad order TL, TR, BR, BL.
inline constexpr std::array<size_t, 4> VULKAN_QUAD_SOURCE_ORDER{0, 2, 3, 1};

[[nodiscard]] inline GUITextureDrawVertex TransformVertex(
    const GUIFontTTFTransformSnapshot& transform,
    float sourceX,
    float sourceY,
    float translateX,
    float translateY,
    float offsetX,
    float offsetY)
{
  // Match the GL/GLES font matrix chain:
  // GUI * scroll-offset * text-translation * GUI-scale * pixel-alignment.
  // TransformMatrix uses column-vector composition, so apply pixel alignment
  // and the inverse GUI scale correction to the glyph-local mesh first.
  const float translatedPixelX =
      transform.guiMatrix.TransformXCoord(translateX, translateY, 0.0F);
  const float translatedPixelY =
      transform.guiMatrix.TransformYCoord(translateX, translateY, 0.0F);
  const float correctionX =
      -translatedPixelX + std::round(translatedPixelX);
  const float correctionY =
      -translatedPixelY + std::round(translatedPixelY);

  float x = (sourceX + correctionX) * transform.guiScaleX + translateX + offsetX;
  float y = (sourceY + correctionY) * transform.guiScaleY + translateY + offsetY;
  float z = 0.0F;
  transform.guiMatrix.TransformPosition(x, y, z);
  return {x, y, z};
}

[[nodiscard]] inline CRect TransformClip(const GUIFontTTFTransformSnapshot& transform,
                                         const CRect& rawClip)
{
  const std::array<std::pair<float, float>, 4> corners{{
      {rawClip.x1, rawClip.y1},
      {rawClip.x2, rawClip.y1},
      {rawClip.x2, rawClip.y2},
      {rawClip.x1, rawClip.y2},
  }};
  float minX = std::numeric_limits<float>::max();
  float minY = std::numeric_limits<float>::max();
  float maxX = std::numeric_limits<float>::lowest();
  float maxY = std::numeric_limits<float>::lowest();
  for (const auto& [x, y] : corners)
  {
    minX = std::min(minX, transform.guiMatrix.TransformXCoord(x, y, 0.0F));
    minY = std::min(minY, transform.guiMatrix.TransformYCoord(x, y, 0.0F));
    maxX = std::max(maxX, transform.guiMatrix.TransformXCoord(x, y, 0.0F));
    maxY = std::max(maxY, transform.guiMatrix.TransformYCoord(x, y, 0.0F));
  }
  CRect finalClip{minX, minY, maxX, maxY};
  finalClip.Intersect(transform.scissor);
  return finalClip;
}

[[nodiscard]] inline float DrawDepth(const GUIFontTTFTransformSnapshot& transform)
{
  return transform.depth;
}

//! Packed ARGB of one glyph vertex. Every vertex of a glyph carries that glyph's colour.
[[nodiscard]] inline unsigned int PackVertexColor(const SVertex& vertex)
{
#ifdef HAS_DX
  return 0xffffffff;
#else
  return (static_cast<unsigned int>(vertex.a) << 24) |
         (static_cast<unsigned int>(vertex.r) << 16) |
         (static_cast<unsigned int>(vertex.g) << 8) | static_cast<unsigned int>(vertex.b);
#endif
}

//! Splits a glyph vertex stream (four vertices per glyph) into runs of consecutive glyphs of one
//! colour, as [begin, end) vertex ranges. A label with [COLOR] runs has a different colour per
//! glyph run; a GUI draw item has one colour, so each run becomes its own item, in order.
[[nodiscard]] inline std::vector<std::pair<size_t, size_t>> GlyphColorRuns(
    const std::vector<SVertex>& vertices)
{
  std::vector<std::pair<size_t, size_t>> runs;
  for (size_t offset = 0; offset + 3 < vertices.size(); offset += 4)
  {
    if (runs.empty() ||
        PackVertexColor(vertices[runs.back().first]) != PackVertexColor(vertices[offset]))
      runs.emplace_back(offset, offset + 4);
    else
      runs.back().second = offset + 4;
  }
  return runs;
}
} // namespace GUIFontTTFVulkanGeometry

class CGUIFontTTFVulkan final : public CGUIFontTTF
{
  friend class CGUIFontTTFVulkanTestAccess;

public:
  explicit CGUIFontTTFVulkan(const std::string& fontIdent);
  ~CGUIFontTTFVulkan() override;

  static void Register();
  [[nodiscard]] static CGUIFontTTF::Factory PrepareFactory();
  static void CommitFactory(CGUIFontTTF::Factory factory) noexcept;

  CVertexBuffer CreateVertexBuffer(const std::vector<SVertex>& vertices) const override;
  void DestroyVertexBuffer(CVertexBuffer& bufferHandle) const override;

protected:
  std::unique_ptr<CTexture> ReallocTexture(unsigned int& newHeight) override;
  bool CopyCharToTexture(FT_BitmapGlyph bitGlyph,
                         unsigned int x1,
                         unsigned int y1,
                         unsigned int x2,
                         unsigned int y2) override;
  void DeleteHardwareTexture() override;

private:
  bool FirstBegin() override;
  void LastEnd() override;

  mutable std::unordered_map<unsigned int, std::vector<SVertex>> m_buffers;
  mutable unsigned int m_nextBuffer{1};
  bool m_textureReady{};
};
