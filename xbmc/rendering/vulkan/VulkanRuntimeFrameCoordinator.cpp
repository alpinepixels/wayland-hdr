#include "VulkanRuntimeFrameCoordinator.h"
#include "VulkanCompositionColor.h"

#include "utils/VulkanDiagnosticControl.h"
#include "utils/log.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool SameContext(const GraphicsExecutionContextIdentity& a,
                 const GraphicsExecutionContextIdentity& b) noexcept
{
  return a.IsValid() && a == b;
}

void LogOutputFinalizeFailure(const char* predicate,
                              int result,
                              VulkanRuntimeSdrOutputGraph* output,
                              uint64_t targetGeneration,
                              uint64_t publicationGeneration,
                              bool compositionLeaseValid,
                              VulkanRuntimeFrameCoordinatorStatus coordinatorState) noexcept
{
  const bool outputLeaseValid = output && output->Executor().HasOutputLease();
  const auto outputLeaseHandle =
      output ? output->Executor().OutputLeaseHandle() : VulkanOutputTargetHandle{};
  const auto outputLeaseState =
      output && outputLeaseHandle.IsValid()
          ? static_cast<int>(output->Targets().State(outputLeaseHandle.slot))
          : -1;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH OUTPUT_FINALIZE predicate={} result={} "
      "targetGeneration={} publicationGeneration={} compositionLeaseValid={} "
      "outputLeaseValid={} outputLeaseState={} outputExecutorState={} "
      "coordinatorState={}",
      predicate, result, targetGeneration, publicationGeneration, compositionLeaseValid,
      outputLeaseValid, outputLeaseState,
      output ? static_cast<int>(output->Executor().State()) : -1,
      static_cast<int>(coordinatorState));
}

} // namespace

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Advance(
    const VulkanRuntimeFrameInput& input) noexcept
{
  return ProgressAccepted(input);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressAccepted(
    const VulkanRuntimeFrameInput& input) noexcept
{
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return Reconcile();
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return m_state;
  return Start(input);
}

bool VulkanRuntimeFrameCoordinator::HasUnconsumedAcceptedVideoInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !input.videoExpected ||
      !input.videoFrame || !input.videoFrame->IsValid())
    return false;

  if (m_input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !m_input.videoFrame)
    return true;

  const auto& candidate = *input.videoFrame;
  const auto& accepted = *m_input.videoFrame;
  return candidate.source.epoch != accepted.source.epoch ||
         candidate.source.sequence != accepted.source.sequence ||
         candidate.source.timelineGeneration != accepted.source.timelineGeneration ||
         candidate.placement != accepted.placement ||
         candidate.rendererExecutionGeneration != accepted.rendererExecutionGeneration ||
         candidate.runtimeGeneration != accepted.runtimeGeneration;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Start(
    const VulkanRuntimeFrameInput& input) noexcept
{
  const auto compositionMode = input.compositionMode;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_START mode={} videoGraph={} outputGraph={} "
      "pqOutputGraph={} guiState={}",
      static_cast<int>(compositionMode), m_video != nullptr, m_output != nullptr,
      m_pqOutput != nullptr,
      m_gui ? static_cast<int>(m_gui->Frame().State()) : -1);
  if (!m_gui || !m_composition || (compositionMode == VulkanCompositionMode::VIDEO_GUI && !m_video))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  // A configured video renderer may temporarily have no PRESENT_CURRENT frame or no
  // coherent geometry. Keep the coordinator retryable and fail closed; never silently
  // reinterpret that state as GUI_ONLY.
  if (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (!input.videoExpected || !input.videoFrame || !input.videoFrame->IsValid()))
  {
    const auto& frame = input.videoFrame;
    const bool sourceValid = frame && frame->source.IsPresentationAdmissible();
    const bool placementValid = frame && frame->placement.IsStructurallyValid();
    const bool rendererGenerationValid = frame && frame->rendererExecutionGeneration != 0;
    const bool runtimeGenerationValid = frame && frame->runtimeGeneration != 0;
    const char* reason = !input.videoExpected       ? "VIDEO_NOT_EXPECTED"
                         : !frame                   ? "NO_VIDEO_FRAME"
                         : !sourceValid             ? "INVALID_SOURCE_IDENTITY"
                         : !placementValid          ? "INVALID_PLACEMENT"
                         : !rendererGenerationValid ? "MISSING_RENDERER_EXECUTION_GENERATION"
                         : !runtimeGenerationValid  ? "MISSING_RUNTIME_GENERATION"
                                                    : "VIDEO_FRAME_INVALID";
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::COMPOSITION, LOGINFO,
        "VULKAN-VIDEO-COMPOSITION VIDEO_UNAVAILABLE predicate=INPUT_VALIDATION "
        "reason={} videoExpected={} hasFrame={} source={}:{}:{} sourceValid={} "
        "sourceRect=({},{} {}x{}) destination=({},{} {}x{}) orientation={} sampling={} "
        "placementValid={} rendererGeneration={} "
        "rendererGenerationValid={} runtimeGeneration={} runtimeGenerationValid={} "
        "stableRead=NOT_REACHED",
        reason, input.videoExpected, frame.has_value(), frame ? frame->source.epoch : 0,
        frame ? frame->source.sequence : 0, frame ? frame->source.timelineGeneration : 0,
        sourceValid, frame ? frame->placement.source.x : 0.0F,
        frame ? frame->placement.source.y : 0.0F, frame ? frame->placement.source.width : 0.0F,
        frame ? frame->placement.source.height : 0.0F,
        frame ? frame->placement.destination.x : 0.0F,
        frame ? frame->placement.destination.y : 0.0F,
        frame ? frame->placement.destination.width : 0.0F,
        frame ? frame->placement.destination.height : 0.0F,
        frame ? frame->placement.orientationDegrees : 0,
        frame ? static_cast<int>(frame->placement.sampling) : -1, placementValid,
        frame ? frame->rendererExecutionGeneration : 0, rendererGenerationValid,
        frame ? frame->runtimeGeneration : 0, runtimeGenerationValid);
    return VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
  }

  if (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      ((!m_output && !m_pqOutput) || !input.outputTransform.IsValid() ||
       input.outputTransformGeneration == 0 ||
       (m_output && input.realizationGeneration == 0)))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto workingDomain = m_composition->WorkingDomain();
  if (!workingDomain.IsValid() ||
      (workingDomain.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
       (!input.guiReferenceWhiteNits ||
        !ResolveGuiHdrWhiteScale(*input.guiReferenceWhiteNits))))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto context = m_composition->ExecutionContext();
  if (!SameContext(context, m_gui->ExecutionContext()) ||
      !SameContext(context, m_composition->ExecutionContext()) ||
      (m_video && !SameContext(context, m_video->ExecutionContext())) ||
      (m_output && !SameContext(context, m_output->ExecutionContext())) ||
      (m_pqOutput && !SameContext(context, m_pqOutput->ExecutionContext())))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto* current = static_cast<const VulkanCompletedVideoTarget*>(nullptr);
  const auto* latestPublication = static_cast<const VulkanCompletedVideoTarget*>(nullptr);
  if (m_video)
  {
    const auto& publication = m_video->Producer().Publication();
    latestPublication = publication.Current() ? &*publication.Current() : nullptr;
    if (compositionMode == VulkanCompositionMode::VIDEO_GUI && input.videoFrame)
      current = publication.FindExact(input.videoFrame->source);
    else
      current = latestPublication;
  }
  if (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (!current || !current->IsCurrentFor(context, input.videoFrame->source,
                                          current->targetGeneration, current->imageGeneration)))
  {
    const bool currentPresent = current != nullptr;
    const bool currentStructurallyValid = currentPresent && current->IsStructurallyValid();
    const bool currentContextMatches = currentPresent && current->executionContext == context;
    const bool currentSourceMatches =
        currentPresent && current->source.epoch == input.videoFrame->source.epoch &&
        current->source.sequence == input.videoFrame->source.sequence &&
        current->source.timelineGeneration == input.videoFrame->source.timelineGeneration;
    const char* reason = !currentPresent             ? "PUBLICATION_CURRENT_ABSENT"
                         : !currentStructurallyValid ? "PUBLICATION_CURRENT_INVALID"
                         : !currentContextMatches    ? "PUBLICATION_CONTEXT_MISMATCH"
                                                     : "PUBLICATION_SOURCE_MISMATCH";
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-COMPOSITION VIDEO_UNAVAILABLE predicate=PUBLICATION_JOIN "
        "reason={} requestedSource={}:{}:{} publishedSource={}:{}:{} currentPresent={} "
        "currentStructurallyValid={} currentContextMatches={} currentSourceMatches={} "
        "targetGeneration={} imageGeneration={} stableRead=NOT_REACHED",
        reason, input.videoFrame->source.epoch, input.videoFrame->source.sequence,
        input.videoFrame->source.timelineGeneration,
        latestPublication ? latestPublication->source.epoch : 0,
        latestPublication ? latestPublication->source.sequence : 0,
        latestPublication ? latestPublication->source.timelineGeneration : 0, currentPresent,
        currentStructurallyValid, currentContextMatches, currentSourceMatches,
        current ? current->targetGeneration : 0, current ? current->imageGeneration : 0);
    return VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
  }

  auto guiLease = m_gui->Frame().AcquireCurrentLease();
  if (!guiLease)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                               "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_GUI status=unavailable");
    return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
  }
  if (!guiLease->IsValid())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  const auto guiView = guiLease->View();
  if (!guiView.IsValid() || guiView.Layout() == VK_IMAGE_LAYOUT_UNDEFINED ||
      guiView.Identity().executionContext != context)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  // VulkanGuiCompletedTargetView is borrowed from guiLease. Snapshot every
  // fact needed by the composition request before transferring the lease.
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();

  m_input = input;
  m_compositionDescriptor = m_composition->CreateDescriptorSet(
      {compositionMode == VulkanCompositionMode::VIDEO_GUI ? current->consumerImageView
                                                           : VK_NULL_HANDLE,
       guiImageView,
       compositionMode == VulkanCompositionMode::VIDEO_GUI ? current->consumerLayout
                                                           : VK_IMAGE_LAYOUT_UNDEFINED,
       guiLayout, compositionMode});
  if (!m_compositionDescriptor)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_STATUS6 predicate=COMPOSITION_DESCRIPTOR "
        "mode={} coordinatorState={} guiImageView={} guiLayout={} videoImageView={} "
        "videoLayout={} videoGraph={} outputGraph={} pendingWork=0",
        static_cast<int>(compositionMode), static_cast<int>(m_state),
        guiImageView != VK_NULL_HANDLE, static_cast<int>(guiLayout),
        compositionMode == VulkanCompositionMode::VIDEO_GUI
            ? current->consumerImageView != VK_NULL_HANDLE
            : false,
        compositionMode == VulkanCompositionMode::VIDEO_GUI
            ? static_cast<int>(current->consumerLayout)
            : static_cast<int>(VK_IMAGE_LAYOUT_UNDEFINED),
        m_video != nullptr, m_output != nullptr);
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  VulkanCompositionFrameInput compositionInput{
      input.videoFrame ? input.videoFrame->source : VideoPictureIdentity{},
      std::move(*guiLease),
      m_compositionDescriptor->Binding(),
      input.videoFrame ? input.videoFrame->placement : VulkanCompositionVideoPlacement{},
      workingDomain.mode,
      input.guiColor,
      input.guiReferenceWhiteIsSdr,
      input.guiPremultipliedAlpha,
      input.guiReferenceWhiteNits,
      guiSignalEnvelope,
      compositionMode};
  const auto compositionResult = m_composition->Executor().Execute(std::move(compositionInput));
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH COMPOSITION_EXECUTE status={}",
                             static_cast<int>(compositionResult));
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_STATUS6 predicate=COMPOSITION_EXECUTE "
        "compositionStatus={} mode={} coordinatorState={} pendingWork={}",
        static_cast<int>(compositionResult), static_cast<int>(compositionMode),
        static_cast<int>(m_state),
        m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING);
  }
  m_state = compositionResult == VulkanCompositionFrameStatus::SUCCESS
                ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
    return m_state;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Reconcile() noexcept
{
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    const char* action = m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING
                             ? "RETURN_EXISTING_STATE"
                         : m_compositionTarget && m_outputDescriptor ? "RECONCILE_OUTPUT"
                                                                     : "RECONCILE_COMPOSITION";
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR phase=RECONCILE_DISPATCH source={}:{}:{} mode={} "
        "coordinatorState={} compositionState={} compositionResultAvailable={} "
        "compositionLeaseValid={} outputRequired={} outputGraphPresent={} "
        "outputExecutorState={} outputLeaseValid={} outputHasFreeTarget={} "
        "outputPublicationCurrent={} outputDescriptorPresent={} chosenAction={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        static_cast<int>(m_input.compositionMode), static_cast<int>(m_state),
        m_composition ? static_cast<int>(m_composition->Executor().State()) : -1,
        m_compositionTarget.has_value(),
        m_compositionTarget && m_compositionTarget->lease.IsValid(),
        m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI, m_output != nullptr,
        m_output ? static_cast<int>(m_output->Executor().State()) : -1,
        m_output && m_output->Executor().HasOutputLease(),
        m_output && m_output->Targets().HasFreeTarget(),
        m_output && m_output->Publication().Current().has_value(), m_outputDescriptor != nullptr,
        action);
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-COORDINATOR OUTPUT_TRANSITION phase=RECONCILE_GUARD "
          "coordinatorState={} compositionState={} compositionTargetRetained={} "
          "outputGraphPresent={} outputExecutorState={} "
          "outputLeaseValid={} chosenAction=RETURN_EXISTING_STATE",
          static_cast<int>(m_state),
          m_composition ? static_cast<int>(m_composition->Executor().State()) : -1,
          m_compositionTarget.has_value(), m_output != nullptr,
          m_output ? static_cast<int>(m_output->Executor().State()) : -1,
          m_output && m_output->Executor().HasOutputLease());
    }
    return m_state;
  }
  if (m_compositionTarget && m_outputDescriptor)
    return ReconcileOutput();
  return ReconcileComposition();
}

