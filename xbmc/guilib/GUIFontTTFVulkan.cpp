#include "GUIFontTTFVulkan.h"

#include "ServiceBroker.h"
#include "windowing/WinSystem.h"

#include "GUITextureVulkan.h"
#include "Texture.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include <ft2build.h>
#include FT_GLYPH_H

namespace
{
class VulkanFontTexture final : public CTexture
{
public:
  VulkanFontTexture(unsigned int width, unsigned int height)
    : CTexture(width, height, XB_FMT_RGBA8)
  {
    SetScalingMethod(TEXTURE_SCALING::LINEAR);
  }

  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int) override {}
};

} // namespace

CGUIFontTTFVulkan::CGUIFontTTFVulkan(const std::string& fontIdent) : CGUIFontTTF(fontIdent)
{
}

CGUIFontTTFVulkan::~CGUIFontTTFVulkan()
{
  m_dynamicCache.Flush();
  DeleteHardwareTexture();
}

void CGUIFontTTFVulkan::Register()
{
  CommitFactory(PrepareFactory());
}

CGUIFontTTF::Factory CGUIFontTTFVulkan::PrepareFactory()
{
  return [](const std::string& fontIdent) { return new CGUIFontTTFVulkan(fontIdent); };
}

void CGUIFontTTFVulkan::CommitFactory(CGUIFontTTF::Factory factory) noexcept
{
  CGUIFontTTF::RegisterFactory(std::move(factory));
}

bool CGUIFontTTFVulkan::FirstBegin()
{
  m_textureReady = m_texture != nullptr && m_texture->GetPixels() != nullptr;
  return m_textureReady;
}

void CGUIFontTTFVulkan::LastEnd()
{
  if (!m_textureReady || !m_texture)
    return;

  // SubmitDrawItem borrows geometry only for the synchronous sink call. Keep
  // the allocation local while flushing, so no in-flight draw borrows cached storage.
  GUITextureDrawItem item;
  item.quads.swap(m_quadScratch);
  for (const auto& translated : m_vertexTrans)
  {
    if (!translated.m_vertexBuffer || translated.m_vertexBuffer->bufferHandle == 0)
      continue;
    const auto it = m_buffers.find(translated.m_vertexBuffer->bufferHandle);
    if (it == m_buffers.end())
      continue;

    const auto& buffer = it->second;
    const auto& vertices = buffer.vertices;
    const GUIFontTTFVulkanGeometry::PreparedVertexTransform vertexTransform(
        translated.m_transform, translated.m_translateX, translated.m_translateY,
        translated.m_offsetX, translated.m_offsetY);
    item.texture = m_texture.get();
    item.diagnosticPrimitive = GUITextureDrawDiagnosticPrimitive::FONT_GLYPHS;
    item.depth = GUIFontTTFVulkanGeometry::DrawDepth(translated.m_transform);
    item.clip = GUIFontTTFVulkanGeometry::TransformClip(translated.m_transform,
                                                        translated.m_clip);
    item.hasClip = translated.m_clip.x2 > translated.m_clip.x1 &&
                   translated.m_clip.y2 > translated.m_clip.y1;
    const auto* winSystem = CServiceBroker::GetWinSystem();
    item.blendPolicy = ResolveGUITextureBlendPolicy(
        true, winSystem && winSystem->IsHdrComposite());

    // One draw item per run of same-coloured glyphs: a label's [COLOR] runs (a coloured
    // "SIZE:" followed by a white value) must keep their own colours, as each GL glyph vertex does.
    for (const auto& [runBegin, runEnd] : buffer.colorRuns)
    {
      item.quads.clear();
      item.quads.reserve((runEnd - runBegin) / 4);
      item.color = GUIFontTTFVulkanGeometry::PackVertexColor(vertices[runBegin]);
      for (size_t offset = runBegin; offset + 3 < runEnd; offset += 4)
      {
        GUITextureDrawQuad quad;
        for (size_t i = 0; i != 4; ++i)
        {
          const auto& source = vertices[offset + GUIFontTTFVulkanGeometry::VULKAN_QUAD_SOURCE_ORDER[i]];
          auto& destination = quad.vertices[i];
          const auto finalVertex = vertexTransform.Apply(source.x, source.y);
          destination.x = finalVertex.x;
          destination.y = finalVertex.y;
          destination.z = finalVertex.z;
          destination.u = source.u;
          destination.v = source.v;
        }
        quad.textureRect = CRect(0.0f, 0.0f, 1.0f, 1.0f);
        quad.diffuseRect = quad.textureRect;
        item.quads.push_back(quad);
      }
      if (!item.quads.empty())
        CGUITextureVulkan::SubmitDrawItem(item);
    }
  }

  // Retain ordinary label capacity, not arbitrarily large one-off text runs.
  item.quads.clear();
  if (item.quads.capacity() <= MAX_RETAINED_QUAD_BYTES / sizeof(GUITextureDrawQuad))
    item.quads.swap(m_quadScratch);
}

