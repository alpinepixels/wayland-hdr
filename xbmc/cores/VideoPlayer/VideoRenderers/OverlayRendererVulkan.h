/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "OverlayRenderer.h"
#include "utils/ColorUtils.h"

#include <cstddef>
#include <memory>
#include <vector>

class CTexture;

namespace OVERLAY
{

/*!
 * \brief Subtitle overlays for the Vulkan GUI.
 *
 * The Vulkan GUI owns drawing through GUITextureDrawItem and
 * CGUITextureVulkan::SubmitDrawItem; these overlays are producers for that
 * path, exactly like CGUIFontTTFVulkan. Pixels live in a CPU-visible CTexture
 * that the Vulkan GUI snapshots and uploads; no graphics API is called here.
 * Overlays are submitted in the GUI's SDR source domain, so the GUI pass maps
 * them into the output (SDR or PQ) like every other GUI element.
 *
 * Every texture is kept within the render system's maximum texture size: a
 * CTexture larger than that is silently clamped, and sampling past the clamp
 * smears the edge texel (truncated lines ending in bars).
 */
class COverlayTextureVulkan : public COverlay
{
public:
  COverlayTextureVulkan(const CDVDOverlayImage& o, CRect& rSource);
  explicit COverlayTextureVulkan(const CDVDOverlaySpu& o);
  ~COverlayTextureVulkan() override;

  void Render(SRenderState& state) override;
  bool HasCompleteGuiGeometry() const noexcept override { return m_completeGeometry; }

private:
  // A vertical strip of the bitmap; strips split images wider than the
  // maximum texture size.
  struct Tile
  {
    std::unique_ptr<CTexture> texture;
    // Strip extent as fractions of the whole bitmap.
    float x1{0.0f};
    float x2{1.0f};
    float y2{1.0f};
    float u{0.0f};
    float v{0.0f};
  };

  void CreateTiles(const uint8_t* pixels, int width, int height, int pitch);

  bool m_completeGeometry{false};
  std::vector<Tile> m_tiles;
};

class COverlayGlyphVulkan : public COverlay
{
public:
  COverlayGlyphVulkan(ASS_Image* images, float width, float height);
  ~COverlayGlyphVulkan() override;

  void Render(SRenderState& state) override;
  bool HasCompleteGuiGeometry() const noexcept override { return m_completeGeometry; }

private:
  struct Glyph
  {
    // Frame-normalised destination and texture-normalised source rectangles.
    float x1{0.0f};
    float y1{0.0f};
    float x2{0.0f};
    float y2{0.0f};
    float u1{0.0f};
    float v1{0.0f};
    float u2{0.0f};
    float v2{0.0f};
  };

  struct ColorRun
  {
    KODI::UTILS::COLOR::Color color{0};
    std::size_t begin{0};
    std::size_t end{0};
  };

  bool m_completeGeometry{false};
  std::unique_ptr<CTexture> m_texture;
  std::vector<Glyph> m_glyphs;
  // libass draws outline, shadow and fill images in order; consecutive glyphs
  // of the same colour share one draw item and the order is preserved.
  std::vector<ColorRun> m_runs;
};

//! The overlay factory the Vulkan render system registers when its GUI is active.
[[nodiscard]] COverlayFactory PrepareVulkanOverlayFactory();

} // namespace OVERLAY
