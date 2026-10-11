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

std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveVulkanRuntimeVideoFrame(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    uint64_t rendererExecutionGeneration,
    uint64_t runtimeGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    KODI::VIDEO::PresentationTargetGeneration targetGeneration,
    KODI::VIDEO::PixelExtent outputExtent,
    const KODI::VIDEO::CompositionResourceGeometry& compositionResource,
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket) noexcept
{
  using namespace KODI::VIDEO;
  if (!publication.IsStructurallyValid() || rendererExecutionGeneration == 0 ||
      runtimeGeneration == 0 || !targetIdentity.IsValid() || !targetGeneration.IsValid() ||
      !outputExtent.IsValid() || !compositionResource.IsStructurallyValid() ||
      compositionResource.extent != ExpectedCompositionResourceExtent(publication.source) ||
      (workTicket && (!workTicket->IsValid() || workTicket->source != publication.frame ||
                      workTicket->rendererExecutionGeneration != rendererExecutionGeneration ||
                      workTicket->runtimeGeneration != runtimeGeneration ||
                      workTicket->presentationTargetIdentity != targetIdentity ||
                      workTicket->presentationTargetGeneration != targetGeneration.value)))
    return std::nullopt;

  const PresentationTargetGeometry target{targetIdentity, targetGeneration, outputExtent,
                                           std::nullopt, std::nullopt};
  const auto geometry = ResolvePresentationGeometry(publication.source, publication.semantic,
                                                    compositionResource, target);
  if (!geometry || geometry->frameIdentity != publication.frame)
    return std::nullopt;
  auto placement = MakeVulkanCompositionVideoPlacement(
      *geometry, {outputExtent.width, outputExtent.height});
  if (!placement)
    return std::nullopt;

  VulkanRuntimeFrameInput::VideoFrame frame{publication.frame, std::move(*placement),
                                            rendererExecutionGeneration, runtimeGeneration,
                                            *geometry, std::move(workTicket)};
  return frame.IsValid() ? std::optional<VulkanRuntimeFrameInput::VideoFrame>(std::move(frame))
                         : std::nullopt;
}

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
         candidate.runtimeGeneration != accepted.runtimeGeneration ||
         candidate.workTicket != accepted.workTicket;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Start(
    const VulkanRuntimeFrameInput& input) noexcept
{
  auto compositionMode = input.compositionMode;
  auto effectiveInput = input;
  KODI_VULKAN_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_START mode={} videoGraph={} outputGraph={} "
      "pqOutputGraph={} guiState={}",
      static_cast<int>(compositionMode), m_video != nullptr, m_output != nullptr,
      m_pqOutput != nullptr,
      m_gui ? static_cast<int>(m_gui->Frame().State()) : -1);
  if (!m_gui || !m_composition)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto requestedCompositionMode = input.compositionMode;
  const auto* current = static_cast<const VulkanCompletedVideoTarget*>(nullptr);
  if (requestedCompositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    const auto& frame = input.videoFrame;
    int decision = 0;
    const char* reason = "EXACT_VIDEO_PUBLICATION";
    if (!input.videoExpected)
    {
      decision = 1;
      reason = "VIDEO_NOT_EXPECTED";
    }
    else if (!frame)
    {
      decision = 2;
      reason = "NO_VIDEO_FRAME";
    }
    else if (!frame->source.IsPresentationAdmissible())
    {
      decision = 3;
      reason = "INVALID_SOURCE_IDENTITY";
    }
    else if (!frame->IsValid())
    {
      decision = 4;
      reason = "CANONICAL_GEOMETRY_CONTRACT_INVALID";
    }
    else if (!frame->placement.IsStructurallyValid())
    {
      decision = 5;
      reason = "INVALID_PLACEMENT";
    }
    else if (frame->rendererExecutionGeneration == 0)
    {
      decision = 6;
      reason = "MISSING_RENDERER_EXECUTION_GENERATION";
    }
    else if (frame->runtimeGeneration == 0)
    {
      decision = 7;
      reason = "MISSING_RUNTIME_GENERATION";
    }
    else if (!m_video)
    {
      decision = 8;
      reason = "VIDEO_GRAPH_UNAVAILABLE";
    }
    else
    {
      const auto& publication = m_video->Producer().Publication();
      const auto* latest = publication.Current() ? &*publication.Current() : nullptr;
      current = publication.FindExact(frame->source);
      if (!current)
      {
        decision = latest ? 9 : 10;
        reason = latest ? "PUBLICATION_SOURCE_MISMATCH" : "PUBLICATION_CURRENT_ABSENT";
      }
      else if (!current->IsStructurallyValid())
      {
        current = nullptr;
        decision = 11;
        reason = "PUBLICATION_CURRENT_INVALID";
      }
      else if (current->executionContext != m_composition->ExecutionContext())
      {
        current = nullptr;
        decision = 12;
        reason = "PUBLICATION_CONTEXT_MISMATCH";
      }
      else if (current->extent.width != frame->geometry->compositionResourceExtent.width ||
               current->extent.height != frame->geometry->compositionResourceExtent.height)
      {
        current = nullptr;
        decision = 13;
        reason = "COMPOSITION_RESOURCE_EXTENT_MISMATCH";
      }
      else if (current->targetGeneration !=
                   frame->geometry->compositionResourceIdentity.targetGeneration ||
               current->imageGeneration !=
                   frame->geometry->compositionResourceIdentity.imageGeneration)
      {
        current = nullptr;
        decision = 14;
        reason = "COMPOSITION_RESOURCE_IDENTITY_MISMATCH";
      }
      else if (m_composition->Targets().Extent().width != frame->geometry->targetExtent.width ||
               m_composition->Targets().Extent().height != frame->geometry->targetExtent.height)
      {
        current = nullptr;
        decision = 15;
        reason = "EXECUTION_TARGET_EXTENT_MISMATCH";
      }
      else if (!current->IsCurrentFor(m_composition->ExecutionContext(), frame->source,
                                      current->targetGeneration, current->imageGeneration))
      {
        current = nullptr;
        decision = 16;
        reason = "PUBLICATION_NOT_CURRENT";
      }
      else if (current->workTicket != frame->workTicket)
      {
        current = nullptr;
        decision = 17;
        reason = "WORK_TICKET_MISMATCH";
      }
    }

    if (decision != m_lastCompositionDecision)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::COMPOSITION, LOGINFO,
          "VULKAN-VIDEO-COMPOSITION DECISION participantExpected={} requestedMode={} "
          "effectiveMode={} exactPublicationUsable={} reason={} source={}:{}:{} "
          "guiPoolState={} guiContentCurrent={} executionGeneration={} next={}",
          input.videoExpected, static_cast<int>(requestedCompositionMode),
          decision == 0 ? static_cast<int>(VulkanCompositionMode::VIDEO_GUI)
                        : static_cast<int>(VulkanCompositionMode::GUI_ONLY),
          decision == 0, reason, frame ? frame->source.epoch : 0,
          frame ? frame->source.sequence : 0, frame ? frame->source.timelineGeneration : 0,
          static_cast<int>(m_gui->Frame().State()), m_gui->Frame().HasCurrentContent(),
          m_composition->ExecutionContext().contextGeneration,
          decision == 0 ? "VIDEO_COMPOSITION" : "GUI_COMPOSITION");
      m_lastCompositionDecision = decision;
    }
    if (decision != 0)
    {
      compositionMode = VulkanCompositionMode::GUI_ONLY;
      effectiveInput.videoFrame.reset();
    }
  }
  else
    effectiveInput.videoFrame.reset();
  effectiveInput.compositionMode = compositionMode;

  if (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      ((!m_output && !m_pqOutput) || !input.outputTransform.IsValid() ||
       input.outputTransformGeneration == 0))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  // The chained VIDEO_GUI path transfers its still-pending composition target directly to the
  // PQ executor. That transfer requires the immutable RenderManager work ticket; reject an
  // incomplete synthetic/legacy frame before issuing composition GPU work rather than leaving
  // an unchainable command pending in the composition executor.
  if (compositionMode == VulkanCompositionMode::VIDEO_GUI && m_pqOutput &&
      (!effectiveInput.videoFrame->workTicket ||
       !effectiveInput.videoFrame->workTicket->IsValid() ||
       effectiveInput.videoFrame->workTicket->source != effectiveInput.videoFrame->source))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-FRAME-COORDINATOR VIDEO_GUI_ADMISSION result=DEFERRED "
        "reason=EXACT_WORK_TICKET_UNAVAILABLE source={}:{}:{} ticketPresent={} ticketValid={} "
        "ticketSourceMatches={}",
        effectiveInput.videoFrame->source.epoch, effectiveInput.videoFrame->source.sequence,
        effectiveInput.videoFrame->source.timelineGeneration,
        effectiveInput.videoFrame->workTicket.has_value(),
        effectiveInput.videoFrame->workTicket && effectiveInput.videoFrame->workTicket->IsValid(),
        effectiveInput.videoFrame->workTicket &&
            effectiveInput.videoFrame->workTicket->source == effectiveInput.videoFrame->source);
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }

  // Output realization is committed by the exact runtime presentation transaction. Do not
  // start a composition/output attempt against a prepared-but-uncommitted Wayland target. The
  // runtime can call Advance again with the same exact input once that authority publishes; no
  // executor or target lease has been acquired and the coordinator remains COMPLETE.
  if (m_output && input.realizationGeneration == 0)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH SDR_OUTPUT_WAIT reason=REALIZATION_NOT_COMMITTED "
        "coordinatorState={} compositionMode={} sourceEnvelope=NOT_YET_COMPOSED",
        static_cast<int>(m_state), static_cast<int>(compositionMode));
    return VulkanRuntimeFrameCoordinatorStatus::WAITING_FOR_REALIZATION;
  }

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

  m_input = effectiveInput;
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
      effectiveInput.videoFrame ? effectiveInput.videoFrame->source : VideoPictureIdentity{},
      std::move(*guiLease),
      m_compositionDescriptor->Binding(),
      effectiveInput.videoFrame ? effectiveInput.videoFrame->placement
                                : VulkanCompositionVideoPlacement{},
      workingDomain.mode,
      input.guiColor,
      input.guiReferenceWhiteIsSdr,
      input.guiPremultipliedAlpha,
      input.guiReferenceWhiteNits,
      guiSignalEnvelope,
      compositionMode,
      effectiveInput.videoFrame ? effectiveInput.videoFrame->workTicket : std::nullopt};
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
  else
    m_lastAcceptedCompositionMode = compositionMode;
  m_state = compositionResult == VulkanCompositionFrameStatus::SUCCESS
                ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
    return m_state;
  if (compositionMode == VulkanCompositionMode::VIDEO_GUI && m_pqOutput)
  {
    auto pending = m_composition->Executor().TakePendingVideoGui();
    if (!pending || !pending->IsValid())
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-FRAME-COORDINATOR VIDEO_GUI_CHAIN result=FAILED reason={} "
          "source={}:{}:{} ticket={} coordinatorState={} compositionState={} "
          "pqGraph={} pqCanAccept={} pendingTargetValid={} producerSignal={}",
          pending ? "PENDING_TARGET_INVALID" : "PENDING_TARGET_UNAVAILABLE",
          input.videoFrame ? input.videoFrame->source.epoch : 0,
          input.videoFrame ? input.videoFrame->source.sequence : 0,
          input.videoFrame ? input.videoFrame->source.timelineGeneration : 0,
          input.videoFrame && input.videoFrame->workTicket
              ? input.videoFrame->workTicket->identity.value
              : 0,
          static_cast<int>(m_state), static_cast<int>(m_composition->Executor().State()),
          m_pqOutput != nullptr,
          m_pqOutput && m_pqOutput->CanAcceptComposition(), pending && pending->IsValid(),
          pending ? pending->producerDependency.Token().timelineValue : 0);
      m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
      return m_state;
    }
    m_pendingCompositionTarget.emplace(std::move(*pending));
    if (m_pqOutput->CanAcceptComposition())
    {
      const auto pqStatus = m_pqOutput->ExecutePendingComposition(
          *m_pendingCompositionTarget, input.outputTransform, input.outputTransformGeneration);
      if (pqStatus != VulkanRuntimePqOutputProgressStatus::SUBMITTED)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-FRAME-COORDINATOR VIDEO_GUI_CHAIN result=FAILED "
            "reason=PQ_PENDING_COMPOSITION_NOT_SUBMITTED pqStatus={} "
            "source={}:{}:{} ticket={} coordinatorState={} compositionState={} "
            "pqState={} pqHasLease={} publicationCurrent={} pendingTargetValid={} "
            "producerSignal={} outputTransformGeneration={}",
            static_cast<int>(pqStatus), input.videoFrame->source.epoch,
            input.videoFrame->source.sequence, input.videoFrame->source.timelineGeneration,
            input.videoFrame->workTicket->identity.value, static_cast<int>(m_state),
            static_cast<int>(m_composition->Executor().State()),
            static_cast<int>(m_pqOutput->Executor().State()),
            m_pqOutput->Executor().HasOutputLease(),
            m_pqOutput->Publication().HasCurrent(), m_pendingCompositionTarget->IsValid(),
            m_pendingCompositionTarget->producerDependency.Token().timelineValue,
            input.outputTransformGeneration);
        m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
        return m_state;
      }
      m_pendingPqSubmitted = true;
    }
  }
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
  if (m_pendingCompositionTarget)
    return ReconcilePendingVideoGui();
  if (m_compositionTarget && m_outputDescriptor)
    return ReconcileOutput();
  return ReconcileComposition();
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcilePendingVideoGui() noexcept
{
  if (!m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() || !m_pqOutput ||
      !m_composition || !m_input.videoFrame || !m_input.videoFrame->workTicket)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  const auto compositionStatus = m_composition->Executor().Reconcile();
  if (compositionStatus != VulkanCompositionFrameStatus::PENDING &&
      compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  if (!m_pendingPqSubmitted && m_pqOutput->CanAcceptComposition())
  {
    const auto pqStatus = m_pqOutput->ExecutePendingComposition(
        *m_pendingCompositionTarget, m_input.outputTransform,
        m_input.outputTransformGeneration);
    if (pqStatus != VulkanRuntimePqOutputProgressStatus::SUBMITTED)
      return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    m_pendingPqSubmitted = true;
  }
  if (!m_pendingPqSubmitted)
    return m_state;

  const auto* const output = m_pqOutput->Publication().Current()
                                 ? &*m_pqOutput->Publication().Current()
                                 : nullptr;
  auto& pending = *m_pendingCompositionTarget;
  if (!output || output->candidate != m_pqOutput->CandidateIdentity() ||
      output->runtimeGeneration != m_pqOutput->RuntimeGeneration() ||
      output->executionContext != pending.executionContext ||
      output->source != pending.view.identity ||
      output->videoSourceIdentity != pending.videoSourceIdentity ||
      output->workTicket != pending.workTicket)
    return m_state;

  if (pending.lease.ReleaseCompleted() != VulkanCompositionTargetPoolStatus::ACQUIRED ||
      !m_composition->Executor().RearmForNextFrame())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  m_pendingCompositionTarget.reset();
  // The exact composition completion and dependent PQ publication are now terminal. Release the
  // descriptor owned by this transaction so later video-participant detachment is not blocked by
  // stale metadata after all GPU and consumer leases have already been discharged.
  m_compositionDescriptor.reset();
  m_pendingPqSubmitted = false;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (!ActivatePendingVideoGraph())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  return m_state;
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
  const bool pendingCompositionOwned =
      m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid();
  const bool outputOwnsTransaction =
      m_output &&
      (m_output->Executor().State() == VulkanSdrOutputExecutorStatus::PENDING ||
       m_output->Executor().HasCompletedResult() || m_output->Executor().HasOutputLease());
  return executorOwnsTransaction || coordinatorOwnsTransaction || pendingCompositionOwned ||
         outputOwnsTransaction;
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
      !m_pendingCompositionTarget &&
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

int VulkanRuntimeFrameCoordinator::VideoGraphDetachBlockerForDiagnostics(
    const VulkanRuntimeVideoGraph& video) const noexcept
{
  return
      m_video != &video                              ? 0
      : m_pendingVideo                              ? 1
      : video.HasOutstandingOwnership()             ? 2
      : m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ? 3
      : m_compositionTarget                         ? 4
      : m_pendingCompositionTarget                  ? 5
      : m_compositionDescriptor                     ? 6
      : m_outputDescriptor                          ? 7
      : !m_composition                              ? 8
      : m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING
          ? 9
      : m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE
          ? 10
      : m_composition->Executor().HasGuiLease()    ? 11
      : m_composition->Executor().HasVideoLease()  ? 12
      : m_composition->Executor().HasOutputLease() ? 13
                                                   : -1;
}

bool VulkanRuntimeFrameCoordinator::DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept
{
  const auto blocker = VideoGraphDetachBlockerForDiagnostics(video);
  if (blocker >= 0)
  {
    if (m_lastVideoDetachBlocker != blocker)
    {
      KODI_VULKAN_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-DETACH state=WAITING blocker={} coordinatorState={} videoOwned={} "
          "pendingVideo={} compositionTarget={} pendingCompositionTarget={} "
          "compositionDescriptor={} outputDescriptor={} executorState={} guiLease={} "
          "videoLease={} outputLease={}",
          blocker, static_cast<int>(m_state), video.HasOutstandingOwnership(),
          m_pendingVideo != nullptr, m_compositionTarget.has_value(),
          m_pendingCompositionTarget.has_value(), m_compositionDescriptor != nullptr,
          m_outputDescriptor != nullptr,
          m_composition ? static_cast<int>(m_composition->Executor().State()) : -1,
          m_composition && m_composition->Executor().HasGuiLease(),
          m_composition && m_composition->Executor().HasVideoLease(),
          m_composition && m_composition->Executor().HasOutputLease());
      m_lastVideoDetachBlocker = blocker;
    }
    return false;
  }

  m_video = nullptr;
  m_lastVideoDetachBlocker = -1;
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

  const auto expectedVideoSource =
      m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI && m_input.videoFrame
          ? std::optional{m_input.videoFrame->source}
          : std::nullopt;
  if (m_compositionTarget->videoSourceIdentity != expectedVideoSource)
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
  const auto expectedVideoSource =
      m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI && m_input.videoFrame
          ? std::optional{m_input.videoFrame->source}
          : std::nullopt;
  const bool compositionSourceMatches =
      m_compositionTarget && m_compositionTarget->videoSourceIdentity == expectedVideoSource;
  if (completed && compositionSourceMatches)
    completed->videoSourceIdentity = m_compositionTarget->videoSourceIdentity;
  const bool completedValid = completed && completed->IsValid() && compositionSourceMatches;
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
