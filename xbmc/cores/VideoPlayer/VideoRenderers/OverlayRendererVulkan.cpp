/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayRendererVulkan.h"

#include "OverlayRendererUtil.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "guilib/GUITexture.h"
#include "guilib/GUITextureVulkan.h"
#include "guilib/Texture.h"
#include "rendering/RenderSystem.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <ass/ass.h>

using namespace OVERLAY;

namespace
{
// CPU-visible pixels only: the Vulkan GUI snapshots GetPixels() by
// SourceIdentity() and owns the GPU image, as for CGUIFontTTFVulkan.
class VulkanOverlayTexture final : public CTexture
{
public:
  VulkanOverlayTexture(unsigned int width, unsigned int height, XB_FMT format)
    : CTexture(width, height, format)
  {
    SetScalingMethod(TEXTURE_SCALING::LINEAR);
  }

  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
};

//! Largest texture edge the active render system accepts. CTexture clamps any
//! larger request, so every overlay texture is sized within this.
int MaxOverlayTextureSize()
{
  const auto* renderSystem = CServiceBroker::GetRenderSystem();
  const unsigned int size = renderSystem ? renderSystem->GetMaxTextureSize() : 0;
  return std::max(64, static_cast<int>(std::min(size, 16384u)));
}

std::unique_ptr<CTexture> AllocateOverlayTexture(int width, int height, XB_FMT format)
{
  if (width <= 0 || height <= 0)
    return nullptr;

  auto texture = std::make_unique<VulkanOverlayTexture>(static_cast<unsigned int>(width),
                                                        static_cast<unsigned int>(height), format);
  if (!texture->GetPixels() || texture->GetWidth() != static_cast<unsigned int>(width) ||
      texture->GetHeight() != static_cast<unsigned int>(height))
    return nullptr;

  std::memset(texture->GetPixels(), 0,
              static_cast<size_t>(texture->GetPitch()) * texture->GetTextureHeight());
  return texture;
}

[[nodiscard]] GUITextureBlendPolicy OverlayBlendPolicy()
{
  const auto* winSystem = CServiceBroker::GetWinSystem();
  return ResolveGUITextureBlendPolicy(true, winSystem && winSystem->IsHdrComposite());
}

[[nodiscard]] bool IsVisibleAssImage(const ASS_Image* image)
{
  // Fully transparent or empty images are not displayed (as convert_quad).
  return (image->color & 0xff) != 0xff && image->w > 0 && image->h > 0 && image->bitmap;
}
} // namespace

COverlayTextureVulkan::COverlayTextureVulkan(const CDVDOverlayImage& o, CRect& rSource)
{
  if (o.palette.empty())
  {
    CreateTiles(o.pixels.data(), o.width, o.height, o.linesize);
  }
  else
  {
    // The Vulkan GUI receives overlays in its SDR source domain and maps the
    // whole GUI into the output itself, so a PQ palette is always converted.
    std::vector<uint32_t> convertedPalette;
    const std::vector<uint32_t>* paletteOverride = nullptr;
    if (o.m_isHDROverlay)
    {
      convertedPalette = o.palette;
      ConvertPQPaletteToSRGB(convertedPalette);
      paletteOverride = &convertedPalette;
    }

    std::vector<uint32_t> rgba(static_cast<size_t>(std::max(o.width, 0)) *
                               static_cast<size_t>(std::max(o.height, 0)));
    if (!rgba.empty())
    {
      convert_rgba(o, false, rgba, paletteOverride);
      CreateTiles(reinterpret_cast<const uint8_t*>(rgba.data()), o.width, o.height, o.width * 4);
    }
  }

  // Geometry is the compiled-in backends' (COverlayTextureGL) unchanged.
  if (o.source_width > 0 && o.source_height > 0)
  {
    m_pos = POSITION_RELATIVE;
    m_x = (0.5f * o.width + o.x) / o.source_width;
    m_y = (0.5f * o.height + o.y) / o.source_height;

    const float subRatio{static_cast<float>(o.source_width) / o.source_height};
    const float vidRatio{rSource.Width() / rSource.Height()};

    if (std::fabs(subRatio - vidRatio) < 0.001f || IsSquareResolution(subRatio))
    {
      m_align = ALIGN_VIDEO;
      m_width = static_cast<float>(o.width) / o.source_width;
      m_height = static_cast<float>(o.height) / o.source_height;
    }
    else
    {
      m_align = ALIGN_SCREEN_AR;
      m_width = static_cast<float>(o.width);
      m_height = static_cast<float>(o.height);
      m_source_width = static_cast<float>(o.source_width);
      m_source_height = static_cast<float>(o.source_height);
    }
  }
  else
  {
    m_align = ALIGN_VIDEO;
    m_pos = POSITION_ABSOLUTE;
    m_x = static_cast<float>(o.x);
    m_y = static_cast<float>(o.y);
    m_width = static_cast<float>(o.width);
    m_height = static_cast<float>(o.height);
  }
}

