/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "TextureManager.h"
#include "TextureScaling.h"
#include "cores/VideoPlayer/GuiCompositionColorDomain.h"
#include "guiinfo/GUIInfoColor.h"
#include "guilib/AspectRatio.h"
#include "utils/ColorUtils.h"
#include "utils/Geometry.h"

#include <array>
#include <functional>
#include <optional>
#include <vector>

enum class GUITextureBlendPolicy
{
  OPAQUE,
  ACCUMULATOR_SOURCE_OVER,
  HDR_SOURCE_OVER,
};

[[nodiscard]] constexpr GUITextureBlendPolicy ResolveGUITextureBlendPolicy(
    bool blending, bool hdrComposite) noexcept
{
  return !blending ? GUITextureBlendPolicy::OPAQUE
                   : (hdrComposite ? GUITextureBlendPolicy::HDR_SOURCE_OVER
                                   : GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER);
}

struct GUITextureDrawDiagnosticOrigin
{
  int windowId{-1};
  int controlId{-1};
  int parentControlId{-1};
  int controlType{-1};
};

[[nodiscard]] GUITextureDrawDiagnosticOrigin GetGUITextureDrawDiagnosticOrigin() noexcept;

class GUITextureDrawDiagnosticOriginScope
{
public:
  GUITextureDrawDiagnosticOriginScope(int controlId, int parentControlId, int controlType,
                                      int windowId = -1) noexcept;
  ~GUITextureDrawDiagnosticOriginScope();
  GUITextureDrawDiagnosticOriginScope(const GUITextureDrawDiagnosticOriginScope&) = delete;
  GUITextureDrawDiagnosticOriginScope& operator=(const GUITextureDrawDiagnosticOriginScope&) = delete;

private:
  GUITextureDrawDiagnosticOrigin m_previous;
};

enum class GUITextureDrawDiagnosticPrimitive
{
  TEXTURED_GEOMETRY,
  SOLID_COLOR_GEOMETRY,
  FONT_GLYPHS,
};

struct GUITextureDrawVertex
{
  float x{0.0f};
  float y{0.0f};
  float z{0.0f};
  float u{0.0f};
  float v{0.0f};
  float diffuseU{0.0f};
  float diffuseV{0.0f};
};

class CGraphicContext;

// Shared final-coordinate conversion used by ordinary GUI quads and backends
// that submit GUI vertices directly instead of going through CGUITexture.
[[nodiscard]] GUITextureDrawVertex TransformGUIVertexToFinal(const CGraphicContext& context,
                                                              float x,
                                                              float y);
[[nodiscard]] CRect TransformGUIRectToFinalBounds(const CGraphicContext& context,
                                                   const CRect& rect);

struct GUITextureDrawQuad
{
  std::array<GUITextureDrawVertex, 4> vertices{};
  CRect textureRect;
  CRect diffuseRect;
  int orientation{0};
};

// GUITextureDrawItem is the backend draw boundary: all submitted vertex
// positions are final render-target pixel coordinates. Each GUI producer
// adapts its own source geometry before constructing the item.
struct GUITextureDrawItem
{
  std::vector<GUITextureDrawQuad> quads;
  CTexture* texture{nullptr};
  CTexture* diffuse{nullptr};
  KODI::UTILS::COLOR::Color color{0xffffffff};
  // Source RGB/tint semantics are producer facts, independent of the eventual working target.
  KODI::VIDEO::GuiSourceColorDomain sourceColorDomain{
      KODI::VIDEO::GuiSourceColorDomain::Unknown()};
  float depth{0.0f};
  CRect clip;
  bool hasClip{false};
  GUITextureBlendPolicy blendPolicy{GUITextureBlendPolicy::OPAQUE};
  GUITextureDrawDiagnosticPrimitive diagnosticPrimitive{
      GUITextureDrawDiagnosticPrimitive::TEXTURED_GEOMETRY};
  int diagnosticControlId{-1};
  int diagnosticParentControlId{-1};
  int diagnosticControlType{-1};
  int diagnosticWindowId{-1};
};