bool VulkanRuntimeFrameCoordinator::HasValidPendingTransaction() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE)
    return false;
  if (!m_composition)
    return false;

  const auto executorState = m_composition->Executor().State();
  const bool executorOwnsTransaction =
      executorState == VulkanCompositionFrameStatus::PENDING ||
      (executorState == VulkanCompositionFrameStatus::COMPLETE &&
       (m_composition->Executor().HasCompletedResult() || m_compositionTarget.has_value()));
  const bool coordinatorOwnsTransaction = m_compositionTarget && m_compositionTarget->IsValid();
  const bool outputOwnsTransaction =
      m_output &&
      (m_output->Executor().State() == VulkanSdrOutputExecutorStatus::PENDING ||
       m_output->Executor().HasCompletedResult() || m_output->Executor().HasOutputLease());
  return executorOwnsTransaction || coordinatorOwnsTransaction || outputOwnsTransaction;
}

VulkanRuntimeVideoGraphAttachResult VulkanRuntimeFrameCoordinator::AttachVideoGraph(
    VulkanRuntimeVideoGraph& video, uint64_t runtimeGeneration) noexcept
{
  if (runtimeGeneration == 0)
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "RUNTIME_GENERATION_INVALID"};
  if (m_video || m_pendingVideo || !m_composition || !m_gui)
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            m_video || m_pendingVideo ? "VIDEO_GRAPH_ALREADY_ATTACHED" : "COMPOSITION_MISSING"};
  const auto context = m_composition->ExecutionContext();
  if (!SameContext(context, video.ExecutionContext()) ||
      !SameContext(context, m_gui->ExecutionContext()) ||
      (m_output && !SameContext(context, m_output->ExecutionContext())) ||
      (m_pqOutput && !SameContext(context, m_pqOutput->ExecutionContext())))
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "EXECUTION_CONTEXT_MISMATCH"};
  if (!video.SetAttachmentPending())
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            "GRAPH_NOT_PRISTINE_FOR_ATTACHMENT"};

  const bool transactionIdle =
      m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      m_composition->Executor().State() != VulkanCompositionFrameStatus::PENDING &&
      m_composition->Executor().State() != VulkanCompositionFrameStatus::COMPLETE &&
      !m_compositionTarget &&
      (!m_output ||
       (m_output->Executor().State() != VulkanSdrOutputExecutorStatus::PENDING &&
        !m_output->Executor().HasCompletedResult() && !m_output->Executor().HasOutputLease()));
  if (transactionIdle)
  {
    if (!m_composition->Executor().BindVideoPublication(video.Producer().Publication()) ||
        !video.ActivateAttachment())
    {
      static_cast<void>(video.CancelPendingAttachment());
      return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
              "IMMEDIATE_PUBLICATION_BIND_FAILED"};
    }
    m_video = &video;
    return {VulkanRuntimeVideoGraphAttachDisposition::IMMEDIATE_ACTIVE, "BOUND_AT_IDLE"};
  }

  if (!HasValidPendingTransaction())
  {
    static_cast<void>(video.CancelPendingAttachment());
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "NO_VALID_COORDINATOR_TRANSACTION"};
  }
  m_pendingVideo = &video;
  m_pendingVideoExecutionContext = video.ExecutionContext();
  m_pendingVideoRuntimeGeneration = runtimeGeneration;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                             "VULKAN-VIDEO-ATTACH state=PENDING reason=COORDINATOR_TRANSACTION "
                             "runtimeOwned=1 executionGeneration={}",
                             m_pendingVideoExecutionContext.contextGeneration);
  return {VulkanRuntimeVideoGraphAttachDisposition::DEFERRED_TRANSACTION,
          "COORDINATOR_TRANSACTION_IN_FLIGHT"};
}