COverlayTextureVulkan::COverlayTextureVulkan(const CDVDOverlaySpu& o)
{
  int min_x = 0;
  int max_x = 0;
  int min_y = 0;
  int max_y = 0;
  std::vector<uint32_t> rgba(static_cast<size_t>(std::max(o.width, 0)) *
                             static_cast<size_t>(std::max(o.height, 0)));
  if (!rgba.empty())
  {
    convert_rgba(o, false, min_x, max_x, min_y, max_y, rgba);
    if (max_x > min_x && max_y > min_y)
      CreateTiles(reinterpret_cast<const uint8_t*>(rgba.data() + min_x + min_y * o.width),
                  max_x - min_x, max_y - min_y, o.width * 4);
  }

  m_align = ALIGN_VIDEO;
  m_pos = POSITION_ABSOLUTE;
  m_x = static_cast<float>(min_x + o.x);
  m_y = static_cast<float>(min_y + o.y);
  m_width = static_cast<float>(max_x - min_x);
  m_height = static_cast<float>(max_y - min_y);
}

COverlayTextureVulkan::~COverlayTextureVulkan() = default;

void COverlayTextureVulkan::CreateTiles(const uint8_t* pixels, int width, int height, int pitch)
{
  // BGRA rows (PIXEL_*SHIFT order, as the GL backend uploads with GL_BGRA).
  if (!pixels || width <= 0 || height <= 0 || pitch < width * 4)
    return;

  const int maxSize = MaxOverlayTextureSize();
  const int rows = std::min(height, maxSize);
  bool complete = rows == height;
  for (int left = 0; left < width; left += maxSize)
  {
    const int columns = std::min(maxSize, width - left);
    Tile tile;
    tile.texture = AllocateOverlayTexture(columns, rows, XB_FMT_A8R8G8B8);
    if (!tile.texture)
    {
      complete = false;
      continue;
    }

    for (int y = 0; y < rows; ++y)
      std::memcpy(tile.texture->GetPixels() + static_cast<size_t>(y) * tile.texture->GetPitch(),
                  pixels + static_cast<size_t>(y) * pitch + static_cast<size_t>(left) * 4,
                  static_cast<size_t>(columns) * 4);
    tile.texture->MarkPixelsModified();

    tile.x1 = static_cast<float>(left) / width;
    tile.x2 = static_cast<float>(left + columns) / width;
    tile.y2 = static_cast<float>(rows) / height;
    tile.u = static_cast<float>(columns) / tile.texture->GetTextureWidth();
    tile.v = static_cast<float>(rows) / tile.texture->GetTextureHeight();
    m_tiles.push_back(std::move(tile));
  }
  m_completeGeometry = complete && !m_tiles.empty();
}

