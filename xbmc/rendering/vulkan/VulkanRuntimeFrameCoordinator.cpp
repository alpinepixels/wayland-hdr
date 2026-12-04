#include "VulkanRuntimeFrameCoordinator.h"
#include "utils/FlightOwnerCausality.h"
#include <type_traits>

#include "VulkanCompositionColor.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <initializer_list>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeFrameCoordinator::~VulkanRuntimeFrameCoordinator()
{
  // Runtime destruction is later than normal DRAIN cancellation, but it must still release
  // an unpublished, already-completed target before the output pool is destroyed.
  if (m_retainedGuiOnlySdr && m_retainedGuiOnlySdr->lease.IsValid())
    static_cast<void>(m_retainedGuiOnlySdr->lease.RetireComplete());
}

namespace
{
std::atomic<uint64_t> g_pqGuiReconcileInvocation{1};
std::optional<VulkanOutputTransformContract> BindOutputTransformToPendingComposition(
    const VulkanOutputTransformContract& outputPolicyTransform,
    const VulkanPendingCompositionTarget& composition) noexcept
{
  if (!outputPolicyTransform.IsValid() || !composition.IsValid())
    return std::nullopt;

  auto bound = outputPolicyTransform;
  bound.inputTarget = composition.view.identity;
  bound.inputExecutionContext = composition.executionContext;
  bound.inputExtent = composition.view.extent;
  bound.inputFormat = composition.view.format;
  bound.inputLayout = composition.view.layout;
  bound.inputMode = composition.mode;
  bound.inputReferenceWhiteIsSdr = composition.referenceWhiteIsSdr;
  bound.inputPremultipliedAlpha = composition.alphaPremultiplied;
  return bound.IsValid() ? std::optional{std::move(bound)} : std::nullopt;
}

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
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                            "VULKAN-FRAME-DISPATCH OUTPUT_FINALIZE predicate={} result={} "
                            "targetGeneration={} publicationGeneration={} compositionLeaseValid={} "
                            "outputLeaseValid={} outputLeaseState={} outputExecutorState={} "
                            "coordinatorState={}",
                            predicate, result, targetGeneration, publicationGeneration,
                            compositionLeaseValid, outputLeaseValid, outputLeaseState,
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
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket,
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation,
    std::optional<KODI::VIDEO::CandidateFrameExecutionAuthorization> candidateAuthorization) noexcept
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
                      workTicket->presentationTargetGeneration != targetGeneration.value)) ||
      (fieldOperation &&
       (!fieldOperation->IsValid() || fieldOperation->source != publication.frame ||
        fieldOperation->rendererExecutionGeneration != rendererExecutionGeneration ||
        fieldOperation->runtimeGeneration != runtimeGeneration || !workTicket)))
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
                                            *geometry, std::move(workTicket),
                                            std::move(fieldOperation),
                                            std::move(candidateAuthorization)};
  return frame.IsValid() ? std::optional<VulkanRuntimeFrameInput::VideoFrame>(std::move(frame))
                         : std::nullopt;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Advance(
    const VulkanRuntimeFrameInput& input, uint64_t diagnosticOpportunityIdentity) noexcept
{
  return ProgressAccepted(input, diagnosticOpportunityIdentity);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressAccepted(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionObservation* admission) noexcept
{
  if (admission)
    *admission = {};
  if (!diagnosticOpportunityIdentity)
    diagnosticOpportunityIdentity = KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity();
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return Reconcile(diagnosticOpportunityIdentity);
  if (m_sdrOutputFlight)
  {
    // Reconcile the previous exact SDR output independently before admitting
    // new composition; this cannot create presentation authority.
    const auto outputState = Reconcile(diagnosticOpportunityIdentity);
    if (outputState == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED)
      return outputState;
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return m_state;
  // The existing pending transaction and SDR flight have been reconciled above. Only NEW
  // ordinary GUI composition requires demand; capacity and GPU completion do not create it.
  if (input.ordinaryGuiDemandTarget && !input.videoExpected &&
      input.compositionMode == VulkanCompositionMode::GUI_ONLY && m_gui)
  {
    const auto content = m_gui->Frame().ObserveCurrentContent();
    if (content && m_guiPresentationDemand.Covers({*content, *input.ordinaryGuiDemandTarget,
                                                  input.outputTransformGeneration,
                                                  input.realizationGeneration}))
      return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  }
  return Start(input, diagnosticOpportunityIdentity, admission);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Start(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionObservation* admission) noexcept
{
  if (admission)
    *admission = {};
  if (!diagnosticOpportunityIdentity)
    diagnosticOpportunityIdentity = KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity();
  m_diagnosticTransactionIdentity = KODI::UTILS::FlightRecorderIsEnabled()
                                        ? KODI::UTILS::NextFlightDiagnosticIdentity()
                                        : 0;
  const auto stateBefore = m_state;
  auto rejection = VulkanVideoAdmissionRejection::NONE;
  const auto result = StartImpl(input, diagnosticOpportunityIdentity, rejection);
  if (admission && result == VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE)
  {
    admission->rejection = rejection;
    if (input.videoFrame)
    {
      admission->source = input.videoFrame->source;
      admission->workTicket = input.videoFrame->workTicket;
    }
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto* frame = input.videoFrame ? &*input.videoFrame : nullptr;
    const auto* ticket = frame && frame->workTicket ? &*frame->workTicket : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(result),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  FRAME_COORDINATOR_START_RESULT),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(stateBefore),
         static_cast<uint64_t>(result), static_cast<uint64_t>(m_state),
         static_cast<uint64_t>(input.compositionMode), frame ? frame->source.epoch : 0,
         frame ? frame->source.sequence : 0,
         frame ? frame->source.timelineGeneration : 0,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0,
         m_gui ? static_cast<uint64_t>(m_gui->Frame().State()) + 1 : 0,
         m_composition ? static_cast<uint64_t>(m_composition->Executor().State()) + 1 : 0});
  }
  return result;
}

bool VulkanRuntimeFrameCoordinator::HasPreparedVideoGuiOutput() const noexcept
{
  return m_preparedVideoGui && m_preparedVideoGui->completed &&
         m_preparedVideoGui->completed->IsValid();
}

std::optional<VulkanCompletionToken>
VulkanRuntimeFrameCoordinator::ObservePendingQueuedVideoGuiCompletion(
    const CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_pqOutput || !m_gui || !m_video || !m_composition || !m_preparedVideoGui ||
      m_preparedVideoGui->completed || !m_preparationDescriptor ||
      !outputTransformGeneration || !realizationGeneration)
    return std::nullopt;
  const auto& prepared = *m_preparedVideoGui;
  const auto& executor = m_composition->PreparationExecutor();
  const auto token = executor.PendingCompletionToken();
  if (!token || !executor.HasOutputLease() ||
      !executor.HasAcceptedQueuedPreparationRead(prepared.snapshot.workTicket, *token) ||
      !executor.HasAcceptedQueuedPreparationGuiRead(prepared.guiContent, *token) ||
      prepared.input.outputTransformGeneration != outputTransformGeneration ||
      prepared.input.realizationGeneration != realizationGeneration ||
      m_gui->Targets().PoolGeneration() != prepared.guiContent.target.poolGeneration ||
      m_gui->Targets().ExecutionContext() != prepared.guiContent.target.executionContext ||
      renderManager.GetVideoPresentationWorkTicketState(prepared.snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, true))
    return std::nullopt;
  return token;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeFrameCoordinator::ObserveCompletedQueuedVideoGui(
    const CRenderManager& renderManager,
    uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_pqOutput || !m_gui || !m_video || !m_composition || m_pendingVideo ||
      !m_preparedVideoGui || !HasPreparedVideoGuiOutput() || m_preparationDescriptor ||
      !outputTransformGeneration || !realizationGeneration)
    return std::nullopt;

  const auto& prepared = *m_preparedVideoGui;
  const auto& ticket = prepared.snapshot.workTicket;
  if (!CanObservePqContinuationWithQueuedPreparation() ||
      prepared.input.outputTransformGeneration != outputTransformGeneration ||
      prepared.input.realizationGeneration != realizationGeneration)
    return std::nullopt;

  // Geometry and the queued role are revalidated under the existing scheduler
  // locks. A selected, revoked or superseded ticket requires the normal consumer.
  if (renderManager.GetVideoPresentationWorkTicketState(ticket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, true))
    return std::nullopt;
  return ticket;
}

bool VulkanRuntimeFrameCoordinator::HasOnlyRetainedQueuedVideoGuiOwnership(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* prepared = PreparedVideoGuiOutput();
  if (!m_composition || !prepared || prepared->workTicket != std::optional{ticket} ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || m_compositionTarget ||
      m_pendingCompositionTarget || m_compositionDescriptor || m_preparationDescriptor ||
      m_composition->Publication().Current())
    return false;
  const auto& executor = m_composition->Executor();
  const auto& preparation = m_composition->PreparationExecutor();
  if ((executor.State() != VulkanCompositionFrameStatus::SUCCESS &&
       executor.State() != VulkanCompositionFrameStatus::COMPLETE) ||
      executor.HasPendingCompletionToken() || executor.HasOutputLease() ||
      executor.HasCompletedResult() || executor.HasGuiLease() || executor.HasVideoReadLease() ||
      preparation.State() != VulkanCompositionFrameStatus::SUCCESS ||
      preparation.HasPendingCompletionToken() || preparation.HasOutputLease() ||
      preparation.HasCompletedResult() || preparation.HasGuiLease() ||
      preparation.HasVideoReadLease())
    return false;

  const auto& targets = m_composition->Targets();
  const auto& retained = prepared->view.identity;
  if (retained.slot >= targets.SlotCount())
    return false;
  for (std::size_t index = 0; index < targets.SlotCount(); ++index)
  {
    const auto slot = targets.ObserveSlot(index);
    if (!slot || !slot->targetValid || slot->dependentReadReserved ||
        slot->dependentReadSubmitted)
      return false;
    if (index == retained.slot)
    {
      if (slot->identity != retained || slot->state != VulkanCompositionTargetSlotState::COMPLETE ||
          !slot->producerComplete || slot->producerCompletion != prepared->producerCompletion)
        return false;
    }
    else if (slot->state != VulkanCompositionTargetSlotState::FREE)
      return false;
  }
  return true;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeFrameCoordinator::QueuedVideoGuiWorkTicket() const noexcept
{
  return m_preparedVideoGui
             ? std::optional{m_preparedVideoGui->snapshot.workTicket}
             : std::nullopt;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::PrepareQueuedVideoGui(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanRuntimeFrameInput& input,
    VulkanCompletedVideoTargetPreparationReadLease&& videoLease) noexcept
{
  const char* rejection = nullptr;
  if (!m_gui || !m_composition || !m_video)
    rejection = "RUNTIME_GRAPH_MISSING";
  // A queued VIDEO_GUI composition is only useful if, once its ticket becomes current, the
  // output owner can adopt the completed target without composing again. Only the PQ output
  // owner has that handoff (ReconcileImpl, ADOPTED_COMPOSITION_TO_PQ). The SDR output executor
  // consumes compositions solely through its own selected-frame transaction, so an adopted
  // composition would park this coordinator in COMPOSITION_COMPLETE with no consumer and stop
  // presentation. Keep SDR runtimes on the selected-frame path; the producer's prepared video
  // target is still adopted at selection by the video graph, independently of this queue.
  else if (!m_pqOutput)
    rejection = "OUTPUT_OWNER_HAS_NO_ADOPTION_HANDOFF";
  else if (!snapshot.IsValid())
    rejection = "SNAPSHOT_INVALID";
  else if (!input.videoExpected || input.compositionMode != VulkanCompositionMode::VIDEO_GUI)
    rejection = "VIDEO_GUI_INPUT_REQUIRED";
  else if (!input.videoFrame || !input.videoFrame->IsValid() ||
           !input.videoFrame->workTicket || !input.videoFrame->geometry)
    rejection = "VIDEO_FRAME_INVALID";
  else if (input.videoFrame->workTicket != std::optional{snapshot.workTicket} ||
           input.videoFrame->source != snapshot.workTicket.source)
    rejection = "FRAME_TICKET_MISMATCH";
  else if (input.videoFrame->geometry->frameIdentity != snapshot.geometry.frame ||
           input.videoFrame->geometry->semanticIdentity != snapshot.geometry.semantic.identity)
    rejection = "FRAME_GEOMETRY_MISMATCH";
  else if (!videoLease.IsValid() || videoLease.WorkTicket() != snapshot.workTicket)
    rejection = "PREPARATION_LEASE_MISMATCH";
  else if (videoLease.PreparationSnapshot().workTicket != snapshot.workTicket ||
           videoLease.PreparationSnapshot().geometry.frame != snapshot.geometry.frame)
    rejection = "LEASE_SNAPSHOT_MISMATCH";
  else if (renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
           KODI::VIDEO::VideoPresentationWorkTicketState::VALID)
    rejection = "LIVE_TICKET_REVOKED";
  else if (!renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot))
    rejection = "LIVE_SNAPSHOT_STALE";
  if (rejection)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=ADMISSION result=REJECTED reason={} source={}:{}:{} "
        "ticket={}",
        rejection, snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
        snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value);
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }

  const auto scheduler = renderManager.GetVideoPresentationInfo();
  if (!scheduler.valid || !scheduler.current || scheduler.identity == snapshot.workTicket.source)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=ADMISSION result=REJECTED reason={} "
        "source={}:{}:{} current={}:{}:{}",
        !scheduler.valid     ? "SCHEDULER_INVALID"
        : !scheduler.current ? "NO_CURRENT_SOURCE"
                             : "SOURCE_ALREADY_CURRENT",
        snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
        snapshot.workTicket.source.timelineGeneration, scheduler.identity.epoch,
        scheduler.identity.sequence, scheduler.identity.timelineGeneration);
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }
  if (m_preparedVideoGui || m_composition->PreparationExecutor().State() ==
                                 VulkanCompositionFrameStatus::PENDING ||
      m_composition->PreparationExecutor().HasCompletedResult() ||
      m_composition->PreparationExecutor().HasOutputLease())
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;
  if (m_composition->PreparationExecutor().State() == VulkanCompositionFrameStatus::COMPLETE &&
      !m_composition->PreparationExecutor().RearmForNextFrame())
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  const auto videoViewForAdmission = videoLease.View();
  const char* resourceRejection = nullptr;
  if (!input.outputTransform.IsValid() || input.outputTransformGeneration == 0)
    resourceRejection = "OUTPUT_TRANSFORM_INVALID";
  else if (!m_composition->WorkingDomain().IsValid())
    resourceRejection = "WORKING_DOMAIN_INVALID";
  else if (!SameContext(m_composition->ExecutionContext(), m_gui->ExecutionContext()))
    resourceRejection = "GUI_EXECUTION_CONTEXT_MISMATCH";
  else if (videoViewForAdmission.executionContext != m_composition->ExecutionContext())
    resourceRejection = "VIDEO_EXECUTION_CONTEXT_MISMATCH";
  else if (videoViewForAdmission.targetGeneration !=
           input.videoFrame->geometry->compositionResourceIdentity.targetGeneration)
    resourceRejection = "VIDEO_TARGET_GENERATION_MISMATCH";
  else if (videoViewForAdmission.imageGeneration !=
           input.videoFrame->geometry->compositionResourceIdentity.imageGeneration)
    resourceRejection = "VIDEO_IMAGE_GENERATION_MISMATCH";
  else if (videoViewForAdmission.extent.width !=
               input.videoFrame->geometry->compositionResourceExtent.width ||
           videoViewForAdmission.extent.height !=
               input.videoFrame->geometry->compositionResourceExtent.height)
    resourceRejection = "VIDEO_RESOURCE_EXTENT_MISMATCH";
  else if (m_composition->Targets().Extent().width !=
               input.videoFrame->geometry->targetExtent.width ||
           m_composition->Targets().Extent().height !=
               input.videoFrame->geometry->targetExtent.height)
    resourceRejection = "COMPOSITION_TARGET_EXTENT_MISMATCH";
  if (resourceRejection)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=ADMISSION result=REJECTED reason={} "
        "source={}:{}:{} ticket={} viewTarget={} viewImage={} geometryTarget={} "
        "geometryImage={}",
        resourceRejection, snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
        snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value,
        videoViewForAdmission.targetGeneration, videoViewForAdmission.imageGeneration,
        input.videoFrame->geometry->compositionResourceIdentity.targetGeneration,
        input.videoFrame->geometry->compositionResourceIdentity.imageGeneration);
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }

  auto guiLease = m_gui->Frame().AcquireCurrentLease();
  if (!guiLease || !guiLease->IsValid())
    return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
  const auto guiView = guiLease->View();
  const char* guiRejection = nullptr;
  if (!guiView.IsValid())
    guiRejection = "GUI_VIEW_INVALID";
  else if (guiView.Layout() == VK_IMAGE_LAYOUT_UNDEFINED)
    guiRejection = "GUI_LAYOUT_UNDEFINED";
  else if (guiView.Identity().executionContext != m_composition->ExecutionContext())
    guiRejection = "GUI_EXECUTION_CONTEXT_MISMATCH";
  else if (guiView.ContentGeneration() == 0)
    guiRejection = "GUI_CONTENT_GENERATION_MISSING";
  if (guiRejection)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=ADMISSION result=REJECTED reason={} "
        "source={}:{}:{} ticket={} guiSlot={} guiPool={} guiTarget={} guiContent={} "
        "guiLayout={} guiViewValid={}",
        guiRejection, snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
        snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value,
        guiView.Identity().slot, guiView.Identity().poolGeneration,
        guiView.Identity().targetGeneration, guiView.ContentGeneration(),
        static_cast<int>(guiView.Layout()), guiView.IsValid());
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }
  const auto videoView = videoLease.View();
  auto descriptor = m_composition->CreateDescriptorSet(
      {videoView.imageView, guiView.ImageView(), videoView.layout,
       guiView.Layout(), VulkanCompositionMode::VIDEO_GUI});
  if (!descriptor)
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  // The view is lease-backed. Capture its exact identity and content facts before moving
  // the lease into the executor input; reading through guiView afterward observes a
  // moved-from lease and would turn a valid HDR GUI envelope into Unknown.
  const auto guiIdentity = guiView.Identity();
  const auto guiContentGeneration = guiView.ContentGeneration();
  const auto guiImageGeneration = guiView.ImageGeneration();
  // Capture the complete immutable GUI identity. Navigation watermark provenance is part
  // of equality; omitting it makes a valid navigated snapshot appear to lose authority.
  const VulkanGuiCurrentContentIdentity guiContent{
      guiIdentity, guiContentGeneration, guiImageGeneration,
      guiView.NavigationMutationIdentity(), guiView.InputIdentity(), guiView.ApplicationIteration(),
      guiView.NavigationEventWatermark(), guiView.WatermarkInputIdentity(),
      guiView.WatermarkApplicationIteration()};
  const auto guiSignalEnvelope = guiView.SignalEnvelope();

  VulkanCompositionFrameInput compositionInput{
      snapshot.workTicket.source,
      std::move(*guiLease),
      descriptor->Binding(),
      input.videoFrame->placement,
      m_composition->WorkingDomain().mode,
      input.guiColor,
      input.guiReferenceWhiteIsSdr,
      input.guiPremultipliedAlpha,
      input.guiReferenceWhiteNits,
      guiSignalEnvelope,
      VulkanCompositionMode::VIDEO_GUI,
      snapshot.workTicket,
      std::nullopt,
      snapshot.fieldOutputOperation};
  compositionInput.preparationVideoLease.emplace(std::move(videoLease));
  const auto result = m_composition->PreparationExecutor().Execute(std::move(compositionInput));
  if (result != VulkanCompositionFrameStatus::SUCCESS)
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  m_preparationDescriptor = std::move(descriptor);
  m_preparedVideoGui.emplace(PreparedVideoGuiTransaction{
      snapshot, input, guiContent, std::nullopt});
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION phase=VIDEO_GUI_SUBMITTED source={}:{}:{} ticket={} "
      "current={}:{}:{} guiPool={} guiSlot={} guiContentGeneration={} "
      "currentCoordinatorState={} currentPublicationUntouched=true nativePermit=false",
      snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
      snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value,
      scheduler.identity.epoch, scheduler.identity.sequence, scheduler.identity.timelineGeneration,
      guiIdentity.poolGeneration, guiIdentity.slot, guiContentGeneration,
      static_cast<int>(m_state));
  return VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ProgressQueuedVideoGuiPreparation(
    CRenderManager& renderManager) noexcept
{
  return ProgressQueuedVideoGuiPreparationImpl(&renderManager, false);
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ProgressQueuedVideoGuiPreparationForDetach() noexcept
{
  return ProgressQueuedVideoGuiPreparationImpl(nullptr, true);
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ProgressQueuedVideoGuiPreparationImpl(
    CRenderManager* renderManager, bool videoDetach) noexcept
{
  if (!m_preparedVideoGui)
    return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;

  auto& executor = m_composition->PreparationExecutor();
  const auto& snapshot = m_preparedVideoGui->snapshot;
  if (executor.State() == VulkanCompositionFrameStatus::PENDING)
  {
    const auto state = executor.Reconcile();
    if (state == VulkanCompositionFrameStatus::PENDING)
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    if (state != VulkanCompositionFrameStatus::COMPLETE)
      return state == VulkanCompositionFrameStatus::CONTAINED || videoDetach
                 ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                 : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    m_preparedVideoGui->completed = executor.TakeCompleted();
    m_preparationDescriptor.reset();
    if (!m_preparedVideoGui->completed || !m_preparedVideoGui->completed->IsValid() ||
        m_preparedVideoGui->completed->videoSourceIdentity !=
            std::optional{snapshot.workTicket.source} ||
        m_preparedVideoGui->completed->workTicket !=
            std::optional{snapshot.workTicket})
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    if (!executor.RearmForNextFrame())
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  // GUI contentGeneration/imageGeneration identify the immutable snapshot consumed by this
  // command; they are not revocation generations. Superseding the current GUI image must not
  // invalidate a still-leased read or a completed composition that already contains that image.
  // Pool/execution identity changes remain fail-closed, as do source-ticket authority checks.
  const bool guiRuntimeStillExact =
      m_gui->Targets().PoolGeneration() == m_preparedVideoGui->guiContent.target.poolGeneration &&
      m_gui->Targets().ExecutionContext() ==
          m_preparedVideoGui->guiContent.target.executionContext;
  const bool guiSnapshotStillExact =
      m_preparedVideoGui->completed
          ? m_preparedVideoGui->completed->guiContentIdentity ==
                std::optional{m_preparedVideoGui->guiContent}
          : executor.HasGuiLeaseFor(m_preparedVideoGui->guiContent);
  const bool stillAuthoritative =
      !videoDetach && renderManager &&
      renderManager->GetVideoPresentationWorkTicketState(snapshot.workTicket) ==
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID &&
      renderManager->ValidateVideoPresentationPreparationSnapshot(snapshot) &&
      guiRuntimeStillExact && guiSnapshotStillExact;

  if (!stillAuthoritative)
  {
    const auto source = snapshot.workTicket.source;
    const auto ticket = snapshot.workTicket.identity.value;
    if (m_preparedVideoGui->completed)
    {
      const auto released = m_preparedVideoGui->completed->lease.ReleaseCompleted();
      if (released != VulkanCompositionTargetPoolStatus::ACQUIRED)
        return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    }
    m_preparedVideoGui.reset();
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=CANCELLED result=RETIRED reason={} "
        "source={}:{}:{} ticket={} gpuWorkTerminal=true",
        videoDetach                                     ? "VIDEO_GRAPH_DETACH_AUTHORITY_REVOKED"
        : guiRuntimeStillExact && guiSnapshotStillExact ? "LIVE_TICKET_REVOKED_OR_SNAPSHOT_STALE"
                                                        : "GUI_SNAPSHOT_AUTHORITY_INVALID",
        source.epoch, source.sequence, source.timelineGeneration, ticket);
    return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  }
  return m_preparedVideoGui->completed ? VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE
                                       : VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

bool VulkanRuntimeFrameCoordinator::AdoptPreparedVideoGui(
    CRenderManager& renderManager,
    const VulkanRuntimeFrameInput& selectedInput) noexcept
{
  if (!m_preparedVideoGui || !m_preparedVideoGui->completed || !m_video ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      selectedInput.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      !selectedInput.videoExpected || !selectedInput.videoFrame ||
      !selectedInput.videoFrame->workTicket)
    return false;

  auto& prepared = *m_preparedVideoGui;
  const auto& frame = *selectedInput.videoFrame;
  const auto& snapshot = prepared.snapshot;
  const auto current = renderManager.GetVideoPresentationInfo();
  const auto sameContractGenerations = [](const auto& left, const auto& right) {
    if (left.has_value() != right.has_value())
      return false;
    if (!left)
      return true;
    return left->policyRendererGeneration == right->policyRendererGeneration &&
           left->policyDisplayGeneration == right->policyDisplayGeneration &&
           left->policySettingsGeneration == right->policySettingsGeneration &&
           left->surfaceAdapterGeneration == right->surfaceAdapterGeneration &&
           left->metadataAdapterGeneration == right->metadataAdapterGeneration &&
           left->metadataPreparedResourceGeneration == right->metadataPreparedResourceGeneration &&
           left->renderTargetAdapterGeneration == right->renderTargetAdapterGeneration &&
           left->executionContextGeneration == right->executionContextGeneration &&
           left->guiAdapterGeneration == right->guiAdapterGeneration &&
           left->guiPreparedResourceGeneration == right->guiPreparedResourceGeneration;
  };
  if (!current.valid || !current.current || current.identity != snapshot.workTicket.source ||
      current.workTicket != std::optional{snapshot.workTicket} ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) ||
      frame.source != snapshot.workTicket.source || frame.workTicket !=
          std::optional{snapshot.workTicket} || !frame.geometry ||
      frame.fieldOperation != snapshot.fieldOutputOperation ||
      frame.geometry != prepared.input.videoFrame->geometry ||
      frame.fieldOperation != prepared.input.videoFrame->fieldOperation ||
      frame.placement != prepared.input.videoFrame->placement ||
      frame.rendererExecutionGeneration != snapshot.workTicket.rendererExecutionGeneration ||
      frame.runtimeGeneration != snapshot.workTicket.runtimeGeneration ||
      selectedInput.outputTransformGeneration != prepared.input.outputTransformGeneration ||
      selectedInput.realizationGeneration != prepared.input.realizationGeneration ||
      selectedInput.outputTransform.surfaceEncoding !=
          prepared.input.outputTransform.surfaceEncoding ||
      selectedInput.outputTransform.primaries != prepared.input.outputTransform.primaries ||
      selectedInput.outputTransform.transfer != prepared.input.outputTransform.transfer ||
      selectedInput.outputTransform.range != prepared.input.outputTransform.range ||
      selectedInput.outputTransform.channelDepth != prepared.input.outputTransform.channelDepth ||
      selectedInput.outputTransform.encoding != prepared.input.outputTransform.encoding ||
      selectedInput.outputTransform.outputWidth != prepared.input.outputTransform.outputWidth ||
      selectedInput.outputTransform.outputHeight != prepared.input.outputTransform.outputHeight ||
      selectedInput.outputTransform.targetFormat != prepared.input.outputTransform.targetFormat ||
      selectedInput.outputTransform.minimumLuminanceNits !=
          prepared.input.outputTransform.minimumLuminanceNits ||
      selectedInput.outputTransform.peakLuminanceNits !=
          prepared.input.outputTransform.peakLuminanceNits ||
      selectedInput.outputTransform.luminanceSource !=
          prepared.input.outputTransform.luminanceSource ||
      selectedInput.outputTransform.sdrReferenceWhiteNits !=
          prepared.input.outputTransform.sdrReferenceWhiteNits ||
      !sameContractGenerations(selectedInput.outputTransform.videoProvenance,
                               prepared.input.outputTransform.videoProvenance) ||
      selectedInput.outputTransform.runtimeOutputRequest !=
          prepared.input.outputTransform.runtimeOutputRequest ||
      selectedInput.guiColor.model != prepared.input.guiColor.model ||
      selectedInput.guiColor.primaries != prepared.input.guiColor.primaries ||
      selectedInput.guiColor.transfer != prepared.input.guiColor.transfer ||
      selectedInput.guiColor.qualification != prepared.input.guiColor.qualification ||
      selectedInput.guiReferenceWhiteNits != prepared.input.guiReferenceWhiteNits ||
      selectedInput.guiReferenceWhiteIsSdr != prepared.input.guiReferenceWhiteIsSdr ||
      selectedInput.guiPremultipliedAlpha != prepared.input.guiPremultipliedAlpha)
    return false;

  const auto currentTarget = m_video->ObserveExactPublication(
      frame.source, frame.fieldOperation, frame.rendererExecutionGeneration);
  const bool currentTargetExact =
      currentTarget &&
      (frame.fieldOperation
           ? currentTarget->IsCurrentFor(
                 m_composition->ExecutionContext(), *frame.fieldOperation,
                 frame.geometry->compositionResourceIdentity.targetGeneration,
                 frame.geometry->compositionResourceIdentity.imageGeneration)
           : currentTarget->IsCurrentFor(
                 m_composition->ExecutionContext(), frame.source,
                 frame.geometry->compositionResourceIdentity.targetGeneration,
                 frame.geometry->compositionResourceIdentity.imageGeneration));
  if (!currentTargetExact ||
      currentTarget->key.workTicket != frame.workTicket)
    return false;

  // The completed output is self-contained and records the exact GUI snapshot consumed by
  // the completed GPU work. Do not acquire the newest GUI image here: its newer generation is
  // not a revocation of the immutable snapshot already composed into this output.
  const bool guiRuntimeStillExact =
      m_gui->Targets().PoolGeneration() == prepared.guiContent.target.poolGeneration &&
      m_gui->Targets().ExecutionContext() == prepared.guiContent.target.executionContext;
  if (!guiRuntimeStillExact ||
      prepared.completed->guiContentIdentity != std::optional{prepared.guiContent})
    return false;

  // The snapshot stays valid, but presenting it must not move the GUI back in time. The
  // composition is prepared well ahead of its vblank, and while the GUI animates, same-video GUI
  // refreshes present newer GUI content in the meantime; showing this composition would show an
  // older GUI for one refresh and then jump forward again, once per video frame. When the GUI has
  // moved on, retire the prepared composition instead: the selected frame's video target is
  // already published, so the ordinary VIDEO_GUI transaction composes it with the current GUI.
  // While the GUI is still, nothing has superseded the snapshot and it is adopted as before.
  const auto currentGui = m_gui->Targets().CurrentContentIdentity();
  const bool guiSuperseded =
      currentGui &&
      currentGui->target.poolGeneration == prepared.guiContent.target.poolGeneration &&
      currentGui->target.executionContext == prepared.guiContent.target.executionContext &&
      currentGui->contentGeneration > prepared.guiContent.contentGeneration;
  if (guiSuperseded)
  {
    // A lease that cannot be released yet keeps the prepared composition and its old behaviour.
    if (prepared.completed->lease.ReleaseCompleted() == VulkanCompositionTargetPoolStatus::ACQUIRED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-VIDEO-PREPARATION phase=CANCELLED result=RETIRED reason=GUI_CONTENT_SUPERSEDED "
          "source={}:{}:{} ticket={} preparedGuiContentGeneration={} "
          "currentGuiContentGeneration={}",
          snapshot.workTicket.source.epoch, snapshot.workTicket.source.sequence,
          snapshot.workTicket.source.timelineGeneration, snapshot.workTicket.identity.value,
          prepared.guiContent.contentGeneration, currentGui->contentGeneration);
      m_preparedVideoGui.reset();
      return false;
    }
  }

  const auto adoptedGuiContentGeneration = prepared.guiContent.contentGeneration;
  const auto adoptedSource = snapshot.workTicket.source;
  const auto adoptedTicket = snapshot.workTicket.identity.value;
  // A prepared composition becomes the accepted current VIDEO_GUI transaction here,
  // without executing StartImpl(). G2's independent same-video GUI refresh gate reads
  // this baseline to distinguish new GUI content from the adopted snapshot. Carry the
  // exact prepared GUI lineage across the ownership transfer; do not substitute the
  // GUI content that happens to be current at adoption time.
  const LastVideoGuiTransaction adoptedTransaction{
      frame.source, frame.workTicket, frame.fieldOperation, frame.placement,
      prepared.guiContent.target,
      prepared.guiContent.contentGeneration, frame.rendererExecutionGeneration,
      frame.runtimeGeneration, selectedInput.outputTransformGeneration,
      selectedInput.realizationGeneration};
  m_compositionTarget.emplace(std::move(*prepared.completed));
  m_preparedVideoGui.reset();
  m_input = selectedInput;
  m_lastVideoGuiTransaction = adoptedTransaction;
  m_lastAcceptedCompositionMode = VulkanCompositionMode::VIDEO_GUI;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION phase=ADOPTED source={}:{}:{} ticket={} "
      "targetGeneration={} guiContentGeneration={} currentPublicationExact=true "
      "nativePermit=false",
      adoptedSource.epoch, adoptedSource.sequence, adoptedSource.timelineGeneration, adoptedTicket,
      m_compositionTarget->view.identity.targetGeneration, adoptedGuiContentGeneration);
  return true;
}

