#pragma once

#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"

namespace KODI::RENDERING::VULKAN
{
class VulkanVideoRenderer final : public CBaseRenderer
{
public:
  static CBaseRenderer* Create(CVideoBuffer* buffer,
                               const VIDEOPLAYER::RendererCreationContext& context);
  static void Register();

  VulkanVideoRenderer(VulkanRuntimeVideoGraph& graph,
                      std::shared_ptr<std::atomic_bool> runtimeValid) noexcept
    : m_graph(&graph), m_runtimeValid(std::move(runtimeValid))
  {
  }
  ~VulkanVideoRenderer() override = default;

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_configured && m_graph != nullptr; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  void AddVideoPicture(const VideoPicture&, const RenderFrameHandle&) override {}
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override {}
  void RenderUpdate(const RenderFrameHandle& handle,
                    const RenderFrameHandle& handle2,
                    bool clear,
                    unsigned int flags,
                    unsigned int alpha) override;
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  bool ConfigChanged(const VideoPicture&) override { return true; }
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }

private:
  VulkanRuntimeVideoGraph* m_graph{};
  std::shared_ptr<std::atomic_bool> m_runtimeValid;
  bool m_configured{};
  bool m_submissionPending{};
  VideoPictureIdentity m_submissionIdentity;
  RenderFrameHandle m_submissionHandle;
};
} // namespace KODI::RENDERING::VULKAN