class CTextureInfo
{
public:
  CTextureInfo();
  explicit CTextureInfo(const std::string &file);
  CTextureInfo(bool large,
               CRect bord,
               bool fill,
               int orient,
               std::string diff,
               KODI::GUILIB::GUIINFO::CGUIInfoColor color,
               std::string f)
    : useLarge(large),
      border(bord),
      m_infill(fill),
      orientation(orient),
      diffuse(std::move(diff)),
      diffuseColor(color),
      filename(std::move(f))
  {
  }

  bool       useLarge;
  CRect      border;          // scaled  - unneeded if we get rid of scale on load
  bool m_infill{
      true}; // if false, the main body of a texture is not drawn. useful for borders with no inner filling
  int        orientation;     // orientation of the texture (0 - 7 == EXIForientation - 1)
  std::string diffuse;         // diffuse overlay texture
  KODI::GUILIB::GUIINFO::CGUIInfoColor diffuseColor; // diffuse color
  std::string filename;        // main texture file
};

class CGUITexture;

using CreateGUITextureFunc = std::function<CGUITexture*(
    float posX, float posY, float width, float height, const CTextureInfo& texture)>;
using DrawQuadFunc = std::function<void(const CRect& coords,
                                        KODI::UTILS::COLOR::Color color,
                                        CTexture* texture,
                                        const CRect* texCoords,
                                        const float depth,
                                        const bool blending)>;

class CGUITexture
{
public:
  virtual ~CGUITexture() = default;

  static void Register(CreateGUITextureFunc createFunction,
                       DrawQuadFunc drawQuadFunction) noexcept;

  static CGUITexture* CreateTexture(
      float posX, float posY, float width, float height, const CTextureInfo& texture);
  virtual CGUITexture* Clone() const = 0;

  static void DrawQuad(const CRect& coords,
                       KODI::UTILS::COLOR::Color color,
                       CTexture* texture = nullptr,
                       const CRect* texCoords = nullptr,
                       const float depth = 1.0,
                       const bool blending = true);

  bool Process(unsigned int currentTime);
  void Render(int32_t depthOffset = 0, int32_t overrideDepth = -1);

  void DynamicResourceAlloc(bool bOnOff);
  bool AllocResources();
  void FreeResources(bool immediately = false);
  void SetInvalid();
  void OnWindowResize();

  bool SetVisible(bool visible);
  bool SetAlpha(unsigned char alpha);
  bool SetDiffuseColor(KODI::UTILS::COLOR::Color color, const CGUIListItem* item = nullptr);
  bool SetPosition(float x, float y);
  bool SetWidth(float width);
  bool SetHeight(float height);
  bool SetFileName(const std::string &filename);
  void SetUseCache(const bool useCache = true);
  bool SetAspectRatio(const CAspectRatio &aspect);
  void SetScalingMethod(TEXTURE_SCALING scalingMethod);
  void SetDiffuseScalingMethod(TEXTURE_SCALING scalingMethod);

  const std::string& GetFileName() const { return m_info.filename; }
  float GetTextureWidth() const { return m_frameWidth; }
  float GetTextureHeight() const { return m_frameHeight; }
  float GetWidth() const { return m_width; }
  float GetHeight() const { return m_height; }
  float GetXPosition() const { return m_posX; }
  float GetYPosition() const { return m_posY; }
  int GetOrientation() const;
  const CRect& GetRenderRect() const { return m_vertex; }
  /*!
   * @brief Size of the rendered quad as computed from the texture size and aspect ratio.
   *
   * Equal to GetRenderRect()'s extent in exact arithmetic, but independent of the position:
   * the render rect stores its far edges as position + size, so its Width()/Height() can vary
   * by a float ULP with the position. Use this when the size feeds back into the position.
   */
  float GetRenderWidth() const { return m_renderWidth; }
  float GetRenderHeight() const { return m_renderHeight; }
  bool IsLazyLoaded() const { return m_info.useLarge; }