bool VulkanRuntimeFrameCoordinator::ReleaseCandidateVideoInputRetentionLease(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseIdentity identity) noexcept
{
  if (!ticket.IsValid() || !identity.IsValid())
    return false;
  bool released{};
  const auto releaseFromInput = [&](VulkanRuntimeFrameInput& input)
  {
    if (!input.videoFrame || !input.videoFrame->workTicket ||
        *input.videoFrame->workTicket != ticket ||
        !input.videoFrame->candidateInputRetentionLease ||
        input.videoFrame->candidateInputRetentionLease->Identity() != identity)
      return;
    input.videoFrame->candidateInputRetentionLease.reset();
    released = true;
  };

  releaseFromInput(m_input);
  if (m_preparedVideoGui)
    releaseFromInput(m_preparedVideoGui->input);
  if (m_sdrOutputFlight)
    releaseFromInput(m_sdrOutputFlight->input);
  return released;
}

bool VulkanRuntimeFrameCoordinator::ReleaseTerminalCandidateVideoInputRetention(
    uint64_t owner,
    uint64_t generation,
    uint64_t targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& target) noexcept
{
  bool released{};
  const auto releaseFromInput = [&](VulkanRuntimeFrameInput& input)
  {
    if (input.videoFrame &&
        input.videoFrame->ReleaseCandidateInputRetentionForTerminalRuntime(
            owner, generation, targetGeneration, target))
      released = true;
  };

  releaseFromInput(m_input);
  if (m_preparedVideoGui)
    releaseFromInput(m_preparedVideoGui->input);
  if (m_sdrOutputFlight)
    releaseFromInput(m_sdrOutputFlight->input);

  return released;
}

bool VulkanRuntimeFrameCoordinator::HasUnconsumedAcceptedVideoInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      !IsVideoCompositionMode(input.compositionMode) || !input.videoExpected ||
      !input.videoFrame || !input.videoFrame->IsValid())
    return false;

  if (!IsVideoCompositionMode(m_input.compositionMode) || !m_input.videoFrame)
    return true;

  const auto& candidate = *input.videoFrame;
  const auto& accepted = *m_input.videoFrame;
  return candidate.source.epoch != accepted.source.epoch ||
         candidate.source.sequence != accepted.source.sequence ||
         candidate.source.timelineGeneration != accepted.source.timelineGeneration ||
         input.compositionMode != m_input.compositionMode ||
         candidate.placement != accepted.placement ||
         candidate.fieldOperation != accepted.fieldOperation ||
         candidate.rendererExecutionGeneration != accepted.rendererExecutionGeneration ||
         candidate.runtimeGeneration != accepted.runtimeGeneration ||
         candidate.workTicket != accepted.workTicket;
}

bool VulkanRuntimeFrameCoordinator::HasCurrentVideoGuiComposition(
    const VulkanRuntimeFrameInput& input,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& retainedQueued) const noexcept
{
  // Default callers still require exclusive current composition. The owner wait
  // caller may supply only its separately qualified completed retained ticket.
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || !m_gui ||
      m_pendingVideo || QueuedVideoGuiWorkTicket() != retainedQueued ||
      (retainedQueued && !HasOnlyRetainedQueuedVideoGuiOwnership(*retainedQueued)) ||
      !m_lastVideoGuiTransaction ||
      m_lastAcceptedCompositionMode != VulkanCompositionMode::VIDEO_GUI ||
      input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !input.videoExpected ||
      !input.videoFrame || !input.videoFrame->IsValid() || !input.videoFrame->workTicket ||
      !input.outputTransform.IsValid())
    return false;

  const auto& frame = *input.videoFrame;
  const auto& previous = *m_lastVideoGuiTransaction;
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  return (!retainedQueued || retainedQueued->source != frame.source) && gui && gui->target.poolGeneration == previous.guiTarget.poolGeneration &&
         gui->target.slot == previous.guiTarget.slot &&
         gui->target.executionContext == previous.guiTarget.executionContext &&
         gui->target.targetGeneration == previous.guiTarget.targetGeneration &&
         gui->contentGeneration == previous.guiContentGeneration &&
         frame.source == previous.source && frame.workTicket == previous.workTicket &&
         frame.fieldOperation == previous.fieldOutputOperation && frame.placement == previous.placement &&
         frame.rendererExecutionGeneration == previous.rendererExecutionGeneration &&
         frame.runtimeGeneration == previous.runtimeGeneration &&
         input.outputTransformGeneration == previous.outputTransformGeneration &&
         input.realizationGeneration == previous.realizationGeneration;
}

