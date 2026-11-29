#pragma once

#include "GUITexture.h"

#include <cstddef>
#include <functional>
#include <utility>

class CGUITextureVulkan : public CGUITexture
{
public:
  // Synchronous borrowed draw: the sink must not retain the item or its geometry.
  using DrawSink = std::function<void(const GUITextureDrawItem&)>;
  using Registration = std::pair<CreateGUITextureFunc, DrawQuadFunc>;

  struct DrawDiagnostics
  {
    std::size_t items{};
    std::size_t quads{};
    std::size_t vertices{};
    std::size_t missingTexture{};
    std::size_t diffuse{};
    std::size_t clipped{};
    std::size_t accumulatorBlend{};
    std::size_t opaqueBlend{};
    std::size_t hdrBlend{};
    std::size_t alphaZero{};
    std::size_t alphaPartial{};
    float minX{};
    float minY{};
    float maxX{};
    float maxY{};
    bool hasBounds{};
  };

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
  // Stamp producer metadata in place without taking ownership of the quad storage.
  static void SubmitDrawItem(GUITextureDrawItem& item);
  static void BeginDrawDiagnosticCapture() noexcept;
  [[nodiscard]] static DrawDiagnostics EndDrawDiagnosticCapture() noexcept;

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
  void ConsumeDrawItem(GUITextureDrawItem& item) override;

private:
  static void AccumulateDrawDiagnostics(const GUITextureDrawItem& item) noexcept;
  CGUITextureVulkan(const CGUITextureVulkan&) = default;
  static DrawSink m_drawSink;
  static DrawDiagnostics m_drawDiagnostics;
  static bool m_captureDrawDiagnostics;
};