  /*!
   * @brief Get the diffuse color (info color) associated to this texture
   * @return the infocolor associated to this texture
  */
  KODI::GUILIB::GUIINFO::CGUIInfoColor GetDiffuseColor() const { return m_info.diffuseColor; }

  bool HitTest(const CPoint& point) const
  {
    return CRect(m_posX, m_posY, m_posX + m_width, m_posY + m_height).PtInRect(point);
  }
  bool IsAllocated() const { return m_isAllocated != NO; }
  bool FailedToAlloc() const
  {
    return m_isAllocated == NORMAL_FAILED || m_isAllocated == LARGE_FAILED;
  }
  bool ReadyToRender() const;

protected:
  CGUITexture(float posX, float posY, float width, float height, const CTextureInfo& texture);
  CGUITexture(const CGUITexture& left);

  bool CalculateSize();
  bool AllocateOnDemand();
  bool UpdateAnimFrame(unsigned int currentTime);
  void Render(float left,
              float top,
              float right,
              float bottom,
              float u1,
              float v1,
              float u2,
              float v2,
              float u3,
              float v3);
  static void OrientateTexture(CRect &rect, float width, float height, int orientation);
  void ResetAnimState();

  // functions that our implementation classes handle
  virtual void Allocate() {}; ///< called after our textures have been allocated
  virtual void Free() {};     ///< called after our textures have been freed
  virtual void Begin(KODI::UTILS::COLOR::Color color) = 0;
  virtual void Draw(float* x,
                    float* y,
                    float* z,
                    const CRect& texture,
                    const CRect& diffuse,
                    int orientation) = 0;
  virtual void End() = 0;
  // The producer owns the item through this synchronous backend call.
  virtual void ConsumeDrawItem(GUITextureDrawItem& item);

  bool m_visible;
  KODI::UTILS::COLOR::Color m_diffuseColor;

  float m_posX;         // size of the frame
  float m_posY;
  float m_width;
  float m_height;
  float m_depth{0};

  // size used to get and release image from LargeTextureManager
  int m_requestWidth = REQUEST_SIZE_UNSET;
  int m_requestHeight = REQUEST_SIZE_UNSET;
  static constexpr int REQUEST_SIZE_UNSET = -1;

  CRect m_vertex;       // vertex coords to render
  float m_renderWidth;  // size of m_vertex before positioning (see GetRenderWidth)
  float m_renderHeight;
  bool m_invalid;       // if true, we need to recalculate
  bool m_use_cache;
  std::optional<bool> m_lastReadyState; // cached ready state for change detection
  unsigned char m_alpha;

  float m_frameWidth, m_frameHeight;          // size in pixels of the actual frame within the texture
  float m_texCoordsScaleU, m_texCoordsScaleV; // scale factor for pixel->texture coordinates

  // animations
  int m_currentLoop;
  unsigned int m_currentFrame;
  uint32_t m_lasttime;

  float m_diffuseU, m_diffuseV;           // size of the diffuse frame (in tex coords)
  float m_diffuseScaleU, m_diffuseScaleV; // scale factor of the diffuse frame (from texture coords to diffuse tex coords)
  CPoint m_diffuseOffset;                 // offset into the diffuse frame (it's not always the origin)

  bool m_allocateDynamically;
  enum ALLOCATE_TYPE { NO = 0, NORMAL, LARGE, NORMAL_FAILED, LARGE_FAILED };
  ALLOCATE_TYPE m_isAllocated;

  TEXTURE_SCALING m_scalingMethod{TEXTURE_SCALING::UNKNOWN};
  TEXTURE_SCALING m_diffuseScalingMethod{TEXTURE_SCALING::UNKNOWN};

  CTextureInfo m_info;
  CAspectRatio m_aspect;

  CTextureArray m_diffuse;
  CTextureArray m_texture;

  GUITextureDrawItem* m_drawItem{nullptr};

private:
  static CreateGUITextureFunc m_createGUITextureFunc;
  static DrawQuadFunc m_drawQuadFunc;
};