bool VulkanRuntimeFrameCoordinator::HasEligibleCurrentGuiRefresh(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  // This is deliberately not part of HasUnconsumedAcceptedVideoInput: drain and
  // candidate execution use that video-only contract. GUI mutation is independently
  // eligible only after a successful VIDEO_GUI transaction against this exact source.
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || !m_gui || !m_video ||
      !m_composition || (!m_pqOutput && !m_output) || m_pendingVideo || m_preparedVideoGui ||
      !m_lastVideoGuiTransaction || !m_input.videoFrame || !input.videoExpected ||
      input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !input.videoFrame ||
      !input.videoFrame->IsValid() || !input.videoFrame->workTicket ||
      !input.outputTransform.IsValid())
    return false;

  const auto& frame = *input.videoFrame;
  const auto& accepted = *m_input.videoFrame;
  const auto& previous = *m_lastVideoGuiTransaction;
  if (m_lastAcceptedCompositionMode != VulkanCompositionMode::VIDEO_GUI ||
      frame.source != accepted.source || frame.workTicket != accepted.workTicket ||
      frame.fieldOperation != accepted.fieldOperation ||
      frame.source != previous.source || frame.workTicket != previous.workTicket ||
      frame.fieldOperation != previous.fieldOutputOperation ||
      frame.placement != previous.placement ||
      frame.rendererExecutionGeneration != previous.rendererExecutionGeneration ||
      frame.runtimeGeneration != previous.runtimeGeneration ||
      input.outputTransformGeneration != previous.outputTransformGeneration ||
      input.realizationGeneration != previous.realizationGeneration ||
      frame.rendererExecutionGeneration == 0 || frame.runtimeGeneration == 0 ||
      input.outputTransformGeneration == 0 || input.realizationGeneration == 0 ||
      !frame.geometry)
    return false;

  // Being resource-readable does not grant output authority. Recheck the
  // producer's *exact* current video target before acquiring any GUI/video lease.
  const auto target = m_video->ObserveExactPublication(
      frame.source, frame.fieldOperation, frame.rendererExecutionGeneration);
  const bool targetCurrent =
      target &&
      (frame.fieldOperation
           ? target->IsCurrentFor(m_composition->ExecutionContext(), *frame.fieldOperation,
                                  frame.geometry->compositionResourceIdentity.targetGeneration,
                                  frame.geometry->compositionResourceIdentity.imageGeneration)
           : target->IsCurrentFor(m_composition->ExecutionContext(), frame.source,
                                  frame.geometry->compositionResourceIdentity.targetGeneration,
                                  frame.geometry->compositionResourceIdentity.imageGeneration));
  if (!target || !target->IsStructurallyValid() ||
      target->key.workTicket != frame.workTicket ||
      !targetCurrent)
    return false;

  // The GUI target's lease slotGeneration changes on each borrow and is not
  // content identity. A different physical GUI target, or a newer completed
  // content generation on the same target, is a new immutable snapshot.
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  if (!gui || gui->target.executionContext != m_composition->ExecutionContext())
    return false;
  const auto& prior = previous.guiTarget;
  const bool sameBacking = gui->target.poolGeneration == prior.poolGeneration &&
                           gui->target.slot == prior.slot &&
                           gui->target.executionContext == prior.executionContext &&
                           gui->target.targetGeneration == prior.targetGeneration;
  return !sameBacking || gui->contentGeneration > previous.guiContentGeneration;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressCurrentGuiRefresh(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionObservation* admission) noexcept
{
  if (admission)
    *admission = {};
  if (!HasEligibleCurrentGuiRefresh(input))
    return m_state;
  // StartImpl retains all nine GUI provenance fields and uses the original
  // completed-video stable read, composition and PQ output-lease contracts.
  return ProgressAccepted(input, diagnosticOpportunityIdentity, admission);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::StartImpl(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionRejection& rejection) noexcept
{
  auto compositionMode = input.compositionMode;
  auto effectiveInput = input;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_START mode={} videoGraph={} outputGraph={} "
      "pqOutputGraph={} guiState={}",
      static_cast<int>(compositionMode), m_video != nullptr, m_output != nullptr,
      m_pqOutput != nullptr, m_gui ? static_cast<int>(m_gui->Frame().State()) : -1);
  if (!m_gui || !m_composition)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto requestedCompositionMode = input.compositionMode;
  int compositionDecision = requestedCompositionMode == VulkanCompositionMode::GUI_ONLY ? 18 : 0;
  std::optional<VulkanCompletedVideoTargetSnapshot> current;
  if (IsVideoCompositionMode(requestedCompositionMode))
  {
    const auto& frame = input.videoFrame;
    auto& decision = compositionDecision;
    const char* reason = "EXACT_VIDEO_PUBLICATION";
    if (!input.videoExpected)
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::VIDEO_NOT_EXPECTED);
      reason = "VIDEO_NOT_EXPECTED";
    }
    else if (!frame)
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::NO_VIDEO_FRAME);
      reason = "NO_VIDEO_FRAME";
    }
    else if (!frame->source.IsPresentationAdmissible())
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::INVALID_SOURCE_IDENTITY);
      reason = "INVALID_SOURCE_IDENTITY";
    }
    else if (!frame->IsValid())
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::CANONICAL_GEOMETRY_CONTRACT_INVALID);
      reason = "CANONICAL_GEOMETRY_CONTRACT_INVALID";
    }
    else if (!frame->placement.IsStructurallyValid())
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::INVALID_PLACEMENT);
      reason = "INVALID_PLACEMENT";
    }
    else if (frame->rendererExecutionGeneration == 0)
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::MISSING_RENDERER_EXECUTION_GENERATION);
      reason = "MISSING_RENDERER_EXECUTION_GENERATION";
    }
    else if (frame->runtimeGeneration == 0)
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::MISSING_RUNTIME_GENERATION);
      reason = "MISSING_RUNTIME_GENERATION";
    }
    else if (!m_video)
    {
      decision = static_cast<int>(VulkanVideoAdmissionRejection::VIDEO_GRAPH_UNAVAILABLE);
      reason = "VIDEO_GRAPH_UNAVAILABLE";
    }
    else
    {
      const auto publications = m_video->ObserveCurrentAndExactPublication(
          frame->source, frame->fieldOperation, frame->rendererExecutionGeneration);
      if (publications.status == VulkanRuntimeVideoGraph::OperationClaimStatus::BUSY)
      {
        // A producer/reconciliation transaction owns mutable publication authority. Preserve
        // this exact input and let the runtime owner retry; do not turn transient graph
        // contention into the terminal-looking VIDEO_UNAVAILABLE result.
        return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
      }
      const auto& latest = publications.current;
      current = publications.exact;
      if (!current)
      {
        decision = static_cast<int>(latest ? VulkanVideoAdmissionRejection::PUBLICATION_SOURCE_MISMATCH
                                           : VulkanVideoAdmissionRejection::PUBLICATION_CURRENT_ABSENT);
        reason = latest ? "PUBLICATION_SOURCE_MISMATCH" : "PUBLICATION_CURRENT_ABSENT";
      }
      else if (!current->IsStructurallyValid())
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::PUBLICATION_CURRENT_INVALID);
        reason = "PUBLICATION_CURRENT_INVALID";
      }
      else if (current->key.executionContext != m_composition->ExecutionContext())
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::PUBLICATION_CONTEXT_MISMATCH);
        reason = "PUBLICATION_CONTEXT_MISMATCH";
      }
      else if (current->extent.width != frame->geometry->compositionResourceExtent.width ||
               current->extent.height != frame->geometry->compositionResourceExtent.height)
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::COMPOSITION_RESOURCE_EXTENT_MISMATCH);
        reason = "COMPOSITION_RESOURCE_EXTENT_MISMATCH";
      }
      else if (current->key.targetGeneration !=
                   frame->geometry->compositionResourceIdentity.targetGeneration ||
               current->key.imageGeneration !=
                   frame->geometry->compositionResourceIdentity.imageGeneration)
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::COMPOSITION_RESOURCE_IDENTITY_MISMATCH);
        reason = "COMPOSITION_RESOURCE_IDENTITY_MISMATCH";
      }
      else if (m_composition->Targets().Extent().width != frame->geometry->targetExtent.width ||
               m_composition->Targets().Extent().height != frame->geometry->targetExtent.height)
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::EXECUTION_TARGET_EXTENT_MISMATCH);
        reason = "EXECUTION_TARGET_EXTENT_MISMATCH";
      }
      else if (!(frame->fieldOperation
                     ? current->IsCurrentFor(m_composition->ExecutionContext(),
                                             *frame->fieldOperation,
                                             current->key.targetGeneration,
                                             current->key.imageGeneration)
                     : current->IsCurrentFor(m_composition->ExecutionContext(), frame->source,
                                             current->key.targetGeneration,
                                             current->key.imageGeneration)))
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::PUBLICATION_NOT_CURRENT);
        reason = "PUBLICATION_NOT_CURRENT";
      }
      else if (current->key.workTicket != frame->workTicket)
      {
        current.reset();
        decision = static_cast<int>(VulkanVideoAdmissionRejection::WORK_TICKET_MISMATCH);
        reason = "WORK_TICKET_MISMATCH";
      }
    }

    if (decision != m_lastCompositionDecision)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::COMPOSITION, LOGINFO,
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
      if (input.videoExpected && IsVideoCompositionMode(requestedCompositionMode))
      {
        // A video-bearing request must never be published as a source-less GUI_ONLY image.
        // Keep the coordinator reusable and let the next ordinary owner opportunity retry when
        // RenderManager supplies an exact current frame and completed T. Explicit GUI_ONLY
        // requests remain independent and continue through the normal path. No target, lease,
        // composition or presentation authority is acquired on this branch.
        rejection = static_cast<VulkanVideoAdmissionRejection>(decision);
        return VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
      }
      compositionMode = VulkanCompositionMode::GUI_ONLY;
      effectiveInput.videoFrame.reset();
    }
  }
  else
    effectiveInput.videoFrame.reset();
  effectiveInput.compositionMode = compositionMode;

  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto* frame = input.videoFrame ? &*input.videoFrame : nullptr;
    const auto* ticket = frame && frame->workTicket ? &*frame->workTicket : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(compositionDecision),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoProgressReason::
                                  COMPOSITION_START_DECISION),
        {m_diagnosticTransactionIdentity, diagnosticOpportunityIdentity,
         frame ? frame->source.epoch : 0, frame ? frame->source.sequence : 0,
         frame ? frame->source.timelineGeneration : 0,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0, static_cast<uint64_t>(input.videoExpected),
         static_cast<uint64_t>(requestedCompositionMode), static_cast<uint64_t>(compositionMode),
         static_cast<uint64_t>(m_state), static_cast<uint64_t>(current.has_value())});
  }
  // This value is consumed only by transition-keyed flight diagnostics. Keep the last actual
  // admission decision visible for later publication context; it never participates in gates.
  m_lastCompositionDecision = compositionDecision;

  if (IsVideoCompositionMode(compositionMode) &&
      ((!m_output && !m_pqOutput) || !input.outputTransform.IsValid() ||
       input.outputTransformGeneration == 0))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  // The chained VIDEO_GUI path transfers its still-pending composition target directly to the
  // PQ executor. That transfer requires the immutable RenderManager work ticket; reject an
  // incomplete synthetic/legacy frame before issuing composition GPU work rather than leaving
  // an unchainable command pending in the composition executor.
  if (IsVideoCompositionMode(compositionMode) && m_pqOutput &&
      (!effectiveInput.videoFrame->workTicket ||
       !effectiveInput.videoFrame->workTicket->IsValid() ||
       effectiveInput.videoFrame->workTicket->source != effectiveInput.videoFrame->source))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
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
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH SDR_OUTPUT_WAIT reason=REALIZATION_NOT_COMMITTED "
        "coordinatorState={} compositionMode={} sourceEnvelope=NOT_YET_COMPOSED",
        static_cast<int>(m_state), static_cast<int>(compositionMode));
    return VulkanRuntimeFrameCoordinatorStatus::WAITING_FOR_REALIZATION;
  }

  const auto workingDomain = m_composition->WorkingDomain();
  if (!workingDomain.IsValid() ||
      (HasGuiCompositionInput(compositionMode) &&
       workingDomain.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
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

  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  VulkanGuiCompletedTargetView guiView;
  VulkanGuiTargetSlotIdentity guiContentIdentity;
  uint64_t guiContentGeneration{};
  std::optional<VulkanGuiPresentationDemandIdentity> ordinaryGuiDemand;
  if (HasGuiCompositionInput(compositionMode))
  {
    guiLease = m_gui->Frame().AcquireCurrentLease();
    if (!guiLease)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_GUI status=unavailable");
      return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
    }
    if (!guiLease->IsValid())
      return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
    guiView = guiLease->View();
    if (!guiView.IsValid() || guiView.Layout() == VK_IMAGE_LAYOUT_UNDEFINED ||
        guiView.Identity().executionContext != context)
      return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
    guiContentIdentity = guiLease->Identity();
    guiContentGeneration = guiView.ContentGeneration();
    if (guiContentGeneration == 0)
      return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
    if (compositionMode == VulkanCompositionMode::GUI_ONLY && !input.videoExpected &&
        input.ordinaryGuiDemandTarget)
    {
      const VulkanGuiCurrentContentIdentity content{
          guiContentIdentity, guiContentGeneration, guiView.ImageGeneration(),
          guiView.NavigationMutationIdentity(), guiView.InputIdentity(),
          guiView.ApplicationIteration(), guiView.NavigationEventWatermark(),
          guiView.WatermarkInputIdentity(), guiView.WatermarkApplicationIteration()};
      const VulkanGuiPresentationDemandIdentity demand{
          content, *input.ordinaryGuiDemandTarget, input.outputTransformGeneration,
          input.realizationGeneration};
      if (demand.IsValid())
      {
        if (m_guiPresentationDemand.Covers(demand))
        {
          const auto released = m_gui->Targets().ReleaseUnconsumed(*guiLease);
          if (released != VulkanGuiTargetPoolStatus::ACQUIRED)
            return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
          return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
        }
        ordinaryGuiDemand = demand;
      }
    }
  }
  if (IsVideoCompositionMode(compositionMode) && effectiveInput.videoFrame &&
      (effectiveInput.videoFrame->workTicket ||
       compositionMode == VulkanCompositionMode::VIDEO_GUI) &&
      m_lastVideoGuiTransaction)
  {
    const auto& frame = *effectiveInput.videoFrame;
    const auto& previous = *m_lastVideoGuiTransaction;
    // A lease's slot generation advances on every borrow. It protects that exact lease from
    // stale release, but it is not content identity. Compare the physical target lineage and
    // the pool's independently-issued completed-content generation instead.
    const bool sameGuiTarget = !HasGuiCompositionInput(compositionMode) ||
        (guiContentIdentity.poolGeneration == previous.guiTarget.poolGeneration &&
         guiContentIdentity.slot == previous.guiTarget.slot &&
         guiContentIdentity.executionContext == previous.guiTarget.executionContext &&
         guiContentIdentity.targetGeneration == previous.guiTarget.targetGeneration);
    const bool sameTransaction =
        frame.source == previous.source && frame.workTicket == previous.workTicket &&
        frame.fieldOperation == previous.fieldOutputOperation &&
        frame.placement == previous.placement &&
        frame.rendererExecutionGeneration == previous.rendererExecutionGeneration &&
        frame.runtimeGeneration == previous.runtimeGeneration &&
        sameGuiTarget &&
        (!HasGuiCompositionInput(compositionMode) ||
         guiContentGeneration == previous.guiContentGeneration) &&
        effectiveInput.outputTransformGeneration == previous.outputTransformGeneration &&
        effectiveInput.realizationGeneration == previous.realizationGeneration;
    if (sameTransaction)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-FRAME-DISPATCH VIDEO_GUI_DUPLICATE_SUPPRESSED source={}:{}:{} ticket={} "
          "guiPool={} guiSlot={} guiSlotGeneration={} guiTargetGeneration={} "
          "guiContentGeneration={} "
          "outputTransformGeneration={} realizationGeneration={}",
          frame.source.epoch, frame.source.sequence, frame.source.timelineGeneration,
          frame.workTicket ? frame.workTicket->identity.value : 0,
          guiContentIdentity.poolGeneration, guiContentIdentity.slot,
          guiContentIdentity.slotGeneration, guiContentIdentity.targetGeneration,
          guiContentGeneration, effectiveInput.outputTransformGeneration,
          effectiveInput.realizationGeneration);
      const auto released = guiLease
                                ? m_gui->Targets().ReleaseUnconsumed(*guiLease)
                                : VulkanGuiTargetPoolStatus::ACQUIRED;
      if (released != VulkanGuiTargetPoolStatus::ACQUIRED)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGERROR,
            "VULKAN-FRAME-DISPATCH VIDEO_GUI_DUPLICATE_SUPPRESSED result=LEASE_RELEASE_FAILED "
            "poolStatus={} pool={} slot={} slotGeneration={} targetGeneration={} "
            "contentGeneration={}",
            static_cast<int>(released), guiContentIdentity.poolGeneration, guiContentIdentity.slot,
            guiContentIdentity.slotGeneration, guiContentIdentity.targetGeneration,
            guiContentGeneration);
        return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
      }
      return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
    }
  }

  // VulkanGuiCompletedTargetView is borrowed from guiLease. Snapshot every
  // fact needed by the composition request before transferring the lease.
  const VkImageView guiImageView = guiView.IsValid() ? guiView.ImageView() : VK_NULL_HANDLE;
  const VkImageLayout guiLayout = guiView.IsValid() ? guiView.Layout() : VK_IMAGE_LAYOUT_UNDEFINED;
  const auto guiSignalEnvelope = guiView.IsValid()
                                     ? guiView.SignalEnvelope()
                                     : KODI::VIDEO::LinearSignalEnvelope::Unknown();

  std::optional<VulkanCompletedVideoTargetReadLease> exactVideoLease;
  VulkanCompletedVideoTargetView videoView;
  if (IsVideoCompositionMode(compositionMode))
  {
    if (!current || !m_video)
    {
      rejection = VulkanVideoAdmissionRejection::EXACT_PUBLICATION_LOST;
      return m_state = VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
    }
    exactVideoLease.emplace();
    const auto acquired = m_video->AcquireExactRead(
        *current, m_composition->CompletionAuthority(), *exactVideoLease);
    if (acquired != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
    {
      exactVideoLease.reset();
      if (acquired == VulkanCompletedVideoTargetReadStatus::CPU_BUSY)
      {
        // The GUI lease was acquired before the video read. Return it explicitly: allowing its
        // destructor to abandon it would quarantine the current GUI target and make the exact
        // same VIDEO_GUI request fail with GUI_UNAVAILABLE on the owner's next retry.
        const auto guiRelease = guiLease
                                    ? m_gui->Targets().ReleaseUnconsumed(*guiLease)
                                    : VulkanGuiTargetPoolStatus::ACQUIRED;
        if (guiRelease != VulkanGuiTargetPoolStatus::ACQUIRED)
        {
          KODI_VIDEO_DIAGNOSTIC_LOG(
              LOGERROR,
              "VULKAN-FRAME-DISPATCH VIDEO_GUI_READ result=BUSY guiLeaseRelease=FAILED "
              "poolStatus={} source={}:{}:{}",
              static_cast<int>(guiRelease), current->key.source.epoch, current->key.source.sequence,
              current->key.source.timelineGeneration);
          return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
        }
        // No composition state or video read identity has been transferred or published. Keep
        // COMPLETE so the existing runtime owner retries this same exact snapshot.
        return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
      }
      rejection = VulkanVideoAdmissionRejection::READ_LEASE_REJECTED;
      return m_state = VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
    }
    videoView = exactVideoLease->View();
    const auto ownership = m_video->ObserveReadLeaseOwnership(*current, *exactVideoLease);
    if (ownership == VulkanVideoReadLeaseOwnership::BUSY)
    {
      // The producer took the graph claim between the exact read and this proof. That is CPU
      // contention, not staleness: return both unconsumed leases to their owners and keep
      // COMPLETE, exactly as the AcquireExactRead CPU_BUSY branch above does.
      static_cast<void>(exactVideoLease->ReleaseUnconsumed());
      exactVideoLease.reset();
      const auto guiRelease = guiLease ? m_gui->Targets().ReleaseUnconsumed(*guiLease)
                                       : VulkanGuiTargetPoolStatus::ACQUIRED;
      if (guiRelease != VulkanGuiTargetPoolStatus::ACQUIRED)
        return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
      return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
    }
    if (ownership != VulkanVideoReadLeaseOwnership::OWNED ||
        videoView.executionContext != m_composition->ExecutionContext() ||
        videoView.source != current->key.source ||
        videoView.publicationIdentity != current->key.publicationIdentity ||
        videoView.targetGeneration != current->key.targetGeneration ||
        videoView.imageGeneration != current->key.imageGeneration ||
        videoView.workTicket != current->key.workTicket ||
        videoView.fieldOutputOperation != current->key.fieldOutputOperation)
    {
      static_cast<void>(exactVideoLease->ReleaseUnconsumed());
      exactVideoLease.reset();
      rejection = VulkanVideoAdmissionRejection::READ_LEASE_OWNERSHIP_OR_IDENTITY_MISMATCH;
      return m_state = VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
    }
  }

  const auto inputBeforeAdmission = m_input;
  m_input = effectiveInput;
  m_compositionDescriptor = m_composition->CreateDescriptorSet(
      {IsVideoCompositionMode(compositionMode) ? videoView.imageView : VK_NULL_HANDLE,
       guiImageView,
       IsVideoCompositionMode(compositionMode) ? videoView.layout : VK_IMAGE_LAYOUT_UNDEFINED,
       guiLayout, compositionMode});
  if (!m_compositionDescriptor)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_STATUS6 predicate=COMPOSITION_DESCRIPTOR "
        "mode={} coordinatorState={} guiImageView={} guiLayout={} videoImageView={} "
        "videoLayout={} videoGraph={} outputGraph={} pendingWork=0",
        static_cast<int>(compositionMode), static_cast<int>(m_state),
        guiImageView != VK_NULL_HANDLE, static_cast<int>(guiLayout),
        IsVideoCompositionMode(compositionMode) ? videoView.imageView != VK_NULL_HANDLE : false,
        IsVideoCompositionMode(compositionMode) ? static_cast<int>(videoView.layout)
                                                : static_cast<int>(VK_IMAGE_LAYOUT_UNDEFINED),
        m_video != nullptr, m_output != nullptr);
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  VulkanCompositionFrameInput compositionInput{
      effectiveInput.videoFrame ? effectiveInput.videoFrame->source : VideoPictureIdentity{},
      guiLease ? std::move(*guiLease) : VulkanGuiCompletedTargetLease{},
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
  if (effectiveInput.videoFrame)
    compositionInput.fieldOutputOperation = effectiveInput.videoFrame->fieldOperation;
  if (current && exactVideoLease)
  {
    compositionInput.videoTargetSnapshot = *current;
    compositionInput.videoLease.emplace(std::move(*exactVideoLease));
  }
  if (IsVideoCompositionMode(compositionMode) && effectiveInput.videoFrame &&
      effectiveInput.videoFrame->workTicket)
  {
    const auto& frame = *effectiveInput.videoFrame;
    const auto target = current ? current->key.targetGeneration : 0;
    const auto image = current ? current->key.imageGeneration : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(compositionMode), 1,
        {frame.source.epoch, frame.source.sequence, frame.source.timelineGeneration,
         frame.workTicket->identity.authorityGeneration, frame.workTicket->identity.value,
         frame.workTicket->runtimeGeneration, frame.rendererExecutionGeneration,
         target, image, effectiveInput.outputTransformGeneration,
         effectiveInput.realizationGeneration, guiContentGeneration});
  }
  if (guiLease && KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto& frame = effectiveInput.videoFrame;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE, static_cast<uint16_t>(compositionMode),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  GUI_COMPOSITION_TRANSACTION_IDENTITY),
        {KODI::UTILS::NextFlightDiagnosticIdentity(),
         KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
         frame ? frame->source.epoch : 0, frame ? frame->source.sequence : 0,
         frame ? frame->source.timelineGeneration : 0,
         frame && frame->workTicket ? frame->workTicket->identity.value : 0,
         guiContentIdentity.poolGeneration, guiContentIdentity.slot,
         guiContentIdentity.slotGeneration, guiContentIdentity.targetGeneration,
         guiContentGeneration, frame && frame->workTicket
                                  ? frame->workTicket->runtimeGeneration
                                  : 0});
  }
  const auto compositionResult = m_composition->Executor().Execute(std::move(compositionInput));
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-FRAME-DISPATCH COMPOSITION_EXECUTE status={}",
                            static_cast<int>(compositionResult));
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_STATUS6 predicate=COMPOSITION_EXECUTE "
        "compositionStatus={} mode={} coordinatorState={} pendingWork={}",
        static_cast<int>(compositionResult), static_cast<int>(compositionMode),
        static_cast<int>(m_state),
        m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING);
  }
  else
    m_lastAcceptedCompositionMode = compositionMode;
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
  {
    // An admission refusal is a property of this one request, not of the runtime. The
    // executor recorded and submitted nothing, is still idle, and returned both read leases to
    // their owners. Withdraw the request exactly as the other pre-admission branches above do:
    // drop its unused descriptor set, keep the coordinator COMPLETE, and let the next owner
    // opportunity start from the then-current exact publication. Only a refusal that left
    // anything owned, or an executor that is not idle, remains a terminal composition failure.
    const auto& reject = m_composition->Executor().LastAdmissionReject();
    if (reject && reject->ReturnedEveryInputLease() &&
        m_composition->Executor().State() == VulkanCompositionFrameStatus::SUCCESS &&
        !m_composition->Executor().HasPendingCompletionToken() &&
        !m_composition->Executor().HasCompletedResult() &&
        !m_composition->Executor().HasVideoReadLease() &&
        !m_composition->Executor().HasGuiLease())
    {
      m_compositionDescriptor.reset();
      m_input = inputBeforeAdmission;
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-FRAME-DISPATCH COMPOSITION_ADMISSION_WITHDRAWN failedGate={} "
          "videoReadPredicate={} mode={} source={}:{}:{} coordinatorState={} next=NEXT_EXACT_"
          "PUBLICATION",
          reject->failedGate, reject->videoReadPredicate, static_cast<int>(compositionMode),
          effectiveInput.videoFrame ? effectiveInput.videoFrame->source.epoch : 0,
          effectiveInput.videoFrame ? effectiveInput.videoFrame->source.sequence : 0,
          effectiveInput.videoFrame ? effectiveInput.videoFrame->source.timelineGeneration : 0,
          static_cast<int>(m_state));
      // Gate 22 is the executor's own observation of producer contention.
      if (reject->failedGate == 22)
        return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
      if (IsVideoCompositionMode(compositionMode))
        rejection = VulkanVideoAdmissionRejection::EXECUTOR_REJECTED;
      return IsVideoCompositionMode(compositionMode)
                 ? VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE
                 : VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
    }
  }
  m_state = compositionResult == VulkanCompositionFrameStatus::SUCCESS
                ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
    return m_state;
  // The executor has accepted the exact lease and composition target. Rejections above must
  // never extinguish a demand, and the target identity must be captured before it is moved
  // into the existing chained output transaction below.
  if (ordinaryGuiDemand)
  {
    if (const auto target = m_composition->Executor().OutputTargetIdentity())
      static_cast<void>(m_guiPresentationDemand.Accept(*ordinaryGuiDemand, *target));
  }
  if (IsVideoCompositionMode(compositionMode) && m_pqOutput)
  {
    auto pending = m_composition->Executor().TakePendingVideoGui();
    if (!pending || !pending->IsValid())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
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
          m_pqOutput != nullptr, m_pqOutput && m_pqOutput->CanAcceptComposition(),
          pending && pending->IsValid(),
          pending ? pending->producerDependency.Token().timelineValue : 0);
      m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
      return m_state;
    }
    m_pendingCompositionTarget.emplace(std::move(*pending));
    if (IsVideoCompositionMode(compositionMode)
            ? m_pqOutput->HasExecutionCapacity()
            : m_pqOutput->CanAcceptComposition())
    {
      const auto targetBoundTransform = BindOutputTransformToPendingComposition(
          input.outputTransform, *m_pendingCompositionTarget);
      if (!targetBoundTransform)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGERROR,
                                  "VULKAN-FRAME-COORDINATOR VIDEO_GUI_CHAIN result=FAILED "
                                  "reason=PQ_TRANSFORM_BINDING_REJECTED source={}:{}:{} ticket={} "
                                  "compositionTargetGeneration={} outputPolicyTargetGeneration={} "
                                  "contextMatch={} targetValid={} outputTransformGeneration={}",
                                  input.videoFrame->source.epoch, input.videoFrame->source.sequence,
                                  input.videoFrame->source.timelineGeneration,
                                  input.videoFrame->workTicket->identity.value,
                                  m_pendingCompositionTarget->view.identity.targetGeneration,
                                  input.outputTransform.inputTarget.targetGeneration,
                                  input.outputTransform.inputExecutionContext ==
                                      m_pendingCompositionTarget->executionContext,
                                  m_pendingCompositionTarget->IsValid(),
                                  input.outputTransformGeneration);
        m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
        return m_state;
      }
      const auto pqStatus = m_pqOutput->ExecutePendingComposition(
          *m_pendingCompositionTarget, *targetBoundTransform,
          input.outputTransformGeneration);
      if (pqStatus != VulkanRuntimePqOutputProgressStatus::SUBMITTED)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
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
            m_pqOutput->Executor().HasOutputLease(), m_pqOutput->Publication().HasCurrent(),
            m_pendingCompositionTarget->IsValid(),
            m_pendingCompositionTarget->producerDependency.Token().timelineValue,
            input.outputTransformGeneration);
        m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
        return m_state;
      }
      m_pendingPqSubmitted = true;
    }
  }
  else if (IsVideoCompositionMode(compositionMode) && m_output && !m_pqOutput &&
           m_input.selectedSdrDependencyContinuation && m_input.videoExpected &&
           m_input.videoFrame && m_input.videoFrame->IsValid() &&
           m_input.videoFrame->workTicket == m_input.selectedSdrDependencyContinuation &&
           !m_input.videoFrame->fieldOperation && !m_input.videoFrame->candidateAuthorization &&
           !m_input.videoFrame->candidateInputRetentionLease && !m_pendingVideo &&
           !m_preparedVideoGui && !m_sdrOutputFlight && !m_firstCandidateSdrObservationBinding &&
           !m_firstCandidateSdrPublishedBinding && !m_heldFirstCandidateSdr &&
           !m_firstCandidateSdrCancellationRequested &&
           m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           m_composition->WorkingDomain().mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
           m_output->ExecutionContext() == m_composition->ExecutionContext() &&
           m_output->Targets().HasFreeTarget() && !m_output->Publication().Current() &&
           m_output->Publication().ReaderCount() == 0 &&
           m_output->Executor().State() == VulkanSdrOutputExecutorStatus::COMPLETE &&
           !m_output->Executor().HasOutputLease() && !m_output->Executor().HasCompletedResult() &&
           m_composition->Executor().HasDependentCommandCapacity())
  {
    auto pending = m_composition->Executor().TakePendingVideoGui();
    if (!pending || !pending->IsValid())
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    m_pendingCompositionTarget.emplace(std::move(*pending));
    const auto outputStatus = SubmitPendingSdr(diagnosticOpportunityIdentity);
    if (outputStatus != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      return m_state = outputStatus;
  }
  else if (compositionMode == VulkanCompositionMode::GUI_ONLY && m_output &&
           m_input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
           m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR)
  {
    auto pending = m_composition->Executor().TakePendingGuiOnly();
    if (!pending || !pending->IsValid())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR, "VULKAN-SDR-PENDING-COMPOSITION result=REJECTED reason={} mode=GUI_ONLY",
          pending ? "PENDING_TARGET_INVALID" : "PENDING_TARGET_UNAVAILABLE");
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_pendingCompositionTarget.emplace(std::move(*pending));
    const auto outputStatus = SubmitPendingSdr(diagnosticOpportunityIdentity);
    if (outputStatus != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      return m_state = outputStatus;
  }
  else if (compositionMode == VulkanCompositionMode::GUI_ONLY && m_pqOutput &&
           m_input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
           m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    auto pending = m_composition->Executor().TakePendingGuiOnly();
    if (!pending || !pending->IsValid())
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGERROR,
                                "VULKAN-PQ-PENDING-GUI result=REJECTED reason={} mode=GUI_ONLY",
                                pending ? "PENDING_TARGET_INVALID" : "PENDING_TARGET_UNAVAILABLE");
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_pendingCompositionTarget.emplace(std::move(*pending));
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
          KODI::UTILS::FlightEvent::TRANSFER, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::PENDING_PRODUCER),
          {diagnosticOpportunityIdentity, m_pendingCompositionTarget->view.identity.poolGeneration,
           m_pendingCompositionTarget->view.identity.slot,
           m_pendingCompositionTarget->view.identity.slotGeneration,
           m_pendingCompositionTarget->view.identity.targetGeneration,
           m_pendingCompositionTarget->producerCompletion.timelineValue,
           m_pendingCompositionTarget->producerDependency.Token().timelineValue,
           m_composition->ExecutionContext().contextGeneration,
           static_cast<uint64_t>(m_composition->Executor().State()), 0, 0, 0});
    const auto outputStatus = SubmitPendingGuiOnlyPq(diagnosticOpportunityIdentity);
    if (outputStatus != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      return m_state = outputStatus;
  }
  if (IsVideoCompositionMode(compositionMode) && effectiveInput.videoFrame &&
      (effectiveInput.videoFrame->workTicket ||
       compositionMode == VulkanCompositionMode::VIDEO_GUI))
  {
    const auto& frame = *effectiveInput.videoFrame;
    m_lastVideoGuiTransaction = LastVideoGuiTransaction{
        frame.source,
        frame.workTicket,
        frame.fieldOperation,
        frame.placement,
        guiContentIdentity,
        guiContentGeneration,
        frame.rendererExecutionGeneration,
        frame.runtimeGeneration,
        effectiveInput.outputTransformGeneration,
        effectiveInput.realizationGeneration};
  }
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Reconcile(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!diagnosticOpportunityIdentity)
    diagnosticOpportunityIdentity = KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity();
  const auto stateBefore = m_state;
  const int compositionBefore = m_composition
                                    ? static_cast<int>(m_composition->Executor().State()) : -1;
  const int outputBefore = m_output ? static_cast<int>(m_output->Executor().State()) : -1;
  const auto result = ReconcileImpl(diagnosticOpportunityIdentity);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(result),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  FRAME_COORDINATOR_RECONCILE_RESULT),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(stateBefore),
         static_cast<uint64_t>(result), static_cast<uint64_t>(m_state),
         static_cast<uint64_t>(compositionBefore + 1),
         m_composition ? static_cast<uint64_t>(m_composition->Executor().State()) + 1 : 0,
         m_composition ? m_composition->Executor().PendingCompletionValue() : 0,
         m_output ? static_cast<uint64_t>(m_output->Executor().State()) + 1 : 0,
         static_cast<uint64_t>(m_output && m_output->Publication().Current().has_value()),
         static_cast<uint64_t>(m_compositionTarget.has_value()),
         static_cast<uint64_t>(m_pendingCompositionTarget.has_value()),
         static_cast<uint64_t>(m_outputDescriptor != nullptr) |
             (static_cast<uint64_t>(outputBefore + 1) << 16U)});
  return result;
}

