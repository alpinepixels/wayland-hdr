#pragma once

#include "VulkanRuntimeExecutionAuthority.h"
#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoOutputCoordinator.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "windowing/RuntimeOutputRequest.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

class CTestVulkanNativeTransportAccess;
class CVulkanVideoRendererRecordTestAccess;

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
  [[nodiscard]] bool SupportsIndependentPlayerGuiReuse() const override
  {
    return true;
  }
  // Libplacebo executes an interlaced Bob frame as an exact FIELD0/FIELD1 pair.
  // This is RenderManager's existing double-pass capability signal.
  bool WantsDoublePass() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  void AddVideoPicture(const VideoPicture&, const RenderFrameHandle&) override {}
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution) override;
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::RendererQualifiedExecutionAdmission admission) override;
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
  bool RequestProcessingReexecution(
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoPresentationWorkTicket& predecessor,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor,
      const KODI::VIDEO::VideoProcessingColorState& processing) override;
  RendererProcessingReexecutionStatus ObserveProcessingReexecution(
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor) override;
  void RetireSupersededProcessingOutputs(
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoPresentationWorkTicket& successor) override;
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
  KODI::VIDEO::RendererColorCapabilities GetPlanningColorCapabilities() const override;

  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override;

  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  ObserveOutputPreparationRenderTarget(
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& field) const override;

  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override
  {
    PrepareQualifiedOutputRenderTarget(handle, 0);
  }

  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle,
                                          uint32_t fieldFlags) override;

  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD method) const override;
  bool Supports(ERENDERFEATURE feature) const override;

  [[nodiscard]] static unsigned int RenderManagerBufferCountForProducerCapacity(
      uint32_t producerCapacity) noexcept;

