#pragma once

#include "GUITexture.h"

#include <functional>
#include <utility>

class CGUITextureVulkan : public CGUITexture
{
public:
  using DrawSink = std::function<void(const GUITextureDrawItem&)>;
  using Registration = std::pair<CreateGUITextureFunc, DrawQuadFunc>;

  static void Register();
  [[nodiscard]] static Registration PrepareRegistration();
  static void CommitRegistration(Registration registration) noexcept;
  static CGUITexture* CreateTexture(float posX,
                                    float posY,
                                    float width,
                                    float height,
                                    const CTextureInfo& texture);
  static void SetDrawSink(DrawSink sink);
  static void ClearDrawSink();
  static void SubmitDrawItem(const GUITextureDrawItem& item);

  CGUITextureVulkan(float posX,
                    float posY,
                    float width,
                    float height,
                    const CTextureInfo& texture);
  ~CGUITextureVulkan() override = default;

  CGUITextureVulkan* Clone() const override;

protected:
  void Begin(KODI::UTILS::COLOR::Color color) override {}
  void Draw(float* x,
            float* y,
            float* z,
            const CRect& texture,
            const CRect& diffuse,
            int orientation) override
  {
  }
  void End() override {}
  void ConsumeDrawItem(const GUITextureDrawItem& item) override;

private:
  CGUITextureVulkan(const CGUITextureVulkan&) = default;
  static DrawSink m_drawSink;
};