bool VulkanRuntimeFrameCoordinator::IsExactPendingSdrVideo() const noexcept
{
  if (!m_composition || !m_output || m_pqOutput || !m_pendingCompositionTarget ||
      !m_pendingCompositionTarget->IsValid() || !m_input.videoExpected ||
      !IsVideoCompositionMode(m_input.compositionMode) || !m_input.videoFrame ||
      !m_input.videoFrame->IsValid() || !m_input.selectedSdrDependencyContinuation ||
      m_input.videoFrame->workTicket != m_input.selectedSdrDependencyContinuation ||
      m_input.videoFrame->fieldOperation || m_input.videoFrame->candidateAuthorization ||
      m_input.videoFrame->candidateInputRetentionLease ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
    return false;
  const auto& pending = *m_pendingCompositionTarget;
  return pending.videoSourceIdentity == std::optional{m_input.videoFrame->source} &&
         pending.workTicket == m_input.videoFrame->workTicket && !pending.fieldOutputOperation &&
         pending.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
         pending.executionContext == m_composition->ExecutionContext() &&
         pending.executionContext == m_output->ExecutionContext();
}

std::optional<VulkanGpuCompletionDependency>
VulkanRuntimeFrameCoordinator::ObservePendingSdrVideoContinuation() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !m_pendingSdrSubmitted ||
      m_sdrOutputFlight || m_pendingVideo || m_preparedVideoGui ||
      m_heldFirstCandidateSdr || m_firstCandidateSdrObservationBinding ||
      m_firstCandidateSdrPublishedBinding || m_firstCandidateSdrCancellationRequested ||
      !IsExactPendingSdrVideo())
    return std::nullopt;
  const auto& pending = *m_pendingCompositionTarget;
  const auto& output = m_output->Executor();
  if (!output.OwnsAcceptedDependentRead(pending.view.identity, pending.producerDependency))
    return std::nullopt;
  return m_composition->Executor().ObservePendingCompositionContinuation(
      pending.producerCompletion, output.CompletionToken(),
      KODI::UTILS::FlightVulkanCommandStage::SDR_OUTPUT);
}

bool VulkanRuntimeFrameCoordinator::CanObservePqContinuationWithQueuedPreparation() const noexcept
{
  if (!m_preparedVideoGui)
    return !m_preparationDescriptor;
  if (!m_pqOutput || !m_gui || !m_video || !m_composition || m_preparationDescriptor ||
      !HasPreparedVideoGuiOutput())
    return false;

  const auto& prepared = *m_preparedVideoGui;
  const auto& completed = *prepared.completed;
  const auto& ticket = prepared.snapshot.workTicket;
  const auto& executor = m_composition->PreparationExecutor();
  if (!prepared.snapshot.IsValid() ||
      executor.State() != VulkanCompositionFrameStatus::SUCCESS ||
      executor.HasPendingCompletionToken() || executor.HasOutputLease() ||
      executor.HasCompletedResult() || executor.HasGuiLease() || executor.HasVideoReadLease() ||
      completed.workTicket != std::optional{ticket} ||
      completed.videoSourceIdentity != std::optional{ticket.source} ||
      completed.fieldOutputOperation != prepared.snapshot.fieldOutputOperation ||
      completed.executionContext != m_composition->ExecutionContext() ||
      completed.lease.Identity() != completed.view.identity ||
      m_gui->Targets().PoolGeneration() != prepared.guiContent.target.poolGeneration ||
      m_gui->Targets().ExecutionContext() != prepared.guiContent.target.executionContext ||
      completed.guiContentIdentity != std::optional{prepared.guiContent})
    return false;

  // Completion is certified by the retained lease and the exact terminal pool slot,
  // not by a missing pending token. No scheduler selection or adoption is performed.
  const auto slot = m_composition->Targets().ObserveSlot(completed.view.identity.slot);
  return slot && slot->identity == completed.view.identity && slot->targetValid &&
         slot->state == VulkanCompositionTargetSlotState::COMPLETE && slot->producerComplete &&
         slot->producerCompletion == completed.producerCompletion && !slot->dependentReadReserved &&
         !slot->dependentReadSubmitted;
}

std::optional<VulkanGpuCompletionDependency>
VulkanRuntimeFrameCoordinator::ObservePendingPqVideoContinuation() const noexcept
{
  if (!m_composition || m_output || !OwnsSubmittedVideoPqOutput() || m_pendingVideo ||
      !CanObservePqContinuationWithQueuedPreparation() || m_sdrOutputFlight ||
      m_pendingSdrSubmitted ||
      m_pendingGuiOnlyPqSubmitted || m_heldFirstCandidateSdr ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested || !m_input.videoExpected ||
      !m_input.videoFrame->IsValid() || m_input.videoFrame->fieldOperation ||
      m_input.videoFrame->candidateAuthorization || m_input.videoFrame->candidateInputRetentionLease)
    return std::nullopt;

  const auto& pending = *m_pendingCompositionTarget;
  const auto& output = m_pqOutput->Executor();
  if (m_preparedVideoGui)
  {
    const auto& prepared = *m_preparedVideoGui;
    // The retained result is an independent queued transaction, never the source
    // or target whose accepted consumer we are about to observe.
    if (prepared.completed->view.identity.slot == pending.view.identity.slot ||
        pending.workTicket == prepared.completed->workTicket ||
        pending.videoSourceIdentity == prepared.completed->videoSourceIdentity ||
        prepared.input.outputTransformGeneration != m_input.outputTransformGeneration ||
        prepared.input.realizationGeneration != m_input.realizationGeneration)
      return std::nullopt;
  }
  if (pending.fieldOutputOperation || pending.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      pending.executionContext != m_composition->ExecutionContext() ||
      !output.OwnsAcceptedDependentRead(pending.view.identity, pending.producerDependency))
    return std::nullopt;

  // Both submissions already own their exact leases and share an accepted GPU dependency.
  // Observe the consumer marker without reclaiming either command or publishing anything.
  return m_composition->Executor().ObservePendingCompositionContinuation(
      pending.producerCompletion, output.CompletionToken(),
      KODI::UTILS::FlightVulkanCommandStage::PQ_OUTPUT);
}

std::optional<VulkanCompletionToken> VulkanRuntimeFrameCoordinator::ObservePendingSdrOutputForTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  if (!ticket.IsValid() || m_input.selectedSdrDependencyContinuation != std::optional{ticket})
    return std::nullopt;
  const auto dependency = ObservePendingSdrVideoContinuation();
  return dependency ? std::optional{dependency->Token()} : std::nullopt;
}

std::optional<VulkanCompletionToken> VulkanRuntimeFrameCoordinator::ObservePendingPqOutputForTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  if (!ticket.IsValid() || !m_composition || m_output || !OwnsSubmittedVideoPqOutput() ||
      m_pendingVideo || HasPendingVideoGraphAttachment() ||
      !CanObservePqContinuationWithQueuedPreparation() || m_sdrOutputFlight ||
      m_pendingSdrSubmitted || m_pendingGuiOnlyPqSubmitted || m_heldFirstCandidateSdr ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested || !m_input.videoExpected ||
      !m_input.videoFrame->IsValid() || m_input.videoFrame->fieldOperation ||
      m_input.videoFrame->candidateAuthorization || m_input.videoFrame->candidateInputRetentionLease ||
      m_input.videoFrame->workTicket != std::optional{ticket})
    return std::nullopt;

  const auto& pending = *m_pendingCompositionTarget;
  const auto& output = m_pqOutput->Executor();
  if (pending.fieldOutputOperation || pending.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      pending.executionContext != m_composition->ExecutionContext() ||
      !output.OwnsAcceptedDependentRead(pending.view.identity, pending.producerDependency))
    return std::nullopt;
  if (m_preparedVideoGui)
  {
    const auto& prepared = *m_preparedVideoGui;
    if (prepared.completed->view.identity.slot == pending.view.identity.slot ||
        pending.workTicket == prepared.completed->workTicket ||
        pending.videoSourceIdentity == prepared.completed->videoSourceIdentity ||
        prepared.input.outputTransformGeneration != m_input.outputTransformGeneration ||
        prepared.input.realizationGeneration != m_input.realizationGeneration)
      return std::nullopt;
  }

  // A still-pending producer needs the existing exact chained certificate. A
  // completed producer must not be mistaken for an independent pending command.
  if (m_composition->Executor().HasPendingCompletionToken())
  {
    const auto chain = ObservePendingPqVideoContinuation();
    if (!chain || chain->Token() != output.CompletionToken())
      return std::nullopt;
  }
  return output.CompletionToken();
}

std::optional<VulkanCompletionToken>
VulkanRuntimeFrameCoordinator::ObservePendingFrameExecutionCompletion() const noexcept
{
  if (!m_composition || m_pendingVideo || m_heldFirstCandidateSdr ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested ||
      (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING &&
       !(m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE && m_sdrOutputFlight)))
    return std::nullopt;

  if (const auto continuation = ObservePendingSdrVideoContinuation())
    return continuation->Token();
  if (const auto continuation = ObservePendingPqVideoContinuation())
    return continuation->Token();

  // Executor PENDING states carry issued completion tokens for accepted work. Do not
  // observe the separate preparation executor or derive a hypothetical timeline value.
  const auto composition = m_composition->Executor().PendingCompletionToken();
  std::optional<VulkanCompletionToken> output;
  if (m_output && (m_sdrOutputFlight || m_pendingSdrSubmitted || m_outputDescriptor))
  {
    const auto& executor = m_output->Executor();
    if (executor.State() == VulkanSdrOutputExecutorStatus::PENDING &&
        executor.HasOutputLease() && executor.CompletionToken().IsValid())
      output = executor.CompletionToken();
  }
  if (m_pqOutput && (m_pendingPqSubmitted || m_pendingGuiOnlyPqSubmitted))
  {
    const auto& executor = m_pqOutput->Executor();
    if (executor.State() == VulkanPqOutputExecutorStatus::PENDING &&
        executor.HasOutputLease() && executor.CompletionToken().IsValid())
    {
      // Simultaneous different output encodings are not an ordinary frame transaction.
      if (output)
        return std::nullopt;
      output = executor.CompletionToken();
    }
  }
  if (!composition)
    return output;
  if (!output)
    return composition;
  if (composition->executionContext != output->executionContext ||
      composition->queue != output->queue || composition->semaphore != output->semaphore)
    return std::nullopt;
  return composition->timelineValue <= output->timelineValue ? composition : output;
}

bool VulkanRuntimeFrameCoordinator::CanReconcileAcceptedSdrVideo(
    uint64_t runtimeGeneration) const noexcept
{
  if (!runtimeGeneration || !m_video || !m_composition || !m_output || m_pendingVideo ||
      m_retainedGuiOnlySdr || m_heldFirstCandidateSdr ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested || m_pendingPqSubmitted ||
      m_pendingGuiOnlyPqSubmitted ||
      ((m_pendingCompositionTarget || m_pendingSdrSubmitted) && !IsExactPendingSdrVideo()))
    return false;

  const auto sourceBearingSdr = [runtimeGeneration](const VulkanRuntimeFrameInput& input)
  {
    return input.videoExpected && IsVideoCompositionMode(input.compositionMode) &&
           input.videoFrame && input.videoFrame->IsValid() &&
           input.videoFrame->runtimeGeneration == runtimeGeneration &&
           input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR;
  };

  // An earlier output flight and the current composition can own different inputs.
  // Qualify both independently; never retarget the earlier flight to CURRENT.
  if (m_sdrOutputFlight &&
      (!sourceBearingSdr(m_sdrOutputFlight->input) ||
       m_sdrOutputFlight->videoSource != std::optional{m_sdrOutputFlight->input.videoFrame->source}))
    return false;
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return sourceBearingSdr(m_input);
  return m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE && m_sdrOutputFlight.has_value();
}

bool VulkanRuntimeFrameCoordinator::CanContinueAcceptedSdrComposition(
    const VulkanRuntimeFrameInput::VideoFrame& current) const noexcept
{
  if (!current.IsValid() || !CanReconcileAcceptedSdrVideo(current.runtimeGeneration) ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || m_sdrOutputFlight ||
      m_pendingCompositionTarget || m_preparedVideoGui || !m_input.videoFrame)
    return false;

  const auto& accepted = *m_input.videoFrame;
  return accepted.source == current.source && accepted.workTicket == current.workTicket &&
         accepted.fieldOperation == current.fieldOperation &&
         accepted.rendererExecutionGeneration == current.rendererExecutionGeneration &&
         accepted.placement == current.placement && accepted.geometry == current.geometry;
}

bool VulkanRuntimeFrameCoordinator::HasPendingGuiOnlySdr() const noexcept
{
  return m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
         m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid() &&
         !m_pendingCompositionTarget->videoSourceIdentity &&
         !m_pendingCompositionTarget->workTicket &&
         m_input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
         m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
         !HasPendingVideoGraphAttachment() &&
         m_output && m_composition;
}

bool VulkanRuntimeFrameCoordinator::HasPendingGuiOnlyPq() const noexcept
{
  return m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
         m_pendingGuiOnlyPqSubmitted && m_pendingCompositionTarget &&
         m_pendingCompositionTarget->IsValid() && !m_pendingCompositionTarget->videoSourceIdentity &&
         !m_pendingCompositionTarget->workTicket && !m_input.videoExpected && !m_input.videoFrame &&
         m_input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
         m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
         !m_pendingVideo && !HasPendingVideoGraphAttachment() && !m_sdrOutputFlight &&
         m_pqOutput && m_composition;
}

bool VulkanRuntimeFrameCoordinator::OwnsSubmittedVideoPqOutput() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !m_pendingPqSubmitted ||
      !m_pqOutput || !m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() ||
      !IsVideoCompositionMode(m_input.compositionMode) || !m_input.videoFrame ||
      !m_input.videoFrame->workTicket ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return false;

  const auto& pending = *m_pendingCompositionTarget;
  const auto& executor = m_pqOutput->Executor();
  return pending.videoSourceIdentity == std::optional{m_input.videoFrame->source} &&
         pending.workTicket == m_input.videoFrame->workTicket &&
         pending.executionContext == m_pqOutput->ExecutionContext() &&
         executor.CurrentSourceIdentity() == pending.videoSourceIdentity &&
         executor.CurrentWorkTicket() == pending.workTicket &&
         executor.CurrentSourceTargetIdentity() == pending.view.identity &&
         ((executor.State() == VulkanPqOutputExecutorStatus::PENDING &&
           executor.HasOutputLease() && executor.CompletionToken().IsValid()) ||
          executor.HasCompletedResult());
}

bool VulkanRuntimeFrameCoordinator::CancelRetainedGuiOnlySdr() noexcept
{
  if (!m_retainedGuiOnlySdr || !m_retainedGuiOnlySdr->IsValid() ||
      m_heldFirstCandidateSdr ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING ||
      !m_pendingCompositionTarget || !m_composition || !m_output)
    return false;

  // B has completed and has never been published. Its target has no presentation reader;
  // cancellation retires the original lease, never A's current publication.
  if (m_retainedGuiOnlySdr->lease.IsValid() &&
      m_retainedGuiOnlySdr->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
    return false;
  m_retainedGuiOnlySdr.reset();
  if (m_pendingCompositionTarget->lease.IsValid() &&
      m_pendingCompositionTarget->lease.ReleaseCompleted() !=
          VulkanCompositionTargetPoolStatus::ACQUIRED)
    return false;
  if (m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE &&
      !m_composition->Executor().RearmForNextFrame())
    return false;
  m_pendingCompositionTarget.reset();
  m_compositionDescriptor.reset();
  m_outputDescriptor.reset();
  m_pendingSdrSubmitted = false;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  return true;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ObserveFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // A completed first-candidate output has its own exact publication and is independent of
  // subsequent ordinary coordinator work. After a DISCARD, newer GUI_ONLY composition/output
  // can be PENDING (or its generic publication can be occupied) while the original candidate
  // remains the only output authorized for the next first-present attempt. Never mistake that
  // unrelated ordinary transaction for an unavailable first-candidate output.
  // This lookup observes existing ownership; it does not issue, publish, retire, or grant FPA.
  if (m_firstCandidateSdrPublishedBinding)
    return binding.IsValid() && !m_firstCandidateSdrCancellationRequested &&
                   m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
                   m_firstCandidateSdrObservationBinding == std::optional{binding} &&
                   m_firstCandidateSdrPublication.Current() &&
                   m_firstCandidateSdrPublication.Current()->IsValid()
               ? VulkanRuntimeFrameCoordinatorStatus::COMPLETE
               : VulkanRuntimeFrameCoordinatorStatus::PENDING;

  // This path observes only commands already submitted by StartImpl. In particular, it must
  // never call SubmitPendingSdr(), publish, reset/rearm, or activate a video graph.
  const bool transactionExact = binding.IsValid() && m_state ==
          VulkanRuntimeFrameCoordinatorStatus::PENDING && m_pendingSdrSubmitted &&
      m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid() &&
      !m_pendingCompositionTarget->videoSourceIdentity &&
      !m_pendingCompositionTarget->workTicket && !m_input.videoExpected && !m_input.videoFrame &&
      !m_pendingVideo && m_input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
      m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      m_output && m_composition && !m_output->Publication().Current() &&
      m_output->Publication().ReaderCount() == 0 &&
      m_pendingCompositionTarget->executionContext == m_composition->ExecutionContext();
  if (!transactionExact)
    return m_state;

  if (m_firstCandidateSdrObservationBinding &&
      *m_firstCandidateSdrObservationBinding != binding)
    return m_state;
  m_firstCandidateSdrObservationBinding = binding;
  if (m_firstCandidateSdrPublishedBinding)
    return *m_firstCandidateSdrPublishedBinding == binding &&
                   m_firstCandidateSdrPublication.Current() &&
                   m_firstCandidateSdrPublication.Current()->IsValid()
               ? VulkanRuntimeFrameCoordinatorStatus::COMPLETE
               : m_state;
  if (m_heldFirstCandidateSdr)
    return m_heldFirstCandidateSdr->binding == binding
               ? VulkanRuntimeFrameCoordinatorStatus::COMPLETE
               : m_state;

  // Reconcile is a single nonblocking poll of each already-issued command. The SDR command's
  // exact timeline wait makes it safe to poll independently; composition reconciliation only
  // materializes/retires that executor's existing completion and submits no new work.
  const auto compositionStatus = m_composition->Executor().Reconcile();
  if (compositionStatus != VulkanCompositionFrameStatus::PENDING &&
      compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
    return m_state;
  if (compositionStatus == VulkanCompositionFrameStatus::PENDING)
    return m_state;

  const auto outputStatus = m_output->Executor().Reconcile(diagnosticOpportunityIdentity);
  if (outputStatus == VulkanSdrOutputExecutorStatus::PENDING)
    return m_state;
  if (outputStatus != VulkanSdrOutputExecutorStatus::COMPLETE)
    return m_state;

  auto completed = m_output->Executor().TakeCompleted(diagnosticOpportunityIdentity);
  const bool completedExact = completed && completed->IsValid() &&
      !completed->videoSourceIdentity &&
      completed->source == m_pendingCompositionTarget->view.identity &&
      completed->executionContext == m_pendingCompositionTarget->executionContext &&
      completed->outputTransformGeneration == m_input.outputTransformGeneration &&
      completed->realizationGeneration == m_input.realizationGeneration;
  if (!completedExact)
  {
    // Keep any returned completed lease local and retire only its exact completed target.
    if (completed && completed->lease.IsValid())
      static_cast<void>(completed->lease.RetireComplete());
    return m_state;
  }

  if (m_firstCandidateSdrCancellationRequested)
  {
    if (!m_pendingCompositionTarget->lease.IsValid() ||
        m_pendingCompositionTarget->lease.ReleaseCompleted() !=
            VulkanCompositionTargetPoolStatus::ACQUIRED ||
        !m_composition->Executor().RearmForNextFrame() ||
        completed->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
      return m_state;
    m_firstCandidateSdrCancellationRequested = false;
    m_firstCandidateSdrObservationBinding.reset();
    m_pendingCompositionTarget.reset();
    m_compositionDescriptor.reset();
    m_outputDescriptor.reset();
    m_pendingSdrSubmitted = false;
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
    return m_state;
  }

  m_heldFirstCandidateSdr.emplace(
      HeldFirstCandidateSdr{binding, std::move(*completed), false});
  return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
}

bool VulkanRuntimeFrameCoordinator::FinalizeFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested ||
      !m_heldFirstCandidateSdr ||
      m_heldFirstCandidateSdr->binding != binding || !m_heldFirstCandidateSdr->output.IsValid() ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !m_pendingSdrSubmitted ||
      !m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() || m_pendingVideo ||
      m_input.videoExpected || m_input.videoFrame ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY || !m_output || !m_composition ||
      m_output->Publication().Current() || m_output->Publication().ReaderCount() != 0 ||
      m_firstCandidateSdrPublication.Current() || m_firstCandidateSdrPublishedBinding ||
      m_heldFirstCandidateSdr->output.source != m_pendingCompositionTarget->view.identity ||
      m_heldFirstCandidateSdr->output.executionContext != m_pendingCompositionTarget->executionContext ||
      m_heldFirstCandidateSdr->output.outputTransformGeneration != m_input.outputTransformGeneration ||
      m_heldFirstCandidateSdr->output.realizationGeneration != m_input.realizationGeneration ||
      m_composition->Executor().State() != VulkanCompositionFrameStatus::COMPLETE)
    return false;

  // The exact composition target is no longer read by the completed SDR command. Retire that
  // owner before transferring the completed output into candidate-scoped presentation storage.
  if (!m_heldFirstCandidateSdr->compositionLeaseReleased)
  {
    if (m_pendingCompositionTarget->lease.ReleaseCompleted() !=
        VulkanCompositionTargetPoolStatus::ACQUIRED)
      return false;
    m_heldFirstCandidateSdr->compositionLeaseReleased = true;
  }
  if (!m_composition->Executor().RearmForNextFrame())
    return false;
  if (!m_firstCandidateSdrPublication.Publish(std::move(m_heldFirstCandidateSdr->output)))
    return false;
  m_firstCandidateSdrPublishedBinding = binding;
  m_heldFirstCandidateSdr.reset();
  m_pendingCompositionTarget.reset();
  m_compositionDescriptor.reset();
  m_outputDescriptor.reset();
  m_pendingSdrSubmitted = false;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  static_cast<void>(diagnosticOpportunityIdentity);
  return true;
}

bool VulkanRuntimeFrameCoordinator::AdoptPublishedFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested ||
      (m_firstCandidateSdrObservationBinding &&
       m_firstCandidateSdrObservationBinding != std::optional{binding}) ||
      m_firstCandidateSdrPublication.Current() || m_firstCandidateSdrPublishedBinding ||
      m_heldFirstCandidateSdr || m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_pendingVideo || m_input.videoExpected || m_input.videoFrame ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY || !m_output || !m_composition ||
      m_output->Publication().ReaderCount() != 0 || !m_output->Publication().Current())
    return false;

  const auto& output = *m_output->Publication().Current();
  if (!output.IsValid() || output.videoSourceIdentity ||
      output.executionContext != m_composition->ExecutionContext() ||
      output.outputTransformGeneration != m_input.outputTransformGeneration ||
      output.realizationGeneration != m_input.realizationGeneration)
    return false;

  if (!m_output->Publication().TransferCurrentTo(m_firstCandidateSdrPublication))
    return false;
  m_firstCandidateSdrObservationBinding = binding;
  m_firstCandidateSdrPublishedBinding = binding;
  m_firstCandidateSdrCancellationRequested = false;
  return true;
}