private:
  friend class ::CTestVulkanNativeTransportAccess;

  struct OutputSignalAcknowledgement
  {
    KODI::VIDEO::VideoOutputColorState output;
    std::optional<KODI::VIDEO::OutputImageDescriptionContract> imageDescription;
    VulkanRuntimeVideoGraph* fallbackGraph{};
    std::shared_ptr<std::atomic_bool> runtimeValidity;
    std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy;
    uint64_t runtimeGeneration{};
    uint64_t rendererExecutionGeneration{};
    VulkanRuntimeExecutionAuthority::Lease executionLease;
    VulkanRuntimeExecutionAuthority::GraphLifetimePin graphLifetimePin;

    [[nodiscard]] VulkanRuntimeVideoGraph* Graph() const noexcept
    {
      return graphLifetimePin ? graphLifetimePin.Graph() : fallbackGraph;
    }
  };

  struct AdmissionContext final : KODI::VIDEO::RendererQualifiedExecutionAdmissionContext
  {
    static const void* TypeTag() noexcept
    {
      static const char tag{};
      return &tag;
    }
    [[nodiscard]] const void* BackendTypeTag() const noexcept override { return TypeTag(); }

    VideoPictureIdentity identity;
    RenderFrameHandle handle;
    uint64_t rendererGeneration{};
    uint64_t rendererExecutionGeneration{};
    KODI::VIDEO::VideoOutputColorState output;
    std::optional<KODI::VIDEO::RendererOutputExecutionBinding> outputBinding;
    VulkanRuntimeExecutionAuthority::Route route{VulkanRuntimeExecutionAuthority::Route::ACTIVE};
    KODI::VIDEO::OutputOwnerInstanceIdentity owner;
    uint64_t runtimeGeneration{};
    uint64_t authorityGeneration{};
    GraphicsExecutionContextIdentity executionContext;
    VulkanRuntimeExecutionAuthority::Lease executionLease;
    VulkanRuntimeExecutionAuthority::GraphLifetimePin graphLifetimePin;
    // Declared after the pin so destruction releases the graph operation claim first.
    VulkanRuntimeVideoGraph::OperationClaim graphOperationClaim;
  };

  [[nodiscard]] KODI::VIDEO::RendererQualifiedExecutionAdmission AttachAdmissionContext(
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::RendererQualifiedExecutionAdmission admission,
      const OutputSignalAcknowledgement& acknowledgement,
      VulkanRuntimeVideoGraph::OperationClaim operationClaim) const;
  [[nodiscard]] RendererSubmissionResult SubmitVideoPictureWithClaim(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      VulkanRuntimeVideoGraph::OperationClaim& operationClaim);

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
    uint64_t rendererExecutionGeneration{};
    uint64_t runtimeGeneration{};
  };

  struct OutputPreparationPublicationIdentity
  {
    const VulkanRuntimeVideoGraph* graph{};
    GraphicsExecutionContextIdentity executionContext;
    uint64_t targetGeneration{};
    uint64_t imageGeneration{};
    uint64_t publicationIdentity{};
    ::VideoPictureIdentity source;
    uint64_t rendererExecutionGeneration{};
    uint64_t runtimeGeneration{};
    uint64_t producerPublicationGeneration{};
    // Diagnostic lineage copied from the exact completed target. These fields
    // do not participate in retirement authority; the identity above remains
    // the production equality contract.
    KODI::VIDEO::GuiCompositionColorDomain targetColor;
    uint64_t producerCompletionValue{};
    uint64_t producerCompletionGeneration{};
    uint64_t executionOwner{};
    uint64_t authorityGeneration{};
    uint8_t executionRoute{};

    [[nodiscard]] bool operator==(
        const OutputPreparationPublicationIdentity& other) const noexcept
    {
      return graph == other.graph && executionContext == other.executionContext &&
             targetGeneration == other.targetGeneration && imageGeneration == other.imageGeneration &&
             publicationIdentity == other.publicationIdentity && source == other.source &&
             rendererExecutionGeneration == other.rendererExecutionGeneration &&
             runtimeGeneration == other.runtimeGeneration &&
             producerPublicationGeneration == other.producerPublicationGeneration;
    }
  };

  struct FrameExecutionRecord final
  {
    FrameExecutionRecord(
        const RenderFrameHandle& frameHandle,
        const ::VideoPictureIdentity& frameSource,
        uint64_t executionGeneration,
        uint64_t frameRuntimeGeneration,
        std::optional<KODI::VIDEO::VideoPresentationWorkTicket> ticket,
        VulkanRuntimeExecutionAuthority::Lease lease,
        VulkanRuntimeVideoGraph* fallbackGraph) noexcept
      : handle(frameHandle),
        source(frameSource),
        rendererExecutionGeneration(executionGeneration),
        runtimeGeneration(frameRuntimeGeneration),
        workTicket(std::move(ticket)),
        executionLease(std::move(lease)),
        fallbackGraph(fallbackGraph)
    {
    }

    [[nodiscard]] VulkanRuntimeVideoGraph* GraphForExecution() const noexcept;

    [[nodiscard]] std::optional<FrameOutputPreparationRecord> OutputPreparation() const
    {
      std::lock_guard lock(mutex);
      return outputPreparation;
    }

    [[nodiscard]] bool SetOutputPreparation(const FrameOutputPreparationRecord& preparation)
    {
      if (preparation.source != source || preparation.graph != GraphForExecution() ||
          preparation.rendererExecutionGeneration != rendererExecutionGeneration ||
          preparation.runtimeGeneration != runtimeGeneration)
        return false;
      std::lock_guard lock(mutex);
      outputPreparation = preparation;
      return true;
    }

    [[nodiscard]] std::optional<OutputPreparationPublicationIdentity>
    OutputPublicationIdentity() const
    {
      std::lock_guard lock(mutex);
      return outputPublicationIdentity;
    }

    void SetOutputPublicationIdentity(
        const OutputPreparationPublicationIdentity& identity)
    {
      if (identity.source != source ||
          identity.rendererExecutionGeneration != rendererExecutionGeneration ||
          identity.runtimeGeneration != runtimeGeneration)
        return;
      std::lock_guard lock(mutex);
      outputPublicationIdentity = identity;
    }

    [[nodiscard]] std::shared_ptr<const VulkanRuntimeVideoGraph::ProcessingReexecutionInputs>
    ReexecutionInputs() const
    {
      std::lock_guard lock(mutex);
      return reexecutionInputs;
    }

    // The ticket RenderManager currently presents this record under: the admitted ticket, or
    // the most recently promoted processing successor.
    [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket> PresentedWorkTicket()
        const
    {
      std::lock_guard lock(mutex);
      return promotedWorkTicket ? promotedWorkTicket : workTicket;
    }

    void SetPromotedWorkTicket(const KODI::VIDEO::VideoPresentationWorkTicket& ticket)
    {
      std::lock_guard lock(mutex);
      promotedWorkTicket = ticket;
    }

    void SetReexecutionInputs(
        std::shared_ptr<const VulkanRuntimeVideoGraph::ProcessingReexecutionInputs> inputs)
    {
      std::lock_guard lock(mutex);
      reexecutionInputs = std::move(inputs);
    }

    void ClearOutputPreparation()
    {
      std::lock_guard lock(mutex);
      outputPreparation.reset();
      outputPublicationIdentity.reset();
    }

    const RenderFrameHandle handle;
    const ::VideoPictureIdentity source;
    const uint64_t rendererExecutionGeneration;
    const uint64_t runtimeGeneration;
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
    VulkanRuntimeExecutionAuthority::Lease executionLease;
    VulkanRuntimeVideoGraph* const fallbackGraph;

  private:
    mutable std::mutex mutex;
    std::optional<FrameOutputPreparationRecord> outputPreparation;
    std::optional<OutputPreparationPublicationIdentity> outputPublicationIdentity;
    // The executed operation's inputs, for a successor-ticket re-execution while this record
    // (the slot's backend retention) lives. Released with the record.
    std::shared_ptr<const VulkanRuntimeVideoGraph::ProcessingReexecutionInputs>
        reexecutionInputs;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> promotedWorkTicket;
  };

  using FrameExecutionRecordPtr = std::shared_ptr<FrameExecutionRecord>;

  [[nodiscard]] FrameExecutionRecordPtr FindFrameRecord(
      const RenderFrameHandle& handle,
      uint64_t rendererExecutionGeneration = 0) const;
  [[nodiscard]] bool InsertFrameRecord(const FrameExecutionRecordPtr& record) noexcept;
  [[nodiscard]] FrameExecutionRecordPtr RemoveFrameRecordIfCurrent(
      const RenderFrameHandle& handle,
      const FrameExecutionRecordPtr& expected) noexcept;
  [[nodiscard]] FrameExecutionRecordPtr RemoveFrameRecordAfterRelease(
      const RenderFrameHandle& handle,
      const FrameExecutionRecordPtr& expected,
      RendererReleaseStatus releaseStatus) noexcept;
  [[nodiscard]] std::vector<FrameExecutionRecordPtr> SnapshotFrameRecords() const;

  void PublishOutputPreparationTarget(VulkanRuntimeVideoGraph& graph,
                                      const FrameExecutionRecordPtr& record,
                                      uint32_t fieldFlags) noexcept;

  void RetireOutputPreparationTarget() noexcept;
  void RetireOutputPreparationTargetIfCurrent(
      const OutputPreparationPublicationIdentity& expected,
      uint64_t owner,
      const char* reason,
      uint8_t reasonCode,
      std::string_view frameHandle = "none") noexcept;
  void RetireOutputPreparationTargetForFrame(
      const FrameExecutionRecordPtr& record,
      const char* reason,
      uint8_t reasonCode) noexcept;
  [[nodiscard]] bool ShouldLogOutputPreparationDiagnostic(uint64_t owner,
                                                          uint64_t runtimeGeneration,
                                                          uint8_t stage,
                                                          uint8_t reason) noexcept;

  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner
      m_outputPreparationTargetProducer;

  mutable std::mutex m_frameRecordsMutex;
  std::map<std::pair<int, uint64_t>, FrameExecutionRecordPtr> m_frameRecords;

  // Protects the renderer's publication identity and the producer transaction as a unit.
  // No graph, Vulkan, libplacebo or callback operation may be performed while held.
  mutable std::mutex m_outputPreparationMutex;
  std::optional<OutputPreparationPublicationIdentity>
      m_outputPreparationPublicationIdentity;

  struct OutputPreparationDiagnosticKey
  {
    uint64_t owner{};
    uint64_t runtimeGeneration{};
    uint8_t stage{};
    uint8_t reason{};
    bool valid{};
  };
  mutable std::mutex m_outputPreparationDiagnosticMutex;
  std::array<OutputPreparationDiagnosticKey, 96> m_outputPreparationDiagnosticKeys{};
  size_t m_outputPreparationDiagnosticKeyCount{};

  VulkanRuntimeVideoGraph* m_graph{};
  std::shared_ptr<std::atomic_bool> m_runtimeValid;
  std::shared_ptr<VulkanRuntimeExecutionAuthority> m_executionAuthority;
  std::optional<OutputSignalAcknowledgement> m_outputSignalAcknowledgement;
  std::optional<::VideoSourceLifetimeIdentity> m_sourceLifetime;
  bool m_configured{};
  std::optional<ConfigurationKey> m_configurationKey;

  [[nodiscard]] std::optional<KODI::VIDEO::RendererColorCapabilities> GetRealizedColorCapabilities() const;
  [[nodiscard]] VulkanRuntimeExecutionAuthority::Lease AcquireConfigurationLease() const noexcept;
  [[nodiscard]] static std::pair<int, uint64_t> FrameKey(const RenderFrameHandle& handle) noexcept
  {
    return {handle.index, handle.generation};
  }

  friend class ::CVulkanVideoRendererRecordTestAccess;
};
} // namespace KODI::RENDERING::VULKAN
