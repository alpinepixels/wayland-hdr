#pragma once

#include "VulkanRuntimeExecutionAuthority.h"
#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "windowing/RuntimeOutputRequest.h"

#include <map>
#include <optional>

class CTestVulkanNativeTransportAccess;

namespace KODI::RENDERING::VULKAN
{
class VulkanVideoRenderer final : public CBaseRenderer
{
public:
  static CBaseRenderer* Create(CVideoBuffer* buffer,
                               const VIDEOPLAYER::RendererCreationContext& context);
  static void Register();

  VulkanVideoRenderer(VulkanRuntimeVideoGraph& graph,
                      std::shared_ptr<std::atomic_bool> runtimeValid,
                      std::shared_ptr<VulkanRuntimeExecutionAuthority> executionAuthority = {}) noexcept
    : m_graph(&graph),
      m_runtimeValid(std::move(runtimeValid)),
      m_executionAuthority(std::move(executionAuthority))
  {
  }
  ~VulkanVideoRenderer() override = default;

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  CRenderInfo GetRenderInfo() override;
  RendererSubmissionCapacity GetSubmissionCapacity() const override;
  bool IsConfigured() override;
  // Native Vulkan video is consumed by the non-GUI RenderManager pass and is
  // then composed with GUI content by the Vulkan runtime. It is neither a
  // legacy GUI-layer renderer nor an independent hardware video plane.
  bool IsGuiLayer() override { return false; }
  bool VideoBypassesFramebuffer() override { return false; }
  // The runtime composes each video frame with the retained GUI target, so the GUI does not
  // have to be redrawn when only the video advances. Reporting a video layer lets the GUI skip
  // clean frames instead of redrawing the whole screen every render pass.
  bool HasVideoPlane() override { return true; }
  // Libplacebo executes an interlaced Bob frame as an exact FIELD0/FIELD1 pair.
  // This is RenderManager's existing double-pass capability signal.
  bool WantsDoublePass() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  void AddVideoPicture(const VideoPicture&, const RenderFrameHandle&) override {}
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution) override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& request) const override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::QualifiedVideoExecution& execution) const override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output,
      const KODI::VIDEO::OutputImageDescriptionContract* imageDescription) override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignalForRuntimeRequest(
      const KODI::VIDEO::VideoOutputColorState& output,
      const KODI::VIDEO::OutputImageDescriptionContract* imageDescription,
      const KODI::WINDOWING::RuntimeOutputRequest* runtimeOutputRequest) override;
  void SetCurrentSourceLifetimeAuthority(
      const ::VideoSourceLifetimeIdentity& lifetime) noexcept override;
  RendererRetirementNotificationStatus RetireFrame(
      const RenderFrameHandle& handle, RendererRetirementReason reason) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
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
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override;

  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override;

  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override
  {
    PrepareQualifiedOutputRenderTarget(handle, 0);
  }

  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle,
                                          uint32_t fieldFlags) override;

  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }

  [[nodiscard]] static unsigned int RenderManagerBufferCountForProducerCapacity(
      uint32_t producerCapacity) noexcept;

private:
  friend class ::CTestVulkanNativeTransportAccess;

  struct OutputSignalAcknowledgement
  {
    KODI::VIDEO::VideoOutputColorState output;
    std::optional<KODI::VIDEO::OutputImageDescriptionContract> imageDescription;
    VulkanRuntimeVideoGraph* graph{};
    std::shared_ptr<std::atomic_bool> runtimeValidity;
    std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy;
    uint64_t runtimeGeneration{};
    uint64_t rendererExecutionGeneration{};
    VulkanRuntimeExecutionAuthority::Lease executionLease;
  };

  struct ConfigurationKey
  {
    uint32_t width{};
    uint32_t height{};
    KODI::VIDEO::VideoSourceLayoutKind layoutKind{
        KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN};
    uint32_t codedWidth{};
    uint32_t codedHeight{};
    AVPixelFormat pixelFormat{AV_PIX_FMT_NONE};
    uint8_t planeCount{};
    uint8_t storageDepth{};
    KODI::VIDEO::VideoSourceScanType executionScan{
        KODI::VIDEO::VideoSourceScanType::UNKNOWN};
    KODI::VIDEO::VideoSourceFactOrigin executionScanOrigin{
        KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED};

    [[nodiscard]] static ConfigurationKey FromPicture(const VideoPicture& picture) noexcept;
    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] bool operator==(const ConfigurationKey&) const noexcept = default;
  };

  struct FrameOutputPreparationRecord
  {
    ::VideoPictureIdentity source;
    KODI::VIDEO::OutputEncoding encoding{KODI::VIDEO::OutputEncoding::INVALID};
    std::optional<KODI::VIDEO::OutputColorRange> outputRange;
    VulkanRuntimeVideoGraph* graph{};
  };

  struct OutputPreparationPublicationIdentity
  {
    const VulkanRuntimeVideoGraph* graph{};
    GraphicsExecutionContextIdentity executionContext;
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
  };

  [[nodiscard]] VulkanRuntimeVideoGraph* FrameGraphForOutputPreparation(
      const RenderFrameHandle& handle) const noexcept;

  void PublishOutputPreparationTarget(VulkanRuntimeVideoGraph& graph,
                                      const RenderFrameHandle& handle,
                                      uint32_t fieldFlags) noexcept;

  void RetireOutputPreparationTarget() noexcept;

  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner
      m_outputPreparationTargetProducer;

  std::map<std::pair<int, uint64_t>, FrameOutputPreparationRecord>
      m_frameOutputPreparation;

  std::optional<OutputPreparationPublicationIdentity>
      m_outputPreparationPublicationIdentity;

  VulkanRuntimeVideoGraph* m_graph{};
  std::shared_ptr<std::atomic_bool> m_runtimeValid;
  std::shared_ptr<VulkanRuntimeExecutionAuthority> m_executionAuthority;
  std::optional<OutputSignalAcknowledgement> m_outputSignalAcknowledgement;
  std::map<std::pair<int, uint64_t>, VulkanRuntimeExecutionAuthority::Lease>
      m_frameExecutionLeases;
  std::optional<::VideoSourceLifetimeIdentity> m_sourceLifetime;
  bool m_configured{};
  std::optional<ConfigurationKey> m_configurationKey;

  [[nodiscard]] VulkanRuntimeExecutionAuthority::Lease AcquireConfigurationLease() const noexcept;
  [[nodiscard]] static std::pair<int, uint64_t> FrameKey(const RenderFrameHandle& handle) noexcept
  {
    return {handle.index, handle.generation};
  }
};
} // namespace KODI::RENDERING::VULKAN
