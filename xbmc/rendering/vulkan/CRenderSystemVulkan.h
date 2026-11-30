#pragma once

#include "VulkanRuntimeBundle.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRendererFactory.h"
#include "guilib/GUITextureVulkan.h"
#include "rendering/RenderSystem.h"

#include <atomic>
#include <functional>
#include <optional>
#include <string>

class CGUIFontTTF;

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

class CRenderSystemVulkan : public CRenderSystemBase
{
public:
  struct HostActivationTicket
  {
    uint64_t value{};

    [[nodiscard]] bool IsValid() const noexcept { return value != 0; }
  };

  CRenderSystemVulkan() = default;
  ~CRenderSystemVulkan() override = default;

  [[nodiscard]] RenderBackend GetRenderBackend() const override { return RenderBackend::VULKAN; }
  bool InitRenderSystem() override;
  bool DestroyRenderSystem() override;
  bool ResetRenderSystem(int width, int height) override;
  bool BeginRender() override;
  //! Open a settled offscreen GUI recording scope without progressing native presentation.
  [[nodiscard]] bool BeginOwnerGuiRecording();
  bool EndRender() override;
  [[nodiscard]] VulkanGuiFrameStatus BeginGuiFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus EndGuiFrame() noexcept;
  [[nodiscard]] VulkanGuiFrameStatus CancelGuiFrame() noexcept;
  [[nodiscard]] bool HasRecordedGuiClear() const noexcept;
  bool RecordGuiSubtitleContent(uint64_t epoch, uint64_t revision) noexcept override;
  [[nodiscard]] bool HasCurrentGuiSubtitleContent(uint64_t epoch,
                                                  uint64_t revision) const noexcept override;
  //! Observe reusable completed GUI content without acquiring ownership.
  //! Valid only within the current deferred GUI admission opportunity.
  [[nodiscard]] bool CanReuseCurrentGuiPublication() const noexcept;
  [[nodiscard]] bool CanReuseCurrentGuiOnlyPublication() const noexcept;
  void SetGuiAdmissionDeferred(bool deferred) noexcept { m_guiAdmissionDeferred = deferred; }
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
  bool RequiresTextureSourceRetention() const override { return true; }
  bool ConsumeGuiReconstructionRequest() noexcept override
  {
    return m_guiReconstructionRequested.exchange(false, std::memory_order_acq_rel);
  }
  void Project(float& x, float& y, float& z) override;
  std::string GetShaderPath(const std::string& filename) override;

  [[nodiscard]] bool AttachRuntimeBundle(VulkanRuntimeBundle& bundle) noexcept;
  [[nodiscard]] bool AttachRuntimeBundle(VulkanRuntimeBundle& bundle,
                                         CRenderManager& renderManager) noexcept;
  [[nodiscard]] std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle& bundle, CRenderManager* renderManager = nullptr) noexcept;
  void CommitHostActivation(HostActivationTicket ticket) noexcept;
  void CancelHostActivation(HostActivationTicket ticket) noexcept;
  [[nodiscard]] bool AttachGuiFrameBridge(VulkanGuiFrameBridge& bridge) noexcept;
  void DetachRuntimeBundle() noexcept;
  void DetachGuiFrameBridge() noexcept;
  [[nodiscard]] VulkanRuntimeBundle* RuntimeBundle() const noexcept { return m_bundle; }
  [[nodiscard]] const VulkanGuiRenderState& RenderState() const noexcept { return m_state; }
  [[nodiscard]] bool IsFrameOpen() const noexcept { return m_state.frameOpen; }

private:
  [[nodiscard]] bool BeginRenderScope();
  [[nodiscard]] bool CanReuseCurrentGuiPublicationForMode(
      bool videoExpected) const noexcept;
  [[nodiscard]] bool FlushPendingGuiClear() noexcept;
  [[nodiscard]] bool ShouldSuppressGuiRendering() const noexcept;
  void SubmitGuiTextureDrawItem(const GUITextureDrawItem& item,
                                VulkanGuiFrameBridge& bridge) noexcept;
  void RecordGuiSuppressionTransition(bool suppressed) noexcept;
  struct PreparedHostActivation
  {
    HostActivationTicket ticket;
    VulkanRuntimeBundle* bundle{};
    VulkanGuiFrameBridge* guiBridge{};
    CGUITextureVulkan::DrawSink drawSink;
    CGUITextureVulkan::Registration textureRegistration;
    std::function<CGUIFontTTF*(const std::string&)> fontFactory;
    OVERLAY::COverlayFactory overlayFactory;
    CRenderManager* renderManager{};
    VIDEOPLAYER::RendererCreationContext rendererContext;
    std::string vendor;
    std::string renderer;
    std::string version;
    int versionMajor{};
    int versionMinor{};
    uint32_t maxTextureSize{};
  };

  VulkanRuntimeBundle* m_bundle{};
  VulkanGuiFrameBridge* m_guiBridge{};
  std::optional<PreparedHostActivation> m_preparedHostActivation;
  std::atomic_bool m_guiReconstructionRequested{false};
  bool m_guiAdmissionDeferred{};
  bool m_guiFrameSuppressed{};
  bool m_videoOnlyGuiSuppressionRecorded{};
  uint64_t m_nextHostActivationTicket{};
  VulkanGuiRenderState m_state;
  VulkanGuiRenderState m_savedState;
};

} // namespace KODI::RENDERING::VULKAN
