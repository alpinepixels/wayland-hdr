#pragma once

#include "GUIFontTTF.h"

#include <unordered_map>
#include <vector>

class CGUIFontTTFVulkan final : public CGUIFontTTF
{
public:
  explicit CGUIFontTTFVulkan(const std::string& fontIdent);
  ~CGUIFontTTFVulkan() override;

  static void Register();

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
