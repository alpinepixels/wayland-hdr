#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanRuntimePqOutputGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimeVideoGraph.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"

#include <memory>
#include <optional>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeFrameCoordinatorStatus
{
  COMPLETE,
  COMPOSITION_COMPLETE,
  PENDING,
  INVALID_INPUT,
  GUI_UNAVAILABLE,
  VIDEO_UNAVAILABLE,
  COMPOSITION_FAILED,
  OUTPUT_FAILED,
  WAITING_FOR_REALIZATION,
};

enum class VulkanRuntimeVideoGraphAttachDisposition
{
  IMMEDIATE_ACTIVE,
  DEFERRED_TRANSACTION,
  REJECTED,
};

struct VulkanRuntimeVideoGraphAttachResult
{
  VulkanRuntimeVideoGraphAttachDisposition disposition{
      VulkanRuntimeVideoGraphAttachDisposition::REJECTED};
  const char* reason{"UNSPECIFIED"};

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return disposition != VulkanRuntimeVideoGraphAttachDisposition::REJECTED;
  }
  explicit operator bool() const noexcept { return IsAccepted(); }
};

struct VulkanRuntimeFrameInput
{
  struct VideoFrame
  {
    VideoFrame() = default;
    VideoFrame(VideoPictureIdentity sourceIn,
               VulkanCompositionVideoPlacement placementIn,
               uint64_t rendererExecutionGenerationIn,
               uint64_t runtimeGenerationIn,
               std::optional<KODI::VIDEO::ResolvedPresentationGeometry> geometryIn = std::nullopt,
               std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicketIn = std::nullopt)
      : source(sourceIn),
        placement(placementIn),
        rendererExecutionGeneration(rendererExecutionGenerationIn),
        runtimeGeneration(runtimeGenerationIn),
        geometry(geometryIn),
        workTicket(std::move(workTicketIn))
    {
    }

    VideoPictureIdentity source;
    VulkanCompositionVideoPlacement placement;
    uint64_t rendererExecutionGeneration{};
    uint64_t runtimeGeneration{};
    std::optional<KODI::VIDEO::ResolvedPresentationGeometry> geometry;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return source.IsPresentationAdmissible() && geometry && placement.IsStructurallyValid() &&
             rendererExecutionGeneration != 0 && runtimeGeneration != 0 &&
             geometry->visible && geometry->frameIdentity == source &&
             placement.canonicalGeometry == geometry &&
             geometry->targetIdentity.IsValid() && geometry->targetGeneration.IsValid() &&
             geometry->compositionResourceIdentity.IsValid() &&
             geometry->compositionResourceExtent.IsValid() && geometry->targetExtent.IsValid() &&
             (!workTicket ||
              (workTicket->IsValid() && workTicket->source == source &&
               workTicket->handle.HasGeneration() &&
               workTicket->runtimeGeneration == runtimeGeneration &&
               geometry->targetIdentity == workTicket->presentationTargetIdentity &&
               geometry->targetGeneration.value == workTicket->presentationTargetGeneration &&
               workTicket->rendererExecutionGeneration == rendererExecutionGeneration));
    }
  };

  bool videoExpected{};
  std::optional<VideoFrame> videoFrame;
  KODI::VIDEO::GuiCompositionColorDomain guiColor;
  bool guiReferenceWhiteIsSdr{true};
  bool guiPremultipliedAlpha{true};
  std::optional<float> guiReferenceWhiteNits;
  VulkanOutputTransformContract outputTransform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::GUI_ONLY};
};

//! Resolve one published frame against the exact resources and sealed execution target of a
//! consuming runtime. This is geometry construction only; it does not consult or mutate PTA/FPA.
[[nodiscard]] std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveVulkanRuntimeVideoFrame(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    uint64_t rendererExecutionGeneration,
    uint64_t runtimeGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    KODI::VIDEO::PresentationTargetGeneration targetGeneration,
    KODI::VIDEO::PixelExtent outputExtent,
    const KODI::VIDEO::CompositionResourceGeometry& compositionResource,
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket = std::nullopt) noexcept;