bool VulkanRuntimeFrameCoordinator::AttachPqOutputGraph(
    VulkanRuntimePqOutputGraph& output) noexcept
{
  if (!m_gui || !m_composition || m_output || m_pqOutput ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      !SameContext(m_composition->ExecutionContext(), m_gui->ExecutionContext()) ||
      !SameContext(m_composition->ExecutionContext(), output.ExecutionContext()) ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ||
      m_composition->Executor().HasCompletedResult() || m_composition->Executor().HasGuiLease() ||
      m_composition->Executor().HasVideoLease() || m_composition->Executor().HasOutputLease() ||
      m_compositionTarget || output.HasOutstandingOwnership() || !output.CanAcceptComposition())
    return false;
  m_pqOutput = &output;
  return true;
}

bool VulkanRuntimeFrameCoordinator::ActivatePendingVideoGraph() noexcept
{
  if (!m_pendingVideo)
    return true;
  auto* video = m_pendingVideo;
  if (!video->IsAcceptingNewWork())
  {
    const bool cancelled = video->CancelPendingAttachment();
    if (cancelled)
    {
      m_pendingVideo = nullptr;
      m_pendingVideoExecutionContext = {};
      m_pendingVideoRuntimeGeneration = 0;
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                                 "VULKAN-VIDEO-ATTACH state=CANCELLED reason=RUNTIME_QUIESCING "
                                 "activation=NOT_PUBLISHED");
      return true;
    }
    return false;
  }
  const bool identityValid =
      m_composition && m_gui &&
      SameContext(m_pendingVideoExecutionContext, m_composition->ExecutionContext()) &&
      SameContext(m_pendingVideoExecutionContext, m_gui->ExecutionContext()) &&
      SameContext(m_pendingVideoExecutionContext, video->ExecutionContext()) &&
      (!m_output || SameContext(m_pendingVideoExecutionContext, m_output->ExecutionContext())) &&
      (!m_pqOutput || SameContext(m_pendingVideoExecutionContext, m_pqOutput->ExecutionContext()));
  if (!identityValid)
  {
    if (!video->CancelPendingAttachment())
      return false;
    m_pendingVideo = nullptr;
    m_pendingVideoExecutionContext = {};
    m_pendingVideoRuntimeGeneration = 0;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING, "VULKAN-VIDEO-ATTACH state=CANCELLED reason=STALE_EXECUTION_IDENTITY");
    return true;
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ||
      m_composition->Executor().HasGuiLease() || m_composition->Executor().HasOutputLease() ||
      m_composition->Executor().HasVideoLease())
    return false;

  if (!m_composition->Executor().BindVideoPublication(video->Producer().Publication()) ||
      !video->ActivateAttachment())
    return false;
  m_video = video;
  m_pendingVideo = nullptr;
  m_pendingVideoExecutionContext = {};
  m_pendingVideoRuntimeGeneration = 0;
  m_pendingVideoRuntimeGeneration = 0;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
                             "VULKAN-VIDEO-ATTACH state=ACTIVE activation=TRANSACTION_REARM "
                             "executionGeneration={}",
                             video->ExecutionContext().contextGeneration);
  return true;
}