bool VulkanRuntimeFrameCoordinator::CancelFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  if (!binding.IsValid())
    return false;
  if (m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
      m_firstCandidateSdrPublication.Current())
  {
    m_firstCandidateSdrCancellationRequested = true;
    ProgressFirstCandidateSdrCancellation();
    return true;
  }
  if (m_firstCandidateSdrObservationBinding != std::optional{binding})
    return false;
  m_firstCandidateSdrCancellationRequested = true;
  if (m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
      m_firstCandidateSdrPublication.Current())
    return true;
  if (m_heldFirstCandidateSdr && m_heldFirstCandidateSdr->binding == binding)
  {
    if (!m_heldFirstCandidateSdr->output.lease.IsValid() || !m_pendingCompositionTarget ||
        !m_pendingCompositionTarget->lease.IsValid() || !m_composition ||
        m_composition->Executor().State() != VulkanCompositionFrameStatus::COMPLETE)
      return false;
    if (!m_heldFirstCandidateSdr->compositionLeaseReleased)
    {
      if (m_pendingCompositionTarget->lease.ReleaseCompleted() !=
          VulkanCompositionTargetPoolStatus::ACQUIRED)
        return false;
      m_heldFirstCandidateSdr->compositionLeaseReleased = true;
    }
    if (!m_composition->Executor().RearmForNextFrame())
      return false;
    if (m_heldFirstCandidateSdr->output.lease.RetireComplete() !=
        VulkanOutputTargetPoolStatus::RETIRED)
      return false;
    m_heldFirstCandidateSdr.reset();
    m_firstCandidateSdrObservationBinding.reset();
    m_firstCandidateSdrCancellationRequested = false;
    m_pendingCompositionTarget.reset();
    m_compositionDescriptor.reset();
    m_outputDescriptor.reset();
    m_pendingSdrSubmitted = false;
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
    return true;
  }
  // The exact command is still pending. Revocation is recorded, but resource retirement waits
  // for the existing nonblocking completion observation in ObserveFirstCandidateGuiOnlySdr.
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING && m_pendingSdrSubmitted &&
      m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid())
    return true;
  m_firstCandidateSdrCancellationRequested = false;
  return false;
}

bool VulkanRuntimeFrameCoordinator::CanCancelFirstCandidateGuiOnlySdrForSupersededTarget(
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity& runtime,
    uint64_t targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    const VulkanOutputTargetHandle& outputHandle) const noexcept
{
  const auto* const binding = m_firstCandidateSdrPublishedBinding
                                  ? &*m_firstCandidateSdrPublishedBinding
                                  : nullptr;
  const auto& publication = m_firstCandidateSdrPublication.Current();
  const bool runtimeValid = runtime.IsValid();
  const bool targetValid = targetGeneration != 0 && targetIdentity.IsValid();
  const bool handleValid = outputHandle.IsValid();
  const bool bindingPresent = binding && m_firstCandidateSdrObservationBinding;
  const bool bindingConsistent = bindingPresent &&
                                 *binding == *m_firstCandidateSdrObservationBinding;
  const bool bindingMatches = binding && binding->IsValid() &&
                              binding->runtime == runtime &&
                              binding->target.generation.value == targetGeneration &&
                              binding->target.identity == targetIdentity;
  // Candidate output publication and a later composition target are separate owners. In
  // particular, a GUI refresh can be retained in PENDING while it waits for the candidate's
  // one-slot output publication to retire. Supersession may retire that exact publication once
  // it has no readers, while the pending composition remains owned for normal runtime drain.
  // Never permit this while an SDR output command or held output is still in flight.
  const bool coordinatorCanRetainIndependentComposition =
      m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING && m_pendingCompositionTarget &&
       m_pendingCompositionTarget->IsValid());
  const bool lifecycleQuiescent = coordinatorCanRetainIndependentComposition &&
                                  !m_pendingSdrSubmitted && !m_sdrOutputFlight &&
                                  !m_heldFirstCandidateSdr;
  const bool outputExact = publication && publication->IsValid() &&
                           !publication->videoSourceIdentity &&
                           publication->view.handle == outputHandle;
  const bool readersDrained = m_firstCandidateSdrPublication.ReaderCount() == 0;
  const bool canCancel = runtimeValid && targetValid && handleValid && bindingConsistent &&
                         bindingMatches && !m_firstCandidateSdrCancellationRequested &&
                         lifecycleQuiescent && outputExact && readersDrained;
  if (!canCancel)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGDEBUG,
        "VULKAN-FIRST-CANDIDATE-SDR-SUPERSESSION result=BLOCKED runtimeValid={} targetValid={} "
        "handleValid={} bindingPresent={} bindingConsistent={} bindingMatches={} "
        "cancellationRequested={} coordinatorState={} pendingSdr={} pendingComposition={} "
        "heldOutput={} publicationPresent={} publicationValid={} publicationVideo={} "
        "handleMatches={} readers={} requestedOwner={} requestedRuntime={} "
        "requestedTargetGeneration={}",
        runtimeValid, targetValid, handleValid, bindingPresent, bindingConsistent, bindingMatches,
        m_firstCandidateSdrCancellationRequested, static_cast<int>(m_state), m_pendingSdrSubmitted,
        m_pendingCompositionTarget.has_value(), m_heldFirstCandidateSdr.has_value(),
        publication.has_value(), publication && publication->IsValid(),
        publication && publication->videoSourceIdentity,
        publication && publication->view.handle == outputHandle,
        m_firstCandidateSdrPublication.ReaderCount(), runtime.owner.value,
        runtime.runtimeGeneration, targetGeneration);
  }
  return canCancel;
}

bool VulkanRuntimeFrameCoordinator::CancelFirstCandidateGuiOnlySdrForSupersededTarget(
    const KODI::VIDEO::PhysicalActivationRuntimeIdentity& runtime,
    uint64_t targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity,
    const VulkanOutputTargetHandle& outputHandle) noexcept
{
  if (!CanCancelFirstCandidateGuiOnlySdrForSupersededTarget(
          runtime, targetGeneration, targetIdentity, outputHandle))
    return false;

  const auto binding = *m_firstCandidateSdrPublishedBinding;
  if (!CancelFirstCandidateGuiOnlySdr(binding))
    return false;
  return !m_firstCandidateSdrPublishedBinding &&
         !m_firstCandidateSdrPublication.Current();
}

void VulkanRuntimeFrameCoordinator::ProgressFirstCandidateSdrCancellation() noexcept
{
  if (!m_firstCandidateSdrCancellationRequested || !m_firstCandidateSdrPublishedBinding ||
      !m_firstCandidateSdrPublication.Current() ||
      m_firstCandidateSdrPublication.ReaderCount() != 0)
    return;
  if (m_firstCandidateSdrPublication.Retire())
  {
    m_firstCandidateSdrPublishedBinding.reset();
    m_firstCandidateSdrObservationBinding.reset();
    m_firstCandidateSdrCancellationRequested = false;
  }
}

bool VulkanRuntimeFrameCoordinator::CancelHeldFirstCandidateGuiOnlySdr() noexcept
{
  return m_firstCandidateSdrObservationBinding &&
         CancelFirstCandidateGuiOnlySdr(*m_firstCandidateSdrObservationBinding);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileImpl(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  ProgressFirstCandidateSdrCancellation();
  if (m_sdrOutputFlight)
  {
    const auto outputStatus = ReconcileOutput(diagnosticOpportunityIdentity);
    if (outputStatus == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED)
      return outputStatus;
  }
  // A queued VIDEO_GUI composition is deliberately retained as a completed target until its
  // exact ticket becomes CURRENT. Adoption changes that existing transaction's lifecycle
  // owner, but does not execute composition again. At that point, feed the completed target
  // through the same PQ executor/read-lease handoff used by an immediately selected frame.
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE && m_compositionTarget &&
      IsVideoCompositionMode(m_input.compositionMode) && m_input.videoFrame &&
      m_input.videoFrame->workTicket && m_pqOutput)
  {
    if (!m_compositionTarget->IsValid() ||
        m_compositionTarget->videoSourceIdentity !=
            std::optional{m_input.videoFrame->source} ||
        m_compositionTarget->workTicket != m_input.videoFrame->workTicket ||
        m_compositionTarget->fieldOutputOperation != m_input.videoFrame->fieldOperation ||
        m_compositionTarget->executionContext != m_pqOutput->ExecutionContext())
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

    auto& completed = *m_compositionTarget;
    VulkanPendingCompositionTarget pending{
        std::move(completed.lease), completed.view, completed.executionContext, completed.mode,
        completed.referenceWhiteIsSdr, completed.alphaPremultiplied,
        completed.signalEnvelope, completed.videoSourceIdentity, completed.workTicket,
        completed.producerCompletion, completed.producerDependency,
        completed.guiContentIdentity, completed.fieldOutputOperation,
        completed.videoPublicationKey,
        completed.qualifiedRpuRenderInputAttached};
    if (!pending.IsValid())
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    m_compositionTarget.reset();
    m_pendingCompositionTarget.emplace(std::move(pending));
    m_pendingPqSubmitted = false;
    m_state = VulkanRuntimeFrameCoordinatorStatus::PENDING;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=ADOPTED_COMPOSITION_TO_PQ source={}:{}:{} ticket={} "
        "targetGeneration={} producerCompletion={} exactDependency=true compositionReused=true",
        m_input.videoFrame->source.epoch, m_input.videoFrame->source.sequence,
        m_input.videoFrame->source.timelineGeneration,
        m_input.videoFrame->workTicket->identity.value,
        m_pendingCompositionTarget->view.identity.targetGeneration,
        m_pendingCompositionTarget->producerCompletion.timelineValue);
  }
  if (IsVideoCompositionMode(m_input.compositionMode))
  {
    const char* action = m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING
                             ? "RETURN_EXISTING_STATE"
                         : m_compositionTarget && m_outputDescriptor ? "RECONCILE_OUTPUT"
                                                                     : "RECONCILE_COMPOSITION";
    KODI_VIDEO_DIAGNOSTIC_LOG(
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
        IsVideoCompositionMode(m_input.compositionMode), m_output != nullptr,
        m_output ? static_cast<int>(m_output->Executor().State()) : -1,
        m_output && m_output->Executor().HasOutputLease(),
        m_output && m_output->Targets().HasFreeTarget(),
        m_output && m_output->Publication().Current().has_value(), m_outputDescriptor != nullptr,
        action);
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    if (IsVideoCompositionMode(m_input.compositionMode))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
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
  if (IsExactPendingSdrVideo())
    return ReconcilePendingVideoSdr(diagnosticOpportunityIdentity);
  if (m_pendingCompositionTarget)
    return m_input.compositionMode == VulkanCompositionMode::GUI_ONLY
               ? (m_input.outputTransform.surfaceEncoding ==
                          KODI::VIDEO::OutputSurfaceEncoding::PQ
                      ? ReconcilePendingGuiOnlyPq(diagnosticOpportunityIdentity)
                      : ReconcilePendingGuiOnlySdr(diagnosticOpportunityIdentity))
               : ReconcilePendingVideoGui(diagnosticOpportunityIdentity);
  if (m_compositionTarget && m_outputDescriptor)
    return ReconcileOutput(diagnosticOpportunityIdentity);
  return ReconcileComposition();
}

bool VulkanRuntimeFrameCoordinator::HasCompletedProducerWithIdleExecutor(
    const VulkanCompositionTargetLease& lease,
    const VulkanCompletionToken& producer) const noexcept
{
  if (!m_composition || !lease.IsValid() || !producer.IsValid() ||
      producer.executionContext != m_composition->ExecutionContext())
    return false;
  const auto& executor = m_composition->Executor();
  if (executor.State() != VulkanCompositionFrameStatus::SUCCESS ||
      executor.HasPendingCompletionToken() || executor.HasOutputLease() ||
      executor.HasCompletedResult() || executor.HasVideoLease() ||
      executor.HasVideoReadLease() || executor.HasGuiLease())
    return false;

  // The preparation executor has already settled the producer. Its exact pool
  // slot may be PENDING again because the PQ consumer reserved a dependent read.
  // Neither that reservation nor an idle ordinary executor is completion proof.
  const auto slot = m_composition->Targets().ObserveSlot(lease.Identity().slot);
  return slot && slot->identity == lease.Identity() && slot->targetValid &&
         slot->producerComplete && slot->producerCompletion == producer &&
         (slot->state == VulkanCompositionTargetSlotState::COMPLETE ||
          slot->state == VulkanCompositionTargetSlotState::PENDING);
}