CVertexBuffer CGUIFontTTFVulkan::CreateVertexBuffer(const std::vector<SVertex>& vertices) const
{
  const auto handle = m_nextBuffer++;
  m_buffers.emplace(handle, CachedGlyphBuffer{
                                vertices, GUIFontTTFVulkanGeometry::GlyphColorRuns(vertices)});
  return CVertexBuffer(handle, vertices.size() / 4, this);
}

void CGUIFontTTFVulkan::DestroyVertexBuffer(CVertexBuffer& bufferHandle) const
{
  if (bufferHandle.bufferHandle != 0)
  {
    m_buffers.erase(bufferHandle.bufferHandle);
    bufferHandle.bufferHandle = 0;
  }
}

std::unique_ptr<CTexture> CGUIFontTTFVulkan::ReallocTexture(unsigned int& newHeight)
{
  newHeight = CTexture::PadPow2(newHeight);
  auto texture = std::make_unique<VulkanFontTexture>(m_textureWidth, newHeight);
  if (!texture || !texture->GetPixels())
    return nullptr;

  std::memset(texture->GetPixels(), 0, texture->GetTextureHeight() * texture->GetPitch());
  if (m_texture)
  {
    const auto rows = std::min(m_texture->GetTextureHeight(), texture->GetTextureHeight());
    const auto bytes = std::min(m_texture->GetPitch(), texture->GetPitch());
    for (unsigned int y = 0; y < rows; ++y)
      std::memcpy(texture->GetPixels() + y * texture->GetPitch(),
                  m_texture->GetPixels() + y * m_texture->GetPitch(), bytes);
    texture->MarkPixelsModified();
  }
  m_textureWidth = texture->GetWidth();
  m_textureHeight = texture->GetHeight();
  m_textureScaleX = 1.0f / m_textureWidth;
  m_textureScaleY = 1.0f / m_textureHeight;
  m_staticCache.Flush();
  m_dynamicCache.Flush();
  return texture;
}

bool CGUIFontTTFVulkan::CopyCharToTexture(FT_BitmapGlyph bitGlyph,
                                           unsigned int x1,
                                           unsigned int y1,
                                           unsigned int x2,
                                           unsigned int y2)
{
  if (!bitGlyph || !m_texture || !m_texture->GetPixels())
    return false;
  if (x2 <= x1 || y2 <= y1)
    return true;

  const auto bitmap = bitGlyph->bitmap;
  if (!bitmap.buffer)
    return false;
  auto* target = m_texture->GetPixels() + y1 * m_texture->GetPitch() + x1 * 4;
  const auto* source = bitmap.buffer;
  for (unsigned int y = y1; y < y2; ++y)
  {
    for (unsigned int x = x1; x < x2; ++x)
    {
      const auto alpha = source[x - x1];
      target[(x - x1) * 4 + 0] = 0xff;
      target[(x - x1) * 4 + 1] = 0xff;
      target[(x - x1) * 4 + 2] = 0xff;
      target[(x - x1) * 4 + 3] = alpha;
    }
    source += bitmap.pitch;
    target += m_texture->GetPitch();
  }
  m_texture->MarkPixelsModified();
  return true;
}

void CGUIFontTTFVulkan::DeleteHardwareTexture()
{
  m_texture.reset();
  m_buffers.clear();
  std::vector<GUITextureDrawQuad>().swap(m_quadScratch);
  m_textureReady = false;
}
