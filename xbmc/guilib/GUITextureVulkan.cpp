#include "GUITextureVulkan.h"

#include "cores/VideoPlayer/GuiCompositionColorDomain.h"
#include "rendering/RenderSystem.h"
#include "ServiceBroker.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <utility>

CGUITextureVulkan::DrawSink CGUITextureVulkan::m_drawSink;
CGUITextureVulkan::DrawDiagnostics CGUITextureVulkan::m_drawDiagnostics;
bool CGUITextureVulkan::m_captureDrawDiagnostics{};

void CGUITextureVulkan::Register()
{
  CommitRegistration(PrepareRegistration());
}

CGUITextureVulkan::Registration CGUITextureVulkan::PrepareRegistration()
{
  return {CGUITextureVulkan::CreateTexture, [](const CRect& coords,
                                               KODI::UTILS::COLOR::Color color,
                                               CTexture* texture,
                                               const CRect* texCoords,
                                               float depth,
                                               bool blending) {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
        RENDER_ORDER_FRONT_TO_BACK)
      return;

    GUITextureDrawItem item;
    item.texture = texture;
    item.diagnosticPrimitive = texture ? GUITextureDrawDiagnosticPrimitive::TEXTURED_GEOMETRY
                                       : GUITextureDrawDiagnosticPrimitive::SOLID_COLOR_GEOMETRY;
    item.color = color;
    item.depth = depth;
    const auto* winSystem = CServiceBroker::GetWinSystem();
    item.blendPolicy = ResolveGUITextureBlendPolicy(
        blending, winSystem && winSystem->IsHdrComposite());
    GUITextureDrawQuad quad;
    quad.textureRect = texCoords ? *texCoords : CRect(0.0f, 0.0f, 1.0f, 1.0f);
    quad.diffuseRect = quad.textureRect;
    quad.vertices = {{{coords.x1, coords.y1, depth, quad.textureRect.x1, quad.textureRect.y1},
                      {coords.x2, coords.y1, depth, quad.textureRect.x2, quad.textureRect.y1},
                      {coords.x2, coords.y2, depth, quad.textureRect.x2, quad.textureRect.y2},
                      {coords.x1, coords.y2, depth, quad.textureRect.x1, quad.textureRect.y2}}};
    item.quads.push_back(quad);
    CGUITextureVulkan::SubmitDrawItem(item);
  }};
}

void CGUITextureVulkan::CommitRegistration(Registration registration) noexcept
{
  CGUITexture::Register(std::move(registration.first), std::move(registration.second));
}

CGUITexture* CGUITextureVulkan::CreateTexture(float posX,
                                              float posY,
                                              float width,
                                              float height,
                                              const CTextureInfo& texture)
{
  return new CGUITextureVulkan(posX, posY, width, height, texture);
}

void CGUITextureVulkan::SetDrawSink(DrawSink sink)
{
  m_drawSink = std::move(sink);
}

void CGUITextureVulkan::ClearDrawSink()
{
  m_drawSink = {};
}

void CGUITextureVulkan::SubmitDrawItem(const GUITextureDrawItem& item)
{
  if (m_drawSink)
  {
    auto diagnosticItem = item;
    diagnosticItem.sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
    const auto origin = GetGUITextureDrawDiagnosticOrigin();
    diagnosticItem.diagnosticWindowId = origin.windowId;
    diagnosticItem.diagnosticControlId = origin.controlId;
    diagnosticItem.diagnosticParentControlId = origin.parentControlId;
    diagnosticItem.diagnosticControlType = origin.controlType;
    AccumulateDrawDiagnostics(diagnosticItem);
    ++CRenderSystemBase::m_GUIElementCount;
    m_drawSink(diagnosticItem);
  }
}

void CGUITextureVulkan::BeginDrawDiagnosticCapture() noexcept
{
  m_drawDiagnostics = {};
  m_captureDrawDiagnostics = true;
}

CGUITextureVulkan::DrawDiagnostics CGUITextureVulkan::EndDrawDiagnosticCapture() noexcept
{
  m_captureDrawDiagnostics = false;
  return m_drawDiagnostics;
}

void CGUITextureVulkan::AccumulateDrawDiagnostics(const GUITextureDrawItem& item) noexcept
{
  if (!m_captureDrawDiagnostics)
    return;

  ++m_drawDiagnostics.items;
  m_drawDiagnostics.quads += item.quads.size();
  if (!item.texture)
    ++m_drawDiagnostics.missingTexture;
  if (item.diffuse)
    ++m_drawDiagnostics.diffuse;
  if (item.hasClip)
    ++m_drawDiagnostics.clipped;
  switch (item.blendPolicy)
  {
    case GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER:
      ++m_drawDiagnostics.accumulatorBlend;
      break;
    case GUITextureBlendPolicy::OPAQUE:
      ++m_drawDiagnostics.opaqueBlend;
      break;
    case GUITextureBlendPolicy::HDR_SOURCE_OVER:
      ++m_drawDiagnostics.hdrBlend;
      break;
  }
  const auto alpha = static_cast<unsigned int>((item.color >> 24) & 0xff);
  if (alpha == 0)
    ++m_drawDiagnostics.alphaZero;
  else if (alpha != 0xff)
    ++m_drawDiagnostics.alphaPartial;

  for (const auto& quad : item.quads)
  {
    for (const auto& vertex : quad.vertices)
    {
      ++m_drawDiagnostics.vertices;
      if (!m_drawDiagnostics.hasBounds)
      {
        m_drawDiagnostics.minX = m_drawDiagnostics.maxX = vertex.x;
        m_drawDiagnostics.minY = m_drawDiagnostics.maxY = vertex.y;
        m_drawDiagnostics.hasBounds = true;
      }
      else
      {
        m_drawDiagnostics.minX = std::min(m_drawDiagnostics.minX, vertex.x);
        m_drawDiagnostics.minY = std::min(m_drawDiagnostics.minY, vertex.y);
        m_drawDiagnostics.maxX = std::max(m_drawDiagnostics.maxX, vertex.x);
        m_drawDiagnostics.maxY = std::max(m_drawDiagnostics.maxY, vertex.y);
      }
    }
  }
}

CGUITextureVulkan::CGUITextureVulkan(float posX,
                                     float posY,
                                     float width,
                                     float height,
                                     const CTextureInfo& texture)
  : CGUITexture(posX, posY, width, height, texture)
{
}

CGUITextureVulkan* CGUITextureVulkan::Clone() const
{
  return new CGUITextureVulkan(*this);
}

void CGUITextureVulkan::ConsumeDrawItem(const GUITextureDrawItem& item)
{
  if (m_drawSink)
  {
    auto diagnosticItem = item;
    diagnosticItem.sourceColorDomain = KODI::VIDEO::GuiSourceColorDomain::KodiGuiConvention();
    const auto origin = GetGUITextureDrawDiagnosticOrigin();
    diagnosticItem.diagnosticWindowId = origin.windowId;
    diagnosticItem.diagnosticControlId = origin.controlId;
    diagnosticItem.diagnosticParentControlId = origin.parentControlId;
    diagnosticItem.diagnosticControlType = origin.controlType;
    AccumulateDrawDiagnostics(diagnosticItem);
    ++CRenderSystemBase::m_GUIElementCount;
    m_drawSink(diagnosticItem);
  }
}