bool VulkanRuntimeFrameCoordinator::CanProgressAdoptedVideoPqOutput(
    const VulkanRuntimeFrameInput& currentInput) const noexcept
{
  if (!m_pqOutput || m_output || !m_compositionTarget || m_pendingCompositionTarget ||
      m_pendingPqSubmitted || HasPendingVideoGraphAttachment() ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE ||
      m_input.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      currentInput.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      !m_input.videoFrame || !m_input.videoFrame->IsValid() ||
      !m_input.videoFrame->workTicket || m_input.videoFrame->fieldOperation ||
      !currentInput.videoFrame || !currentInput.videoFrame->IsValid() ||
      !currentInput.videoExpected || !m_input.videoExpected ||
      currentInput.videoFrame->workTicket != m_input.videoFrame->workTicket ||
      currentInput.videoFrame->source != m_input.videoFrame->source ||
      currentInput.outputTransformGeneration != m_input.outputTransformGeneration ||
      currentInput.realizationGeneration != m_input.realizationGeneration ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      currentInput.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return false;

  const auto& completed = *m_compositionTarget;
  if (!completed.IsValid() || completed.lease.Identity() != completed.view.identity ||
      completed.videoSourceIdentity != std::optional{m_input.videoFrame->source} ||
      completed.workTicket != m_input.videoFrame->workTicket || completed.fieldOutputOperation ||
      completed.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      completed.executionContext != m_pqOutput->ExecutionContext() ||
      !HasCompletedProducerWithIdleExecutor(completed.lease, completed.producerCompletion))
    return false;

  const auto slot = m_composition->Targets().ObserveSlot(completed.view.identity.slot);
  return slot && slot->state == VulkanCompositionTargetSlotState::COMPLETE &&
         !slot->dependentReadReserved && !slot->dependentReadSubmitted;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcilePendingVideoGui(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const bool recorderEnabled = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t invocation = recorderEnabled
                                  ? g_pqGuiReconcileInvocation.fetch_add(
                                        1, std::memory_order_relaxed)
                                  : 0;
  const auto emit = [recorderEnabled, invocation, diagnosticOpportunityIdentity](
                        KODI::UTILS::FlightPqGuiReconcileReason reason, uint16_t result,
                        std::initializer_list<uint64_t> values) noexcept {
    if (recorderEnabled)
    {
      std::array<uint64_t, 12> facts{};
      std::copy_n(values.begin(), std::min(values.size(), facts.size()), facts.begin());
      KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::PQ_GUI_COORDINATOR,
                                     KODI::UTILS::FlightEvent::STATE, result,
                                     static_cast<uint16_t>(reason), facts);
    }
  };
  const auto* initial = m_pendingCompositionTarget ? &*m_pendingCompositionTarget : nullptr;
  emit(KODI::UTILS::FlightPqGuiReconcileReason::ENTRY,
       static_cast<uint16_t>(m_state),
       {invocation, diagnosticOpportunityIdentity, static_cast<uint64_t>(m_state),
        static_cast<uint64_t>(initial != nullptr),
        initial ? initial->view.identity.poolGeneration : 0,
        initial ? initial->view.identity.slot : 0,
        initial ? initial->view.identity.slotGeneration : 0,
        initial ? initial->view.identity.targetGeneration : 0,
        initial ? initial->executionContext.contextGeneration : 0,
        initial ? initial->producerCompletion.timelineValue : 0,
        initial ? initial->producerDependency.Token().timelineValue : 0,
        static_cast<uint64_t>(m_pendingPqSubmitted)});
  emit(KODI::UTILS::FlightPqGuiReconcileReason::ENTRY_EXECUTOR_STATE, 0,
       {invocation, diagnosticOpportunityIdentity,
        m_composition ? static_cast<uint64_t>(m_composition->Executor().State()) : 0,
        m_pqOutput ? static_cast<uint64_t>(m_pqOutput->Executor().State()) : 0,
        static_cast<uint64_t>(m_pqOutput && m_pqOutput->Publication().Current().has_value()),
        m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid(),
        m_pendingCompositionTarget && m_pendingCompositionTarget->lease.IsValid(),
        m_pendingCompositionTarget
            ? m_pendingCompositionTarget->view.identity.poolGeneration : 0,
        m_pendingCompositionTarget ? m_pendingCompositionTarget->view.identity.slot : 0,
        m_pendingCompositionTarget
            ? m_pendingCompositionTarget->view.identity.slotGeneration : 0,
        m_pendingCompositionTarget
            ? m_pendingCompositionTarget->view.identity.targetGeneration : 0,
        m_pendingCompositionTarget
            ? m_pendingCompositionTarget->executionContext.contextGeneration : 0});
  uint64_t entryFailure = 0;
  if (!m_pendingCompositionTarget)
    entryFailure = 1;
  else if (!m_pendingCompositionTarget->IsValid())
    entryFailure = 2;
  else if (!m_pqOutput)
    entryFailure = 3;
  else if (!m_composition)
    entryFailure = 4;
  else if (!m_input.videoFrame)
    entryFailure = 5;
  else if (!m_input.videoFrame->workTicket)
    entryFailure = 6;
  if (entryFailure != 0)
  {
    emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION,
         static_cast<uint16_t>(VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED),
         {invocation, diagnosticOpportunityIdentity, entryFailure,
          static_cast<uint64_t>(m_state),
          static_cast<uint64_t>(VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED),
          0, 0, 0, 0, 0, 0, 0});
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  const auto compositionBefore = m_composition->Executor().State();
  const bool producerAlreadySettled = HasCompletedProducerWithIdleExecutor(
      m_pendingCompositionTarget->lease, m_pendingCompositionTarget->producerCompletion);
  const auto compositionStatus = producerAlreadySettled
                                     ? VulkanCompositionFrameStatus::COMPLETE
                                     : m_composition->Executor().Reconcile();
  const auto compositionAfter = m_composition->Executor().State();
  const bool compositionPending = compositionStatus == VulkanCompositionFrameStatus::PENDING;
  emit(KODI::UTILS::FlightPqGuiReconcileReason::COMPOSITION_RECONCILE,
       static_cast<uint16_t>(compositionStatus),
       {invocation, diagnosticOpportunityIdentity, static_cast<uint64_t>(compositionBefore), 1,
        static_cast<uint64_t>(compositionStatus), static_cast<uint64_t>(compositionAfter),
        m_pendingCompositionTarget->producerCompletion.timelineValue,
        m_pendingCompositionTarget->producerDependency.Token().timelineValue,
        static_cast<uint64_t>(compositionBefore != compositionAfter),
        static_cast<uint64_t>(!compositionPending), static_cast<uint64_t>(compositionPending),
        compositionPending ? m_pendingCompositionTarget->producerDependency.Token().timelineValue
                           : 0});
  if (compositionStatus != VulkanCompositionFrameStatus::PENDING &&
      compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
  {
    emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION,
         static_cast<uint16_t>(VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED),
         {invocation, diagnosticOpportunityIdentity, 7,
          static_cast<uint64_t>(compositionStatus),
          static_cast<uint64_t>(m_state),
          m_pendingCompositionTarget->producerDependency.Token().timelineValue,
          0, 0, 0, 0, 0, 0});
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  const bool capacity = !m_pendingPqSubmitted && m_pqOutput->HasExecutionCapacity();
  const auto capacityBlocker = (m_pendingPqSubmitted || capacity)
                                   ? VulkanPqExecutionCapacityBlocker::NONE
                                   : m_pqOutput->AdmissionBlockerForDiagnostics(true);
  emit(KODI::UTILS::FlightPqGuiReconcileReason::EXECUTION_CAPACITY,
       static_cast<uint16_t>(capacityBlocker),
       {invocation, diagnosticOpportunityIdentity, static_cast<uint64_t>(m_pendingPqSubmitted),
        static_cast<uint64_t>(capacity), static_cast<uint64_t>(capacityBlocker),
        static_cast<uint64_t>(m_pqOutput->Executor().State()),
        static_cast<uint64_t>(m_pqOutput->Targets().HasFreeTarget()),
        static_cast<uint64_t>(m_pqOutput->Publication().Current().has_value()),
        static_cast<uint64_t>(m_pqOutput->Executor().HasOutputLease()),
        static_cast<uint64_t>(m_pqOutput->Executor().HasCompletedResult()),
        m_pqOutput->RuntimeGeneration(), m_pqOutput->CandidateIdentity().value});
  const auto* capacityPublication = m_pqOutput->Publication().Current()
                                       ? &*m_pqOutput->Publication().Current()
                                       : nullptr;
  const auto executorOutput = m_pqOutput->Executor().OutputHandle();
  emit(KODI::UTILS::FlightPqGuiReconcileReason::CAPACITY_LIFETIME_DETAILS, 0,
       {invocation, diagnosticOpportunityIdentity,
        static_cast<uint64_t>(capacityBlocker),
        capacityPublication ? capacityPublication->view.handle.poolGeneration : 0,
        capacityPublication ? capacityPublication->view.handle.slot : 0,
        capacityPublication ? capacityPublication->view.handle.slotGeneration : 0,
        capacityPublication ? capacityPublication->view.handle.targetGeneration : 0,
        capacityPublication ? capacityPublication->completion.timelineValue : 0,
        executorOutput.poolGeneration, executorOutput.slot, executorOutput.slotGeneration,
        m_pqOutput->Executor().CompletionToken().timelineValue});
  if (!m_pendingPqSubmitted && capacity)
  {
    const auto targetBoundTransform = BindOutputTransformToPendingComposition(
        m_input.outputTransform, *m_pendingCompositionTarget);
    if (!targetBoundTransform)
    {
      emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION, 0,
           {invocation, diagnosticOpportunityIdentity, 8, 0, 0,
            m_pendingCompositionTarget->producerDependency.Token().timelineValue,
            0, 0, 0, 0, 0, 0});
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "VULKAN-FRAME-COORDINATOR VIDEO_GUI_CHAIN result=FAILED "
          "reason=PQ_TRANSFORM_BINDING_REJECTED source={}:{}:{} ticket={} "
          "compositionTargetGeneration={} outputPolicyTargetGeneration={} "
          "contextMatch={} targetValid={} outputTransformGeneration={}",
          m_input.videoFrame->source.epoch, m_input.videoFrame->source.sequence,
          m_input.videoFrame->source.timelineGeneration,
          m_input.videoFrame->workTicket->identity.value,
          m_pendingCompositionTarget->view.identity.targetGeneration,
          m_input.outputTransform.inputTarget.targetGeneration,
          m_input.outputTransform.inputExecutionContext ==
              m_pendingCompositionTarget->executionContext,
          m_pendingCompositionTarget->IsValid(), m_input.outputTransformGeneration);
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    const auto pqExecutorBefore = m_pqOutput->Executor().State();
    const auto pqStatus = m_pqOutput->ExecutePendingComposition(
        *m_pendingCompositionTarget, *targetBoundTransform,
        m_input.outputTransformGeneration);
    emit(KODI::UTILS::FlightPqGuiReconcileReason::EXECUTE_PENDING_COMPOSITION,
         static_cast<uint16_t>(pqStatus),
         {invocation, diagnosticOpportunityIdentity,
          m_pendingCompositionTarget->view.identity.poolGeneration,
          m_pendingCompositionTarget->view.identity.slot,
          m_pendingCompositionTarget->view.identity.slotGeneration,
          m_pendingCompositionTarget->view.identity.targetGeneration,
          m_input.videoFrame->source.epoch, m_input.videoFrame->source.sequence,
          m_input.videoFrame->source.timelineGeneration,
          m_input.videoFrame->workTicket->identity.value,
          static_cast<uint64_t>(pqExecutorBefore),
          static_cast<uint64_t>(m_pqOutput->Executor().State())});
    if (pqStatus != VulkanRuntimePqOutputProgressStatus::SUBMITTED)
    {
      emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION,
           static_cast<uint16_t>(pqStatus),
           {invocation, diagnosticOpportunityIdentity, 9,
            static_cast<uint64_t>(pqExecutorBefore),
            static_cast<uint64_t>(m_pqOutput->Executor().State()),
            m_pendingCompositionTarget->producerDependency.Token().timelineValue,
            0, 0, 0, 0, 0, 0});
      return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    }
    m_pendingPqSubmitted = true;
  }
  if (!m_pendingPqSubmitted)
  {
    emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION,
         static_cast<uint16_t>(m_state),
         {invocation, diagnosticOpportunityIdentity,
          capacity ? 3U : 10U, static_cast<uint64_t>(capacity),
          static_cast<uint64_t>(capacity ? 1 : 0),
          capacity ? 0 : static_cast<uint64_t>(capacityBlocker),
          capacity ? 0 : m_pendingCompositionTarget->producerDependency.Token().timelineValue,
          static_cast<uint64_t>(compositionPending), 0, 0, 0, 0});
    return m_state;
  }

  // The coordinator already owns this submitted PQ transaction. Previously it could only
  // observe a publication produced by the broad runtime sweep, even on an exact GPU wake.
  // Settle the exact executor here. An older publication can occupy the mailbox while this
  // transaction executes; retain the completed successor until that capacity is released.
  if (OwnsSubmittedVideoPqOutput())
  {
    if (m_pqOutput->Executor().HasCompletedResult() && !m_pqOutput->HasPublicationCapacity())
      return m_state;
    const auto outputStatus = m_pqOutput->Reconcile();
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO, "VULKAN-FRAME-DISPATCH PQ_OUTPUT_RECONCILE status={} published={}",
        static_cast<int>(outputStatus), m_pqOutput->Publication().HasCurrent());
    // Preserve the existing containment/retry contract on a nonterminal or failed observation.
    // Neither an occupied mailbox nor failed GPU observation proves publication or retirement.
    if (outputStatus != VulkanRuntimePqOutputProgressStatus::COMPLETE)
      return m_state;
  }

  const auto* const output = m_pqOutput->Publication().Current()
                                 ? &*m_pqOutput->Publication().Current()
                                 : nullptr;
  auto& pending = *m_pendingCompositionTarget;
  uint64_t publicationFailure = !output ? 1 : 0;
  if (output && publicationFailure == 0 &&
      output->candidate != m_pqOutput->CandidateIdentity())
    publicationFailure = 2;
  if (output && publicationFailure == 0 &&
      output->runtimeGeneration != m_pqOutput->RuntimeGeneration())
    publicationFailure = 3;
  if (output && publicationFailure == 0 && output->executionContext != pending.executionContext)
    publicationFailure = 4;
  if (output && publicationFailure == 0 && output->source != pending.view.identity)
    publicationFailure = 5;
  if (output && publicationFailure == 0 && output->videoSourceIdentity != pending.videoSourceIdentity)
    publicationFailure = 6;
  if (output && publicationFailure == 0 && output->workTicket != pending.workTicket)
    publicationFailure = 7;
  emit(KODI::UTILS::FlightPqGuiReconcileReason::PUBLICATION_MATCH,
       static_cast<uint16_t>(publicationFailure),
       {invocation, diagnosticOpportunityIdentity, static_cast<uint64_t>(output != nullptr),
        publicationFailure, m_pqOutput->CandidateIdentity().value,
        output ? output->candidate.value : 0,
        m_pqOutput->RuntimeGeneration(), output ? output->runtimeGeneration : 0,
        pending.view.identity.targetGeneration,
        output && output->workTicket ? output->workTicket->identity.value : 0,
        output && output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
        output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0});
  emit(KODI::UTILS::FlightPqGuiReconcileReason::PUBLICATION_IDENTITY_DETAILS, 0,
       {invocation, diagnosticOpportunityIdentity,
        output ? output->view.handle.poolGeneration : 0,
        output ? output->view.handle.slot : 0,
        output ? output->view.handle.slotGeneration : 0,
        output ? output->view.handle.targetGeneration : 0,
        output && output->videoSourceIdentity
            ? output->videoSourceIdentity->timelineGeneration : 0,
        output ? output->runtimeGeneration : 0,
        output ? output->executionContext.contextGeneration : 0,
        output ? static_cast<uint64_t>(output->executionContext.backendType) : 0,
        output ? output->executionContext.physicalDevice.value : 0,
        output ? output->candidate.value : 0});
  emit(KODI::UTILS::FlightPqGuiReconcileReason::PUBLICATION_SOURCE_DETAILS, 0,
       {invocation, diagnosticOpportunityIdentity,
        output ? output->source.poolGeneration : 0,
        output ? output->source.slot : 0,
        output ? output->source.slotGeneration : 0,
        output ? output->source.targetGeneration : 0,
        output && output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
        output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
        output && output->videoSourceIdentity
            ? output->videoSourceIdentity->timelineGeneration : 0,
        output && output->workTicket ? output->workTicket->identity.authorityGeneration : 0,
        output && output->workTicket ? output->workTicket->identity.value : 0,
        output ? output->completion.timelineValue : 0});
  emit(KODI::UTILS::FlightPqGuiReconcileReason::PENDING_SOURCE_DETAILS, 0,
       {invocation, diagnosticOpportunityIdentity,
        pending.view.identity.poolGeneration, pending.view.identity.slot,
        pending.view.identity.slotGeneration, pending.view.identity.targetGeneration,
        pending.videoSourceIdentity ? pending.videoSourceIdentity->epoch : 0,
        pending.videoSourceIdentity ? pending.videoSourceIdentity->sequence : 0,
        pending.videoSourceIdentity ? pending.videoSourceIdentity->timelineGeneration : 0,
        pending.workTicket ? pending.workTicket->identity.authorityGeneration : 0,
        pending.workTicket ? pending.workTicket->identity.value : 0,
        pending.producerCompletion.timelineValue});
  if (publicationFailure != 0)
  {
    emit(KODI::UTILS::FlightPqGuiReconcileReason::WAITING_FOR_SUBMISSION, 0,
         {invocation, diagnosticOpportunityIdentity, 11, publicationFailure,
          static_cast<uint64_t>(compositionPending), 0, 0, 0, 0, 0, 0, 0});
    return m_state;
  }

  const auto readCountBefore = m_composition->Targets().DependentReadCount(pending.view.identity);
  const auto releaseStatus = pending.lease.ReleaseCompleted();
  const auto readCountAfter = m_composition->Targets().DependentReadCount(pending.view.identity);
  emit(KODI::UTILS::FlightPqGuiReconcileReason::SOURCE_RELEASE,
       static_cast<uint16_t>(releaseStatus),
       {invocation, diagnosticOpportunityIdentity, 1,
        static_cast<uint64_t>(releaseStatus), pending.view.identity.poolGeneration,
        pending.view.identity.slot, pending.view.identity.slotGeneration,
        pending.view.identity.targetGeneration,
        readCountBefore ? *readCountBefore : UINT64_MAX,
        readCountAfter ? *readCountAfter : UINT64_MAX,
        static_cast<uint64_t>(compositionPending ? VulkanCompositionTargetSlotState::PENDING
                                                 : VulkanCompositionTargetSlotState::COMPLETE),
        static_cast<uint64_t>(releaseStatus == VulkanCompositionTargetPoolStatus::ACQUIRED
                                  ? VulkanCompositionTargetSlotState::FREE
                                  : VulkanCompositionTargetSlotState::CONTAINED)});
  if (releaseStatus != VulkanCompositionTargetPoolStatus::ACQUIRED)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  const auto executorBeforeRearm = m_composition->Executor().State();
  const bool rearmed = producerAlreadySettled || m_composition->Executor().RearmForNextFrame();
  emit(KODI::UTILS::FlightPqGuiReconcileReason::EXECUTOR_REARM,
       static_cast<uint16_t>(rearmed),
       {invocation, diagnosticOpportunityIdentity, 1,
        static_cast<uint64_t>(executorBeforeRearm),
        static_cast<uint64_t>(m_composition->Executor().State()),
        static_cast<uint64_t>(rearmed), static_cast<uint64_t>(rearmed),
        static_cast<uint64_t>(!rearmed), 0, 0, 0, 0});
  if (!rearmed)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  const auto coordinatorBeforeTerminal = m_state;
  emit(KODI::UTILS::FlightPqGuiReconcileReason::TERMINAL, 1,
       {invocation, diagnosticOpportunityIdentity,
        pending.view.identity.poolGeneration, pending.view.identity.slot,
        pending.view.identity.slotGeneration, pending.view.identity.targetGeneration,
        output->view.handle.slot, output->view.handle.slotGeneration,
        static_cast<uint64_t>(releaseStatus), static_cast<uint64_t>(rearmed),
        static_cast<uint64_t>(coordinatorBeforeTerminal),
        static_cast<uint64_t>(VulkanRuntimeFrameCoordinatorStatus::COMPLETE)});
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

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::SubmitPendingSdr(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const auto* const entryTarget = m_pendingCompositionTarget
                                      ? &*m_pendingCompositionTarget
                                      : nullptr;
  bool outputTargetAvailable{};
  if (m_output)
  {
    for (std::size_t slot = 0; slot < m_output->Targets().TargetCount(); ++slot)
      outputTargetAvailable |=
          m_output->Targets().State(slot) == VulkanOutputTargetState::FREE;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::PENDING_COMPOSITION_HANDOFF),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(m_state),
         static_cast<uint64_t>(entryTarget != nullptr),
         entryTarget ? entryTarget->view.identity.poolGeneration : 0,
         entryTarget ? entryTarget->view.identity.slot : 0,
         entryTarget ? entryTarget->view.identity.slotGeneration : 0,
         entryTarget ? entryTarget->view.identity.targetGeneration : 0,
         entryTarget ? entryTarget->producerCompletion.timelineValue : 0,
         entryTarget ? entryTarget->producerDependency.Token().timelineValue : 0,
         static_cast<uint64_t>(outputTargetAvailable),
         static_cast<uint64_t>(m_pendingSdrSubmitted),
         static_cast<uint64_t>(m_output && m_output->Publication().Current().has_value())});
  const bool videoContinuation = IsExactPendingSdrVideo();
  if (!m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() || !m_output ||
      !m_composition || (!videoContinuation && m_input.compositionMode != VulkanCompositionMode::GUI_ONLY) ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-SDR-PENDING-COMPOSITION result=REJECTED reason=HANDOFF_STATE_INVALID "
        "coordinatorState={} pendingTargetPresent={} pendingTargetValid={} outputGraph={} "
        "compositionGraph={} mode={} encoding={}",
        static_cast<int>(m_state), m_pendingCompositionTarget.has_value(),
        m_pendingCompositionTarget && m_pendingCompositionTarget->IsValid(), m_output != nullptr,
        m_composition != nullptr, static_cast<int>(m_input.compositionMode),
        static_cast<int>(m_input.outputTransform.surfaceEncoding));
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (m_pendingSdrSubmitted)
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;
  auto& source = *m_pendingCompositionTarget;

  // Output executor ownership is separate from output-target capacity. A VIDEO_GUI
  // flight may already own the single SDR executor even with another free target.
  // Retain the exact GUI_ONLY composition/dependency instead of treating this as
  // an OUTPUT_FAILED transaction or issuing a second executor request.
  if (m_sdrOutputFlight ||
      m_output->Executor().State() != VulkanSdrOutputExecutorStatus::COMPLETE ||
      m_output->Executor().HasCompletedResult() || m_output->Executor().HasOutputLease())
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;

  // Output-target ownership remains an independent admission prerequisite. Keep the exact
  // completed-or-pending composition lease in the coordinator until a real target is available.
  if (!m_output->Targets().HasFreeTarget())
  {
    const auto pendingIdentity = source.view.identity;
    const auto* const publication = m_output->Publication().Current()
                                        ? &*m_output->Publication().Current()
                                        : nullptr;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
          KODI::UTILS::FlightEvent::REJECT, 1,
          static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::NO_TARGET_AVAILABLE),
          {diagnosticOpportunityIdentity,
           static_cast<uint64_t>(m_state),
           pendingIdentity.poolGeneration, pendingIdentity.slot,
           pendingIdentity.slotGeneration, pendingIdentity.targetGeneration,
           source.producerCompletion.timelineValue,
           source.producerDependency.Token().timelineValue,
           m_output->Targets().TargetCount(),
           static_cast<uint64_t>(publication != nullptr),
           publication ? publication->view.handle.slot : UINT64_MAX,
           publication ? publication->view.handle.slotGeneration : 0});
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-SDR-PENDING-COMPOSITION result=WAITING reason=NO_TARGET_AVAILABLE "
        "coordinatorState={} pendingCompositionTarget={}:{}:{}:{} producerToken={} "
        "dependencyToken={} outputTargetCount={} publicationCurrent={} "
        "publicationSlot={} publicationSlotGeneration={} publicationReaders={}",
        static_cast<int>(m_state), pendingIdentity.poolGeneration, pendingIdentity.slot,
        pendingIdentity.slotGeneration, pendingIdentity.targetGeneration,
        source.producerCompletion.timelineValue, source.producerDependency.Token().timelineValue,
        m_output->Targets().TargetCount(), publication != nullptr,
        publication ? publication->view.handle.slot : UINT64_MAX,
        publication ? publication->view.handle.slotGeneration : 0,
        m_output->Publication().ReaderCount());
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;
  }

  const auto boundTransform = BindOutputTransformToPendingComposition(m_input.outputTransform,
                                                                       source);
  if (!boundTransform)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-SDR-PENDING-COMPOSITION result=REJECTED "
        "reason=OUTPUT_TRANSFORM_BINDING_REJECTED producerToken={} target={}:{}:{}:{}",
        source.producerCompletion.timelineValue, source.view.identity.poolGeneration,
        source.view.identity.slot, source.view.identity.slotGeneration,
        source.view.identity.targetGeneration);
    return videoContinuation ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                             : VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_outputDescriptor = m_output->CreateDescriptorSet(
      source.view.imageView, source.view.layout, source.view.identity.targetGeneration);
  VulkanCompositionTargetReadLease readLease;
  const bool readReserved = m_outputDescriptor &&
      source.lease.ReserveDependentRead(source.producerDependency, readLease);
  if (!readReserved)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-SDR-PENDING-COMPOSITION result=REJECTED reason={} target={}:{}:{}:{} "
        "producerToken={} descriptorAvailable={}",
        m_outputDescriptor ? "DEPENDENT_READ_RESERVATION_FAILED" : "DESCRIPTOR_UNAVAILABLE",
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration,
        source.producerCompletion.timelineValue, m_outputDescriptor != nullptr);
    if (videoContinuation)
    {
      m_outputDescriptor.reset();
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    }
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::ADMIT, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::DEPENDENT_READ_RESERVED),
      {source.view.identity.poolGeneration, source.view.identity.slot,
       source.view.identity.slotGeneration, source.view.identity.targetGeneration,
       source.producerCompletion.timelineValue,
       source.producerDependency.Token().timelineValue,
       m_composition->Executor().PendingCompletionValue(),
       m_composition->ExecutionContext().contextGeneration,
       static_cast<uint64_t>(m_input.compositionMode), 0, 0, 0});
  VulkanSdrOutputRequest request{{}, source.view, source.signalEnvelope, *boundTransform,
                                 m_input.outputTransformGeneration,
                                 m_input.realizationGeneration,
                                 m_outputDescriptor->Set(), std::move(readLease),
                                 source.guiContentIdentity,
                                 source.videoSourceIdentity,
                                 source.workTicket,
                                 source.fieldOutputOperation};
  const auto outputStatus = m_output->Executor().Execute(std::move(request),
                                                         diagnosticOpportunityIdentity);
  if (outputStatus != VulkanSdrOutputExecutorStatus::SUCCESS)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-SDR-PENDING-COMPOSITION result=REJECTED reason=SDR_EXECUTOR status={} "
        "producerToken={} target={}:{}:{}:{}",
        static_cast<int>(outputStatus), source.producerCompletion.timelineValue,
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration);
    // A contained downstream issue may still reference both descriptors and the
    // producer target. Keep the exact video transaction for terminal drain.
    if (!videoContinuation ||
        m_output->Executor().State() != VulkanSdrOutputExecutorStatus::CONTAINED)
      m_outputDescriptor.reset();
    if (videoContinuation &&
        (outputStatus == VulkanSdrOutputExecutorStatus::OUTPUT_NOT_AVAILABLE ||
         outputStatus == VulkanSdrOutputExecutorStatus::COMMAND_BEGIN_FAILED) &&
        m_output->Executor().State() == VulkanSdrOutputExecutorStatus::COMPLETE &&
        !m_output->Executor().HasPendingSourceRead() && !m_output->Executor().HasOutputLease())
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_pendingSdrSubmitted = true;
  if (videoContinuation && KODI::UTILS::CAUSAL::Enabled())
  {
    const auto& producer = source.producerCompletion;
    const auto& consumer = m_output->Executor().CompletionToken();
    const auto handleValue = []<typename T>(T handle) -> uint64_t
    {
      if constexpr (std::is_pointer_v<T>)
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
      else
        return static_cast<uint64_t>(handle);
    };
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::GPU_DEPENDENCY_CHAIN,
        KODI::UTILS::FlightEvent::TRANSFER, 0,
        {KODI::UTILS::CurrentFlightApplicationIteration(), 0,
         producer.executionContext.physicalDevice.value, producer.executionContext.contextGeneration,
         producer.queue.family, producer.queue.index, handleValue(producer.semaphore),
         producer.timelineValue, producer.presentationGeneration, consumer.timelineValue,
         source.workTicket->runtimeOwnerIdentity, source.workTicket->runtimeGeneration});
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::SUBMITTED_WITH_PENDING_SOURCE),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(m_state),
         source.view.identity.poolGeneration, source.view.identity.slot,
         source.view.identity.slotGeneration, source.view.identity.targetGeneration,
         source.producerCompletion.timelineValue,
         source.producerDependency.Token().timelineValue,
         m_output->Executor().CompletionToken().timelineValue,
         static_cast<uint64_t>(m_composition->Executor().State()),
         static_cast<uint64_t>(m_output->Targets().TargetCount()),
         static_cast<uint64_t>(m_pendingSdrSubmitted)});
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "VULKAN-SDR-PENDING-COMPOSITION result=SUBMITTED mode={} "
      "producerToken={} dependentRead=true timelineWaitStage=FRAGMENT_SHADER "
      "outputToken={} sourceTarget={}:{}:{}:{} hostProducerState={}",
      videoContinuation ? "VIDEO_GUI" : "GUI_ONLY", source.producerCompletion.timelineValue,
      m_output->Executor().CompletionToken().timelineValue, source.view.identity.poolGeneration, source.view.identity.slot,
      source.view.identity.slotGeneration, source.view.identity.targetGeneration,
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ? "HOST_COMPLETE"
                                                                                  : "PENDING");
  return VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcilePendingVideoSdr(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!IsExactPendingSdrVideo() || m_sdrOutputFlight)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;

  const auto composition = m_composition->Executor().Reconcile();
  if (composition == VulkanCompositionFrameStatus::PENDING)
    return m_state;
  if (composition != VulkanCompositionFrameStatus::COMPLETE)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  if (m_pendingSdrSubmitted)
    return ReconcileOutput(diagnosticOpportunityIdentity);

  // No downstream issue was accepted. Recover the exact completed producer lease
  // and its original provenance, then use ordinary completed-source SDR admission.
  auto& pending = *m_pendingCompositionTarget;
  if (m_output->Executor().State() != VulkanSdrOutputExecutorStatus::COMPLETE ||
      m_output->Executor().HasPendingSourceRead() || m_output->Executor().HasOutputLease() ||
      m_output->Executor().HasCompletedResult() ||
      m_composition->Targets().State(pending.view.identity.slot) !=
          VulkanCompositionTargetSlotState::COMPLETE)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  m_compositionTarget.emplace(VulkanCompletedCompositionTarget{
      std::move(pending.lease), pending.view, pending.executionContext, pending.mode,
      pending.referenceWhiteIsSdr, pending.alphaPremultiplied, pending.signalEnvelope,
      pending.videoSourceIdentity, pending.workTicket, pending.producerCompletion,
      pending.producerDependency, pending.guiContentIdentity, pending.fieldOutputOperation,
      pending.videoPublicationKey, pending.qualifiedRpuRenderInputAttached});
  m_pendingCompositionTarget.reset();
  m_outputDescriptor.reset();
  return ReconcileComposition();
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcilePendingGuiOnlySdr(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // A published first candidate retains its own presentation and retirement
  // ownership, but must not intercept reconciliation of later ordinary SDR work.
  if (m_firstCandidateSdrObservationBinding &&
      !m_firstCandidateSdrPublishedBinding)
    return ObserveFirstCandidateGuiOnlySdr(*m_firstCandidateSdrObservationBinding,
                                           diagnosticOpportunityIdentity);
  if (!m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_output || !m_composition)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;

  // The dependent SDR command is submitted with the composition token as a GPU timeline wait.
  // Host reconciliation remains necessary for exact resource retirement, but is no longer an
  // admission prerequisite for that command.
  const auto compositionStatus = m_composition->Executor().Reconcile();
  if (compositionStatus != VulkanCompositionFrameStatus::PENDING &&
      compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-SDR-PENDING-GUI reconcile=FAILED reason=COMPOSITION_RECONCILE_TERMINAL "
        "coordinatorState={} compositionStatus={} compositionState={} "
        "compositionCompletion={} target={}:{}:{}:{} producerToken={} "
        "producerDependency={} sdrState={} sdrCompletion={} sdrHasLease={} "
        "publicationCurrent={} pendingSdrSubmitted={} targetGeneration={} "
        "executionContextGeneration={} outputTransformGeneration={} opportunity={}",
        static_cast<int>(m_state), static_cast<int>(compositionStatus),
        static_cast<int>(m_composition->Executor().State()),
        m_composition->Executor().PendingCompletionValue(),
        m_pendingCompositionTarget->view.identity.poolGeneration,
        m_pendingCompositionTarget->view.identity.slot,
        m_pendingCompositionTarget->view.identity.slotGeneration,
        m_pendingCompositionTarget->view.identity.targetGeneration,
        m_pendingCompositionTarget->producerCompletion.timelineValue,
        m_pendingCompositionTarget->producerDependency.Token().timelineValue,
        static_cast<int>(m_output->Executor().State()),
        m_output->Executor().CompletionToken().timelineValue, m_output->Executor().HasOutputLease(),
        m_output->Publication().Current().has_value(), m_pendingSdrSubmitted,
        m_pendingCompositionTarget->view.identity.targetGeneration,
        m_pendingCompositionTarget->executionContext.contextGeneration,
        m_input.outputTransformGeneration, diagnosticOpportunityIdentity);
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  if (!m_pendingSdrSubmitted)
  {
    const auto submitStatus = SubmitPendingSdr(diagnosticOpportunityIdentity);
    if (submitStatus != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      return m_state = submitStatus;
    if (!m_pendingSdrSubmitted)
      return m_state;
  }

  if (!m_retainedGuiOnlySdr)
  {
    const auto outputStatus = m_output->Executor().Reconcile(diagnosticOpportunityIdentity);
    if (outputStatus == VulkanSdrOutputExecutorStatus::PENDING)
      return m_state;
    if (outputStatus != VulkanSdrOutputExecutorStatus::COMPLETE ||
        compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
      return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    m_retainedGuiOnlySdr = m_output->Executor().TakeCompleted(diagnosticOpportunityIdentity);
  }

  const bool completedValid = m_retainedGuiOnlySdr && m_retainedGuiOnlySdr->IsValid() &&
                              !m_retainedGuiOnlySdr->videoSourceIdentity &&
                              m_retainedGuiOnlySdr->source ==
                                  m_pendingCompositionTarget->view.identity &&
                              m_retainedGuiOnlySdr->executionContext == m_output->ExecutionContext() &&
                              m_retainedGuiOnlySdr->outputTransformGeneration ==
                                  m_input.outputTransformGeneration &&
                              m_retainedGuiOnlySdr->realizationGeneration ==
                                  m_input.realizationGeneration;
  const bool publicationBefore = m_output->Publication().Current().has_value();
  const auto readersBefore = m_output->Publication().ReaderCount();
  const auto completedHandle = m_retainedGuiOnlySdr ? m_retainedGuiOnlySdr->view.handle
                                                   : VulkanOutputTargetHandle{};
  using PublishResult = VulkanCompletedSdrOutputPublication::PublishResult;
  const auto publicationResult = completedValid
      ? m_output->Publication().TryPublish(*m_retainedGuiOnlySdr)
      : PublishResult::INVALID_OUTPUT;
  const bool published = publicationResult == PublishResult::PUBLISHED;
  const bool publicationAttempted = completedValid;
  const auto* publicationAfter = m_output->Publication().Current()
                                     ? &*m_output->Publication().Current() : nullptr;
  if (KODI::UTILS::FlightRecorderIsEnabled() && published && publicationAfter)
  {
    const auto& output = *publicationAfter;
    const auto gui = output.guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        published ? KODI::UTILS::FlightEvent::TRANSFER : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(published),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputLifecycleReason::SDR_PUBLICATION),
        {output.completion.timelineValue, output.view.handle.poolGeneration,
         output.view.handle.slot, output.view.handle.slotGeneration,
         output.view.handle.targetGeneration, output.view.handle.imageGeneration,
         gui.target.poolGeneration, gui.target.slot, gui.target.slotGeneration,
         gui.target.targetGeneration, gui.contentGeneration, gui.navigationMutationIdentity});
    const auto& handle = output.view.handle;
    const uint16_t provenance = output.videoSourceIdentity
                                    ? 1
                                    : m_input.videoExpected ? 3 : 2;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::TRANSFER, provenance,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::VIDEO_SOURCE_BINDING),
        {handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         handle.imageGeneration,
         output.videoSourceIdentity ? output.videoSourceIdentity->epoch : 0,
         output.videoSourceIdentity ? output.videoSourceIdentity->sequence : 0,
         output.videoSourceIdentity ? output.videoSourceIdentity->timelineGeneration : 0,
         0, 0, 0, handle.executionContext.contextGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::STATE, provenance,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::OUTPUT_TRANSACTION_CONTEXT),
        {m_diagnosticTransactionIdentity, diagnosticOpportunityIdentity,
         handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         handle.imageGeneration, static_cast<uint64_t>(m_input.videoExpected),
         static_cast<uint64_t>(m_lastCompositionDecision),
         static_cast<uint64_t>(m_input.compositionMode), output.completion.timelineValue,
         gui.contentGeneration});
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        published ? KODI::UTILS::FlightEvent::TRANSFER : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(published),
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::OUTPUT_PUBLICATION),
        {diagnosticOpportunityIdentity, m_output->Executor().CompletionToken().timelineValue,
         completedHandle.poolGeneration, completedHandle.slot,
         completedHandle.slotGeneration, completedHandle.targetGeneration,
         static_cast<uint64_t>(publicationBefore),
         static_cast<uint64_t>(publicationAttempted),
         static_cast<uint64_t>(publicationAfter != nullptr),
         publicationAfter ? publicationAfter->outputTransformGeneration : 0,
         static_cast<uint64_t>(completedValid),
         (static_cast<uint64_t>(published) << 32U) | readersBefore});
  // Occupancy is backpressure even without a live reader. The publication can still be
  // current while its exact native presentation or retirement is being resolved.
  // Keep the completed successor and its original lease; retry after the owner retires A.
  if (publicationResult == PublishResult::OCCUPIED && publicationBefore)
    return m_state;
  if (!published)
  {
    if (m_retainedGuiOnlySdr && m_retainedGuiOnlySdr->lease.IsValid())
    {
      if (m_retainedGuiOnlySdr->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
        return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    }
    m_retainedGuiOnlySdr.reset();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_retainedGuiOnlySdr.reset(); // The publication now owns the one original lease.

  if (m_pendingCompositionTarget->lease.ReleaseCompleted() !=
      VulkanCompositionTargetPoolStatus::ACQUIRED)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  const auto retiredTarget = m_pendingCompositionTarget->view.identity;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::TRANSFER, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::SOURCE_TARGET_RETIRED),
      {retiredTarget.poolGeneration, retiredTarget.slot, retiredTarget.slotGeneration,
       retiredTarget.targetGeneration,
       m_pendingCompositionTarget->producerCompletion.timelineValue,
       m_output->Executor().CompletionToken().timelineValue,
       m_composition->ExecutionContext().contextGeneration, 0, 0, 0, 0, 0});
  if (!m_composition->Executor().RearmForNextFrame())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-SDR-PENDING-COMPOSITION result=RETIRED producerToken={} dependentReadReleased=true "
      "outputPublished=true target={}:{}:{}:{}",
      m_pendingCompositionTarget->producerCompletion.timelineValue,
      m_pendingCompositionTarget->view.identity.poolGeneration,
      m_pendingCompositionTarget->view.identity.slot,
      m_pendingCompositionTarget->view.identity.slotGeneration,
      m_pendingCompositionTarget->view.identity.targetGeneration);
  m_pendingCompositionTarget.reset();
  m_compositionDescriptor.reset();
  m_outputDescriptor.reset();
  m_pendingSdrSubmitted = false;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (!ActivatePendingVideoGraph())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::SubmitPendingGuiOnlyPq(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() || !m_pqOutput ||
      !m_composition || m_input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      m_pendingCompositionTarget->videoSourceIdentity ||
      m_pendingCompositionTarget->workTicket)
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  if (m_pendingGuiOnlyPqSubmitted)
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;
  if (!m_pqOutput->CanAcceptComposition())
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;

  auto& source = *m_pendingCompositionTarget;
  const auto boundTransform = BindOutputTransformToPendingComposition(m_input.outputTransform,
                                                                      source);
  if (!boundTransform)
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  const auto result = m_pqOutput->ExecutePendingGuiOnlyComposition(
      source, *boundTransform, m_input.outputTransformGeneration,
      diagnosticOpportunityIdentity);
  if (result != VulkanRuntimePqOutputProgressStatus::SUBMITTED)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-PQ-PENDING-GUI result=REJECTED reason=PQ_EXECUTOR status={} detail={} "
        "producerToken={} target={}:{}:{}:{}",
        static_cast<int>(result), m_pqOutput->LastPendingCompositionRejection(),
        source.producerCompletion.timelineValue, source.view.identity.poolGeneration,
        source.view.identity.slot, source.view.identity.slotGeneration,
        source.view.identity.targetGeneration);
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_pendingGuiOnlyPqSubmitted = true;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::SUBMIT, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::OUTPUT_SUBMITTED),
        {diagnosticOpportunityIdentity, source.view.identity.poolGeneration,
         source.view.identity.slot, source.view.identity.slotGeneration,
         source.view.identity.targetGeneration, source.producerCompletion.timelineValue,
         source.producerDependency.Token().timelineValue,
         m_pqOutput->Executor().CompletionToken().timelineValue,
         m_pqOutput->Executor().CommandRecordingInstance(),
         static_cast<uint64_t>(m_composition->Executor().State()), 1, 0});
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-PQ-PENDING-GUI result=SUBMITTED producerToken={} outputToken={} "
      "dependentRead=true timelineWaitStage=FRAGMENT_SHADER hostProducerState={}",
      source.producerCompletion.timelineValue,
      m_pqOutput->Executor().CompletionToken().timelineValue,
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ? "HOST_COMPLETE"
                                                                                  : "PENDING");
  return VulkanRuntimeFrameCoordinatorStatus::PENDING;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcilePendingGuiOnlyPq(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  if (!m_pendingCompositionTarget || !m_pendingCompositionTarget->IsValid() || !m_pqOutput ||
      !m_composition || m_input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      m_pendingCompositionTarget->videoSourceIdentity ||
      m_pendingCompositionTarget->workTicket)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;

  const auto compositionStatus = m_composition->Executor().Reconcile();
  if (compositionStatus != VulkanCompositionFrameStatus::PENDING &&
      compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (compositionStatus == VulkanCompositionFrameStatus::COMPLETE &&
      KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::COMPLETE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::HOST_COMPOSITION_COMPLETE),
        {diagnosticOpportunityIdentity, m_pendingCompositionTarget->view.identity.poolGeneration,
         m_pendingCompositionTarget->view.identity.slot,
         m_pendingCompositionTarget->view.identity.slotGeneration,
         m_pendingCompositionTarget->view.identity.targetGeneration,
         m_pendingCompositionTarget->producerCompletion.timelineValue,
         m_pendingCompositionTarget->producerDependency.Token().timelineValue,
         m_composition->ExecutionContext().contextGeneration,
         static_cast<uint64_t>(compositionStatus), 0, 0, 0});

  if (!m_pendingGuiOnlyPqSubmitted)
  {
    const auto submitStatus = SubmitPendingGuiOnlyPq(diagnosticOpportunityIdentity);
    if (submitStatus != VulkanRuntimeFrameCoordinatorStatus::PENDING)
      return m_state = submitStatus;
    if (!m_pendingGuiOnlyPqSubmitted)
      return m_state;
  }

  // Reconcile the PQ executor until it publishes. Once published, do not call its one-shot
  // completed-result transfer again while waiting for composition's host-side retirement
  // observation; the publication itself is the executor's authoritative completed result.
  const bool dependentReadBefore = m_pqOutput->Executor().HasPendingSourceRead();
  const bool alreadyPublished = m_pqOutput->Publication().HasCurrent();
  const auto outputStatus = alreadyPublished
                                ? VulkanRuntimePqOutputProgressStatus::COMPLETE
                                : m_pqOutput->Reconcile();
  if (dependentReadBefore && !m_pqOutput->Executor().HasPendingSourceRead() &&
      KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::DEPENDENT_READ_RELEASED),
        {diagnosticOpportunityIdentity, m_pendingCompositionTarget->view.identity.poolGeneration,
         m_pendingCompositionTarget->view.identity.slot,
         m_pendingCompositionTarget->view.identity.slotGeneration,
         m_pendingCompositionTarget->view.identity.targetGeneration,
         m_pendingCompositionTarget->producerCompletion.timelineValue,
         m_pqOutput->Executor().CompletionToken().timelineValue,
         m_composition->ExecutionContext().contextGeneration,
         static_cast<uint64_t>(m_composition->Executor().State()), 1, 0, 0});
  if (outputStatus == VulkanRuntimePqOutputProgressStatus::PENDING)
    return m_state;
  if (outputStatus != VulkanRuntimePqOutputProgressStatus::COMPLETE)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-PQ-PENDING-GUI reconcile=FAILED reason=PQ_OUTPUT_RECONCILE_TERMINAL "
        "coordinatorState={} outputStatus={} compositionStatus={} "
        "compositionState={} compositionCompletion={} pqState={} pqCompletion={} "
        "pqHasLease={} publicationCurrent={} target={}:{}:{}:{} producerToken={} "
        "producerDependency={} targetGeneration={} executionContextGeneration={} "
        "outputTransformGeneration={} opportunity={}",
        static_cast<int>(m_state), static_cast<int>(outputStatus),
        static_cast<int>(compositionStatus), static_cast<int>(m_composition->Executor().State()),
        m_composition->Executor().PendingCompletionValue(),
        static_cast<int>(m_pqOutput->Executor().State()),
        m_pqOutput->Executor().CompletionToken().timelineValue,
        m_pqOutput->Executor().HasOutputLease(), m_pqOutput->Publication().HasCurrent(),
        m_pendingCompositionTarget->view.identity.poolGeneration,
        m_pendingCompositionTarget->view.identity.slot,
        m_pendingCompositionTarget->view.identity.slotGeneration,
        m_pendingCompositionTarget->view.identity.targetGeneration,
        m_pendingCompositionTarget->producerCompletion.timelineValue,
        m_pendingCompositionTarget->producerDependency.Token().timelineValue,
        m_pendingCompositionTarget->view.identity.targetGeneration,
        m_pendingCompositionTarget->executionContext.contextGeneration,
        m_input.outputTransformGeneration, diagnosticOpportunityIdentity);
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (compositionStatus != VulkanCompositionFrameStatus::COMPLETE)
    return m_state;

  const auto& published = m_pqOutput->Publication().Current();
  const bool publicationMatches = published && published->IsValid() &&
      !published->videoSourceIdentity && !published->workTicket &&
      published->candidate == m_pqOutput->CandidateIdentity() &&
      published->runtimeGeneration == m_pqOutput->RuntimeGeneration() &&
      published->executionContext == m_pendingCompositionTarget->executionContext &&
      published->source == m_pendingCompositionTarget->view.identity;
  if (!publicationMatches)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::OUTPUT_PUBLISHED),
        {diagnosticOpportunityIdentity, published->source.poolGeneration,
         published->source.slot, published->source.slotGeneration,
         published->source.targetGeneration, published->completion.timelineValue,
         published->candidate.value, published->runtimeGeneration,
         published->executionContext.contextGeneration, 0, 0, 0});

  const auto target = m_pendingCompositionTarget->view.identity;
  const auto producerToken = m_pendingCompositionTarget->producerCompletion.timelineValue;
  if (m_pendingCompositionTarget->lease.ReleaseCompleted() !=
      VulkanCompositionTargetPoolStatus::ACQUIRED)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (!m_composition->Executor().RearmForNextFrame())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  m_pendingCompositionTarget.reset();
  m_pendingGuiOnlyPqSubmitted = false;
  m_compositionDescriptor.reset();
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                            "VULKAN-PQ-PENDING-GUI result=RETIRED producerToken={} outputToken={} "
                            "dependentReadReleased=true published=true target={}:{}:{}:{}",
                            producerToken, published->completion.timelineValue,
                            target.poolGeneration, target.slot, target.slotGeneration,
                            target.targetGeneration);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::RETIRE, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::TARGET_RETIRED),
        {diagnosticOpportunityIdentity, target.poolGeneration, target.slot,
         target.slotGeneration, target.targetGeneration, producerToken,
         published->completion.timelineValue, m_composition->ExecutionContext().contextGeneration,
         static_cast<uint64_t>(m_composition->Executor().State()), 1, 0, 0});
  if (!ActivatePendingVideoGraph())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  return m_state;
}

