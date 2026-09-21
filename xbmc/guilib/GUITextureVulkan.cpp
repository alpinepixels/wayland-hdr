#include "GUITextureVulkan.h"

#include "ServiceBroker.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <utility>

CGUITextureVulkan::DrawSink CGUITextureVulkan::m_drawSink;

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
    item.color = color;
    item.depth = depth;
    item.blendPolicy = blending ? GUITextureBlendPolicy::ACCUMULATOR_SOURCE_OVER
                                : GUITextureBlendPolicy::OPAQUE;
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
    m_drawSink(item);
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
    m_drawSink(item);
}