bool VulkanRuntimeFrameCoordinator::CancelPendingVideoGraph(VulkanRuntimeVideoGraph& video) noexcept
{
  if (m_pendingVideo != &video || video.HasOutstandingOwnership() ||
      !video.CancelPendingAttachment())
    return false;
  m_pendingVideo = nullptr;
  m_pendingVideoExecutionContext = {};
  m_pendingVideoRuntimeGeneration = 0;
  return true;
}

bool VulkanRuntimeFrameCoordinator::DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept
{
  if (m_video != &video || m_pendingVideo || video.HasOutstandingOwnership() ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || m_compositionTarget ||
      m_compositionDescriptor || m_outputDescriptor || !m_composition ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ||
      m_composition->Executor().HasGuiLease() || m_composition->Executor().HasVideoLease() ||
      m_composition->Executor().HasOutputLease())
    return false;

  m_video = nullptr;
  m_input.videoExpected = false;
  m_input.videoFrame.reset();
  m_input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  return true;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileComposition() noexcept
{
  if (!m_compositionTarget)
  {
    const auto status = m_composition->Executor().Reconcile();
    if (status == VulkanCompositionFrameStatus::PENDING)
      return m_state;
    if (status != VulkanCompositionFrameStatus::COMPLETE)
    {
      ResetTransient();
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_compositionTarget = m_composition->Executor().TakeCompleted();
  }
  if (!m_compositionTarget || !m_compositionTarget->IsValid())
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  const bool videoGui = m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI;
  const bool hasFreeOutputTarget = m_output && m_output->Targets().HasFreeTarget();
  const char* outputAction = !m_output              ? "RETURN_COMPOSITION_COMPLETE"
                             : !hasFreeOutputTarget ? "RETURN_PENDING_NO_OUTPUT_TARGET"
                                                    : "OUTPUT_EXECUTE";
  if (videoGui)
  {
    const auto& target = m_compositionTarget->view;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR OUTPUT_TRANSITION phase=COMPOSITION_COMPLETE "
        "sourceEpoch={} sourceSequence={} sourceTimelineGeneration={} "
        "coordinatorState={} compositionState={} compositionReconcileStatus={} "
        "compositionResultAvailable={} compositionResultValid={} compositionLeaseValid={} "
        "compositionTargetGeneration={} compositionEnvelopeKnown={} "
        "outputRequired={} outputGraphPresent={} outputHasFreeTarget={} "
        "outputExecutorState={} outputLeaseValid={} mode={} chosenAction={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        static_cast<int>(m_state), static_cast<int>(m_composition->Executor().State()),
        static_cast<int>(VulkanCompositionFrameStatus::COMPLETE), m_compositionTarget.has_value(),
        m_compositionTarget->IsValid(), m_compositionTarget->lease.IsValid(),
        target.identity.targetGeneration, m_compositionTarget->signalEnvelope.IsKnown(), videoGui,
        m_output != nullptr, hasFreeOutputTarget,
        m_output ? static_cast<int>(m_output->Executor().State()) : -1,
        m_output && m_output->Executor().HasOutputLease(),
        static_cast<int>(m_input.compositionMode), outputAction);
  }
  if (!m_output)
  {
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    return m_state;
  }
  if (!hasFreeOutputTarget)
  {
    return m_state;
  }
  const auto view = m_compositionTarget->view;
  m_outputDescriptor =
      m_output->CreateDescriptorSet(view.imageView, view.layout, view.identity.targetGeneration);
  if (!m_outputDescriptor)
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure("descriptor_create", -1, m_output, view.identity.targetGeneration,
                             publicationGeneration, m_compositionTarget->lease.IsValid(), m_state);
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  VulkanSdrOutputRequest request{std::move(m_compositionTarget->lease),
                                 view,
                                 m_compositionTarget->signalEnvelope,
                                 m_input.outputTransform,
                                 m_input.outputTransformGeneration,
                                 m_input.realizationGeneration,
                                 m_outputDescriptor->Set()};
  const auto outputResult = m_output->Executor().Execute(std::move(request));
  if (videoGui)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR OUTPUT_TRANSITION phase=OUTPUT_EXECUTE "
        "sourceEpoch={} sourceSequence={} sourceTimelineGeneration={} "
        "compositionTargetGeneration={} result={} outputExecutorState={} "
        "outputLeaseValid={} outputTargetGeneration={} outputSlotGeneration={} "
        "nextCoordinatorState={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        view.identity.targetGeneration, static_cast<int>(outputResult),
        static_cast<int>(m_output->Executor().State()), m_output->Executor().HasOutputLease(),
        m_output->Executor().OutputLeaseHandle().targetGeneration,
        m_output->Executor().OutputLeaseHandle().slotGeneration,
        static_cast<int>(outputResult == VulkanSdrOutputExecutorStatus::SUCCESS
                             ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                             : VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED));
  }
  if (outputResult != VulkanSdrOutputExecutorStatus::SUCCESS)
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure("output_execute", static_cast<int>(outputResult), m_output,
                             view.identity.targetGeneration, publicationGeneration,
                             m_compositionTarget->lease.IsValid(), m_state);
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_state = VulkanRuntimeFrameCoordinatorStatus::PENDING;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileOutput() noexcept
{
  const auto status = m_output->Executor().Reconcile();
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR OUTPUT_TRANSITION phase=OUTPUT_RECONCILE "
        "sourceEpoch={} sourceSequence={} sourceTimelineGeneration={} "
        "result={} outputExecutorState={} outputLeaseValid={} completedAvailable={} "
        "publicationCurrent={} chosenAction={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        static_cast<int>(status), static_cast<int>(m_output->Executor().State()),
        m_output->Executor().HasOutputLease(), status == VulkanSdrOutputExecutorStatus::COMPLETE,
        m_output->Publication().Current().has_value(),
        status == VulkanSdrOutputExecutorStatus::PENDING    ? "RETURN_PENDING"
        : status == VulkanSdrOutputExecutorStatus::COMPLETE ? "FINALIZE_OUTPUT"
                                                            : "OUTPUT_FAILED");
  }
  if (status == VulkanSdrOutputExecutorStatus::PENDING)
    return m_state;
  if (status != VulkanSdrOutputExecutorStatus::COMPLETE)
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure(
        "output_reconcile", static_cast<int>(status), m_output,
        m_compositionTarget ? m_compositionTarget->view.identity.targetGeneration : 0,
        publicationGeneration, m_compositionTarget.has_value(), m_state);
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  auto completed = m_output->Executor().TakeCompleted();
  const bool completedValid = completed && completed->IsValid();
  const auto completedTargetGeneration = completed ? completed->view.handle.targetGeneration : 0;
  const auto compositionSourceTargetGeneration = completed ? completed->source.targetGeneration : 0;
  const bool published = completedValid && m_output->Publication().Publish(std::move(*completed));
  if (!completedValid || !published)
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure(!completed        ? "output_take_completed"
                             : !completedValid ? "output_completed_invalid"
                                               : "output_publish",
                             completedValid ? static_cast<int>(published) : -1, m_output,
                             completedTargetGeneration, publicationGeneration,
                             m_compositionTarget.has_value(), m_state);
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    const auto& output = *m_output->Publication().Current();
    const auto& handle = output.view.handle;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-OUTPUT-PUBLICATION sourceEpoch={} sourceSequence={} "
        "sourceTimelineGeneration={} published=true targetGeneration={} imageGeneration={} "
        "poolGeneration={} slot={} slotGeneration={} publicationGeneration={} "
        "realizationGeneration={} imageValid={} imageViewValid={} layout={} extent={}x{} "
        "format={} executionContextGeneration={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        handle.targetGeneration, handle.imageGeneration, handle.poolGeneration, handle.slot,
        handle.slotGeneration, output.outputTransformGeneration, output.realizationGeneration,
        output.view.image != VK_NULL_HANDLE, output.view.imageView != VK_NULL_HANDLE,
        static_cast<int>(output.view.layout), output.view.extent.width, output.view.extent.height,
        static_cast<int>(output.view.format), output.executionContext.contextGeneration);
  }
  if (!m_composition->Executor().RearmForNextFrame())
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure("composition_rearm", 0, m_output, completedTargetGeneration,
                             publicationGeneration, m_compositionTarget.has_value(), m_state);
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR phase=TRANSACTION_REARM source={}:{}:{} "
        "previousState={} newState={} mode={} compositionState={} "
        "compositionResultAvailable={} compositionLeaseValid={} outputState={} "
        "outputLeaseValid={} outputPublished={} compositionTargetGeneration={} "
        "outputTargetGeneration={}",
        m_input.videoFrame ? m_input.videoFrame->source.epoch : 0,
        m_input.videoFrame ? m_input.videoFrame->source.sequence : 0,
        m_input.videoFrame ? m_input.videoFrame->source.timelineGeneration : 0,
        static_cast<int>(m_state), static_cast<int>(VulkanRuntimeFrameCoordinatorStatus::COMPLETE),
        static_cast<int>(m_input.compositionMode),
        static_cast<int>(m_composition->Executor().State()), m_compositionTarget.has_value(),
        m_compositionTarget && m_compositionTarget->lease.IsValid(),
        static_cast<int>(m_output->Executor().State()), m_output->Executor().HasOutputLease(),
        m_output->Publication().Current().has_value(), compositionSourceTargetGeneration,
        completedTargetGeneration);
  }
  ResetTransient();
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (!ActivatePendingVideoGraph())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
                               "VULKAN-VIDEO-ATTACH activation=FAILED boundary=TRANSACTION_REARM "
                               "pendingRetained={} coordinatorState={}",
                               m_pendingVideo != nullptr, static_cast<int>(m_state));
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }
  return m_state;
}

void VulkanRuntimeFrameCoordinator::ResetTransient() noexcept
{
  m_compositionDescriptor.reset();
  m_outputDescriptor.reset();
  m_compositionTarget.reset();
}

std::optional<VulkanCompletedCompositionTarget> VulkanRuntimeFrameCoordinator::
    TakeCompletedComposition() noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE || !m_compositionTarget)
    return std::nullopt;
  auto result = std::move(m_compositionTarget);
  m_compositionTarget.reset();
  m_compositionDescriptor.reset();
  if (!m_composition->Executor().RearmForNextFrame())
    return std::nullopt;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (!ActivatePendingVideoGraph())
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGERROR,
                               "VULKAN-VIDEO-ATTACH activation=FAILED boundary=COMPOSITION_REARM "
                               "pendingRetained={} coordinatorState={}",
                               m_pendingVideo != nullptr, static_cast<int>(m_state));
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    return std::nullopt;
  }
  return result;
}
} // namespace KODI::RENDERING::VULKAN