bool VulkanRuntimeFrameCoordinator::HasValidPendingTransaction() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE &&
      !m_sdrOutputFlight)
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
  if (video.RuntimeGeneration() != runtimeGeneration)
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            "RUNTIME_GENERATION_MISMATCH"};
  if (m_video || m_pendingVideo || !m_composition || !m_gui)
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            m_video || m_pendingVideo ? "VIDEO_GRAPH_ALREADY_ATTACHED" : "COMPOSITION_MISSING"};
  const auto context = m_composition->ExecutionContext();
  if (!SameContext(context, video.ExecutionContext()) ||
      !SameContext(context, m_gui->ExecutionContext()) ||
      (m_output && !SameContext(context, m_output->ExecutionContext())) ||
      (m_pqOutput && !SameContext(context, m_pqOutput->ExecutionContext())))
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED, "EXECUTION_CONTEXT_MISMATCH"};
  const auto attachmentPending = video.SetAttachmentPending();
  if (attachmentPending != VulkanRuntimeVideoGraph::AttachmentPendingStatus::PENDING)
    return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
            attachmentPending == VulkanRuntimeVideoGraph::AttachmentPendingStatus::BUSY
                ? "GRAPH_OPERATION_BUSY"
                : "GRAPH_NOT_PRISTINE_FOR_ATTACHMENT"};

  const bool transactionIdle =
      m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      !m_preparedVideoGui &&
      m_composition->Executor().State() != VulkanCompositionFrameStatus::PENDING &&
      m_composition->Executor().State() != VulkanCompositionFrameStatus::COMPLETE &&
      m_composition->PreparationExecutor().State() != VulkanCompositionFrameStatus::PENDING &&
      m_composition->PreparationExecutor().State() != VulkanCompositionFrameStatus::COMPLETE &&
      !m_composition->PreparationExecutor().HasCompletedResult() &&
      !m_composition->PreparationExecutor().HasOutputLease() &&
      !m_compositionTarget &&
      !m_pendingCompositionTarget &&
      (!m_output ||
       (m_output->Executor().State() != VulkanSdrOutputExecutorStatus::PENDING &&
        !m_output->Executor().HasCompletedResult() && !m_output->Executor().HasOutputLease()));
  if (transactionIdle)
  {
    if (!m_composition->Executor().BindVideoProvider(video))
    {
      static_cast<void>(video.CancelPendingAttachment());
      return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
              "IMMEDIATE_PROVIDER_BIND_FAILED"};
    }
    if (!m_composition->PreparationExecutor().BindVideoProvider(video))
    {
      static_cast<void>(m_composition->Executor().UnbindVideoProvider(video));
      static_cast<void>(video.CancelPendingAttachment());
      return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
              "IMMEDIATE_PREPARATION_PROVIDER_BIND_FAILED"};
    }
    if (!video.ActivateAttachment())
    {
      static_cast<void>(m_composition->PreparationExecutor().UnbindVideoProvider(video));
      static_cast<void>(m_composition->Executor().UnbindVideoProvider(video));
      static_cast<void>(video.CancelPendingAttachment());
      return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
              "IMMEDIATE_ATTACHMENT_ACTIVATION_FAILED"};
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
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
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
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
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
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGWARNING, "VULKAN-VIDEO-ATTACH state=CANCELLED reason=STALE_EXECUTION_IDENTITY");
    return true;
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || m_sdrOutputFlight ||
      m_preparedVideoGui ||
      m_composition->PreparationExecutor().State() == VulkanCompositionFrameStatus::PENDING ||
      m_composition->PreparationExecutor().State() == VulkanCompositionFrameStatus::COMPLETE ||
      m_composition->PreparationExecutor().HasGuiLease() ||
      m_composition->PreparationExecutor().HasVideoLease() ||
      m_composition->PreparationExecutor().HasOutputLease() ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::PENDING ||
      m_composition->Executor().State() == VulkanCompositionFrameStatus::COMPLETE ||
      m_composition->Executor().HasGuiLease() || m_composition->Executor().HasOutputLease() ||
      m_composition->Executor().HasVideoLease())
    return false;

  if (!m_composition->Executor().BindVideoProvider(*video))
    return false;
  if (!m_composition->PreparationExecutor().BindVideoProvider(*video))
  {
    static_cast<void>(m_composition->Executor().UnbindVideoProvider(*video));
    return false;
  }
  if (!video->ActivateAttachment())
  {
    static_cast<void>(m_composition->PreparationExecutor().UnbindVideoProvider(*video));
    static_cast<void>(m_composition->Executor().UnbindVideoProvider(*video));
    return false;
  }
  m_video = video;
  m_pendingVideo = nullptr;
  m_pendingVideoExecutionContext = {};
  m_pendingVideoRuntimeGeneration = 0;
  m_pendingVideoRuntimeGeneration = 0;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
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
      : m_preparedVideoGui                          ? 14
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
      : m_composition->PreparationExecutor().State() == VulkanCompositionFrameStatus::PENDING
          ? 15
      : m_composition->PreparationExecutor().State() == VulkanCompositionFrameStatus::COMPLETE
          ? 16
      : m_composition->PreparationExecutor().HasCompletedResult() ? 17
      : m_composition->PreparationExecutor().HasGuiLease()         ? 18
      : m_composition->PreparationExecutor().HasVideoLease()       ? 19
      : m_composition->PreparationExecutor().HasOutputLease()      ? 20
                                                   : -1;
}