void COverlayTextureVulkan::Render(SRenderState& state)
{
  if (m_tiles.empty())
    return;

  CRect rd;
  if (m_pos == POSITION_RELATIVE)
    rd.SetRect(state.x - state.width * 0.5f, state.y - state.height * 0.5f,
               state.x + state.width * 0.5f, state.y + state.height * 0.5f);
  else
    rd.SetRect(state.x, state.y, state.x + state.width, state.y + state.height);

  for (const Tile& tile : m_tiles)
  {
    const float x1 = rd.x1 + tile.x1 * rd.Width();
    const float x2 = rd.x1 + tile.x2 * rd.Width();
    const float y1 = rd.y1;
    const float y2 = rd.y1 + tile.y2 * rd.Height();

    GUITextureDrawItem item;
    item.texture = tile.texture.get();
    item.diagnosticPrimitive = GUITextureDrawDiagnosticPrimitive::TEXTURED_GEOMETRY;
    item.color = 0xffffffff;
    item.blendPolicy = OverlayBlendPolicy();

    GUITextureDrawQuad quad;
    quad.textureRect = CRect(0.0f, 0.0f, tile.u, tile.v);
    quad.diffuseRect = quad.textureRect;
    quad.vertices = {{{x1, y1, 0.0f, 0.0f, 0.0f},
                      {x2, y1, 0.0f, tile.u, 0.0f},
                      {x2, y2, 0.0f, tile.u, tile.v},
                      {x1, y2, 0.0f, 0.0f, tile.v}}};
    item.quads.push_back(quad);
    CGUITextureVulkan::SubmitDrawItem(item);
  }
}

COverlayGlyphVulkan::COverlayGlyphVulkan(ASS_Image* images, float width, float height)
{
  m_width = 1.0f;
  m_height = 1.0f;
  m_align = ALIGN_SCREEN;
  m_pos = POSITION_RELATIVE;
  m_x = 0.0f;
  m_y = 0.0f;

  if (!images || !(width > 0.0f) || !(height > 0.0f))
    return;

  // Shelf-pack the libass bitmaps into one coverage atlas no wider or taller
  // than the maximum texture size. libass can return a whole line as one
  // bitmap, so a bitmap wider than the atlas is split into vertical strips;
  // each strip is drawn at its own destination, so the line is unchanged.
  struct Piece
  {
    const ASS_Image* image{nullptr};
    int sourceX{0};
    int w{0};
    int u{0};
    int v{0};
  };

  const int maxSize = MaxOverlayTextureSize();
  std::vector<Piece> pieces;
  int atlasWidth = 0;
  int shelfY = 0;
  int shelfHeight = 0;
  int cursorX = 0;
  bool complete = true;
  for (const ASS_Image* image = images; image; image = image->next)
  {
    if (!IsVisibleAssImage(image))
      continue;
    if (image->h > maxSize)
    {
      complete = false;
      continue;
    }

    for (int sourceX = 0; sourceX < image->w; sourceX += maxSize)
    {
      const int w = std::min(maxSize, image->w - sourceX);
      if (cursorX + w > maxSize)
      {
        shelfY += shelfHeight + 1;
        cursorX = 0;
        shelfHeight = 0;
      }
      if (shelfY + image->h > maxSize)
      {
        complete = false;
        break;
      }

      pieces.push_back({image, sourceX, w, cursorX, shelfY});
      atlasWidth = std::max(atlasWidth, cursorX + w);
      shelfHeight = std::max(shelfHeight, image->h);
      cursorX += w + 1;
    }
  }
  const int atlasHeight = shelfY + shelfHeight;
  if (pieces.empty() || atlasWidth <= 0 || atlasHeight <= 0)
    return;

  // White glyph coverage in alpha; each run's colour modulates it, exactly as
  // the Vulkan GUI font draws its glyph atlas.
  m_texture = AllocateOverlayTexture(atlasWidth, atlasHeight, XB_FMT_RGBA8);
  if (!m_texture)
    return;

  uint8_t* const atlas = m_texture->GetPixels();
  const size_t pitch = m_texture->GetPitch();
  for (const Piece& piece : pieces)
  {
    const ASS_Image& image = *piece.image;
    for (int y = 0; y < image.h; ++y)
    {
      const uint8_t* source =
          image.bitmap + static_cast<size_t>(y) * image.stride + piece.sourceX;
      uint8_t* target = atlas + static_cast<size_t>(piece.v + y) * pitch +
                        static_cast<size_t>(piece.u) * 4;
      for (int x = 0; x < piece.w; ++x)
      {
        target[x * 4 + 0] = 0xff;
        target[x * 4 + 1] = 0xff;
        target[x * 4 + 2] = 0xff;
        target[x * 4 + 3] = source[x];
      }
    }
  }
  m_texture->MarkPixelsModified();

  const float scaleU = 1.0f / m_texture->GetTextureWidth();
  const float scaleV = 1.0f / m_texture->GetTextureHeight();
  const float scaleX = 1.0f / width;
  const float scaleY = 1.0f / height;

  m_glyphs.reserve(pieces.size());
  for (const Piece& piece : pieces)
  {
    const ASS_Image& image = *piece.image;
    const uint32_t assColor = image.color;
    const KODI::UTILS::COLOR::Color color =
        (static_cast<KODI::UTILS::COLOR::Color>(255 - (assColor & 0xff)) << 24) |
        (static_cast<KODI::UTILS::COLOR::Color>((assColor >> 24) & 0xff) << 16) |
        (static_cast<KODI::UTILS::COLOR::Color>((assColor >> 16) & 0xff) << 8) |
        static_cast<KODI::UTILS::COLOR::Color>((assColor >> 8) & 0xff);

    const int dstX = image.dst_x + piece.sourceX;
    Glyph glyph;
    glyph.x1 = dstX * scaleX;
    glyph.y1 = image.dst_y * scaleY;
    glyph.x2 = (dstX + piece.w) * scaleX;
    glyph.y2 = (image.dst_y + image.h) * scaleY;
    glyph.u1 = piece.u * scaleU;
    glyph.v1 = piece.v * scaleV;
    glyph.u2 = (piece.u + piece.w) * scaleU;
    glyph.v2 = (piece.v + image.h) * scaleV;

    if (m_runs.empty() || m_runs.back().color != color)
      m_runs.push_back({color, m_glyphs.size(), m_glyphs.size()});
    m_glyphs.push_back(glyph);
    m_runs.back().end = m_glyphs.size();
  }
  m_completeGeometry = complete && !m_glyphs.empty();
}