//! Advances the existing graph owners without duplicating device, queue,
//! command-pool or completion authority.
class VulkanRuntimeFrameCoordinator final
{
public:
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimePqOutputGraph& output) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition), m_pqOutput(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimePqOutputGraph& output) noexcept
    : m_gui(&gui), m_composition(&composition), m_pqOutput(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(const VulkanRuntimeFrameCoordinator&) = delete;
  VulkanRuntimeFrameCoordinator& operator=(const VulkanRuntimeFrameCoordinator&) = delete;

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Advance(
      const VulkanRuntimeFrameInput& input) noexcept;
  //! Progresses work already accepted by the GUI/video producer owners. This
  //! may consume a completed GUI lease and create downstream composition or
  //! output work, but it never begins a producer frame or admits source work.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressAccepted(
      const VulkanRuntimeFrameInput& input) noexcept;
  //! True if input carries a valid VIDEO_GUI frame identity that has not yet
  //! been accepted by this coordinator. Stable GUI content is intentionally not
  //! an admission token.
  [[nodiscard]] bool HasUnconsumedAcceptedVideoInput(
      const VulkanRuntimeFrameInput& input) const noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Reconcile() noexcept;
  //! Binds a newly admitted video graph without replacing the coordinator.
  //! Existing GUI-only work may already be pending in the shared composition
  //! executor and must retain its original reconciliation owner.
  [[nodiscard]] VulkanRuntimeVideoGraphAttachResult AttachVideoGraph(
      VulkanRuntimeVideoGraph& video, uint64_t runtimeGeneration) noexcept;
  [[nodiscard]] bool AttachPqOutputGraph(VulkanRuntimePqOutputGraph& output) noexcept;
  [[nodiscard]] bool CancelPendingVideoGraph(VulkanRuntimeVideoGraph& video) noexcept;
  //! Removes an exact ACTIVE video participant after its transaction and producer ownership
  //! have drained. GUI/composition/output authorities remain in this coordinator.
  [[nodiscard]] bool DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept;
  //! Exact first detach guard, exposed for lifecycle diagnostics and regression assertions.
  [[nodiscard]] int VideoGraphDetachBlockerForDiagnostics(
      const VulkanRuntimeVideoGraph& video) const noexcept;
  [[nodiscard]] bool HasPendingVideoGraphAttachment() const noexcept
  {
    return m_pendingVideo != nullptr;
  }
  [[nodiscard]] uint64_t PendingVideoGraphRuntimeGeneration() const noexcept
  {
    return m_pendingVideoRuntimeGeneration;
  }
  [[nodiscard]] std::optional<VulkanCompletedCompositionTarget> TakeCompletedComposition() noexcept;
  //! Read-only source identity for the exact completed VIDEO_GUI composition retained by this
  //! coordinator. It does not transfer the composition target or its lease.
  [[nodiscard]] bool HasRetainedComposition() const noexcept
  {
    return m_compositionTarget.has_value();
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus State() const noexcept { return m_state; }
  [[nodiscard]] VulkanCompositionMode LastAcceptedCompositionMode() const noexcept
  {
    return m_lastAcceptedCompositionMode;
  }
  //! Diagnostic-only view of the exact input currently owned by this coordinator transaction.
  [[nodiscard]] VulkanCompositionMode InputCompositionModeForDiagnostics() const noexcept
  {
    return m_input.compositionMode;
  }
  [[nodiscard]] std::optional<VideoPictureIdentity> InputVideoSourceForDiagnostics() const noexcept
  {
    return m_input.videoFrame ? std::optional{m_input.videoFrame->source} : std::nullopt;
  }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  InputVideoWorkTicketForDiagnostics() const noexcept
  {
    return m_input.videoFrame ? m_input.videoFrame->workTicket : std::nullopt;
  }
  [[nodiscard]] int LastCompositionDecisionForDiagnostics() const noexcept
  {
    return m_lastCompositionDecision;
  }

private:
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Start(
      const VulkanRuntimeFrameInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileComposition() noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileOutput() noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcilePendingVideoGui() noexcept;
  [[nodiscard]] bool ActivatePendingVideoGraph() noexcept;
  [[nodiscard]] bool HasValidPendingTransaction() const noexcept;
  void ResetTransient() noexcept;

  VulkanRuntimeGuiGraph* m_gui{};
  VulkanRuntimeVideoGraph* m_video{};
  VulkanRuntimeVideoGraph* m_pendingVideo{};
  GraphicsExecutionContextIdentity m_pendingVideoExecutionContext{};
  uint64_t m_pendingVideoRuntimeGeneration{};
  int m_lastVideoDetachBlocker{-1};
  VulkanRuntimeCompositionGraph* m_composition{};
  VulkanRuntimeSdrOutputGraph* m_output{};
  VulkanRuntimePqOutputGraph* m_pqOutput{};
  VulkanRuntimeFrameCoordinatorStatus m_state{
      VulkanRuntimeFrameCoordinatorStatus::COMPLETE};
  VulkanRuntimeFrameInput m_input;
  VulkanCompositionMode m_lastAcceptedCompositionMode{VulkanCompositionMode::GUI_ONLY};
  std::unique_ptr<VulkanCompositionDescriptorSet> m_compositionDescriptor;
  std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> m_outputDescriptor;
  std::optional<VulkanCompletedCompositionTarget> m_compositionTarget;
  std::optional<VulkanPendingCompositionTarget> m_pendingCompositionTarget;
  bool m_pendingPqSubmitted{};
  int m_lastCompositionDecision{-1};
};
} // namespace KODI::RENDERING::VULKAN
