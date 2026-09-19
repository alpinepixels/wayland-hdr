#pragma once

#include "VulkanRuntimeBundle.h"
#include "rendering/RenderSystem.h"

namespace KODI::RENDERING::VULKAN
{

class VulkanGuiFrameBridge;

struct VulkanGuiRenderState
{
  CRect viewport;
  CRect scissor;
  CPoint camera;
  int screenWidth{};
  int screenHeight{};
  float stereoFactor{};
  KODI::UTILS::COLOR::Color clearColor{};
  DepthCulling depthCulling{DepthCulling::OFF};
  bool scissorEnabled{};
  bool clearRequested{};
  uint64_t frameGeneration{};
  uint64_t runtimeGeneration{};
  bool frameOpen{};
};

class CRenderSystemVulkan final : public CRenderSystemBase
{
public:
  CRenderSystemVulkan() = default;
  ~CRenderSystemVulkan() override = default;

  bool InitRenderSystem() override;
  bool DestroyRenderSystem() override;
  bool ResetRenderSystem(int width, int height) override;
  bool BeginRender() override;
  bool EndRender() override;
  void PresentRender(bool rendered, bool videoLayer) override;
  void InvalidateColorBuffer() override;
  bool ClearBuffers(KODI::UTILS::COLOR::Color color) override;
  bool IsExtSupported(const char* extension) const override;
  void SetViewPort(const CRect& viewPort) override;
  void GetViewPort(CRect& viewPort) override;
  void RestoreViewPort() override;
  bool ScissorsCanEffectClipping() override;
  CRect ClipRectToScissorRect(const CRect& rect) override;
  void SetScissors(const CRect& rect) override;
  void ResetScissors() override;
  void SetDepthCulling(DepthCulling culling) override;
  void CaptureStateBlock() override;
  void ApplyStateBlock() override;
  void SetCameraPosition(const CPoint& camera,
                         int screenWidth,
                         int screenHeight,
                         float stereoFactor = 0.0f) override;
  bool SupportsNPOT(bool dxt) const override;
  bool SupportsStereo(RenderStereoMode mode) const override;
  void Project(float& x, float& y, float& z) override;
  std::string GetShaderPath(const std::string& filename) override;

  [[nodiscard]] bool AttachRuntimeBundle(VulkanRuntimeBundle& bundle) noexcept;
  [[nodiscard]] bool AttachRuntimeBundle(VulkanRuntimeBundle& bundle,
                                         CRenderManager& renderManager) noexcept;
  [[nodiscard]] bool AttachGuiFrameBridge(VulkanGuiFrameBridge& bridge) noexcept;
  void DetachRuntimeBundle() noexcept { m_bundle = nullptr; }
  void DetachGuiFrameBridge() noexcept { m_guiBridge = nullptr; }
  [[nodiscard]] VulkanRuntimeBundle* RuntimeBundle() const noexcept { return m_bundle; }
  [[nodiscard]] const VulkanGuiRenderState& RenderState() const noexcept { return m_state; }
  [[nodiscard]] bool IsFrameOpen() const noexcept { return m_state.frameOpen; }

private:
  VulkanRuntimeBundle* m_bundle{};
  VulkanGuiFrameBridge* m_guiBridge{};
  VulkanGuiRenderState m_state;
  VulkanGuiRenderState m_savedState;
};

} // namespace KODI::RENDERING::VULKAN