COverlayGlyphVulkan::~COverlayGlyphVulkan() = default;

void COverlayGlyphVulkan::Render(SRenderState& state)
{
  if (!m_texture || m_glyphs.empty())
    return;

  GUITextureDrawItem item;
  item.texture = m_texture.get();
  item.diagnosticPrimitive = GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS;
  item.blendPolicy = OverlayBlendPolicy();

  for (const ColorRun& run : m_runs)
  {
    item.quads.clear();
    item.color = run.color;
    for (std::size_t i = run.begin; i < run.end; ++i)
    {
      const Glyph& g = m_glyphs[i];
      const float x1 = state.x + g.x1 * state.width;
      const float y1 = state.y + g.y1 * state.height;
      const float x2 = state.x + g.x2 * state.width;
      const float y2 = state.y + g.y2 * state.height;

      GUITextureDrawQuad quad;
      quad.textureRect = CRect(g.u1, g.v1, g.u2, g.v2);
      quad.diffuseRect = quad.textureRect;
      quad.vertices = {{{x1, y1, 0.0f, g.u1, g.v1},
                        {x2, y1, 0.0f, g.u2, g.v1},
                        {x2, y2, 0.0f, g.u2, g.v2},
                        {x1, y2, 0.0f, g.u1, g.v2}}};
      item.quads.push_back(quad);
    }
    if (!item.quads.empty())
      CGUITextureVulkan::SubmitDrawItem(item);
  }
}

COverlayFactory OVERLAY::PrepareVulkanOverlayFactory()
{
  COverlayFactory factory;
  factory.image = [](const CDVDOverlayImage& o, CRect& rSource) -> std::shared_ptr<COverlay>
  { return std::make_shared<COverlayTextureVulkan>(o, rSource); };
  factory.spu = [](const CDVDOverlaySpu& o) -> std::shared_ptr<COverlay>
  { return std::make_shared<COverlayTextureVulkan>(o); };
  factory.libass = [](ASS_Image* images, float width, float height) -> std::shared_ptr<COverlay>
  { return std::make_shared<COverlayGlyphVulkan>(images, width, height); };
  return factory;
}