bool VulkanRuntimeFrameCoordinator::DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept
{
  const auto blocker = VideoGraphDetachBlockerForDiagnostics(video);
  if (blocker >= 0)
  {
    if (m_lastVideoDetachBlocker != blocker)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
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

  // The graph is destroyed by VulkanRuntimeBundle only after this call. Remove
  // the executor's actionable provider reference first; a failed unbind leaves
  // m_video and the graph ownership intact for a later owner-thread retry.
  if (!m_composition->PreparationExecutor().UnbindVideoProvider(video))
    return false;
  if (!m_composition->Executor().UnbindVideoProvider(video))
  {
    // Under the coordinator's owner-thread contract the idle checks above make
    // this rollback exceptional, but retain the graph binding if the second
    // exact unbind refuses so the runtime owner can safely retry retirement.
    static_cast<void>(m_composition->PreparationExecutor().BindVideoProvider(video));
    return false;
  }

  m_video = nullptr;
  m_lastVideoDetachBlocker = -1;
  m_input.videoExpected = false;
  m_input.videoFrame.reset();
  m_input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  return true;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileRevokedCandidate(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // Already-submitted consumers still own their exact producer dependencies.
  if (m_pendingPqSubmitted || m_pendingGuiOnlyPqSubmitted || m_pendingSdrSubmitted)
    return Reconcile(diagnosticOpportunityIdentity);
  if (m_sdrOutputFlight)
  {
    const auto outputStatus = ReconcileOutput(diagnosticOpportunityIdentity);
    if (outputStatus == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED)
      return outputStatus;
  }

  // A failed VIDEO_GUI/PQ transaction can still own a submitted composition producer even
  // though the coordinator has become terminal. The pending target lease was transferred out
  // of the composition executor before the PQ consumer was rejected, so ordinary Reconcile()
  // returns the terminal coordinator state without polling that producer command. During drain,
  // consume only this exact producer submission when no downstream PQ consumer was accepted.
  const bool failedCoordinator =
      m_state == VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED ||
      m_state == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  const bool failedUnsubmittedSdr =
      failedCoordinator && !m_pendingSdrSubmitted && IsExactPendingSdrVideo() &&
      m_output->Executor().State() == VulkanSdrOutputExecutorStatus::COMPLETE &&
      !m_output->Executor().HasPendingSourceRead() && !m_output->Executor().HasOutputLease() &&
      !m_output->Executor().HasCompletedResult();
  const bool failedUnsubmittedVideoComposition =
      failedUnsubmittedSdr || (failedCoordinator && !m_sdrOutputFlight && m_pendingCompositionTarget &&
      m_pendingCompositionTarget->IsValid() && IsVideoCompositionMode(m_input.compositionMode) &&
      m_input.videoFrame && m_input.videoFrame->workTicket && m_pqOutput && m_composition &&
      m_pendingCompositionTarget->videoSourceIdentity ==
          std::optional{m_input.videoFrame->source} &&
      m_pendingCompositionTarget->workTicket == m_input.videoFrame->workTicket &&
      m_pendingCompositionTarget->executionContext == m_composition->ExecutionContext() &&
      m_pqOutput->ExecutionContext() == m_pendingCompositionTarget->executionContext &&
      m_pqOutput->Executor().State() != VulkanPqOutputExecutorStatus::PENDING &&
      m_pqOutput->Executor().State() != VulkanPqOutputExecutorStatus::CONTAINED &&
      !m_pqOutput->Executor().HasPendingSourceRead() &&
      !m_pqOutput->Executor().HasOutputLease() &&
      !m_pqOutput->Executor().HasCompletedResult());
  const auto compositionState = m_composition
                                    ? m_composition->Executor().State()
                                    : VulkanCompositionFrameStatus::INVALID_STATE;
  const bool producerAlreadySettled =
      m_pendingCompositionTarget && m_pqOutput && IsVideoCompositionMode(m_input.compositionMode) &&
      m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      HasCompletedProducerWithIdleExecutor(m_pendingCompositionTarget->lease,
                                           m_pendingCompositionTarget->producerCompletion);
  const bool exactCompositionSubmission =
      failedUnsubmittedVideoComposition &&
      (producerAlreadySettled || compositionState == VulkanCompositionFrameStatus::COMPLETE ||
       (compositionState == VulkanCompositionFrameStatus::PENDING &&
        m_composition->Executor().HasPendingCompletionToken() &&
        m_composition->Executor().PendingCompletionValue() ==
            m_pendingCompositionTarget->producerCompletion.timelineValue));

  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      !exactCompositionSubmission)
    return m_state;
  if (!m_pendingCompositionTarget)
    return ReconcileComposition(false);

  // The transferred producer lease has no submitted downstream consumer.
  // Keep it until the executor observes completion and the pool accepts release.
  auto& executor = m_composition->Executor();
  const auto status = producerAlreadySettled ? VulkanCompositionFrameStatus::COMPLETE
                                            : executor.Reconcile();
  if (status == VulkanCompositionFrameStatus::PENDING)
    return m_state;
  if (status != VulkanCompositionFrameStatus::COMPLETE)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (producerAlreadySettled &&
      m_composition->Targets().State(m_pendingCompositionTarget->view.identity.slot) ==
          VulkanCompositionTargetSlotState::PENDING &&
      m_composition->Targets().Poll() == VulkanCompositionTargetPoolStatus::CONTAINED)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  const auto targetIdentity = m_pendingCompositionTarget->view.identity;
  const auto completionValue = m_pendingCompositionTarget->producerCompletion.timelineValue;
  const auto source = m_pendingCompositionTarget->videoSourceIdentity;
  const auto ticket = m_pendingCompositionTarget->workTicket;
  if (m_pendingCompositionTarget->lease.ReleaseCompleted() !=
      VulkanCompositionTargetPoolStatus::ACQUIRED)
    return m_state;
  m_pendingCompositionTarget.reset();
  if (!producerAlreadySettled && !executor.RearmForNextFrame())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  ResetTransient();
  if (exactCompositionSubmission)
  {
    // Keep the coordinator failure latched. The owner is quiescing, and turning this failed
    // transaction into COMPLETE would make the drain path eligible to admit the same unconsumed
    // source again on its next pass.
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FAILED-COMPOSITION-DRAIN result=RETIRED reason=NO_DOWNSTREAM_SUBMISSION "
        "coordinatorState={} source={}:{}:{} ticket={} target={}:{}:{}:{} completion={}",
        static_cast<int>(m_state), source ? source->epoch : 0, source ? source->sequence : 0,
        source ? source->timelineGeneration : 0, ticket ? ticket->identity.value : 0,
        targetIdentity.poolGeneration, targetIdentity.slot, targetIdentity.slotGeneration,
        targetIdentity.targetGeneration, completionValue);
    return m_state;
  }
  return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileComposition(
    bool allowOutputSubmission) noexcept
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
      IsVideoCompositionMode(m_input.compositionMode) && m_input.videoFrame
          ? std::optional{m_input.videoFrame->source}
          : std::nullopt;
  if (m_compositionTarget->videoSourceIdentity != expectedVideoSource)
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  const bool videoGui = IsVideoCompositionMode(m_input.compositionMode);
  const bool hasFreeOutputTarget = m_output && m_output->Targets().HasFreeTarget();
  const char* outputAction = (!allowOutputSubmission || !m_output)              ? "RETURN_COMPOSITION_COMPLETE"
                             : !hasFreeOutputTarget ? "RETURN_PENDING_NO_OUTPUT_TARGET"
                                                    : "OUTPUT_EXECUTE";
  if (videoGui)
  {
    const auto& target = m_compositionTarget->view;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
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
  if (!allowOutputSubmission || !m_output)
  {
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    return m_state;
  }
  if (!hasFreeOutputTarget || m_sdrOutputFlight ||
      m_output->Executor().State() != VulkanSdrOutputExecutorStatus::COMPLETE ||
      m_output->Executor().HasCompletedResult() || m_output->Executor().HasOutputLease())
  {
    // Keep this exact completed composition/lease until the single SDR output
    // executor returns to its admitted state; never treat busy as failure.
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
                                 m_outputDescriptor->Set(), {},
                                 m_compositionTarget->guiContentIdentity,
                                 m_compositionTarget->videoSourceIdentity,
                                 m_compositionTarget->workTicket,
                                 m_compositionTarget->fieldOutputOperation};
  const auto outputResult = m_output->Executor().Execute(std::move(request));
  if (videoGui)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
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
  if (m_sdrOutputFlight)
  {
    // This cannot happen after the executor's single-in-flight admission gate.
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  SdrOutputFlight flight;
  flight.input = m_input;
  flight.videoSource = m_compositionTarget->videoSourceIdentity;
  flight.compositionTargetGeneration = view.identity.targetGeneration;
  flight.descriptor = std::move(m_outputDescriptor);
  flight.diagnosticTransactionIdentity = m_diagnosticTransactionIdentity;
  flight.compositionDecision = m_lastCompositionDecision;
  m_sdrOutputFlight.emplace(std::move(flight));
  if (!m_composition->Executor().RearmForNextFrame())
  {
    // Preserve the output flight and its descriptor for fail-closed drain.
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  // Composition is independently reusable; SDR output still owns its GPU
  // read and transaction descriptor until publication or exact cancellation.
  ResetTransient();
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileOutput(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  const auto* flight = m_sdrOutputFlight ? &*m_sdrOutputFlight : nullptr;
  const bool pendingVideo = !flight && m_pendingSdrSubmitted && IsExactPendingSdrVideo();
  const auto& outputInput = flight ? flight->input : m_input;
  const auto outputSource = flight ? flight->videoSource
                           : pendingVideo ? m_pendingCompositionTarget->videoSourceIdentity
                           : m_compositionTarget ? m_compositionTarget->videoSourceIdentity
                                                 : std::optional<VideoPictureIdentity>{};
  const uint64_t outputCompositionGeneration =
      flight ? flight->compositionTargetGeneration
      : pendingVideo ? m_pendingCompositionTarget->view.identity.targetGeneration
      : m_compositionTarget ? m_compositionTarget->view.identity.targetGeneration : 0;
  const uint64_t outputTransactionIdentity =
      flight ? flight->diagnosticTransactionIdentity : m_diagnosticTransactionIdentity;
  const int outputCompositionDecision =
      flight ? flight->compositionDecision : m_lastCompositionDecision;
  const auto status = m_output->Executor().Reconcile(diagnosticOpportunityIdentity);
  if (IsVideoCompositionMode(outputInput.compositionMode))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-FRAME-COORDINATOR OUTPUT_TRANSITION phase=OUTPUT_RECONCILE "
        "sourceEpoch={} sourceSequence={} sourceTimelineGeneration={} "
        "result={} outputExecutorState={} outputLeaseValid={} completedAvailable={} "
        "publicationCurrent={} chosenAction={}",
        outputInput.videoFrame ? outputInput.videoFrame->source.epoch : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.sequence : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.timelineGeneration : 0,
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
        outputCompositionGeneration,
        publicationGeneration, (flight != nullptr || m_compositionTarget.has_value()), m_state);
    if (!flight && !pendingVideo)
      ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  // The previously published SDR frame may still own the mailbox (and may
  // have an active presentation reader). This is ordinary backpressure, not a
  // terminal failure. Leave the new completed target and its move-only lease
  // in the output executor until the old publication has legally retired.
  // Reconcile() on COMPLETE is idempotent; no GPU work or new output is issued.
  if (m_output->Publication().Current() || m_output->Publication().ReaderCount() != 0)
    return m_state;

  auto completed = m_output->Executor().TakeCompleted(diagnosticOpportunityIdentity);
  const auto expectedVideoSource =
      IsVideoCompositionMode(outputInput.compositionMode) && outputInput.videoFrame
          ? std::optional{outputInput.videoFrame->source}
          : std::nullopt;
  const auto expectedWorkTicket =
      IsVideoCompositionMode(outputInput.compositionMode) && outputInput.videoFrame
          ? outputInput.videoFrame->workTicket
          : std::nullopt;
  const auto expectedFieldOperation =
      IsVideoCompositionMode(outputInput.compositionMode) && outputInput.videoFrame
          ? outputInput.videoFrame->fieldOperation
          : std::nullopt;
  const bool compositionSourceMatches = completed && outputSource == expectedVideoSource &&
                                        completed->videoSourceIdentity == expectedVideoSource &&
                                        completed->workTicket == expectedWorkTicket &&
                                        completed->fieldOutputOperation == expectedFieldOperation;
  if (completed && compositionSourceMatches)
  {
    completed->videoSourceIdentity = outputSource;
    completed->workTicket = expectedWorkTicket;
    completed->fieldOutputOperation = expectedFieldOperation;
  }
  const bool exactPendingOutput = !pendingVideo ||
      (completed && completed->source == m_pendingCompositionTarget->view.identity &&
       completed->executionContext == m_pendingCompositionTarget->executionContext &&
       completed->outputTransformGeneration == outputInput.outputTransformGeneration &&
       completed->realizationGeneration == outputInput.realizationGeneration &&
       !m_output->Executor().HasPendingSourceRead());
  const bool completedValid = completed && completed->IsValid() && compositionSourceMatches &&
                              exactPendingOutput;
  if (pendingVideo)
  {
    // Neither the upstream command nor the dependent read may be inferred complete.
    // ReconcilePendingVideoSdr has reconciled the producer, and the SDR executor
    // has now reconciled and released its accepted consumer read.
    if (!completedValid || m_composition->Executor().State() != VulkanCompositionFrameStatus::COMPLETE ||
        m_pendingCompositionTarget->lease.ReleaseCompleted() !=
            VulkanCompositionTargetPoolStatus::ACQUIRED)
    {
      if (completed && completed->lease.IsValid())
        static_cast<void>(completed->lease.RetireComplete());
      return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    }
    m_pendingCompositionTarget.reset();
    m_pendingSdrSubmitted = false;
  }
  const auto completedTargetGeneration = completed ? completed->view.handle.targetGeneration : 0;
  const auto compositionSourceTargetGeneration = completed ? completed->source.targetGeneration : 0;
  const bool publicationBefore = m_output->Publication().Current().has_value();
  const auto readersBefore = m_output->Publication().ReaderCount();
  const auto completedHandle = completed ? completed->view.handle : VulkanOutputTargetHandle{};
  const bool publicationAttempted = completedValid;
  const bool published = publicationAttempted &&
                         m_output->Publication().Publish(std::move(*completed));
  const auto* publicationAfter = m_output->Publication().Current()
                                     ? &*m_output->Publication().Current() : nullptr;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        published ? KODI::UTILS::FlightEvent::TRANSFER : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(published),
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::OUTPUT_PUBLICATION),
        {diagnosticOpportunityIdentity, m_output->Executor().CompletionToken().timelineValue,
         completedHandle.poolGeneration, completedHandle.slot,
         completedHandle.slotGeneration, completedHandle.targetGeneration,
         static_cast<uint64_t>(publicationBefore),
         static_cast<uint64_t>(publicationAttempted),
         static_cast<uint64_t>(publicationAfter != nullptr),
         publicationAfter ? publicationAfter->outputTransformGeneration : 0,
         static_cast<uint64_t>(completedValid),
         (static_cast<uint64_t>(published) << 32U) | readersBefore});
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
                             (flight != nullptr || m_compositionTarget.has_value()), m_state);
    if (!flight)
      ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  const auto& output = *m_output->Publication().Current();
  const auto& handle = output.view.handle;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const bool hasVideoSource = output.videoSourceIdentity.has_value();
    const auto ticket = hasVideoSource && outputInput.videoFrame
                            ? outputInput.videoFrame->workTicket
                            : std::nullopt;
    const bool exactTicket = ticket && ticket->IsValid() &&
                             ticket->source == *output.videoSourceIdentity;
    const uint16_t provenance = hasVideoSource ? 1
                                : outputInput.compositionMode == VulkanCompositionMode::GUI_ONLY ? 2
                                                                                              : 3;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::TRANSFER, provenance,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::VIDEO_SOURCE_BINDING),
        {handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         handle.imageGeneration,
         hasVideoSource ? output.videoSourceIdentity->epoch : 0,
         hasVideoSource ? output.videoSourceIdentity->sequence : 0,
         hasVideoSource ? output.videoSourceIdentity->timelineGeneration : 0,
         exactTicket ? ticket->identity.authorityGeneration : 0,
         exactTicket ? ticket->identity.value : 0,
         hasVideoSource && outputInput.videoFrame ? outputInput.videoFrame->runtimeGeneration : 0,
         handle.executionContext.contextGeneration});
    const auto gui = output.guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::SDR_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::STATE, provenance,
        static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::OUTPUT_TRANSACTION_CONTEXT),
        {outputTransactionIdentity, diagnosticOpportunityIdentity,
         handle.poolGeneration, handle.slot, handle.slotGeneration, handle.targetGeneration,
         handle.imageGeneration, static_cast<uint64_t>(outputInput.videoExpected),
         static_cast<uint64_t>(outputCompositionDecision),
         static_cast<uint64_t>(outputInput.compositionMode), output.completion.timelineValue,
         gui.contentGeneration});
  }
  if (IsVideoCompositionMode(outputInput.compositionMode))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-OUTPUT-PUBLICATION sourceEpoch={} sourceSequence={} "
        "sourceTimelineGeneration={} published=true targetGeneration={} imageGeneration={} "
        "poolGeneration={} slot={} slotGeneration={} publicationGeneration={} "
        "realizationGeneration={} imageValid={} imageViewValid={} layout={} extent={}x{} "
        "format={} executionContextGeneration={}",
        outputInput.videoFrame ? outputInput.videoFrame->source.epoch : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.sequence : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.timelineGeneration : 0,
        handle.targetGeneration, handle.imageGeneration, handle.poolGeneration, handle.slot,
        handle.slotGeneration, output.outputTransformGeneration, output.realizationGeneration,
        output.view.image != VK_NULL_HANDLE, output.view.imageView != VK_NULL_HANDLE,
        static_cast<int>(output.view.layout), output.view.extent.width, output.view.extent.height,
        static_cast<int>(output.view.format), output.executionContext.contextGeneration);
  }
  if (!flight && !m_composition->Executor().RearmForNextFrame())
  {
    const auto publicationGeneration =
        m_output->Publication().Current()
            ? m_output->Publication().Current()->view.handle.targetGeneration
            : 0;
    LogOutputFinalizeFailure("composition_rearm", 0, m_output, completedTargetGeneration,
                             publicationGeneration, (flight != nullptr || m_compositionTarget.has_value()), m_state);
    if (!flight)
      ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (IsVideoCompositionMode(outputInput.compositionMode))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-FRAME-COORDINATOR phase=TRANSACTION_REARM source={}:{}:{} "
        "previousState={} newState={} mode={} compositionState={} "
        "compositionResultAvailable={} compositionLeaseValid={} outputState={} "
        "outputLeaseValid={} outputPublished={} compositionTargetGeneration={} "
        "outputTargetGeneration={}",
        outputInput.videoFrame ? outputInput.videoFrame->source.epoch : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.sequence : 0,
        outputInput.videoFrame ? outputInput.videoFrame->source.timelineGeneration : 0,
        static_cast<int>(m_state), static_cast<int>(VulkanRuntimeFrameCoordinatorStatus::COMPLETE),
        static_cast<int>(outputInput.compositionMode),
        static_cast<int>(m_composition->Executor().State()),
        (flight != nullptr || m_compositionTarget.has_value()),
        (m_compositionTarget && m_compositionTarget->lease.IsValid()),
        static_cast<int>(m_output->Executor().State()), m_output->Executor().HasOutputLease(),
        m_output->Publication().Current().has_value(), compositionSourceTargetGeneration,
        completedTargetGeneration);
  }
  if (flight)
    m_sdrOutputFlight.reset();
  else
    ResetTransient();
  if (!flight)
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
      !ActivatePendingVideoGraph())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGERROR,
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
  m_diagnosticTransactionIdentity = 0;
}

std::optional<VulkanCompletedCompositionTarget> VulkanRuntimeFrameCoordinator::
    TakeCompletedComposition() noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE || !m_compositionTarget)
    return std::nullopt;

  // A queued composition is reconciled and its executor rearmed before it is
  // retained for later selection. A selected-source composition, in contrast,
  // still has a COMPLETE executor here. Only the latter needs rearming. Keep
  // the coordinator-owned target in place if the executor cannot lawfully
  // transition; never move it out before that prerequisite is known.
  const auto executorState = m_composition->Executor().State();
  if (executorState != VulkanCompositionFrameStatus::SUCCESS &&
      executorState != VulkanCompositionFrameStatus::COMPLETE)
    return std::nullopt;
  if (executorState == VulkanCompositionFrameStatus::COMPLETE &&
      !m_composition->Executor().RearmForNextFrame())
    return std::nullopt;

  auto result = std::move(m_compositionTarget);
  m_compositionTarget.reset();
  m_compositionDescriptor.reset();
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  if (!ActivatePendingVideoGraph())
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGERROR,
                              "VULKAN-VIDEO-ATTACH activation=FAILED boundary=COMPOSITION_REARM "
                              "pendingRetained={} coordinatorState={}",
                              m_pendingVideo != nullptr, static_cast<int>(m_state));
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    return std::nullopt;
  }
  return result;
}

} // namespace KODI::RENDERING::VULKAN
