#include "VulkanRuntimeFrameCoordinator.h"
#include "utils/FlightOwnerCausality.h"
#include <type_traits>

#include "VulkanCompositionColor.h"
#include "VulkanOutputNumericalPolicy.h"
#include "VulkanWaylandPresentationTarget.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <limits>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimeFrameCoordinator::~VulkanRuntimeFrameCoordinator()
{
  for (auto& transaction : m_fusedTransactions)
    if (transaction)
      ReleasePqPublicationReservation(*transaction);
}

namespace
{
bool SameContext(const GraphicsExecutionContextIdentity& a,
                 const GraphicsExecutionContextIdentity& b) noexcept
{
  return a.IsValid() && a == b;
}

// Logical SDR policy alone does not select the physical fused shader encoding.
// Both ordinary composition and advance preparation must use the bound transform,
// exactly as the output graph's pipeline and the executor validate it.
VulkanFusedOutputEncoding FusedEncodingForTransform(
    const VulkanOutputTransformContract& transform) noexcept
{
  if (transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return transform.IsLinearHdr() ? VulkanFusedOutputEncoding::HDR_LINEAR
                                   : VulkanFusedOutputEncoding::PQ_ST2084;
  return transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR
             ? VulkanFusedOutputEncoding::SDR_LINEAR
             : VulkanFusedOutputEncoding::SDR_BT1886;
}

// Observe the execution lanes, not published images. A completed publication can
// remain available for presentation after its executor has relinquished ownership.
// Containment is an outstanding obligation even when the local leases were moved
// into the terminal retirement authorities.
bool FusedExecutionOwnsWork(const VulkanFusedOutputExecutor* executor) noexcept
{
  return executor &&
         (executor->State() == VulkanFusedOutputExecutorStatus::PENDING ||
          executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE ||
          executor->State() == VulkanFusedOutputExecutorStatus::CONTAINED ||
          executor->HasCompletedResult() || executor->HasGuiLease() ||
          executor->HasVideoLease() || executor->HasOutputLease() || executor->HasRecording());
}

bool FusedLanesOwnWork(VulkanRuntimeSdrOutputGraph* sdr,
                       VulkanRuntimePqOutputGraph* pq) noexcept
{
  return (sdr && (!sdr->NormalExecutionIdle() ||
                  FusedExecutionOwnsWork(&sdr->FusedPreparationExecutor()))) ||
         (pq && (!pq->NormalExecutionIdle() ||
                 FusedExecutionOwnsWork(pq->FusedPreparationExecutor())));
}

} // namespace

bool MatchesPromotedCandidateVideoFrame(
    const KODI::VIDEO::CandidateFrameExecutionAuthorization& authorization,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::PresentationTargetInstance& activeTarget,
    KODI::VIDEO::OutputOwnerInstanceIdentity activeOwner,
    uint64_t activeRuntimeGeneration,
    uint64_t activeExecutionContextGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity activePolicy,
    KODI::VIDEO::OutputEnvironmentIdentity activeEnvironment) noexcept
{
  const auto& binding = authorization.executionBinding;
  const auto& scope = authorization.candidateScope;
  return authorization.IsValid() && ticket.IsValid() && activeTarget.IsStructurallyValid() &&
         activeTarget.AdmitsNewUse() &&
         authorization.frameIdentity == ticket.source && authorization.frameHandle == ticket.handle &&
         authorization.rendererLifecycleGeneration == ticket.rendererLifecycleGeneration &&
         authorization.rendererExecutionGeneration == ticket.rendererExecutionGeneration &&
         authorization.rendererGeneration == ticket.rendererPolicyGeneration &&
         scope.displayGeneration == ticket.displayPolicyGeneration &&
         scope.settingsGeneration == ticket.settingsPolicyGeneration &&
         binding.owner == activeOwner && ticket.runtimeOwnerIdentity == activeOwner.value &&
         binding.runtimeGeneration == activeRuntimeGeneration &&
         ticket.runtimeGeneration == activeRuntimeGeneration &&
         binding.executionContextGeneration == activeExecutionContextGeneration &&
         ticket.executionContextGeneration == activeExecutionContextGeneration &&
         binding.presentationIdentity == activeTarget.identity &&
         ticket.presentationTargetIdentity == activeTarget.identity &&
         binding.presentationGeneration == activeTarget.generation &&
         ticket.presentationTargetGeneration == activeTarget.generation.value &&
         binding.outputPolicy == activePolicy &&
         ticket.outputPolicyAuthorityIdentity == activePolicy.authorityIdentity &&
         ticket.outputPolicyGeneration == activePolicy.generation &&
         binding.outputEnvironment == activeEnvironment;
}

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

std::optional<VulkanRuntimeFrameInput::VideoFrame> ResolveVulkanJoinedOutputVideoFrame(
    const KODI::VIDEO::VideoPresentationGeometryPublication& publication,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const VulkanOutputTargetView& output) noexcept
{
  using namespace KODI::VIDEO;
  if (!output.IsValid() ||
      (!IsVulkanSdrOutputTargetFormat(output.format) &&
       output.format != VK_FORMAT_R16G16B16A16_SFLOAT &&
       output.format != VK_FORMAT_A2B10G10R10_UNORM_PACK32) ||
      output.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || !ticket.IsValid() ||
      output.handle.executionContext.contextGeneration != ticket.executionContextGeneration ||
      publication.frame != ticket.source ||
      publication.semantic.rotation != VideoQuarterTurn::DEG_0 ||
      publication.semantic.warp != VideoSpatialWarp::LINEAR)
    return std::nullopt;
  const PixelExtent extent{output.extent.width, output.extent.height};
  const auto rectangle = ResolveVulkanJoinedVideoRectangle(
      publication, extent, output.format == VK_FORMAT_R16G16B16A16_SFLOAT ||
                               output.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  if (!rectangle)
    return std::nullopt;
  const auto sourceExtent = ExpectedCompositionResourceExtent(publication.source);
  const PresentationTargetGeometry target{ticket.presentationTargetIdentity,
      {ticket.presentationTargetGeneration}, extent, std::nullopt, std::nullopt};
  auto geometry = ResolvePresentationGeometry(publication.source, publication.semantic,
      {{output.handle.targetGeneration, output.handle.imageGeneration}, sourceExtent}, target);
  if (!geometry || !geometry->visible || geometry->frameIdentity != publication.frame)
    return std::nullopt;
  // The producer has already reconstructed the source into the encoded output.
  // Preserve decoded sample provenance, but the completed resource now covers the
  // output canvas, not the original source. No second scaling/read is authorized.
  geometry->compositionResourceExtent = extent;
  geometry->sample = {0, 0, static_cast<double>(extent.width), static_cast<double>(extent.height)};
  // The output already contains the video rectangle, bars and full-canvas GUI.
  // Preserve original decoded provenance and semantic identity, but describe
  // the complete encoded image as the resource used by presentation.
  geometry->destination = {0, 0, static_cast<double>(extent.width),
                           static_cast<double>(extent.height)};
  geometry->coverage = {0, 0, extent.width, extent.height};
  auto placement = MakeVulkanCompositionVideoPlacement(*geometry, output.extent);
  if (!placement)
    return std::nullopt;
  VulkanRuntimeFrameInput::VideoFrame frame{publication.frame, std::move(*placement),
      ticket.rendererExecutionGeneration, ticket.runtimeGeneration, *geometry, ticket};
  frame.joinedOutput = output.handle;
  return frame.IsValid() ? std::optional{std::move(frame)} : std::nullopt;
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
  return ProgressAcceptedImpl(input, diagnosticOpportunityIdentity, admission, false);
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ProgressOwnerSelectedSecondTransaction(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionObservation* admission) noexcept
{
  return ProgressAcceptedImpl(input, diagnosticOpportunityIdentity, admission, true);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressAcceptedImpl(
    const VulkanRuntimeFrameInput& input,
    uint64_t diagnosticOpportunityIdentity,
    VulkanVideoAdmissionObservation* admission,
    bool allowSecondTransaction) noexcept
{
  if (admission)
    *admission = {};
  if (!diagnosticOpportunityIdentity)
    diagnosticOpportunityIdentity = KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity();
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    const bool hadFusedTransactions = HasPendingFusedTransactions();
    const auto reconciled = Reconcile(diagnosticOpportunityIdentity);
    // A queued input may occupy the second bounded lane while an earlier fused transaction
    // remains pending. If the reconciliation emptied the ledger, preserve the existing one-shot
    // completion behavior and let the next authoritative owner opportunity admit new work.
    if (!allowSecondTransaction || !hadFusedTransactions || !HasPendingFusedTransactions() ||
        !CanAcceptTransactionInput(input))
      return reconciled;
    return Start(input, diagnosticOpportunityIdentity, admission);
  }
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return m_state;
  // The existing pending transaction has been reconciled above. Only NEW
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

std::size_t VulkanRuntimeFrameCoordinator::PendingFusedTransactionCount() const noexcept
{
  return std::count_if(m_fusedTransactions.begin(), m_fusedTransactions.end(),
                       [](const auto& transaction) { return transaction.has_value(); });
}

VulkanRuntimeFrameCoordinator::PendingFusedOutputTransaction*
VulkanRuntimeFrameCoordinator::OldestPendingFusedTransaction() noexcept
{
  PendingFusedOutputTransaction* oldest{};
  for (auto& transaction : m_fusedTransactions)
    if (transaction && (!oldest || transaction->identity < oldest->identity))
      oldest = &*transaction;
  return oldest;
}

const VulkanRuntimeFrameCoordinator::PendingFusedOutputTransaction*
VulkanRuntimeFrameCoordinator::OldestPendingFusedTransaction() const noexcept
{
  const PendingFusedOutputTransaction* oldest{};
  for (const auto& transaction : m_fusedTransactions)
    if (transaction && (!oldest || transaction->identity < oldest->identity))
      oldest = &*transaction;
  return oldest;
}

VulkanRuntimeFrameCoordinator::PendingFusedOutputTransaction*
VulkanRuntimeFrameCoordinator::FindPendingFusedTransaction(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept
{
  if (!ticket.IsValid())
    return nullptr;
  for (auto& transaction : m_fusedTransactions)
    if (transaction && transaction->input.videoFrame &&
        transaction->input.videoFrame->workTicket == std::optional{ticket})
      return &*transaction;
  return nullptr;
}

const VulkanRuntimeFrameCoordinator::PendingFusedOutputTransaction*
VulkanRuntimeFrameCoordinator::FindPendingFusedTransaction(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  if (!ticket.IsValid())
    return nullptr;
  for (const auto& transaction : m_fusedTransactions)
    if (transaction && transaction->input.videoFrame &&
        transaction->input.videoFrame->workTicket == std::optional{ticket})
      return &*transaction;
  return nullptr;
}

bool VulkanRuntimeFrameCoordinator::IsDuplicatePendingInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (!m_composition || !input.outputTransform.IsValid())
    return false;
  const VulkanLogicalCompositionContract logicalComposition{
      m_composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, m_composition->WorkingDomain().mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto boundOutputTransform = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{logicalComposition}
             ? std::optional{input.outputTransform}
             : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform, logicalComposition);
  if (!boundOutputTransform)
    return false;

  std::optional<VulkanGuiCurrentContentIdentity> guiContent;
  if (m_gui)
    guiContent = m_gui->Targets().CurrentContentIdentity();
  for (const auto& transaction : m_fusedTransactions)
  {
    if (!transaction || transaction->input.compositionMode != input.compositionMode ||
        transaction->input.outputTransformGeneration != input.outputTransformGeneration ||
        transaction->input.realizationGeneration != input.realizationGeneration ||
        !SameOutputTransform(transaction->input.outputTransform, *boundOutputTransform) ||
        transaction->input.videoFrame.has_value() != input.videoFrame.has_value())
      continue;
    if (input.videoFrame)
    {
      const auto& prior = *transaction->input.videoFrame;
      const auto& next = *input.videoFrame;
      if (prior.source != next.source || prior.workTicket != next.workTicket ||
          prior.fieldOperation != next.fieldOperation || prior.placement != next.placement ||
          prior.runtimeGeneration != next.runtimeGeneration ||
          prior.rendererExecutionGeneration != next.rendererExecutionGeneration)
        continue;
    }
    if (HasGuiCompositionInput(input.compositionMode) &&
        transaction->expectedGuiContent != guiContent)
      continue;
    if (!HasGuiCompositionInput(input.compositionMode) ||
        transaction->expectedGuiContent == guiContent)
      return true;
  }
  return false;
}

void VulkanRuntimeFrameCoordinator::SyncFusedTransactionSummary() noexcept
{
  auto* const oldest = OldestPendingFusedTransaction();
  m_fusedOutputPending = oldest != nullptr;
  if (!oldest)
  {
    m_fusedOutputPq = false;
    m_fusedExpectedGuiContent.reset();
    m_diagnosticTransactionIdentity = 0;
    return;
  }
  m_fusedOutputPq = oldest->pq;
  m_fusedExpectedGuiContent = oldest->expectedGuiContent;
  m_diagnosticTransactionIdentity = oldest->diagnosticTransactionIdentity;
}

bool VulkanRuntimeFrameCoordinator::CanAcceptTransactionInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING ||
      PendingFusedTransactionCount() >= MAX_PENDING_FUSED_TRANSACTIONS ||
      !m_composition || !m_gui || m_pendingVideo || HasPendingVideoGraphAttachment() ||
      !input.outputTransform.IsValid() ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested || IsDuplicatePendingInput(input))
    return false;
  const auto* const oldest = OldestPendingFusedTransaction();
  const VulkanLogicalCompositionContract logicalComposition{
      m_composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, m_composition->WorkingDomain().mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto boundOutputTransform = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{logicalComposition}
             ? std::optional{input.outputTransform}
             : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform, logicalComposition);
  // The second lane exists to overlap future selected video sources. GUI-only refreshes,
  // candidate work and transitions retain their existing single-transaction ordering.
  if (!oldest || !oldest->input.videoExpected || !oldest->input.videoFrame ||
      !IsVideoCompositionMode(oldest->input.compositionMode) || !input.videoExpected ||
      !input.videoFrame || !IsVideoCompositionMode(input.compositionMode) ||
      oldest->input.outputTransformGeneration != input.outputTransformGeneration ||
      oldest->input.realizationGeneration != input.realizationGeneration ||
      !boundOutputTransform ||
      !SameOutputTransform(oldest->input.outputTransform, *boundOutputTransform) ||
      oldest->pq != (input.outputTransform.surfaceEncoding ==
                     KODI::VIDEO::OutputSurfaceEncoding::PQ))
    return false;
  const auto& oldestFrame = *oldest->input.videoFrame;
  const auto& nextFrame = *input.videoFrame;
  if ((IsVideoCompositionMode(input.compositionMode) && !input.videoExpected) ||
      !nextFrame.IsValid() || !nextFrame.workTicket || !oldestFrame.workTicket ||
      !oldestFrame.workTicket->IsValid() || !nextFrame.workTicket->IsValid() ||
      nextFrame.workTicket->source != nextFrame.source)
    return false;
  const auto& oldestTicket = *oldestFrame.workTicket;
  const auto& nextTicket = *nextFrame.workTicket;
  if (oldestFrame.runtimeGeneration != nextFrame.runtimeGeneration ||
      oldestFrame.rendererExecutionGeneration != nextFrame.rendererExecutionGeneration ||
      oldestTicket.timelineGeneration != nextTicket.timelineGeneration ||
      oldestTicket.schedulerLifecycleGeneration != nextTicket.schedulerLifecycleGeneration ||
      oldestTicket.rendererLifecycleGeneration != nextTicket.rendererLifecycleGeneration ||
      oldestTicket.runtimeOwnerIdentity != nextTicket.runtimeOwnerIdentity ||
      oldestTicket.runtimeGeneration != nextTicket.runtimeGeneration ||
      oldestTicket.executionContextGeneration != nextTicket.executionContextGeneration ||
      oldestTicket.presentationTargetGeneration != nextTicket.presentationTargetGeneration ||
      oldestTicket.presentationTargetIdentity != nextTicket.presentationTargetIdentity ||
      oldestTicket.outputPolicyAuthorityIdentity != nextTicket.outputPolicyAuthorityIdentity ||
      oldestTicket.outputPolicyGeneration != nextTicket.outputPolicyGeneration ||
      oldestTicket.rendererPolicyGeneration != nextTicket.rendererPolicyGeneration ||
      oldestTicket.displayPolicyGeneration != nextTicket.displayPolicyGeneration ||
      oldestTicket.settingsPolicyGeneration != nextTicket.settingsPolicyGeneration)
    return false;
  if (nextFrame.candidateAuthorization || nextFrame.candidateInputRetentionLease)
    return false;
  if (input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return m_pqOutput && m_pqOutput->HasExecutionCapacity(
                             IsVideoCompositionMode(input.compositionMode) && input.videoExpected);
  if (input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR || !m_output)
    return false;
  return m_output->AvailableNormalLane().has_value() && m_output->Targets().HasFreeTarget();
}

bool VulkanRuntimeFrameCoordinator::CanAcceptFreshOwnerPqSecondTransaction(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING ||
      PendingFusedTransactionCount() != 1 ||
      input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !input.videoExpected ||
      input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      !input.videoFrame || !input.videoFrame->workTicket ||
      input.videoFrame->fieldOperation || input.videoFrame->candidateAuthorization ||
      input.videoFrame->candidateInputRetentionLease || IsRejectedPqVideoInput(input))
    return false;

  const auto* const oldest = OldestPendingFusedTransaction();
  if (!oldest || !oldest->pq || oldest->publicationRevokedForVideoDetach ||
      oldest->input.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      !oldest->input.videoFrame || !oldest->input.videoFrame->workTicket ||
      oldest->input.videoFrame->fieldOperation || oldest->input.videoFrame->candidateAuthorization ||
      oldest->input.videoFrame->candidateInputRetentionLease)
    return false;

  const auto& prior = *oldest->input.videoFrame;
  const auto& next = *input.videoFrame;
  // A same-source GUI refresh is not a new video transaction, even when its GUI
  // generation changed. Require a strictly newer source in the same timeline.
  if (next.source.epoch != prior.source.epoch ||
      next.source.timelineGeneration != prior.source.timelineGeneration ||
      next.source.sequence <= prior.source.sequence ||
      HasAcceptedVideoCompositionSource(next.source) ||
      !m_lastVideoGuiTransaction || m_lastVideoGuiTransaction->source != prior.source ||
      m_lastVideoGuiTransaction->workTicket != prior.workTicket)
    return false;

  // Existing coordinator authority retains exact transform, ticket, capacity,
  // target and duplicate-input qualification. No new lane or buffer is created.
  return CanAcceptTransactionInput(input);
}

bool VulkanRuntimeFrameCoordinator::OwnsPendingFrameExecutionCompletion(
    const VulkanCompletionToken& completion) const noexcept
{
  if (!completion.IsValid())
    return false;
  return std::any_of(m_fusedTransactions.begin(), m_fusedTransactions.end(),
                     [this, &completion](const auto& transaction) {
                       if (!transaction || transaction->completion != completion)
                         return false;
                       const auto* const executor = transaction->pq
                           ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane)
                                         : nullptr)
                           : (m_output ? m_output->FusedExecutor(transaction->outputLane) : nullptr);
                       return executor && executor->State() ==
                                              VulkanFusedOutputExecutorStatus::PENDING &&
                              executor->CompletionToken() == completion;
                     });
}

std::optional<VulkanGpuCompletionDependency>
VulkanRuntimeFrameCoordinator::ObservePendingFusedExecutionDependency(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(ticket);
  if (!transaction || !transaction->input.videoExpected ||
      !IsVideoCompositionMode(transaction->input.compositionMode))
    return std::nullopt;
  const auto* const executor = transaction->pq
                                   ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane)
                                                 : nullptr)
                                   : (m_output ? m_output->FusedExecutor(transaction->outputLane)
                                               : nullptr);
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::PENDING ||
      !executor->CompletionToken().IsValid() ||
      !executor->AcceptedCompletion().IsValid() ||
      executor->AcceptedCompletion().Token() != executor->CompletionToken() ||
      transaction->completion != executor->CompletionToken() ||
      transaction->completionDependency != executor->AcceptedCompletion() ||
      transaction->outputHandle != executor->OutputHandle())
    return std::nullopt;
  return transaction->completionDependency;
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
  const bool addingBehindPendingWork =
      stateBefore == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      HasPendingFusedTransactions();
  const auto inputBefore = m_input;
  std::optional<std::size_t> availableLaneBefore;
  const bool pqRouteBefore = input.outputTransform.surfaceEncoding ==
                             KODI::VIDEO::OutputSurfaceEncoding::PQ;
  if (pqRouteBefore && m_pqOutput)
    availableLaneBefore = m_pqOutput->AvailableNormalLane();
  else if (!pqRouteBefore && m_output)
    availableLaneBefore = m_output->AvailableNormalLane();
  auto rejection = VulkanVideoAdmissionRejection::NONE;
  const auto result = StartImpl(input, diagnosticOpportunityIdentity, rejection);
  if (addingBehindPendingWork && result != VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    const auto* const newlyUsedLane =
        availableLaneBefore
            ? (pqRouteBefore
                   ? (m_pqOutput ? m_pqOutput->FusedExecutor(*availableLaneBefore) : nullptr)
                   : (m_output ? m_output->FusedExecutor(*availableLaneBefore) : nullptr))
            : nullptr;
    const bool submissionContained = newlyUsedLane &&
        newlyUsedLane->State() == VulkanFusedOutputExecutorStatus::CONTAINED;
    if (!submissionContained)
    {
      // A rejected second input is not authority to invalidate the first admitted transaction.
      // Restore the logical owner summary while preserving the exact rejection for its caller.
      m_state = stateBefore;
      m_input = inputBefore;
      m_compositionDescriptor.reset();
      SyncFusedTransactionSummary();
    }
  }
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
         0 /* retired split composition state */});
  }
  return result;
}

bool VulkanRuntimeFrameCoordinator::HasPreparedVideoGuiOutput() const noexcept
{
  return m_preparedVideoGui && m_preparedVideoGui->completed &&
         m_preparedVideoGui->completed->IsValid();
}

std::optional<VulkanRuntimeFrameInput::VideoFrame>
VulkanRuntimeFrameCoordinator::ResolveSelectedJoinedVideoFrame(
    CRenderManager& renderManager, const KODI::VIDEO::VideoPresentationInfo& current,
    uint64_t outputTransformGeneration, uint64_t realizationGeneration) const noexcept
{
  using namespace KODI::VIDEO;
  if ((!m_output && !m_pqOutput) || (m_output && m_pqOutput) ||
      !m_gui || !m_composition || !current.IsCurrent() ||
      !current.workTicket || !current.geometryPublication || current.selectedFieldSample ||
      current.candidateFrameExecutionAuthorization ||
      current.fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB ||
      !renderManager.ValidateVideoPresentationWorkTicket(*current.workTicket))
    return std::nullopt;
  const auto* prepared = PreparedVideoGuiOutput();
  if (prepared && prepared->joinedProducer &&
      prepared->workTicket == current.workTicket &&
      prepared->outputTransformGeneration == outputTransformGeneration &&
      prepared->realizationGeneration == realizationGeneration &&
      prepared->view.handle.executionContext == m_composition->ExecutionContext() &&
      m_preparedVideoGui->snapshot.geometry.semantic == current.geometryPublication->semantic &&
      renderManager.ValidateVideoPresentationPreparationSnapshot(m_preparedVideoGui->snapshot, false) &&
      m_gui->Targets().PoolGeneration() == m_preparedVideoGui->guiContent.target.poolGeneration &&
      m_gui->Targets().ExecutionContext() == m_preparedVideoGui->guiContent.target.executionContext)
    return ResolveVulkanJoinedOutputVideoFrame(*current.geometryPublication, *current.workTicket,
                                               prepared->view);

  // Re-observe an adopted product only while the real encoded publication still owns it.
  // No synthetic raw publication, nor a new claim on a retired output.
  const auto view = [&](const auto& published) -> std::optional<VulkanOutputTargetView> {
    if (!published || !published->IsValid() || !published->joinedProducer ||
        published->workTicket != current.workTicket || !m_input.videoFrame ||
        m_input.videoFrame->joinedOutput != std::optional{published->view.handle} ||
        published->outputTransformGeneration != outputTransformGeneration ||
        published->realizationGeneration != realizationGeneration)
      return std::nullopt;
    return published->view;
  };
  const auto published = m_pqOutput ? view(m_pqOutput->Publication().Current())
                                    : view(m_output->Publication().Current());
  if (!published)
    return std::nullopt;
  auto resolved = ResolveVulkanJoinedOutputVideoFrame(*current.geometryPublication,
                                                      *current.workTicket, *published);
  if (!resolved || resolved->geometry != m_input.videoFrame->geometry ||
      resolved->placement != m_input.videoFrame->placement)
    return std::nullopt;
  return resolved;
}

std::optional<VulkanCompletionToken>
VulkanRuntimeFrameCoordinator::ObservePendingQueuedVideoGuiCompletion(
    const CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_pqOutput || m_output || !m_gui || !m_video || !m_composition || !m_preparedVideoGui ||
      m_preparedVideoGui->completed || !m_preparationDescriptor ||
      !outputTransformGeneration || !realizationGeneration)
    return std::nullopt;
  const auto& prepared = *m_preparedVideoGui;
  const auto* executor = m_pqOutput->FusedPreparationExecutor();
  if (!executor || prepared.input.outputTransform.surfaceEncoding !=
                       KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      prepared.input.outputTransformGeneration != outputTransformGeneration ||
      prepared.input.realizationGeneration != realizationGeneration ||
      m_gui->Targets().PoolGeneration() != prepared.guiContent.target.poolGeneration ||
      m_gui->Targets().ExecutionContext() != prepared.guiContent.target.executionContext ||
      !executor->HasAcceptedVideoRead(prepared.snapshot.workTicket, true) ||
      !executor->OwnsPendingGuiReadFor(prepared.guiContent) ||
      renderManager.GetVideoPresentationWorkTicketState(prepared.snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, true))
    return std::nullopt;
  return executor->CompletionToken();
}

std::optional<VulkanRuntimeFrameCoordinator::QueuedPreparationLane>
VulkanRuntimeFrameCoordinator::PqQueuedPreparationLane() const noexcept
{
  if (!m_pqOutput)
    return std::nullopt;
  return QueuedPreparationLane{&m_pqOutput->Targets(), m_pqOutput->FusedPreparationExecutor(),
                               m_pqOutput->Publication().HasCurrent(),
                               KODI::VIDEO::OutputSurfaceEncoding::PQ, m_output == nullptr};
}

std::optional<VulkanRuntimeFrameCoordinator::QueuedPreparationLane>
VulkanRuntimeFrameCoordinator::SdrQueuedPreparationLane() const noexcept
{
  if (!m_output)
    return std::nullopt;
  return QueuedPreparationLane{&m_output->Targets(), &m_output->FusedPreparationExecutor(),
                               m_output->Publication().Current().has_value(),
                               KODI::VIDEO::OutputSurfaceEncoding::SDR, m_pqOutput == nullptr};
}

bool VulkanRuntimeFrameCoordinator::CanObserveContinuationWithQueuedPreparation(
    const std::optional<QueuedPreparationLane>& lane) const noexcept
{
  if (!m_preparedVideoGui)
    return !m_preparationDescriptor && !m_deferredPreparedVideoGuiTicket &&
           (!lane || !FusedExecutionOwnsWork(lane->executor));
  if (!lane || !lane->exclusive || !m_gui || !m_video || !m_composition || m_preparationDescriptor ||
      m_deferredPreparedVideoGuiTicket || !HasPreparedVideoGuiOutput())
    return false;
  const auto& prepared = *m_preparedVideoGui;
  const auto& completed = *prepared.completed;
  const auto& ticket = prepared.snapshot.workTicket;
  const auto* executor = lane->executor;
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
      executor->HasPendingCompletionToken() || FusedExecutionOwnsWork(executor) ||
      !prepared.snapshot.IsValid() ||
      completed.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      completed.transform.surfaceEncoding != lane->encoding ||
      completed.workTicket != std::optional{ticket} ||
      completed.videoSourceIdentity != std::optional{ticket.source} ||
      completed.fieldOutputOperation != prepared.snapshot.fieldOutputOperation ||
      completed.logicalComposition.executionContext != m_composition->ExecutionContext() ||
      completed.outputTransformGeneration != prepared.input.outputTransformGeneration ||
      completed.realizationGeneration != prepared.input.realizationGeneration ||
      !SameOutputTransform(completed.transform, prepared.input.outputTransform) ||
      m_gui->Targets().PoolGeneration() != prepared.guiContent.target.poolGeneration ||
      m_gui->Targets().ExecutionContext() != prepared.guiContent.target.executionContext ||
      completed.guiContentIdentity != std::optional{prepared.guiContent})
    return false;

  const auto slot = lane->targets->ObserveSlot(completed.view.handle.slot);
  return slot && slot->handle == completed.view.handle && slot->targetValid &&
         slot->state == VulkanOutputTargetState::COMPLETE && !slot->completion.IsValid();
}

bool VulkanRuntimeFrameCoordinator::CanObservePqContinuationWithQueuedPreparation() const noexcept
{
  return CanObserveContinuationWithQueuedPreparation(PqQueuedPreparationLane());
}

bool VulkanRuntimeFrameCoordinator::CanObserveSdrContinuationWithQueuedPreparation() const noexcept
{
  // An SDR observation requires a prepared transaction; without one there is nothing retained.
  return m_preparedVideoGui &&
         CanObserveContinuationWithQueuedPreparation(SdrQueuedPreparationLane());
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeFrameCoordinator::ObserveCompletedQueuedVideoGuiIn(
    bool continuation, const CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_preparedVideoGui || m_pendingVideo || !outputTransformGeneration ||
      !realizationGeneration || !continuation)
    return std::nullopt;
  const auto& prepared = *m_preparedVideoGui;
  const auto& ticket = prepared.snapshot.workTicket;
  if (prepared.input.outputTransformGeneration != outputTransformGeneration ||
      prepared.input.realizationGeneration != realizationGeneration ||
      renderManager.GetVideoPresentationWorkTicketState(ticket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, true))
    return std::nullopt;
  return ticket;
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeFrameCoordinator::ObserveCompletedQueuedVideoGui(
    const CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  return ObserveCompletedQueuedVideoGuiIn(CanObservePqContinuationWithQueuedPreparation(),
                                          renderManager, outputTransformGeneration,
                                          realizationGeneration);
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimeFrameCoordinator::ObserveCompletedQueuedSdrVideoGui(
    const CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  return ObserveCompletedQueuedVideoGuiIn(CanObserveSdrContinuationWithQueuedPreparation(),
                                          renderManager, outputTransformGeneration,
                                          realizationGeneration);
}

bool VulkanRuntimeFrameCoordinator::HasOnlyRetainedQueuedVideoGuiOwnershipIn(
    const std::optional<QueuedPreparationLane>& lane, bool continuation,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* prepared = PreparedVideoGuiOutput();
  if (!m_composition || !lane || !prepared || prepared->workTicket != std::optional{ticket} ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || m_fusedOutputPending ||
      m_compositionDescriptor || m_preparationDescriptor || m_pendingVideo ||
      lane->publicationCurrent || m_composition->HasOutstandingOwnership() ||
      FusedLanesOwnWork(m_output, m_pqOutput) || !continuation)
    return false;

  const auto& targets = *lane->targets;
  const auto retained = prepared->view.handle;
  if (retained.slot >= targets.TargetCount())
    return false;
  for (std::size_t index = 0; index < targets.TargetCount(); ++index)
  {
    const auto slot = targets.ObserveSlot(index);
    if (!slot || !slot->targetValid)
      return false;
    if (index == retained.slot)
    {
      if (slot->handle != retained || slot->state != VulkanOutputTargetState::COMPLETE ||
          slot->completion.IsValid())
        return false;
    }
    else if (slot->state != VulkanOutputTargetState::FREE)
      return false;
  }
  return true;
}

bool VulkanRuntimeFrameCoordinator::HasOnlyRetainedQueuedVideoGuiOwnership(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  return HasOnlyRetainedQueuedVideoGuiOwnershipIn(
      PqQueuedPreparationLane(), CanObservePqContinuationWithQueuedPreparation(), ticket);
}

bool VulkanRuntimeFrameCoordinator::HasOnlyRetainedQueuedSdrVideoGuiOwnership(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  return HasOnlyRetainedQueuedVideoGuiOwnershipIn(
      SdrQueuedPreparationLane(), CanObserveSdrContinuationWithQueuedPreparation(), ticket);
}

bool VulkanRuntimeFrameCoordinator::IsExactDeferredPreparedVideoGuiSelection(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (!m_deferredPreparedVideoGuiTicket || !m_preparedVideoGui ||
      !m_preparedVideoGui->completed || !m_video || !m_gui || !m_composition ||
      input.compositionMode != VulkanCompositionMode::VIDEO_GUI || !input.videoExpected ||
      !input.videoFrame || !input.videoFrame->workTicket || !input.videoFrame->geometry ||
      !input.outputTransform.IsValid())
    return false;

  const auto& prepared = *m_preparedVideoGui;
  const auto& selected = *input.videoFrame;
  const auto& preparedFrame = prepared.input.videoFrame;
  const bool joined = prepared.completed->joinedProducer.has_value();
  if ((joined ? (!selected.IsValid() ||
                 selected.joinedOutput != std::optional{prepared.completed->view.handle} ||
                 selected.geometry->semanticIdentity != prepared.snapshot.geometry.semantic.identity) :
                (selected.joinedOutput || !preparedFrame || !preparedFrame->workTicket ||
                 selected.fieldOperation != preparedFrame->fieldOperation ||
                 selected.geometry != preparedFrame->geometry ||
                 selected.placement != preparedFrame->placement)) ||
      prepared.snapshot.workTicket != *m_deferredPreparedVideoGuiTicket ||
      selected.source != prepared.snapshot.workTicket.source ||
      selected.workTicket != std::optional{prepared.snapshot.workTicket} ||
      selected.fieldOperation != prepared.snapshot.fieldOutputOperation ||
      selected.rendererExecutionGeneration != prepared.snapshot.workTicket.rendererExecutionGeneration ||
      selected.runtimeGeneration != prepared.snapshot.workTicket.runtimeGeneration ||
      input.outputTransformGeneration != prepared.input.outputTransformGeneration ||
      input.realizationGeneration != prepared.input.realizationGeneration ||
      input.guiColor.model != prepared.input.guiColor.model ||
      input.guiColor.primaries != prepared.input.guiColor.primaries ||
      input.guiColor.transfer != prepared.input.guiColor.transfer ||
      input.guiColor.qualification != prepared.input.guiColor.qualification ||
      input.guiReferenceWhiteNits != prepared.input.guiReferenceWhiteNits ||
      input.guiReferenceWhiteIsSdr != prepared.input.guiReferenceWhiteIsSdr ||
      input.guiPremultipliedAlpha != prepared.input.guiPremultipliedAlpha)
    return false;

  const VulkanLogicalCompositionContract selectedLogicalComposition{
      m_composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, m_composition->WorkingDomain().mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto selectedOutputTransform = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{selectedLogicalComposition}
             ? std::optional{input.outputTransform}
             : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform,
                                                selectedLogicalComposition);
  const auto currentGui = m_gui->Targets().CurrentContentIdentity();
  return selectedOutputTransform &&
         SameOutputTransform(*selectedOutputTransform, prepared.input.outputTransform) &&
         (joined || currentGui == std::optional{prepared.guiContent}) &&
         prepared.completed->guiContentIdentity == std::optional{prepared.guiContent};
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
  if (!m_gui || !m_composition || !m_video || !input.outputTransform.IsValid())
    rejection = "RUNTIME_GRAPH_MISSING";
  else if ((input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
            !m_output) ||
           (input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
            !m_pqOutput))
    rejection = "FUSED_OUTPUT_PREPARATION_OWNER_UNAVAILABLE";
  else if (input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR &&
           input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    rejection = "UNSUPPORTED_OUTPUT_SURFACE_ENCODING";
  else if (!snapshot.IsValid())
    rejection = "SNAPSHOT_INVALID";
  else if (!input.videoExpected || input.compositionMode != VulkanCompositionMode::VIDEO_GUI)
    rejection = "VIDEO_GUI_INPUT_REQUIRED";
  else if (!input.videoFrame || !input.videoFrame->IsValid() || input.videoFrame->joinedOutput ||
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
  auto* fusedPreparationExecutor =
      input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ
          ? m_pqOutput->FusedPreparationExecutor()
          : (m_output ? &m_output->FusedPreparationExecutor() : nullptr);
  if (!fusedPreparationExecutor)
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  if (fusedPreparationExecutor->State() == VulkanFusedOutputExecutorStatus::CONTAINED)
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (m_preparedVideoGui ||
      fusedPreparationExecutor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
      fusedPreparationExecutor->HasCompletedResult() ||
      fusedPreparationExecutor->HasOutputLease())
    return VulkanRuntimeFrameCoordinatorStatus::PENDING;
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
  else if (input.videoFrame->geometry->targetExtent.width != input.outputTransform.outputWidth ||
           input.videoFrame->geometry->targetExtent.height != input.outputTransform.outputHeight)
    resourceRejection = "OUTPUT_TARGET_EXTENT_MISMATCH";
  else if ((input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
            (m_output->Targets().Extent().width != input.outputTransform.outputWidth ||
             m_output->Targets().Extent().height != input.outputTransform.outputHeight)) ||
           (input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
            (m_pqOutput->Targets().Extent().width != input.outputTransform.outputWidth ||
             m_pqOutput->Targets().Extent().height != input.outputTransform.outputHeight)))
    resourceRejection = "ENCODED_OUTPUT_TARGET_EXTENT_MISMATCH";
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

  const VulkanLogicalCompositionContract logicalComposition{
      m_composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, m_composition->WorkingDomain().mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto boundOutputTransform = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{logicalComposition}
             ? std::optional{input.outputTransform}
             : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform, logicalComposition);
  if (!boundOutputTransform)
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  VulkanRuntimeFrameInput preparedInput = input;
  preparedInput.outputTransform = *boundOutputTransform;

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
  VulkanFusedOutputRequest fusedRequest{
      std::move(compositionInput), *boundOutputTransform,
      input.outputTransformGeneration, input.realizationGeneration,
      FusedEncodingForTransform(*boundOutputTransform)};
  const auto fusedStatus = fusedPreparationExecutor->Execute(std::move(fusedRequest));
  if (fusedStatus != VulkanFusedOutputExecutorStatus::PENDING)
  {
    if (fusedPreparationExecutor->State() == VulkanFusedOutputExecutorStatus::CONTAINED)
    {
      m_composition->ContainDescriptorAfterIssue(std::move(descriptor),
                                                 fusedPreparationExecutor->AcceptedCompletion());
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    return fusedStatus == VulkanFusedOutputExecutorStatus::OUTPUT_UNAVAILABLE ||
                   fusedStatus == VulkanFusedOutputExecutorStatus::SOURCE_READ_UNAVAILABLE
               ? VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY
               : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }

  m_preparationDescriptor = std::move(descriptor);
  m_preparedVideoGui.emplace(PreparedVideoGuiTransaction{
      snapshot, std::move(preparedInput), guiContent, std::nullopt});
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

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::PrepareDeferredJoinedVideoGui(
    CRenderManager& renderManager,
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanRuntimeFrameInput& input,
    std::optional<VulkanOutputTargetHandle> retiredOutput,
    std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> activeTarget,
    VulkanWaylandPresentationTarget* directTarget,
    VulkanCompletionAuthority* directCompletion,
    bool heldDirectRecovery) noexcept
{
  using namespace KODI::VIDEO;
  using namespace KODI::VIDEO::LIBPLACEBO;
  using Status = VulkanRuntimeFrameCoordinatorStatus;
  const bool pq = input.outputTransform.surfaceEncoding == OutputSurfaceEncoding::PQ;
  // The two same-ticket recoveries are exclusive: a retired pool output, or a held picture whose
  // latest presentation was a direct write. Neither may take the direct destination again.
  if (heldDirectRecovery && (retiredOutput || directTarget || directCompletion))
    return Status::INVALID_INPUT;
  auto* pool = pq ? (m_pqOutput && !m_output ? &m_pqOutput->Targets() : nullptr)
                  : (m_output && !m_pqOutput ? &m_output->Targets() : nullptr);
  if (!m_video || !m_gui || !m_composition || !pool ||
      !snapshot.IsValid() || snapshot.fieldOutputOperation || !input.videoExpected ||
      input.videoFrame || input.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      !input.outputTransform.IsValid() || !input.outputTransformGeneration ||
      !input.realizationGeneration || !input.guiReferenceWhiteIsSdr ||
      !input.guiPremultipliedAlpha ||
      (pq ? (!input.outputTransform.MatchesHdrOutputFormat(pool->Format()) ||
             input.outputTransform.range != OutputColorRange::FULL || !activeTarget ||
             activeTarget->targetGeneration.value != snapshot.workTicket.presentationTargetGeneration ||
             activeTarget->targetIdentity != snapshot.workTicket.presentationTargetIdentity)
          : (input.outputTransform.surfaceEncoding != OutputSurfaceEncoding::SDR ||
             !input.outputTransform.MatchesSdrOutputFormat(pool->Format()) ||
             input.outputTransform.sdrPixelTransfer != m_output->Realization().sdrPixelTransfer ||
             (input.outputTransform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR &&
              (!m_output->Realization().IsLinearSdrStorage() ||
               m_output->Realization().sdrReferenceWhiteNits != input.outputTransform.sdrReferenceWhiteNits)))) ||
      pool->Extent().width != input.outputTransform.outputWidth ||
      pool->Extent().height != input.outputTransform.outputHeight ||
      m_video->ExecutionContext() != m_composition->ExecutionContext() ||
      m_gui->ExecutionContext() != m_composition->ExecutionContext() ||
      (pq ? m_pqOutput->ExecutionContext() : m_output->ExecutionContext()) !=
          m_composition->ExecutionContext() ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot, false))
    return Status::INVALID_INPUT;
  if (m_preparedVideoGui || m_preparationDescriptor || m_pendingVideo ||
      (pq ? FusedExecutionOwnsWork(m_pqOutput->FusedPreparationExecutor())
          : FusedExecutionOwnsWork(&m_output->FusedPreparationExecutor())))
    return Status::PENDING;
  const auto producer = m_video->ObserveProducerState();
  if (producer.status != VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED || !producer.facts)
    return Status::CPU_BUSY;
  if (retiredOutput ?
          m_video->ObserveJoinedRecoveryOutput(snapshot.workTicket, *pool) != retiredOutput :
      heldDirectRecovery ?
          (!LastPresentedDirect(snapshot.workTicket) ||
           !renderManager.IsPausedHoldOfCurrent(snapshot.workTicket) ||
           !m_video->ObserveHeldDirectRecoverySource(snapshot.workTicket)) :
          (producer.facts->deferredJoinedTicket != std::optional{snapshot.workTicket} ||
           producer.facts->deferredJoinedAttempted || producer.facts->deferredJoinedRetiring))
    return Status::VIDEO_UNAVAILABLE;
  const VulkanLogicalCompositionContract logical{
      m_composition->ExecutionContext(),
      {input.outputTransform.outputWidth, input.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, m_composition->WorkingDomain().mode,
      input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  const auto bound = input.outputTransform.logicalComposition
      ? (input.outputTransform.logicalComposition == std::optional{logical}
             ? std::optional{input.outputTransform} : std::nullopt)
      : BindOutputTransformToLogicalComposition(input.outputTransform, logical);
  if (!bound)
    return Status::INVALID_INPUT;
  auto gui = m_gui->Frame().AcquireCurrentLease();
  const auto content = m_gui->Targets().CurrentContentIdentity();
  if (!gui || !gui->IsValid())
    return Status::GUI_UNAVAILABLE;
  const auto releaseGui = [&]() noexcept {
    if (gui->IsValid())
      static_cast<void>(m_gui->Targets().ReleaseUnconsumed(*gui));
  };
  if (!content)
  {
    releaseGui();
    return Status::GUI_UNAVAILABLE;
  }
  // Direct is an alternative destination of this same preparation transaction.
  // Do not acquire any pool output on the admitted direct path.
  const bool directOutputIdle = pq
      ? bound->nativePqPolicy.has_value() && !m_pqOutput->HasOutstandingOwnership()
      : bound->sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR &&
            m_output->NormalExecutionIdle() && !m_output->Publication().Current();
  if (!retiredOutput && activeTarget && directTarget && directCompletion &&
      m_state == Status::COMPLETE && directOutputIdle && directTarget->IsReady() &&
      directTarget->Identity().swapchainGeneration == input.realizationGeneration &&
      renderManager.ObserveCurrentPresentationTransport().workTicket ==
          std::optional{snapshot.workTicket} &&
      ResolveVulkanJoinedVideoRectangle(snapshot.geometry,
          {bound->outputWidth, bound->outputHeight}, true))
  {
    auto& swapchain = *directTarget->Swapchain();
    auto& lifecycle = *directTarget->Lifecycle();
    if (swapchain.PresentationContract().requiredImageUsage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE &&
        (!pq || (swapchain.PresentationContract().IsDirectHdrStorage(
                     swapchain.Format(), swapchain.ColorSpace()) &&
                 bound->MatchesHdrOutputFormat(swapchain.Format()))))
    {
      VulkanWaylandAcquiredImage acquired;
      const auto acquiredStatus = lifecycle.AcquireForDirectPreparation(swapchain, acquired);
      // A successful native acquire can still be awaiting its fence or predecessor
      // release. Give the exact acquisition the normal WSI observation opportunity;
      // a later unqualified selection may still use the conventional copy path.
      if (acquiredStatus == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
          acquiredStatus == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
      {
        releaseGui();
        return Status::CPU_BUSY;
      }
      VulkanWaylandDirectWriteTarget target;
      if ((acquiredStatus == VulkanWaylandFrameStatus::SUCCESS ||
           acquiredStatus == VulkanWaylandFrameStatus::SUBOPTIMAL) &&
          lifecycle.ClaimDirectWrite(swapchain, acquired, *directCompletion, target) ==
              VulkanWaylandFrameStatus::SUCCESS)
      {
        const VulkanJoinedProducerDirectDestination native{*directTarget, lifecycle, swapchain, target};
        VulkanJoinedProducerDestination destination{m_gui->Targets(), *gui, nullptr,
            snapshot.workTicket, *content, {}, LibplaceboGuiRowOrder::MATCH_DESTINATION,
            {*bound, input.outputTransformGeneration, input.realizationGeneration},
            std::nullopt, activeTarget, std::nullopt, &native};
        const auto render = m_video->ExecuteDeferredJoinedSource(renderManager, snapshot, &destination);
        if (render.status == LibplaceboOperationStatus::SUCCESS ||
            !lifecycle.WithdrawUnissuedDirectWrite(swapchain, target, *directCompletion,
                                                    target.ownershipReturn))
        {
          auto preparedInput = input;
          preparedInput.outputTransform = *bound;
          m_preparedVideoGui.emplace(PreparedVideoGuiTransaction{
              snapshot, std::move(preparedInput), *content, std::nullopt, std::nullopt,
              DirectJoinedPreparation{directTarget, directCompletion, target, std::nullopt,
                  false, render.status != LibplaceboOperationStatus::SUCCESS}});
          KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
              KODI::UTILS::VideoDiagnosticCategory::PRESENTATION, LOGINFO,
              "VULKAN-F15-DIRECT phase=WRITE ticket={} swapchain={} index={} serial={} status={}",
              snapshot.workTicket.identity.value, acquired.swapchainGeneration, acquired.index,
              acquired.acquireSerial, static_cast<int>(render.status));
          return Status::PENDING;
        }
        // Only an explicitly unissued, retryable destination rejection can try
        // the ordinary pool producer here. Never replay an accepted write.
        if (!gui->IsValid() || render.status != LibplaceboOperationStatus::UNSUPPORTED ||
            render.rejectionPredicate != "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED")
        {
          releaseGui();
          return render.status == LibplaceboOperationStatus::CPU_BUSY ||
                         render.status == LibplaceboOperationStatus::RETRY_LATER
                     ? Status::CPU_BUSY : Status::COMPOSITION_FAILED;
        }
      }
    }
  }
  VulkanOutputTargetLease output;
  if (pool->Acquire(output) != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    releaseGui();
    return Status::CPU_BUSY;
  }
  VulkanJoinedProducerDestination destination{m_gui->Targets(), *gui, &output,
      snapshot.workTicket, *content, output.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
      {*bound, input.outputTransformGeneration, input.realizationGeneration}, retiredOutput,
      activeTarget};
  destination.heldDirectRecovery = heldDirectRecovery;
  const auto render = m_video->ExecuteDeferredJoinedSource(renderManager, snapshot, &destination);
  if (render.status != LibplaceboOperationStatus::SUCCESS)
  {
    // Only the explicitly unissued geometry and producer guards permit fallback. The
    // output pool's exact ACQUIRED state proves that no external write was admitted.
    const auto slot = pool->ObserveSlot(output.Handle().slot);
    const bool unissued = output.IsValid() && slot && slot->handle == output.Handle() &&
                          slot->state == VulkanOutputTargetState::ACQUIRED;
    if (render.status != LibplaceboOperationStatus::CPU_BUSY &&
        render.status != LibplaceboOperationStatus::RETRY_LATER)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
          "VULKAN-G3-PREPARATION rejected=true ticket={} status={} predicate={} unissued={} "
          "outputValid={} outputState={}",
          snapshot.workTicket.identity.value, static_cast<int>(render.status),
          render.rejectionPredicate, unissued, output.IsValid(),
          slot ? static_cast<int>(slot->state) : -1);
    }
    if (unissued)
    {
      releaseGui();
      static_cast<void>(output.ReleaseAcquired());
    }
    if (unissued && render.status == LibplaceboOperationStatus::UNSUPPORTED &&
        (render.rejectionPredicate == "DEFERRED_JOINED_GEOMETRY_NOT_QUALIFIED" ||
         render.rejectionPredicate == "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED"))
      return Status::INVALID_INPUT;
    if (unissued && (render.status == LibplaceboOperationStatus::CPU_BUSY ||
                     render.status == LibplaceboOperationStatus::RETRY_LATER))
      return Status::CPU_BUSY;
    // If GPU access began, retain the accepted/pending native lease under this owner
    // for exact completion or containment. Never retry the source through G2 here.
    if (output.IsValid() && slot && slot->handle == output.Handle() &&
        (slot->state == VulkanOutputTargetState::PENDING ||
         slot->state == VulkanOutputTargetState::COMPLETE))
    {
      auto preparedInput = input;
      preparedInput.outputTransform = *bound;
      m_preparedVideoGui.emplace(PreparedVideoGuiTransaction{
          snapshot, std::move(preparedInput), *content, std::nullopt, std::move(output)});
    }
    return Status::COMPOSITION_FAILED;
  }
  auto preparedInput = input;
  preparedInput.outputTransform = *bound;
  m_preparedVideoGui.emplace(PreparedVideoGuiTransaction{
      snapshot, std::move(preparedInput), *content, std::nullopt, std::move(output)});
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
      "VULKAN-G3-PREPARATION issued=true recovery={} heldDirect={} ticket={} source={}:{}:{}",
      retiredOutput.has_value() || heldDirectRecovery, heldDirectRecovery,
      snapshot.workTicket.identity.value, snapshot.workTicket.source.epoch,
      snapshot.workTicket.source.sequence, snapshot.workTicket.source.timelineGeneration);
  return Status::PENDING;
}

bool VulkanRuntimeFrameCoordinator::HasDirectJoinedPreparation() const noexcept
{
  return m_preparedVideoGui && m_preparedVideoGui->direct.has_value();
}

std::optional<VulkanRuntimeFrameCoordinator::ReadyDirectJoinedOutput>
VulkanRuntimeFrameCoordinator::ObserveReadyDirectJoinedOutput() const noexcept
{
  if (!HasDirectJoinedPreparation())
    return std::nullopt;
  const auto& prepared = *m_preparedVideoGui;
  const auto& direct = *prepared.direct;
  if (!direct.ready || direct.discard)
    return std::nullopt;
  return ReadyDirectJoinedOutput{prepared.snapshot.workTicket, direct.target.acquired,
      *direct.ready, prepared.input.outputTransformGeneration, prepared.input.realizationGeneration,
      direct.qualifiedRpuRenderInputAttached};
}

void VulkanRuntimeFrameCoordinator::FinishDirectJoinedPresentation(bool executorOwnsAcquisition,
                                                                   bool submitted) noexcept
{
  if (!HasDirectJoinedPreparation())
    return;
  const auto& prepared = *m_preparedVideoGui;
  // Record only an actual submission of a ready, undiscarded write. A failed or pending
  // presentation changes nothing on screen and therefore leaves the record as it was.
  if (executorOwnsAcquisition && submitted && prepared.direct->ready && !prepared.direct->discard)
    m_lastDirectPresentation = DirectPresentation{prepared.snapshot.workTicket, prepared.guiContent,
        prepared.input.outputTransformGeneration, prepared.input.realizationGeneration};
  if (executorOwnsAcquisition)
    m_preparedVideoGui.reset();
  else
    m_preparedVideoGui->direct->discard = true;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressDirectJoinedPreparation(
    CRenderManager* renderManager, bool videoDetach) noexcept
{
  using Status = VulkanRuntimeFrameCoordinatorStatus;
  using Receipt = VulkanRuntimeVideoGraph::JoinedReceiptDisposition;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  auto& prepared = *m_preparedVideoGui;
  auto& direct = *prepared.direct;
  const auto& ticket = prepared.snapshot.workTicket;
  auto& swapchain = *direct.owner->Swapchain();
  auto& lifecycle = *direct.owner->Lifecycle();
  const auto& acquired = direct.target.acquired;
  direct.discard = direct.discard || videoDetach || !renderManager || !m_gui ||
      renderManager->ObserveCurrentPresentationTransport().workTicket != std::optional{ticket} ||
      !renderManager->ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, false) ||
      m_gui->Targets().PoolGeneration() != prepared.guiContent.target.poolGeneration ||
      m_gui->Targets().ExecutionContext() != prepared.guiContent.target.executionContext;
  if (!direct.producerSettled)
  {
    const auto producer = m_video->ReconcileJoinedPreparation(ticket);
    if (producer.status == RendererCompletionReconcileStatus::CPU_BUSY ||
        producer.status == RendererCompletionReconcileStatus::PENDING)
      return Status::PENDING;
    const KODI::VIDEO::VideoPresentationDirectOutputIdentity identity{
        swapchain.SurfaceGeneration(), acquired.swapchainGeneration, acquired.index,
        acquired.imageGeneration, acquired.acquireSerial};
    const auto transfer = m_video->TransferDirectJoinedPreparationReceipt(
        direct.discard ? nullptr : renderManager, prepared.snapshot, identity);
    if (transfer.disposition == Receipt::BUSY)
      return Status::PENDING;
    direct.producerSettled = true;
    // The writer's GUI read carries the writer's own completion token, now settled. Retire it
    // here, as the fused executor does after its producer settles: this is the one settlement
    // point shared by presented and discarded direct writes, and nothing else on the direct
    // route polls the GUI pool. A contained pool means the read's completion failed; the
    // write is then not presented.
    if (m_gui && m_gui->Targets().Poll() == VulkanGuiTargetPoolStatus::CONTAINED)
      direct.discard = true;
    const auto* record = lifecycle.Record(acquired.index);
    if (!direct.discard && transfer.disposition == Receipt::ACCEPTED && transfer.receipt &&
        transfer.receipt->directOutput == std::optional{identity} &&
        transfer.receipt->guiContent == prepared.guiContent &&
        transfer.receipt->binding.outputTransformGeneration == prepared.input.outputTransformGeneration &&
        transfer.receipt->binding.realizationGeneration == prepared.input.realizationGeneration &&
        transfer.receipt->directDependency && transfer.receipt->directDependency->IsValid() &&
        (prepared.input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
         (prepared.input.outputTransform.nativePqPolicy.has_value() &&
          prepared.input.outputTransform.MatchesHdrOutputFormat(swapchain.Format()) &&
          transfer.receipt->encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
          transfer.receipt->format == swapchain.Format() &&
          QualifyVulkanPqInputEnvelope(prepared.input.outputTransform, transfer.receipt->signalEnvelope,
              acquired.imageGeneration, acquired.imageGeneration).IsValid())) &&
        record && record->directProducerCompletion == transfer.receipt->directDependency->Token())
    {
      direct.ready = *transfer.receipt->directDependency;
      direct.qualifiedRpuRenderInputAttached = transfer.receipt->qualifiedRpuRenderInputAttached;
    }
    else
      direct.discard = true;
  }
  if (!direct.discard && direct.ready)
    return Status::COMPOSITION_COMPLETE;
  const auto release = lifecycle.ReleaseCompletedDirectWrite(swapchain, direct.target, *direct.completion);
  if (release != VulkanWaylandFrameStatus::SUCCESS)
    return Status::PENDING;
  // Release proved the exact writer complete. A writer that had not completed when the
  // producer settled leaves its GUI read pending; retire it before this transaction, its
  // only owner on the direct route, is reset.
  if (m_gui)
    static_cast<void>(m_gui->Targets().Poll());
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
      "VULKAN-F15-DIRECT phase=RELEASE ticket={} swapchain={} index={} serial={}",
      ticket.identity.value, acquired.swapchainGeneration, acquired.index, acquired.acquireSerial);
  m_preparedVideoGui.reset();
  return Status::COMPLETE;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressJoinedPreparation(
    CRenderManager* renderManager, bool videoDetach) noexcept
{
  using Status = VulkanRuntimeFrameCoordinatorStatus;
  using Receipt = VulkanRuntimeVideoGraph::JoinedReceiptDisposition;
  using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
  if (!m_preparedVideoGui || !m_preparedVideoGui->joinedOutput || !m_video ||
      (!m_output && !m_pqOutput) || !m_gui)
    return Status::INVALID_INPUT;
  auto& prepared = *m_preparedVideoGui;
  auto& output = *prepared.joinedOutput;
  const auto& ticket = prepared.snapshot.workTicket;
  const auto producer = m_video->ReconcileJoinedPreparation(ticket);
  if (producer.status == RendererCompletionReconcileStatus::CPU_BUSY ||
      producer.status == RendererCompletionReconcileStatus::PENDING)
    return Status::PENDING;
  const auto outputStatus = output.Poll();
  if (outputStatus == VulkanOutputTargetPoolStatus::PENDING)
    return Status::PENDING;
  const bool authoritative = !videoDetach && renderManager &&
      producer.status == RendererCompletionReconcileStatus::SUCCESS &&
      outputStatus == VulkanOutputTargetPoolStatus::COMPLETE &&
      m_gui->Targets().PoolGeneration() == prepared.guiContent.target.poolGeneration &&
      m_gui->Targets().ExecutionContext() == prepared.guiContent.target.executionContext;
  const auto transfer = m_video->TransferJoinedPreparationReceipt(
      authoritative ? renderManager : nullptr, prepared.snapshot, output.Handle());
  if (transfer.disposition == Receipt::BUSY)
    return Status::PENDING;
  if (transfer.disposition == Receipt::ACCEPTED && transfer.receipt)
  {
    auto completed = MakeCompletedJoinedOutput(*transfer.receipt, output,
        prepared.input.outputTransform, prepared.input.outputTransformGeneration,
        prepared.input.realizationGeneration);
    if (completed)
    {
      prepared.completed = std::move(completed);
      prepared.joinedOutput.reset();
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
          "VULKAN-G3-PREPARATION completed=true ticket={} target={}",
          ticket.identity.value, prepared.completed->view.handle.targetGeneration);
      return Status::COMPOSITION_COMPLETE;
    }
  }
  // If the producer reports terminal success but the receipt was not transferred, do not
  // abandon an exact completed lease while the producer may still own that receipt.
  if (transfer.disposition == Receipt::NOT_READY &&
      producer.status == RendererCompletionReconcileStatus::SUCCESS)
    return Status::PENDING;
  if (outputStatus == VulkanOutputTargetPoolStatus::COMPLETE)
  {
    if (output.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
      return Status::PENDING;
  }
  else if (outputStatus != VulkanOutputTargetPoolStatus::CONTAINED && output.IsValid())
  {
    static_cast<void>(output.ContainAfterIssue());
  }
  m_preparedVideoGui.reset();
  return !authoritative || transfer.disposition == Receipt::REVOKED
             ? Status::COMPLETE : Status::COMPOSITION_FAILED;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ProgressQueuedVideoGuiPreparation(
    CRenderManager& renderManager, uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) noexcept
{
  const bool joinedInFlight = m_preparedVideoGui && (m_preparedVideoGui->joinedOutput || m_preparedVideoGui->direct);
  const bool revoked = m_preparedVideoGui &&
      (m_preparedVideoGui->direct || m_preparedVideoGui->joinedOutput || (m_preparedVideoGui->completed &&
                                         m_preparedVideoGui->completed->joinedProducer)) &&
      ((outputTransformGeneration && m_preparedVideoGui->input.outputTransformGeneration !=
                                         outputTransformGeneration) ||
       (realizationGeneration && m_preparedVideoGui->input.realizationGeneration !=
                                    realizationGeneration));
  const auto status = revoked ? ProgressQueuedVideoGuiPreparationImpl(nullptr, true)
                              : ProgressQueuedVideoGuiPreparationImpl(&renderManager, false);
  // Receipt transfer or terminal containment frees the producer independently of
  // native output presentation. Notify only after graph operations have returned.
  if (joinedInFlight && m_video && !m_video->JoinedSubmissionBlocksCapacity())
    renderManager.NotifyBackendCapacityChanged();
  return status;
}

namespace
{
// Called only for an accepted native submission (presentation status SUBMITTED). The
// submission itself moves the output target out of COMPLETE/SHADER_READ_ONLY, so the
// completed output's IsValid() (which requires an unconsumed libplacebo write) is the
// admission evidence, not a submission observation: it is necessarily false here. The
// record is keyed by the exact output handle (pool, slot and slot generation, target,
// image, execution context) and work ticket that the accepted frame selected.
template<typename Output>
const char* JoinedNativeSubmissionMismatch(const Output& output,
                                           const VulkanRuntimeFrameInput& input) noexcept
{
  if (!output.joinedProducer)
    return "NOT_JOINED";
  if (!output.view.handle.IsValid() || !output.workTicket || !output.workTicket->IsValid())
    return "OUTPUT_IDENTITY";
  if (output.joinedProducer->ticket != *output.workTicket ||
      output.joinedProducer->outputHandle != output.view.handle)
    return "PRODUCER_IDENTITY";
  if (!input.videoFrame)
    return "NO_ACCEPTED_FRAME";
  if (output.workTicket != input.videoFrame->workTicket)
    return "WORK_TICKET";
  if (input.videoFrame->joinedOutput != std::optional{output.view.handle})
    return "OUTPUT_HANDLE";
  return nullptr;
}

void LogJoinedNativeSubmission(const char* mismatch, uint64_t ticket) noexcept
{
  // Transition-keyed diagnostic only; never consulted for admission.
  static thread_local const char* last = "UNSET";
  if (mismatch == last)
    return;
  last = mismatch;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(KODI::UTILS::VideoDiagnosticCategory::RUNTIME, LOGDEBUG,
      "VULKAN-G3-PAUSED-REFRESH phase=SUBMISSION_NOTE ticket={} recorded={} mismatch={}", ticket,
      mismatch == nullptr, mismatch ? mismatch : "NONE");
}
} // namespace

void VulkanRuntimeFrameCoordinator::NoteJoinedNativeSubmission(
    const VulkanCompletedSdrOutput& output) noexcept
{
  const char* mismatch = JoinedNativeSubmissionMismatch(output, m_input);
  LogJoinedNativeSubmission(mismatch, output.workTicket ? output.workTicket->identity.value : 0);
  // A pool output submission is now the latest presentation, not an earlier direct write.
  m_lastDirectPresentation.reset();
  if (!mismatch)
    m_lastSubmittedJoinedOutput = output.view.handle;
}

void VulkanRuntimeFrameCoordinator::NoteJoinedNativeSubmission(
    const VulkanCompletedPqOutput& output) noexcept
{
  const char* mismatch = JoinedNativeSubmissionMismatch(output, m_input);
  LogJoinedNativeSubmission(mismatch, output.workTicket ? output.workTicket->identity.value : 0);
  // A pool output submission is now the latest presentation, not an earlier direct write.
  m_lastDirectPresentation.reset();
  if (!mismatch)
    m_lastSubmittedJoinedOutput = output.view.handle;
}

bool VulkanRuntimeFrameCoordinator::JoinedSelectionAlreadySubmitted(
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanRuntimeFrameInput& input) const noexcept
{
  return JoinedSelectionSubmissionMismatch(snapshot, input) == nullptr;
}

const char* VulkanRuntimeFrameCoordinator::JoinedSelectionSubmissionMismatch(
    const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (!m_gui)
    return "GUI_GRAPH";
  if (!m_input.videoFrame)
    return "NO_ACCEPTED_FRAME";
  if (!m_input.videoFrame->geometry)
    return "NO_ACCEPTED_GEOMETRY";
  if (!m_lastVideoGuiTransaction)
    return "NO_VIDEO_GUI_TRANSACTION";
  if (!m_lastSubmittedJoinedOutput)
    return "NO_SUBMITTED_OUTPUT";
  if (m_input.videoFrame->joinedOutput != m_lastSubmittedJoinedOutput)
    return "SUBMITTED_OUTPUT";
  if (m_input.videoFrame->workTicket != std::optional{snapshot.workTicket})
    return "WORK_TICKET";
  if (m_input.videoFrame->geometry->semanticIdentity != snapshot.geometry.semantic.identity)
    return "GEOMETRY";
  if (m_input.outputTransformGeneration != input.outputTransformGeneration)
    return "OUTPUT_TRANSFORM_GENERATION";
  if (m_input.realizationGeneration != input.realizationGeneration)
    return "REALIZATION_GENERATION";
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  const auto& prior = *m_lastVideoGuiTransaction;
  if (!gui)
    return "NO_GUI_CONTENT";
  if (gui->target.poolGeneration != prior.guiTarget.poolGeneration ||
      gui->target.executionContext != prior.guiTarget.executionContext)
    return "GUI_POOL";
  if (gui->contentGeneration != prior.guiContentGeneration)
    return "GUI_CONTENT_GENERATION";
  return nullptr;
}

bool VulkanRuntimeFrameCoordinator::HeldJoinedOutputCurrent(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_gui || !m_input.videoFrame || !m_input.videoFrame->joinedOutput ||
      m_input.videoFrame->workTicket != std::optional{ticket} || !m_lastSubmittedJoinedOutput ||
      m_input.videoFrame->joinedOutput != m_lastSubmittedJoinedOutput ||
      !m_lastVideoGuiTransaction || m_lastVideoGuiTransaction->workTicket != std::optional{ticket} ||
      m_input.outputTransformGeneration != outputTransformGeneration ||
      m_input.realizationGeneration != realizationGeneration || m_preparedVideoGui)
    return false;
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  const auto& prior = *m_lastVideoGuiTransaction;
  return gui && gui->target.poolGeneration == prior.guiTarget.poolGeneration &&
         gui->target.executionContext == prior.guiTarget.executionContext &&
         gui->contentGeneration == prior.guiContentGeneration;
}

bool VulkanRuntimeFrameCoordinator::HeldDirectOutputCurrent(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) const noexcept
{
  if (!m_gui || !m_lastDirectPresentation || m_lastDirectPresentation->ticket != ticket ||
      m_lastDirectPresentation->outputTransformGeneration != outputTransformGeneration ||
      m_lastDirectPresentation->realizationGeneration != realizationGeneration || m_preparedVideoGui)
    return false;
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  return gui && *gui == m_lastDirectPresentation->guiContent;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::RetireHeldJoinedLookaheadForGuiRefresh(
    const KODI::VIDEO::VideoPresentationWorkTicket& current) noexcept
{
  using Status = VulkanRuntimeFrameCoordinatorStatus;
  if (!m_gui || !m_preparedVideoGui || !m_lastVideoGuiTransaction || !current.IsValid())
    return Status::INVALID_INPUT;
  auto& prepared = *m_preparedVideoGui;
  const auto& ticket = prepared.snapshot.workTicket;
  const auto& last = *m_lastVideoGuiTransaction;
  // Only a completed joined product that no native submission has consumed. Issued,
  // direct and fused-lane preparations keep their own settlement owners.
  if (prepared.joinedOutput || prepared.direct || !prepared.completed ||
      !prepared.completed->joinedProducer || !prepared.completed->IsValid() ||
      m_lastSubmittedJoinedOutput == std::optional{prepared.completed->view.handle})
    return Status::INVALID_INPUT;
  // The held picture is the last VIDEO_GUI transaction; the look-ahead is a later picture
  // of the same timeline. A new or replaced CURRENT picture never qualifies.
  if (last.workTicket != std::optional{current} || last.source != current.source ||
      ticket == current || ticket.source.epoch != current.source.epoch ||
      ticket.source.timelineGeneration != current.source.timelineGeneration ||
      ticket.source.sequence <= current.source.sequence)
    return Status::INVALID_INPUT;
  // GUI content changed since the held picture's transaction. Unchanged content needs no
  // refresh, and the look-ahead stays for resume.
  const auto gui = m_gui->Targets().CurrentContentIdentity();
  if (!gui || (gui->target.poolGeneration == last.guiTarget.poolGeneration &&
               gui->target.executionContext == last.guiTarget.executionContext &&
               gui->contentGeneration == last.guiContentGeneration))
    return Status::INVALID_INPUT;
  if (prepared.completed->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
    return Status::PENDING;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::RUNTIME, LOGDEBUG,
      "VULKAN-G3-PAUSED-REFRESH phase=LOOKAHEAD_RETIRED held={} lookahead={} "
      "guiGeneration={} heldGuiGeneration={}",
      current.identity.value, ticket.identity.value, gui->contentGeneration,
      last.guiContentGeneration);
  m_preparedVideoGui.reset();
  m_deferredPreparedVideoGuiTicket.reset();
  m_retiredJoinedLookahead = ticket;
  return Status::COMPLETE;
}

void VulkanRuntimeFrameCoordinator::ReleaseRetiredJoinedLookahead(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket, const char* reason) noexcept
{
  if (m_retiredJoinedLookahead != std::optional{ticket})
    return;
  m_retiredJoinedLookahead.reset();
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(KODI::UTILS::VideoDiagnosticCategory::RUNTIME, LOGDEBUG,
      "VULKAN-G3-PAUSED-REFRESH phase=LOOKAHEAD_RELEASED ticket={} reason={}",
      ticket.identity.value, reason ? reason : "UNSPECIFIED");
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
  if (m_preparedVideoGui->direct)
    return ProgressDirectJoinedPreparation(renderManager, videoDetach);
  if (m_preparedVideoGui->joinedOutput)
    return ProgressJoinedPreparation(renderManager, videoDetach);
  if (m_preparedVideoGui->completed && m_preparedVideoGui->completed->joinedProducer)
  {
    auto& prepared = *m_preparedVideoGui;
    const bool authoritative = !videoDetach && renderManager && m_gui &&
        prepared.completed->IsValid() &&
        renderManager->ValidateVideoPresentationPreparationSnapshot(prepared.snapshot, false) &&
        m_gui->Targets().PoolGeneration() == prepared.guiContent.target.poolGeneration &&
        m_gui->Targets().ExecutionContext() == prepared.guiContent.target.executionContext &&
        prepared.completed->guiContentIdentity == std::optional{prepared.guiContent};
    if (authoritative)
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    if (prepared.completed->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    m_preparedVideoGui.reset();
    m_deferredPreparedVideoGuiTicket.reset();
    return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  }

  const auto& snapshot = m_preparedVideoGui->snapshot;
  auto* executor = m_preparedVideoGui->input.outputTransform.surfaceEncoding ==
                           KODI::VIDEO::OutputSurfaceEncoding::PQ
                       ? (m_pqOutput ? m_pqOutput->FusedPreparationExecutor() : nullptr)
                       : (m_output ? &m_output->FusedPreparationExecutor() : nullptr);
  if (!executor)
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (executor->State() == VulkanFusedOutputExecutorStatus::CONTAINED)
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (executor->State() == VulkanFusedOutputExecutorStatus::PENDING)
  {
    const auto state = executor->Reconcile();
    if (state == VulkanFusedOutputExecutorStatus::PENDING)
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    if (state != VulkanFusedOutputExecutorStatus::COMPLETE)
    {
      if (state == VulkanFusedOutputExecutorStatus::CONTAINED)
        m_composition->ContainDescriptorAfterIssue(std::move(m_preparationDescriptor),
                                                   executor->AcceptedCompletion());
      return state != VulkanFusedOutputExecutorStatus::CONTAINED && videoDetach
                 ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                 : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_preparedVideoGui->completed = executor->TakeCompleted();
    m_preparationDescriptor.reset();
    if (!m_preparedVideoGui->completed || !m_preparedVideoGui->completed->IsValid() ||
        m_preparedVideoGui->completed->compositionMode != VulkanCompositionMode::VIDEO_GUI ||
        m_preparedVideoGui->completed->videoSourceIdentity !=
            std::optional{snapshot.workTicket.source} ||
        m_preparedVideoGui->completed->workTicket !=
            std::optional{snapshot.workTicket} ||
        m_preparedVideoGui->completed->fieldOutputOperation != snapshot.fieldOutputOperation ||
        m_preparedVideoGui->completed->guiContentIdentity !=
            std::optional{m_preparedVideoGui->guiContent} ||
        !SameOutputTransform(m_preparedVideoGui->completed->transform,
                             m_preparedVideoGui->input.outputTransform) ||
        m_preparedVideoGui->completed->outputTransformGeneration !=
            m_preparedVideoGui->input.outputTransformGeneration ||
        m_preparedVideoGui->completed->realizationGeneration !=
            m_preparedVideoGui->input.realizationGeneration)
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
          : executor->HasGuiLeaseFor(m_preparedVideoGui->guiContent);
  const bool liveTicket = !videoDetach && renderManager &&
      renderManager->GetVideoPresentationWorkTicketState(snapshot.workTicket) ==
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID;
  const bool ordinarySnapshot = liveTicket &&
      renderManager->ValidateVideoPresentationPreparationSnapshot(snapshot);
  // The GPU command has already been accepted; a CURRENT-to-PAST transition is
  // not in itself revocation of that exact completed preparation. Require the
  // existing retained presentation authority AND an adopted source publication,
  // so a stranded prepared producer result cannot hold the output indefinitely.
  bool retainedSnapshot = false;
  bool retainedAuthority = false;
  bool retainedGuiSuperseded = false;
  if (!ordinarySnapshot && liveTicket && guiRuntimeStillExact && guiSnapshotStillExact &&
      m_pqOutput && !m_output && m_video && m_composition && m_preparedVideoGui->completed &&
      !snapshot.fieldOutputOperation &&
      m_preparedVideoGui->input.outputTransform.surfaceEncoding ==
          KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      renderManager->ValidateRetainedVideoPresentationPreparationSnapshot(snapshot))
  {
    retainedAuthority = true;
    const auto& frame = m_preparedVideoGui->input.videoFrame;
    const auto currentGui = m_gui->Targets().CurrentContentIdentity();
    retainedGuiSuperseded = currentGui &&
        currentGui->target.poolGeneration == m_preparedVideoGui->guiContent.target.poolGeneration &&
        currentGui->target.executionContext ==
            m_preparedVideoGui->guiContent.target.executionContext &&
        currentGui->contentGeneration > m_preparedVideoGui->guiContent.contentGeneration;
    if (frame && frame->geometry && !retainedGuiSuperseded)
    {
      const auto publication = m_video->ObserveCurrentAndExactPublication(
          snapshot.workTicket.source, std::nullopt,
          snapshot.workTicket.rendererExecutionGeneration);
      if (publication.status != VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED)
        return VulkanRuntimeFrameCoordinatorStatus::PENDING;
      retainedSnapshot = publication.exact &&
          publication.exact->key.workTicket == std::optional{snapshot.workTicket} &&
          publication.exact->IsCurrentFor(
              m_composition->ExecutionContext(), snapshot.workTicket.source,
              frame->geometry->compositionResourceIdentity.targetGeneration,
              frame->geometry->compositionResourceIdentity.imageGeneration);
    }
  }
  const bool stillAuthoritative = liveTicket && (ordinarySnapshot || retainedSnapshot) &&
      guiRuntimeStillExact && guiSnapshotStillExact;

  if (!stillAuthoritative)
  {
    const auto source = snapshot.workTicket.source;
    const auto ticket = snapshot.workTicket.identity.value;
    if (m_preparedVideoGui->completed)
    {
      const auto released = m_preparedVideoGui->completed->lease.RetireComplete();
      if (released != VulkanOutputTargetPoolStatus::RETIRED)
        return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    }
    m_preparedVideoGui.reset();
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-VIDEO-PREPARATION phase=CANCELLED result=RETIRED reason={} "
        "source={}:{}:{} ticket={} gpuWorkTerminal=true",
        videoDetach                                       ? "VIDEO_GRAPH_DETACH_AUTHORITY_REVOKED"
        : !liveTicket                                     ? "LIVE_TICKET_REVOKED"
        : !guiRuntimeStillExact || !guiSnapshotStillExact  ? "GUI_SNAPSHOT_AUTHORITY_INVALID"
        : retainedGuiSuperseded                           ? "RETAINED_GUI_CONTENT_SUPERSEDED"
        : retainedAuthority                               ? "RETAINED_EXACT_TARGET_UNAVAILABLE"
                                                           : "LIVE_SNAPSHOT_STALE",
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
  if (m_deferredPreparedVideoGuiTicket &&
      !IsExactDeferredPreparedVideoGuiSelection(selectedInput))
    m_deferredPreparedVideoGuiTicket.reset();
  if (IsRejectedPqVideoInput(selectedInput) || !m_preparedVideoGui ||
      !m_preparedVideoGui->completed || !m_preparedVideoGui->completed->IsValid() ||
      !m_video || !m_gui || !m_composition ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      selectedInput.compositionMode != VulkanCompositionMode::VIDEO_GUI ||
      !selectedInput.videoExpected || !selectedInput.videoFrame ||
      !selectedInput.videoFrame->workTicket)
    return false;

  auto& prepared = *m_preparedVideoGui;
  const auto& frame = *selectedInput.videoFrame;
  const auto& snapshot = prepared.snapshot;
  const auto current = renderManager.GetVideoPresentationInfo();
  const bool joined = prepared.completed->joinedProducer.has_value();
  const auto joinedFrame = joined ? ResolveSelectedJoinedVideoFrame(
      renderManager, current, selectedInput.outputTransformGeneration,
      selectedInput.realizationGeneration) : std::nullopt;
  if (!frame.IsValid() || (joined ?
      (!joinedFrame || frame.joinedOutput != std::optional{prepared.completed->view.handle} ||
       frame.joinedOutput != joinedFrame->joinedOutput ||
       frame.geometry != joinedFrame->geometry || frame.placement != joinedFrame->placement) :
      (frame.joinedOutput || !prepared.input.videoFrame ||
       frame.geometry != prepared.input.videoFrame->geometry ||
       frame.fieldOperation != prepared.input.videoFrame->fieldOperation ||
       frame.placement != prepared.input.videoFrame->placement)))
    return false;
  const bool exactCurrent = current.valid && current.current &&
      current.identity == snapshot.workTicket.source &&
      current.workTicket == std::optional{snapshot.workTicket};
  const bool exactRetained = !exactCurrent && !joined && m_pqOutput && !m_output &&
      !snapshot.fieldOutputOperation &&
      prepared.input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      renderManager.ValidateRetainedVideoPresentationPreparationSnapshot(snapshot);
  const VulkanLogicalCompositionContract selectedLogicalComposition{
      m_composition ? m_composition->ExecutionContext() : GraphicsExecutionContextIdentity{},
      {selectedInput.outputTransform.outputWidth, selectedInput.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT,
      m_composition ? m_composition->WorkingDomain().mode
                    : VulkanCompositionWorkingMode::SDR_LINEAR_BT709,
      selectedInput.guiReferenceWhiteIsSdr, selectedInput.guiPremultipliedAlpha};
  const auto selectedOutputTransform = [&]() -> std::optional<VulkanOutputTransformContract> {
    if (selectedInput.outputTransform.logicalComposition)
      return selectedInput.outputTransform.logicalComposition ==
                     std::optional{selectedLogicalComposition}
                 ? std::optional{selectedInput.outputTransform}
                 : std::nullopt;
    return BindOutputTransformToLogicalComposition(selectedInput.outputTransform,
                                                   selectedLogicalComposition);
  }();
  if ((!exactCurrent && !exactRetained) ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          KODI::VIDEO::VideoPresentationWorkTicketState::VALID ||
      (!exactRetained && !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot)) ||
      frame.source != snapshot.workTicket.source || frame.workTicket !=
          std::optional{snapshot.workTicket} || !frame.geometry ||
      frame.fieldOperation != snapshot.fieldOutputOperation ||
      frame.rendererExecutionGeneration != snapshot.workTicket.rendererExecutionGeneration ||
      frame.runtimeGeneration != snapshot.workTicket.runtimeGeneration ||
      selectedInput.outputTransformGeneration != prepared.input.outputTransformGeneration ||
      selectedInput.realizationGeneration != prepared.input.realizationGeneration ||
      !selectedOutputTransform ||
      !SameOutputTransform(*selectedOutputTransform, prepared.input.outputTransform) ||
      selectedInput.guiColor.model != prepared.input.guiColor.model ||
      selectedInput.guiColor.primaries != prepared.input.guiColor.primaries ||
      selectedInput.guiColor.transfer != prepared.input.guiColor.transfer ||
      selectedInput.guiColor.qualification != prepared.input.guiColor.qualification ||
      selectedInput.guiReferenceWhiteNits != prepared.input.guiReferenceWhiteNits ||
      selectedInput.guiReferenceWhiteIsSdr != prepared.input.guiReferenceWhiteIsSdr ||
      selectedInput.guiPremultipliedAlpha != prepared.input.guiPremultipliedAlpha)
    return false;

  if (!joined)
  {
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
  }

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
  if (guiSuperseded && !joined)
  {
    // The exact prepared encoded output is no longer useful once its immutable GUI input has
    // been superseded. Retire that output lease only after its fused GPU completion.
    if (prepared.completed->lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED)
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
      m_deferredPreparedVideoGuiTicket.reset();
      return false;
    }
    return false;
  }

  // The output publication is the existing handoff to the presentation graph. Do not evict a
  // current output or publish over outstanding SDR readers. Keep the exact prepared output and
  // its leases intact until that publication slot becomes available on a later owner pass.
  if (prepared.input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
  {
    if (!m_pqOutput || !m_pqOutput->Publication().CanPublish())
    {
      m_deferredPreparedVideoGuiTicket = snapshot.workTicket;
      return false;
    }
  }
  else
  {
    // The existing output mailbox may relinquish a GUI-only result to exact selected
    // video. Never evict an outstanding reader or another video publication here.
    if (joined && m_output && m_output->Publication().Current() &&
        !m_output->Publication().Current()->videoSourceIdentity &&
        m_output->Publication().ReaderCount() == 0)
      static_cast<void>(m_output->Publication().Retire());
    if (!m_output || m_output->Publication().Current() ||
        m_output->Publication().ReaderCount() != 0)
    {
      m_deferredPreparedVideoGuiTicket = snapshot.workTicket;
      return false;
    }
  }

  const auto publishPreparedOutput = [&]() noexcept {
    if (prepared.input.outputTransform.surfaceEncoding ==
        KODI::VIDEO::OutputSurfaceEncoding::PQ)
    {
      auto wrapped = m_pqOutput->WrapFusedOutput(std::move(*prepared.completed));
      if (!wrapped)
        return false;
      const auto result = m_pqOutput->Publication().TryPublish(*wrapped);
      if (result != VulkanCompletedPqOutputPublication::PublishResult::PUBLISHED &&
          wrapped->lease.IsValid())
        static_cast<void>(wrapped->lease.RetireComplete());
      return result == VulkanCompletedPqOutputPublication::PublishResult::PUBLISHED;
    }

    auto wrapped = m_output->WrapFusedOutput(std::move(*prepared.completed));
    if (!wrapped)
      return false;
    const auto result = m_output->Publication().TryPublish(*wrapped);
    if (result != VulkanCompletedSdrOutputPublication::PublishResult::PUBLISHED)
    {
      if (wrapped->lease.IsValid())
        static_cast<void>(wrapped->lease.RetireComplete());
      return false;
    }
    return true;
  };
  if (exactRetained &&
      !renderManager.ValidateRetainedVideoPresentationPreparationSnapshot(snapshot))
    return false;
  const auto adoptedOutputTargetGeneration = prepared.completed->view.handle.targetGeneration;
  if (!publishPreparedOutput())
  {
    // The publication owner rejected the already-completed lease. Keep the failure closed and
    // retire that exact output rather than leaving a moved-from prepared transaction behind.
    if (prepared.completed && prepared.completed->lease.IsValid())
      static_cast<void>(prepared.completed->lease.RetireComplete());
    m_preparedVideoGui.reset();
    m_deferredPreparedVideoGuiTicket.reset();
    m_preparationDescriptor.reset();
    return false;
  }

  if (joined)
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
        "VULKAN-G3-SELECTION adopted=true ticket={} target={}",
        snapshot.workTicket.identity.value, adoptedOutputTargetGeneration);
  const auto adoptedGuiContentGeneration = prepared.guiContent.contentGeneration;
  const auto adoptedSource = snapshot.workTicket.source;
  const auto adoptedTicket = snapshot.workTicket.identity.value;
  // The encoded output becomes the existing publication owner here, without executing
  // StartImpl() or creating a physical composition image. The graph transaction is complete:
  // both composition and output processing already completed before this publication transfer.
  // Native submission and physical presentation authority remain owned by their existing
  // presentation paths. G2's independent same-video GUI refresh gate reads this baseline to
  // distinguish new GUI content from the adopted snapshot. Carry the exact prepared GUI lineage;
  // never substitute content current at adoption time.
  const LastVideoGuiTransaction adoptedTransaction{
      frame.source, frame.workTicket, frame.fieldOperation, frame.placement,
      prepared.guiContent.target,
      prepared.guiContent.contentGeneration, frame.rendererExecutionGeneration,
      frame.runtimeGeneration, selectedInput.outputTransformGeneration,
      selectedInput.realizationGeneration};
  m_preparedVideoGui.reset();
  m_deferredPreparedVideoGuiTicket.reset();
  m_input = selectedInput;
  m_lastVideoGuiTransaction = adoptedTransaction;
  m_lastAcceptedCompositionMode = VulkanCompositionMode::VIDEO_GUI;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION phase=ADOPTED source={}:{}:{} ticket={} "
      "outputTargetGeneration={} guiContentGeneration={} outputPublished=true "
      "nativePermit=false retainedContinuation={}",
      adoptedSource.epoch, adoptedSource.sequence, adoptedSource.timelineGeneration, adoptedTicket,
      adoptedOutputTargetGeneration, adoptedGuiContentGeneration, exactRetained);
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
  for (auto& transaction : m_fusedTransactions)
    if (transaction)
      releaseFromInput(transaction->input);
  if (m_preparedVideoGui)
    releaseFromInput(m_preparedVideoGui->input);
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
  for (auto& transaction : m_fusedTransactions)
    if (transaction)
      releaseFromInput(transaction->input);
  if (m_preparedVideoGui)
    releaseFromInput(m_preparedVideoGui->input);

  return released;
}

bool VulkanRuntimeFrameCoordinator::IsRejectedPqVideoInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  return m_rejectedPqVideoTicket && input.videoFrame &&
         input.videoFrame->workTicket == m_rejectedPqVideoTicket;
}

bool VulkanRuntimeFrameCoordinator::HasUnconsumedAcceptedVideoInput(
    const VulkanRuntimeFrameInput& input) const noexcept
{
  if (IsRejectedPqVideoInput(input) || m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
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
         candidate.joinedOutput != accepted.joinedOutput ||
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
  if (IsRejectedPqVideoInput(input) ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || !m_gui ||
      m_pendingVideo || QueuedVideoGuiWorkTicket() != retainedQueued ||
      (retainedQueued && !HasOnlyRetainedQueuedVideoGuiOwnership(*retainedQueued) &&
       !HasOnlyRetainedQueuedSdrVideoGuiOwnership(*retainedQueued)) ||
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
  if (IsRejectedPqVideoInput(input) || m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || !m_gui || !m_video ||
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
  // No newer GUI snapshot, placement or capacity notification can re-authorize
  // an already rejected exact picture. A new work ticket is a different input.
  if (IsVideoCompositionMode(input.compositionMode) && IsRejectedPqVideoInput(input))
    return m_state;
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

  // A completed queued VIDEO_GUI result is already the exact fused work for its selected
  // source. If the previous publication still occupies the single publication slot, keep that
  // result and let the existing owner/presentation progression release the slot. Starting a
  // second composition for the same immutable transaction here would duplicate GPU work and
  // strand the prepared target lease. A later owner pass retries adoption after the publication
  // consumer has moved or retired the predecessor. Nonmatching or GUI-superseded preparations
  // retain the ordinary current-frame composition path.
  if (m_deferredPreparedVideoGuiTicket)
  {
    if (IsExactDeferredPreparedVideoGuiSelection(input))
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    m_deferredPreparedVideoGuiTicket.reset();
  }

  // A joined selection never authorizes a read from the raw video pool. If its
  // output is still prepared, adoption is the sole next action. An accepted
  // selection remains an observation, not authority for a second GPU issue.
  if (IsVideoCompositionMode(input.compositionMode) && input.videoFrame &&
      input.videoFrame->joinedOutput)
  {
    const auto& frame = *input.videoFrame;
    const auto* prepared = PreparedVideoGuiOutput();
    const auto matchesPublished = [&](const auto& published) {
      return published && published->IsValid() && published->joinedProducer &&
          frame.joinedOutput == std::optional{published->view.handle} &&
          frame.workTicket == published->workTicket &&
          input.outputTransformGeneration == published->outputTransformGeneration &&
          input.realizationGeneration == published->realizationGeneration;
    };
    const bool exactPrepared = prepared && prepared->joinedProducer &&
        frame.joinedOutput == std::optional{prepared->view.handle} &&
        frame.workTicket == prepared->workTicket &&
        input.outputTransformGeneration == prepared->outputTransformGeneration &&
        input.realizationGeneration == prepared->realizationGeneration;
    const bool exactPublished =
        (m_output && matchesPublished(m_output->Publication().Current())) ||
        (m_pqOutput && matchesPublished(m_pqOutput->Publication().Current()));
    const bool exactAlreadySubmitted = m_lastSubmittedJoinedOutput &&
        frame.joinedOutput == m_lastSubmittedJoinedOutput && m_input.videoFrame &&
        frame.workTicket == m_input.videoFrame->workTicket &&
        frame.geometry == m_input.videoFrame->geometry &&
        input.outputTransformGeneration == m_input.outputTransformGeneration &&
        input.realizationGeneration == m_input.realizationGeneration;
    if (input.videoExpected && frame.IsValid() &&
        (exactPrepared || exactPublished || exactAlreadySubmitted))
      return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    rejection = VulkanVideoAdmissionRejection::EXACT_PUBLICATION_LOST;
    return VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
  }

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
      else if (m_composition->Extent().width != frame->geometry->targetExtent.width ||
               m_composition->Extent().height != frame->geometry->targetExtent.height)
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

  // PQ video output requires the immutable RenderManager work ticket for the exact
  // fused execution and publication. Reject incomplete input before issuing GPU work.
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

  // The native coordinator has only fused physical execution routes. An unrealized
  // core owns no output executor yet; wait for realization rather than borrowing
  // GUI/video input or falling through to the retired split composition path.
  const auto encoding = effectiveInput.outputTransform.surfaceEncoding;
  const bool sdrFusedRoute = encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR && m_output;
  const bool pqFusedRoute = encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
                            m_pqOutput && m_pqOutput->FusedExecutor();
  if (!sdrFusedRoute && !pqFusedRoute)
  {
    if (!m_output && !m_pqOutput && input.realizationGeneration == 0 &&
        (encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR ||
         encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ))
      return VulkanRuntimeFrameCoordinatorStatus::WAITING_FOR_REALIZATION;

    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-FUSED_OUTPUT result=REJECTED boundary=EXECUTION_AUTHORITY "
        "surfaceEncoding={} sdrGraph={} pqGraph={} pqFusedExecutor={} realizationGeneration={}",
        static_cast<int>(encoding), m_output != nullptr, m_pqOutput != nullptr,
        m_pqOutput && m_pqOutput->FusedExecutor(), input.realizationGeneration);
    return VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  }

  // Select a bounded executor lane before acquiring any source, GUI or output lease. The lane
  // index becomes part of this transaction's owner record and is never inferred again from
  // whichever executor happens to be idle during completion observation.
  const auto outputLane = pqFusedRoute ? m_pqOutput->AvailableNormalLane()
                                       : m_output->AvailableNormalLane();
  const bool outputTargetAvailable = pqFusedRoute
                                         ? m_pqOutput->Targets().HasFreeTarget()
                                         : m_output->Targets().HasFreeTarget();
  if (!outputLane || !outputTargetAvailable ||
      PendingFusedTransactionCount() >= MAX_PENDING_FUSED_TRANSACTIONS)
    return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;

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
  std::optional<VulkanGuiCurrentContentIdentity> guiContentSnapshot;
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
    guiContentSnapshot = VulkanGuiCurrentContentIdentity{
        guiContentIdentity, guiContentGeneration, guiView.ImageGeneration(),
        guiView.NavigationMutationIdentity(), guiView.InputIdentity(),
        guiView.ApplicationIteration(), guiView.NavigationEventWatermark(),
        guiView.WatermarkInputIdentity(), guiView.WatermarkApplicationIteration()};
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
  const auto* const selectedExecutor = pqFusedRoute
                                          ? m_pqOutput->FusedExecutor(*outputLane)
                                          : m_output->FusedExecutor(*outputLane);
  const auto executorState = selectedExecutor ? selectedExecutor->State()
                                               : VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  if (executorState != VulkanFusedOutputExecutorStatus::IDLE)
  {
    m_compositionDescriptor.reset();
    m_input = inputBeforeAdmission;
    return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
  }
  const VulkanLogicalCompositionContract logicalComposition{
      m_composition->ExecutionContext(),
      {effectiveInput.outputTransform.outputWidth, effectiveInput.outputTransform.outputHeight},
      VulkanGuiWorkingTargetContract::FORMAT, workingDomain.mode,
      effectiveInput.guiReferenceWhiteIsSdr, effectiveInput.guiPremultipliedAlpha};
  const auto boundTransform = effectiveInput.outputTransform.logicalComposition
      ? (effectiveInput.outputTransform.logicalComposition ==
                 std::optional{logicalComposition}
             ? std::optional{effectiveInput.outputTransform}
             : std::nullopt)
      : BindOutputTransformToLogicalComposition(effectiveInput.outputTransform,
                                                logicalComposition);
  if (!boundTransform)
  {
    CLog::Log(LOGERROR,
              "VULKAN_FUSED_OUTPUT result=REJECTED boundary=LOGICAL_TRANSFORM_BIND "
              "surfaceEncoding={} outputTransformGeneration={} realizationGeneration={}",
              static_cast<int>(effectiveInput.outputTransform.surfaceEncoding),
              effectiveInput.outputTransformGeneration, effectiveInput.realizationGeneration);
    m_compositionDescriptor.reset();
    m_input = inputBeforeAdmission;
    return VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }
  effectiveInput.outputTransform = *boundTransform;
  m_input = effectiveInput;
  const auto transactionSlot = std::find_if(
      m_fusedTransactions.begin(), m_fusedTransactions.end(),
      [](const auto& transaction) { return !transaction.has_value(); });
  if (transactionSlot == m_fusedTransactions.end() || m_nextFusedTransactionIdentity == 0 ||
      m_nextFusedTransactionIdentity == std::numeric_limits<uint64_t>::max())
  {
    m_compositionDescriptor.reset();
    m_input = inputBeforeAdmission;
    return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
  }
  VulkanFusedOutputRequest request{
      std::move(compositionInput), *boundTransform, effectiveInput.outputTransformGeneration,
      effectiveInput.realizationGeneration,
      FusedEncodingForTransform(*boundTransform)};
  std::size_t actualOutputLane = *outputLane;
  const auto fusedStatus = pqFusedRoute
                               ? m_pqOutput->ExecuteFused(std::move(request), actualOutputLane)
                               : m_output->ExecuteFused(std::move(request), actualOutputLane);
  m_lastFusedOutputStatusForDiagnostics = fusedStatus;
  auto* const fusedExecutor = pqFusedRoute ? m_pqOutput->FusedExecutor(actualOutputLane)
                                           : m_output->FusedExecutor(actualOutputLane);
  m_lastFusedOutputFailureForDiagnostics = fusedExecutor
                                               ? fusedExecutor->LastFailureForDiagnostics()
                                               : "EXECUTOR_UNAVAILABLE";
  if (fusedStatus != VulkanFusedOutputExecutorStatus::PENDING)
  {
    CLog::Log(LOGERROR,
              "VULKAN_FUSED_OUTPUT result=REJECTED boundary=EXECUTE status={} failure={} "
              "encoding={} compositionMode={} outputTransformGeneration={} "
              "realizationGeneration={} source={}:{}:{} ticket={} guiLease={} videoLease={}",
              static_cast<int>(fusedStatus),
              m_lastFusedOutputFailureForDiagnostics,
              static_cast<int>(effectiveInput.outputTransform.surfaceEncoding),
              static_cast<int>(compositionMode), effectiveInput.outputTransformGeneration,
              effectiveInput.realizationGeneration,
              effectiveInput.videoFrame ? effectiveInput.videoFrame->source.epoch : 0,
              effectiveInput.videoFrame ? effectiveInput.videoFrame->source.sequence : 0,
              effectiveInput.videoFrame ? effectiveInput.videoFrame->source.timelineGeneration : 0,
              effectiveInput.videoFrame && effectiveInput.videoFrame->workTicket
                  ? effectiveInput.videoFrame->workTicket->identity.value : 0,
              compositionInput.guiLease.IsValid(),
              compositionInput.videoLease && compositionInput.videoLease->IsValid());
    if (fusedExecutor && fusedExecutor->State() == VulkanFusedOutputExecutorStatus::CONTAINED)
    {
      m_composition->ContainDescriptorAfterIssue(std::move(m_compositionDescriptor),
                                                 fusedExecutor->AcceptedCompletion());
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_compositionDescriptor.reset();
    m_input = inputBeforeAdmission;
    // Signal rejection happens before command recording or submission. The fused
    // executor has released its provisional leases; there is no producer to drain.
    // Restrict discard authority to ordinary active progressive video, as before.
    if (pqFusedRoute && effectiveInput.allowRejectedPqVideoRetirement &&
        IsVideoCompositionMode(compositionMode) && effectiveInput.videoFrame &&
        effectiveInput.videoFrame->IsValid() && effectiveInput.videoFrame->workTicket &&
        !effectiveInput.videoFrame->fieldOperation &&
        !effectiveInput.videoFrame->candidateAuthorization &&
        !effectiveInput.videoFrame->candidateInputRetentionLease &&
        (fusedStatus == VulkanFusedOutputExecutorStatus::UNKNOWN_PQ_INPUT_ENVELOPE ||
         fusedStatus == VulkanFusedOutputExecutorStatus::PQ_INPUT_OUT_OF_SIGNAL_DOMAIN) &&
        !FusedExecutionOwnsWork(fusedExecutor))
    {
      m_rejectedPqVideoTicket = effectiveInput.videoFrame->workTicket;
      if (m_lastVideoGuiTransaction &&
          m_lastVideoGuiTransaction->workTicket == m_rejectedPqVideoTicket)
        m_lastVideoGuiTransaction.reset();
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO, "VULKAN-FUSED-PQ result=REJECTED_PRE_ISSUE ticket={} status={}",
          m_rejectedPqVideoTicket->identity.value, static_cast<int>(fusedStatus));
      return m_state;
    }
    if (fusedStatus == VulkanFusedOutputExecutorStatus::OUTPUT_UNAVAILABLE ||
        fusedStatus == VulkanFusedOutputExecutorStatus::SOURCE_READ_UNAVAILABLE)
      return VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY;
    return IsVideoCompositionMode(compositionMode)
               ? VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE
               : VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
  }
  const auto transactionIdentity = m_nextFusedTransactionIdentity++;
  transactionSlot->emplace(PendingFusedOutputTransaction{
      transactionIdentity, effectiveInput, std::move(m_compositionDescriptor), pqFusedRoute,
      guiContentSnapshot, m_diagnosticTransactionIdentity, actualOutputLane,
      fusedExecutor ? fusedExecutor->OutputHandle() : VulkanOutputTargetHandle{},
      fusedExecutor ? fusedExecutor->CompletionToken() : VulkanCompletionToken{},
      fusedExecutor ? fusedExecutor->AcceptedCompletion() : VulkanGpuCompletionDependency{},
      std::nullopt, std::nullopt, false});
  m_fusedOutputPending = true;
  SyncFusedTransactionSummary();
  m_lastAcceptedCompositionMode = compositionMode;
  m_state = VulkanRuntimeFrameCoordinatorStatus::PENDING;
  // Only an accepted fused submission can satisfy this logical composition demand.
  // Rejected requests above must never extinguish it.
  if (ordinaryGuiDemand)
  {
    const VulkanLogicalCompositionContract logicalComposition{
        m_composition->ExecutionContext(),
        {effectiveInput.outputTransform.outputWidth, effectiveInput.outputTransform.outputHeight},
        VulkanGuiWorkingTargetContract::FORMAT, workingDomain.mode,
        effectiveInput.guiReferenceWhiteIsSdr, effectiveInput.guiPremultipliedAlpha};
    static_cast<void>(m_guiPresentationDemand.Accept(*ordinaryGuiDemand, logicalComposition));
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
  const int compositionBefore = -1; // retired split composition executor
  const int outputBefore = -1; // retired split SDR executor
  const auto result = ReconcileImpl();
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(result),
        static_cast<uint16_t>(KODI::UTILS::FlightGenericSdrPresentReason::
                                  FRAME_COORDINATOR_RECONCILE_RESULT),
        {diagnosticOpportunityIdentity, static_cast<uint64_t>(stateBefore),
         static_cast<uint64_t>(result), static_cast<uint64_t>(m_state),
         static_cast<uint64_t>(compositionBefore + 1),
         0 /* retired split composition state */,
         0 /* retired split composition completion */,
         0, // retired split SDR executor
         static_cast<uint64_t>(m_output && m_output->Publication().Current().has_value()),
         0, // retired intermediate publication
         0, // retired pending intermediate
         (static_cast<uint64_t>(outputBefore + 1) << 16U)});
  return result;
}

std::optional<VulkanCompletionToken> VulkanRuntimeFrameCoordinator::ObservePendingSdrOutputForTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(ticket);
  if (!transaction || transaction->pq || !m_output || m_pqOutput || m_preparedVideoGui ||
      m_preparationDescriptor ||
      transaction->input.selectedSdrDependencyContinuation != std::optional{ticket} ||
      !CanReconcileAcceptedSdrVideo(ticket.runtimeGeneration))
    return std::nullopt;
  return ObserveExactFusedVideoOutput(ticket);
}

std::optional<VulkanCompletionToken> VulkanRuntimeFrameCoordinator::ObservePendingPqOutputForTicket(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(ticket);
  if (!transaction || !transaction->pq || !m_pqOutput || m_output ||
      !CanObservePqContinuationWithQueuedPreparation())
    return std::nullopt;
  const auto token = ObserveExactFusedVideoOutput(ticket);
  if (!token)
    return std::nullopt;
  if (m_preparedVideoGui)
  {
    const auto& prepared = *m_preparedVideoGui;
    const auto* const executor = m_pqOutput->FusedExecutor(transaction->outputLane);
    if (!executor ||
        prepared.completed->view.handle.slot == executor->OutputHandle().slot ||
        prepared.snapshot.workTicket == ticket || prepared.snapshot.workTicket.source == ticket.source ||
        prepared.input.outputTransformGeneration != transaction->input.outputTransformGeneration ||
        prepared.input.realizationGeneration != transaction->input.realizationGeneration)
      return std::nullopt;
  }
  return token;
}

std::optional<VulkanPendingFusedVideoOutputRead>
VulkanRuntimeFrameCoordinator::ObservePendingVideoOutputRead(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(ticket);
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !transaction ||
      transaction != OldestPendingFusedTransaction() || transaction->outputPublished ||
      transaction->publicationRevokedForVideoDetach || m_pendingVideo ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested ||
      (transaction->pq ? (!m_pqOutput || m_pqOutput->Publication().Current())
                       : (!m_output || m_output->Publication().Current())))
    return std::nullopt;
  const auto token = transaction->pq ? ObservePendingPqOutputForTicket(ticket)
                                     : ObservePendingSdrOutputForTicket(ticket);
  const auto dependency = ObservePendingFusedExecutionDependency(ticket);
  if (!token || !dependency || !dependency->IsValid() || dependency->Token() != *token ||
      !transaction->outputHandle.IsValid() || !transaction->input.outputTransformGeneration ||
      !transaction->input.realizationGeneration)
    return std::nullopt;
  return VulkanPendingFusedVideoOutputRead{ticket, transaction->identity,
      transaction->outputHandle, *dependency, transaction->input.outputTransformGeneration,
      transaction->input.realizationGeneration, transaction->pq};
}

VulkanFusedOutputExecutor* VulkanRuntimeFrameCoordinator::FindPendingVideoOutputReadExecutor(
    const VulkanPendingFusedVideoOutputRead& binding) noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(binding.ticket);
  // Settlement and cancellation must still reach their original owner after admission
  // closes (for example, after producer settlement or runtime revocation).
  if (!transaction || transaction->identity != binding.transactionIdentity ||
      transaction->pq != binding.pq || transaction->outputPublished ||
      transaction->outputHandle != binding.handle ||
      transaction->completionDependency != binding.producer ||
      transaction->completion != binding.producer.Token() ||
      transaction->input.outputTransformGeneration != binding.outputTransformGeneration ||
      transaction->input.realizationGeneration != binding.realizationGeneration)
    return nullptr;
  auto* const executor = binding.pq
      ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane) : nullptr)
      : (m_output ? m_output->FusedExecutor(transaction->outputLane) : nullptr);
  return executor && executor->State() == VulkanFusedOutputExecutorStatus::PENDING &&
         executor->OutputHandle() == binding.handle &&
         executor->AcceptedCompletion() == binding.producer &&
         executor->CompletionToken() == binding.producer.Token() ? executor : nullptr;
}

std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
VulkanRuntimeFrameCoordinator::ReservePendingPqPresentationIdentity(
    const VulkanPendingFusedVideoOutputRead& binding) noexcept
{
  if (!binding.pq || !m_pqOutput ||
      ObservePendingVideoOutputRead(binding.ticket) != std::optional{binding})
    return std::nullopt;
  auto* const transaction = FindPendingFusedTransaction(binding.ticket);
  if (!transaction || !FindPendingVideoOutputReadExecutor(binding) ||
      binding.ticket.runtimeGeneration != m_pqOutput->RuntimeGeneration() ||
      binding.handle.executionContext != m_pqOutput->ExecutionContext())
    return std::nullopt;
  auto& publication = m_pqOutput->Publication();
  if (transaction->pqPublicationReservation)
    return publication.ReservedIdentity() == transaction->pqPublicationReservation
               ? transaction->pqPublicationReservation : std::nullopt;
  const auto& handle = binding.handle;
  KODI::VIDEO::VideoPresentationOutputIdentity identity{
      binding.ticket.identity, binding.ticket.source, 0,
      handle.poolGeneration, static_cast<uint64_t>(handle.slot), handle.slotGeneration,
      handle.targetGeneration, handle.imageGeneration, handle.executionContext.contextGeneration,
      m_pqOutput->CandidateIdentity().value, m_pqOutput->RuntimeGeneration(), std::nullopt,
      binding.producer.Token().timelineValue, binding.outputTransformGeneration};
  transaction->pqPublicationReservation = publication.ReservePendingIdentity(identity);
  return transaction->pqPublicationReservation;
}

std::optional<VulkanPqPresentationRpuEvidence>
VulkanRuntimeFrameCoordinator::ObservePendingPqRpuEvidence(
    const KODI::VIDEO::VideoPresentationPermit& permit) noexcept
{
  if (!permit.IsValid() || !m_pqOutput ||
      m_pqOutput->Publication().ReservedIdentity() != std::optional{permit.output})
    return std::nullopt;
  const auto binding = ObservePendingVideoOutputRead(permit.workTicket);
  const auto* transaction = FindPendingFusedTransaction(permit.workTicket);
  if (!binding || !binding->pq || !transaction ||
      transaction->pqPublicationReservation != std::optional{permit.output})
    return std::nullopt;
  const auto* executor = FindPendingVideoOutputReadExecutor(*binding);
  return executor ? executor->ObservePendingPqRpuEvidence(permit) : std::nullopt;
}

void VulkanRuntimeFrameCoordinator::ReleasePqPublicationReservation(
    PendingFusedOutputTransaction& transaction) noexcept
{
  if (m_pqOutput && transaction.pqPublicationReservation)
    static_cast<void>(m_pqOutput->Publication().CancelReservedIdentity(
        *transaction.pqPublicationReservation));
  transaction.pqPublicationReservation.reset();
}

bool VulkanRuntimeFrameCoordinator::ReservePendingPqPresentationCopy(
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit, VulkanOutputTargetView& view) noexcept
{
  view = {};
  if (!binding.pq || !m_pqOutput || !permit.IsValid() ||
      permit.workTicket != binding.ticket || permit.outputRetentionLeaseIdentity ||
      permit.output.fieldOutputOperation ||
      ObservePendingVideoOutputRead(binding.ticket) != std::optional{binding})
    return false;
  auto* const transaction = FindPendingFusedTransaction(binding.ticket);
  if (!transaction || transaction->pqNativeCopyPermit || transaction->pqNativeCopySubmitted ||
      transaction->pqPublicationReservation != std::optional{permit.output} ||
      m_pqOutput->Publication().ReservedIdentity() != std::optional{permit.output})
    return false;
  if (!ReservePendingVideoOutputRead(binding, view))
    return false;
  transaction->pqNativeCopyPermit = permit;
  return true;
}

bool VulkanRuntimeFrameCoordinator::MarkPendingPqPresentationCopySubmitted(
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const VulkanAcceptedTransferContinuation& accepted) noexcept
{
  auto* const executor = FindPendingVideoOutputReadExecutor(binding);
  auto* const transaction = FindPendingFusedTransaction(binding.ticket);
  if (!executor || !transaction || !transaction->pqNativeCopyPermit ||
      transaction->pqNativeCopySubmitted)
    return false;
  if (transaction->pqNativeCopyPermit != std::optional{permit} ||
      !m_pqOutput || m_pqOutput->Publication().ReservedIdentity() != std::optional{permit.output})
  {
    // This call follows native queue issue. An identity mismatch cannot prove non-issue.
    executor->ContainPendingOutputReadAfterIssue();
    return false;
  }
  if (!executor->MarkPendingOutputReadSubmitted(accepted))
    return false;
  transaction->pqNativeCopySubmitted = true;
  return true;
}

bool VulkanRuntimeFrameCoordinator::ReservePendingVideoOutputRead(
    const VulkanPendingFusedVideoOutputRead& binding, VulkanOutputTargetView& view) noexcept
{
  view = {};
  if (ObservePendingVideoOutputRead(binding.ticket) != std::optional{binding})
    return false;
  auto* const executor = FindPendingVideoOutputReadExecutor(binding);
  return executor && executor->ReservePendingOutputRead(binding.handle, binding.producer, view);
}

bool VulkanRuntimeFrameCoordinator::RecordPendingVideoOutputReadBarrier(
    const VulkanPendingFusedVideoOutputRead& binding, const VulkanCommandRecording& recording,
    VkImageLayout oldLayout, VkImageLayout newLayout) noexcept
{
  auto* const executor = FindPendingVideoOutputReadExecutor(binding);
  return executor && executor->RecordPendingOutputReadBarrier(recording, oldLayout, newLayout);
}

bool VulkanRuntimeFrameCoordinator::CancelUnsubmittedPendingVideoOutputRead(
    const VulkanPendingFusedVideoOutputRead& binding) noexcept
{
  auto* const executor = FindPendingVideoOutputReadExecutor(binding);
  if (!executor || !executor->CancelUnsubmittedPendingOutputRead())
    return false;
  if (auto* const transaction = FindPendingFusedTransaction(binding.ticket))
    transaction->pqNativeCopyPermit.reset();
  return true;
}

bool VulkanRuntimeFrameCoordinator::MarkPendingVideoOutputReadSubmitted(
    const VulkanPendingFusedVideoOutputRead& binding,
    const VulkanAcceptedTransferContinuation& accepted) noexcept
{
  auto* const executor = FindPendingVideoOutputReadExecutor(binding);
  const auto* const transaction = FindPendingFusedTransaction(binding.ticket);
  if (executor && transaction && transaction->pqNativeCopyPermit)
  {
    // A native copy must settle through its exact permit-bearing path.
    executor->ContainPendingOutputReadAfterIssue();
    return false;
  }
  return executor && executor->MarkPendingOutputReadSubmitted(accepted);
}

void VulkanRuntimeFrameCoordinator::ContainPendingVideoOutputReadAfterIssue(
    const VulkanPendingFusedVideoOutputRead& binding) noexcept
{
  if (auto* const executor = FindPendingVideoOutputReadExecutor(binding))
    executor->ContainPendingOutputReadAfterIssue();
}

std::optional<VulkanCompletionToken> VulkanRuntimeFrameCoordinator::ObserveExactFusedVideoOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
{
  const auto* const transaction = FindPendingFusedTransaction(ticket);
  if (!ticket.IsValid() || !transaction || !m_composition || !m_video ||
      !transaction->input.videoExpected ||
      !IsVideoCompositionMode(transaction->input.compositionMode) ||
      !transaction->input.videoFrame || !transaction->input.videoFrame->IsValid() ||
      transaction->input.videoFrame->fieldOperation ||
      transaction->input.videoFrame->candidateAuthorization ||
      transaction->input.videoFrame->candidateInputRetentionLease ||
      transaction->input.videoFrame->workTicket != std::optional{ticket} ||
      transaction->input.videoFrame->source != ticket.source || !transaction->descriptor ||
      transaction->input.outputTransform.surfaceEncoding != (transaction->pq
          ? KODI::VIDEO::OutputSurfaceEncoding::PQ : KODI::VIDEO::OutputSurfaceEncoding::SDR))
    return std::nullopt;
  const auto* const executor = transaction->pq
                                   ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane)
                                                 : nullptr)
                                   : (m_output ? m_output->FusedExecutor(transaction->outputLane)
                                               : nullptr);
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::PENDING ||
      !executor->CompletionToken().IsValid() || !executor->HasAcceptedVideoRead(ticket, false) ||
      executor->CompletionToken() != transaction->completion ||
      executor->OutputHandle() != transaction->outputHandle ||
      executor->AcceptedCompletion() != transaction->completionDependency ||
      (HasGuiCompositionInput(transaction->input.compositionMode) &&
       (!transaction->expectedGuiContent ||
        !executor->OwnsPendingGuiReadFor(*transaction->expectedGuiContent))))
    return std::nullopt;
  return executor->CompletionToken();
}

std::optional<VulkanCompletionToken>
VulkanRuntimeFrameCoordinator::ObservePendingFrameExecutionCompletion() const noexcept
{
  if (!m_composition || m_pendingVideo ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !m_fusedOutputPending)
    return std::nullopt;

  uint64_t earliestIdentity = std::numeric_limits<uint64_t>::max();
  std::optional<VulkanCompletionToken> earliestToken;
  for (const auto& transaction : m_fusedTransactions)
  {
    if (!transaction || transaction->identity >= earliestIdentity)
      continue;
    const auto* const executor = transaction->pq
                                    ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane)
                                                  : nullptr)
                                    : (m_output ? m_output->FusedExecutor(transaction->outputLane)
                                                : nullptr);
    if (executor && executor->State() == VulkanFusedOutputExecutorStatus::PENDING &&
        executor->HasOutputLease() && executor->CompletionToken().IsValid() &&
        executor->AcceptedCompletion().IsValid() &&
        executor->AcceptedCompletion().Token() == executor->CompletionToken() &&
        transaction->completion == executor->CompletionToken() &&
        transaction->completionDependency == executor->AcceptedCompletion() &&
        transaction->outputHandle == executor->OutputHandle())
    {
      earliestIdentity = transaction->identity;
      earliestToken = executor->CompletionToken();
    }
  }
  return earliestToken;
}

bool VulkanRuntimeFrameCoordinator::CanReconcileAcceptedSdrVideo(
    uint64_t runtimeGeneration) const noexcept
{
  if (!runtimeGeneration || !m_video || !m_composition || !m_output || m_pendingVideo ||
      m_firstCandidateSdrObservationBinding || m_firstCandidateSdrPublishedBinding ||
      m_firstCandidateSdrCancellationRequested || !ObservePendingFrameExecutionCompletion())
    return false;

  return std::any_of(m_fusedTransactions.begin(), m_fusedTransactions.end(),
                     [runtimeGeneration](const auto& transaction) {
                       return transaction && !transaction->pq &&
                              transaction->input.videoExpected &&
                              IsVideoCompositionMode(transaction->input.compositionMode) &&
                              transaction->input.videoFrame &&
                              transaction->input.videoFrame->IsValid() &&
                              transaction->input.videoFrame->runtimeGeneration ==
                                  runtimeGeneration &&
                              transaction->input.outputTransform.surfaceEncoding ==
                                  KODI::VIDEO::OutputSurfaceEncoding::SDR;
                     });
}

bool VulkanRuntimeFrameCoordinator::HasPendingGuiOnlySdr() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING ||
      HasPendingVideoGraphAttachment() || !m_output || !m_composition)
    return false;

  return HasPendingFusedGuiOnlyOutput(false);
}

bool VulkanRuntimeFrameCoordinator::HasPendingGuiOnlyPq() const noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || m_pendingVideo ||
      HasPendingVideoGraphAttachment() || !m_pqOutput ||
      !m_composition)
    return false;

  return HasPendingFusedGuiOnlyOutput(true);
}

bool VulkanRuntimeFrameCoordinator::HasPendingFusedGuiOnlyOutput(bool pq) const noexcept
{
  if (!m_composition)
    return false;
  for (const auto& transaction : m_fusedTransactions)
  {
    if (!transaction || transaction->pq != pq ||
        transaction->input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
        transaction->input.videoExpected || transaction->input.videoFrame ||
        transaction->input.outputTransform.surfaceEncoding !=
            (pq ? KODI::VIDEO::OutputSurfaceEncoding::PQ
                : KODI::VIDEO::OutputSurfaceEncoding::SDR) ||
        !transaction->input.outputTransform.logicalComposition ||
        !transaction->input.outputTransform.logicalComposition->IsValid() ||
        m_composition->ExecutionContext() !=
            (pq ? m_pqOutput->ExecutionContext() : m_output->ExecutionContext()))
      continue;
    const auto* const executor = pq
                                     ? m_pqOutput->FusedExecutor(transaction->outputLane)
                                     : m_output->FusedExecutor(transaction->outputLane);
    if (transaction->outputPublished ||
        (executor && executor->State() == VulkanFusedOutputExecutorStatus::PENDING &&
         executor->HasOutputLease() && executor->CompletionToken().IsValid()) ||
        (executor && executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
         executor->HasCompletedResult()))
      return true;
  }
  return false;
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

  // Observe only exact commands already issued by the active candidate. The fused route owns a
  // single output command and therefore has no separate pending composition target or SDR
  // executor submission. It still reconciles through the same coordinator and transfers the
  // exact completed output from the ordinary mailbox into the candidate-scoped publication
  // before the native presenter can select it.
  const bool transactionExact = CanObserveFirstCandidateGuiOnlySdr(binding);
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
  if (!m_fusedOutputPending)
    return m_state;
  const auto status = Reconcile(diagnosticOpportunityIdentity);
  if (status != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return status;
  return AdoptPublishedFirstCandidateGuiOnlySdr(binding)
             ? VulkanRuntimeFrameCoordinatorStatus::COMPLETE
             : m_state;
}

bool VulkanRuntimeFrameCoordinator::RetireSupersededFirstCandidateGuiOnlySdrPublication(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  const auto* const transaction = OldestPendingFusedTransaction();
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested ||
      m_firstCandidateSdrPublishedBinding ||
      (m_firstCandidateSdrObservationBinding &&
       m_firstCandidateSdrObservationBinding != std::optional{binding}) ||
      !m_output || !m_composition || m_pendingVideo || m_input.videoExpected ||
      m_input.videoFrame || m_input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_input.outputTransform.logicalComposition ||
      !m_input.outputTransform.logicalComposition->IsValid() ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !transaction ||
      PendingFusedTransactionCount() != 1 ||
      m_fusedOutputPq || !m_fusedExpectedGuiContent ||
      !m_fusedExpectedGuiContent->IsValid() || m_output->Publication().ReaderCount() != 0)
    return false;

  const auto& current = m_output->Publication().Current();
  if (!current || !current->IsValid() || current->videoSourceIdentity || current->workTicket ||
      current->fieldOutputOperation || !current->guiContentIdentity ||
      *current->guiContentIdentity == *m_fusedExpectedGuiContent ||
      current->executionContext != m_composition->ExecutionContext() ||
      current->outputTransformGeneration != m_input.outputTransformGeneration ||
      current->realizationGeneration != m_input.realizationGeneration ||
      current->logicalComposition != transaction->input.outputTransform.logicalComposition ||
      current->view.extent.width != transaction->input.outputTransform.outputWidth ||
      current->view.extent.height != transaction->input.outputTransform.outputHeight)
    return false;

  const auto* const executor = m_output->FusedExecutor(transaction->outputLane);
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::PENDING ||
      !executor->HasOutputLease() || !executor->HasPendingCompletionToken() ||
      !executor->CompletionToken().IsValid() ||
      !executor->OwnsPendingGuiReadFor(*m_fusedExpectedGuiContent))
    return false;

  // Publication::Retire is the existing ownership boundary. It refuses to release a result
  // while any native presentation consumer still holds its read lease.
  return m_output->Publication().Retire();
}

bool VulkanRuntimeFrameCoordinator::CanObserveFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) const noexcept
{
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested || !m_output ||
      !m_composition || m_pendingVideo || m_input.videoExpected || m_input.videoFrame ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      m_output->Publication().ReaderCount() != 0)
    return false;

  if (m_firstCandidateSdrPublishedBinding)
    return m_firstCandidateSdrPublishedBinding == std::optional{binding} &&
           m_firstCandidateSdrObservationBinding == std::optional{binding} &&
           m_firstCandidateSdrPublication.Current() &&
           m_firstCandidateSdrPublication.Current()->IsValid();
  if (m_firstCandidateSdrObservationBinding &&
      m_firstCandidateSdrObservationBinding != std::optional{binding})
    return false;
  const auto* const transaction = OldestPendingFusedTransaction();
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING || !transaction ||
      PendingFusedTransactionCount() != 1 ||
      m_output->Publication().Current())
    return false;

  const bool commonOutputContract =
      m_input.outputTransform.logicalComposition &&
      m_input.outputTransform.logicalComposition->IsValid() &&
      m_input.outputTransform.logicalComposition->executionContext ==
          m_composition->ExecutionContext();
  if (!commonOutputContract)
    return false;

  if (m_fusedOutputPending)
  {
    const auto* const executor = m_output->FusedExecutor(transaction->outputLane);
    return !m_fusedOutputPq && m_fusedExpectedGuiContent &&
           m_fusedExpectedGuiContent->IsValid() && executor && executor->State() ==
               VulkanFusedOutputExecutorStatus::PENDING && executor->HasOutputLease() &&
           executor->HasPendingCompletionToken() && executor->CompletionToken().IsValid() &&
           executor->OwnsPendingGuiReadFor(*m_fusedExpectedGuiContent);
  }

  return false;
}

bool VulkanRuntimeFrameCoordinator::IsValidFirstCandidateGuiOnlySdrOutput(
    const VulkanCompletedSdrOutput& output) const noexcept
{
  if (!m_output || !m_composition || m_pendingVideo || m_input.videoExpected || m_input.videoFrame ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY || m_fusedOutputPq ||
      m_input.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR ||
      !m_input.outputTransform.logicalComposition ||
      !m_input.outputTransform.logicalComposition->IsValid())
    return false;

  if (!output.IsValid() || output.source.IsValid() || output.videoSourceIdentity ||
      output.workTicket || output.fieldOutputOperation || !output.guiContentIdentity ||
      !output.guiContentIdentity->IsValid() ||
      output.logicalComposition != m_input.outputTransform.logicalComposition ||
      output.executionContext != m_composition->ExecutionContext() ||
      output.view.handle.executionContext != m_composition->ExecutionContext() ||
      output.outputTransformGeneration != m_input.outputTransformGeneration ||
      output.realizationGeneration != m_input.realizationGeneration ||
      output.view.extent.width != m_input.outputTransform.outputWidth ||
      output.view.extent.height != m_input.outputTransform.outputHeight)
    return false;

  // The completed output carries the exact nine-field GUI snapshot identity consumed by its
  // fused command. ReconcileFusedOutput already joined it to m_fusedExpectedGuiContent before
  // publishing; after completion that transaction-local expectation is intentionally cleared.
  return true;
}

bool VulkanRuntimeFrameCoordinator::CanAdoptPublishedFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) const noexcept
{
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested ||
      (m_firstCandidateSdrObservationBinding &&
       m_firstCandidateSdrObservationBinding != std::optional{binding}) ||
      m_firstCandidateSdrPublication.Current() || m_firstCandidateSdrPublishedBinding ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE || m_fusedOutputPending || !m_output ||
      m_output->Publication().ReaderCount() != 0 || !m_output->Publication().Current())
    return false;

  return IsValidFirstCandidateGuiOnlySdrOutput(*m_output->Publication().Current());
}

bool VulkanRuntimeFrameCoordinator::IsFirstCandidateGuiOnlySdrOutputReady(
    const VulkanFirstCandidateSdrBinding& binding) const noexcept
{
  if (!binding.IsValid() || m_firstCandidateSdrCancellationRequested ||
      m_firstCandidateSdrObservationBinding != std::optional{binding} ||
      m_firstCandidateSdrPublishedBinding != std::optional{binding} ||
      !m_firstCandidateSdrPublication.Current())
    return false;

  return IsValidFirstCandidateGuiOnlySdrOutput(*m_firstCandidateSdrPublication.Current());
}

bool VulkanRuntimeFrameCoordinator::AdoptPublishedFirstCandidateGuiOnlySdr(
    const VulkanFirstCandidateSdrBinding& binding) noexcept
{
  if (!CanAdoptPublishedFirstCandidateGuiOnlySdr(binding))
    return false;

  if (!m_output->Publication().TransferCurrentTo(m_firstCandidateSdrPublication))
    return false;
  m_firstCandidateSdrObservationBinding = binding;
  m_firstCandidateSdrPublishedBinding = binding;
  m_firstCandidateSdrCancellationRequested = false;
  return IsFirstCandidateGuiOnlySdrOutputReady(binding);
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
  // The fused transaction has one output command and no physical composition target or
  // split-stage "SDR submitted" flag. Accept exact candidate cancellation while that command
  // is outstanding, but keep its output lease until the ordinary owner observes the exact GPU
  // completion. ReconcileFusedOutput() then retires the completed generic publication without
  // transferring it to candidate or presentation authority.
  if (m_fusedOutputPending && !m_fusedOutputPq &&
      m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING && m_output && m_composition &&
      PendingFusedTransactionCount() == 1 && OldestPendingFusedTransaction() &&
      m_input.compositionMode == VulkanCompositionMode::GUI_ONLY && !m_input.videoExpected &&
      !m_input.videoFrame &&
      m_input.outputTransform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      !m_output->Publication().Current() && m_output->Publication().ReaderCount() == 0 &&
      !m_firstCandidateSdrPublication.Current() && !m_firstCandidateSdrPublishedBinding)
  {
    const auto* const transaction = OldestPendingFusedTransaction();
    const auto* const executor = transaction
                                     ? m_output->FusedExecutor(transaction->outputLane)
                                     : nullptr;
    const bool submitted = executor &&
                           executor->State() == VulkanFusedOutputExecutorStatus::PENDING &&
                           executor->HasOutputLease() &&
                           executor->HasPendingCompletionToken() &&
                           executor->CompletionToken().IsValid();
    const bool completed = executor &&
                           executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
                           executor->HasCompletedResult();
    if (submitted || completed)
      return true;
  }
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
  // Preserve the existing supersession gate: no independent split transaction exists.
  const bool lifecycleQuiescent = m_state == VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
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
        "publicationPresent={} publicationValid={} publicationVideo={} "
        "handleMatches={} readers={} requestedOwner={} requestedRuntime={} "
        "requestedTargetGeneration={}",
        runtimeValid, targetValid, handleValid, bindingPresent, bindingConsistent, bindingMatches,
        m_firstCandidateSdrCancellationRequested, static_cast<int>(m_state), false,
        false,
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

bool VulkanRuntimeFrameCoordinator::CancelObservedFirstCandidateGuiOnlySdr() noexcept
{
  return m_firstCandidateSdrObservationBinding &&
         CancelFirstCandidateGuiOnlySdr(*m_firstCandidateSdrObservationBinding);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileImpl() noexcept
{
  ProgressFirstCandidateSdrCancellation();
  // StartImpl admits only fused execution. The exact accepted fused transaction is
  // the only source of ordinary frame execution completion, including during drain.
  if (m_fusedOutputPending)
    return ReconcileFusedOutput();
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    CLog::Log(LOGERROR,
              "VULKAN_FUSED_OUTPUT result=REJECTED boundary=RECONCILE_AUTHORITY "
              "reason=PENDING_WITHOUT_FUSED_TRANSACTION");
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }
  return m_state;
}

bool VulkanRuntimeFrameCoordinator::HasAdoptedVideoPqOutput(
    const VulkanRuntimeFrameInput& currentInput) const noexcept
{
  if (!m_pqOutput || m_output || !m_composition || m_fusedOutputPending || m_preparedVideoGui ||
      m_compositionDescriptor || m_preparationDescriptor || HasPendingVideoGraphAttachment() ||
      m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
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
      currentInput.outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      !HasCurrentVideoGuiComposition(currentInput))
    return false;
  const auto& output = m_pqOutput->Publication().Current();
  return output && output->IsValid() && output->logicalComposition &&
         output->workTicket == m_input.videoFrame->workTicket &&
         output->videoSourceIdentity == std::optional{m_input.videoFrame->source} &&
         !output->fieldOutputOperation &&
         output->runtimeGeneration == m_input.videoFrame->runtimeGeneration &&
         output->executionContext == m_composition->ExecutionContext() &&
         output->outputTransformGeneration == currentInput.outputTransformGeneration &&
         output->realizationGeneration == currentInput.realizationGeneration;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcileFusedOutput() noexcept
{
  m_lastFusedOutputJoinFailureForDiagnostics = "NONE";
  if (!HasPendingFusedTransactions())
  {
    m_lastFusedOutputJoinFailureForDiagnostics = "FUSED_LEDGER_EMPTY";
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }

  for (auto& slot : m_fusedTransactions)
  {
    if (!slot)
      continue;
    auto& transaction = *slot;
    const auto retireTransaction = [&]() noexcept {
      ReleasePqPublicationReservation(transaction);
      slot.reset();
    };

    if (transaction.pqOutputForRetirement)
    {
      auto& output = *transaction.pqOutputForRetirement;
      if (!output.lease.IsValid() ||
          output.lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
        continue;
      transaction.pqOutputForRetirement.reset();
      retireTransaction();
      continue;
    }

    // Once a prior exact join has failed, remaining work still owns its resources and must
    // complete through its own token. It can no longer publish into the single-current
    // mailbox; retain the completed lease here until its exact pool retirement succeeds.
    if (transaction.completedForRetirement)
    {
      auto& completed = *transaction.completedForRetirement;
      if (!completed.lease.IsValid() ||
          completed.lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
        continue;
      transaction.completedForRetirement.reset();
      retireTransaction();
      continue;
    }

    auto* const executor = transaction.pq
                               ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction.outputLane)
                                             : nullptr)
                               : (m_output ? m_output->FusedExecutor(transaction.outputLane)
                                           : nullptr);
    if (!executor)
    {
      m_lastFusedOutputJoinFailureForDiagnostics = "TRANSACTION_EXECUTOR_UNAVAILABLE";
      m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
      continue;
    }

    if (!transaction.outputHandle.IsValid() || !transaction.completion.IsValid() ||
        !transaction.completionDependency.IsValid() ||
        transaction.completionDependency.Token() != transaction.completion ||
        (!transaction.outputPublished &&
         (executor->OutputHandle() != transaction.outputHandle ||
          executor->CompletionToken() != transaction.completion ||
          executor->AcceptedCompletion() != transaction.completionDependency)))
    {
      m_lastFusedOutputJoinFailureForDiagnostics = "TRANSACTION_EXECUTION_IDENTITY_MISMATCH";
      m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    }

    if (!transaction.outputPublished)
    {
      const auto progress = transaction.pq
                               ? m_pqOutput->ReconcileFusedExecution(transaction.outputLane)
                               : m_output->ReconcileFusedExecution(transaction.outputLane);
      if (progress == VulkanFusedOutputProgressStatus::PENDING)
      {
        // A dependent copy can retain the image after the original producer command
        // has retired. Its transfer-only recording does not reference this descriptor.
        if (executor->ProducerSettled())
          transaction.descriptor.reset();
        continue;
      }
      if (progress != VulkanFusedOutputProgressStatus::COMPLETE)
      {
        m_lastFusedOutputJoinFailureForDiagnostics =
            progress == VulkanFusedOutputProgressStatus::INVALID_INPUT
                ? "FUSED_GRAPH_RECONCILE_INVALID_INPUT"
                : "FUSED_GRAPH_RECONCILE_EXECUTION_FAILED";
        if (!transaction.pq && m_output)
          m_lastFusedOutputJoinFailureForDiagnostics =
              m_output->LastFusedReconcileFailureForDiagnostics();
        if (executor->State() == VulkanFusedOutputExecutorStatus::CONTAINED)
        {
          if (transaction.descriptor)
            m_composition->ContainDescriptorAfterIssue(
                std::move(transaction.descriptor), executor->AcceptedCompletion());
          retireTransaction(); // The command and descriptor now belong to their exact containment owners.
        }
        else if (executor->State() == VulkanFusedOutputExecutorStatus::IDLE &&
                 !executor->HasPendingCompletionToken() && !executor->HasOutputLease() &&
                 !executor->HasCompletedResult() && !executor->HasGuiLease() &&
                 !executor->HasVideoLease())
        {
          // A pre-issue rejection has no asynchronous owner left to drain. Release the exact
          // descriptor and transaction now; retain all other failures until their executor or
          // completed-output owner reports the corresponding retirement event.
          transaction.descriptor.reset();
          retireTransaction();
        }
        m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
        continue;
      }

      // Reconcile() observed both command and output-target completion. The descriptor is no
      // longer referenced by the submitted command buffer; source and lease provenance remain
      // in this ledger record for FIFO publication and exact joining.
      transaction.descriptor.reset();
    }

    if (transaction.pqNativeCopySubmitted)
    {
      // The transfer has already taken this output's one-shot presentation opportunity.
      // GPU completion returns the lease to this coordinator, not to the rolling mailbox.
      // Native issue/feedback and swapchain release remain separate owners.
      auto completed = executor->TakeCompleted();
      if (!completed)
      {
        m_lastFusedOutputJoinFailureForDiagnostics = "NATIVE_PQ_COPY_RESULT_ABSENT";
        m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
        continue;
      }
      const auto& permit = transaction.pqNativeCopyPermit;
      const bool exact = permit && permit->IsValid() && m_pqOutput &&
          transaction.pqPublicationReservation == std::optional{permit->output} &&
          m_pqOutput->Publication().ReservedIdentity() == std::optional{permit->output} &&
          completed->IsValid() && completed->view.handle == transaction.outputHandle &&
          completed->completion == transaction.completion &&
          completed->workTicket == std::optional{permit->workTicket} &&
          completed->videoSourceIdentity == std::optional{permit->source} &&
          !completed->fieldOutputOperation &&
          completed->guiContentIdentity == transaction.expectedGuiContent &&
          SameOutputTransform(completed->transform, transaction.input.outputTransform) &&
          completed->outputTransformGeneration == transaction.input.outputTransformGeneration &&
          completed->realizationGeneration == transaction.input.realizationGeneration;
      if (!exact)
      {
        m_lastFusedOutputJoinFailureForDiagnostics = "NATIVE_PQ_COPY_RESULT_MISMATCH";
        m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
      }
      // Even a rejected join must retain its actual completed lease until retirement.
      transaction.completedForRetirement.emplace(std::move(*completed));
      if (transaction.completedForRetirement->lease.IsValid() &&
          transaction.completedForRetirement->lease.RetireComplete() ==
              VulkanOutputTargetPoolStatus::RETIRED)
      {
        transaction.completedForRetirement.reset();
        retireTransaction();
      }
      continue;
    }

    if (transaction.publicationRevokedForVideoDetach)
    {
      if (!transaction.completedForRetirement &&
          executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
          executor->HasCompletedResult())
        transaction.completedForRetirement = executor->TakeCompleted();
      if (transaction.completedForRetirement)
      {
        auto& completed = *transaction.completedForRetirement;
        if (completed.lease.IsValid() &&
            completed.lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED)
        {
          transaction.completedForRetirement.reset();
          retireTransaction();
        }
      }
      continue;
    }

    if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING)
    {
      if (transaction.outputPublished)
      {
        const auto joined = ReconcileFusedOutput(transaction, false);
        if (joined == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
        {
          if (transaction.pq)
          {
            auto output = m_pqOutput->Publication().Take();
            if (output)
            {
              transaction.outputPublished = false;
              transaction.pqOutputForRetirement.emplace(std::move(*output));
              if (transaction.pqOutputForRetirement->lease.IsValid() &&
                  transaction.pqOutputForRetirement->lease.RetireComplete() ==
                      VulkanOutputTargetPoolStatus::RETIRED)
              {
                transaction.pqOutputForRetirement.reset();
                retireTransaction();
              }
            }
          }
          else if (m_output->Publication().Retire())
          {
            transaction.outputPublished = false;
            retireTransaction();
          }
        }
        else if (!transaction.outputPublished && !transaction.pqOutputForRetirement)
          retireTransaction();
        continue;
      }
      if (!transaction.completedForRetirement &&
          executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
          executor->HasCompletedResult())
        transaction.completedForRetirement = executor->TakeCompleted();
      if (transaction.completedForRetirement)
      {
        auto& completed = *transaction.completedForRetirement;
        if (completed.lease.IsValid() &&
            completed.lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED)
        {
          transaction.completedForRetirement.reset();
          retireTransaction();
        }
      }
      continue;
    }

    const auto* const oldest = OldestPendingFusedTransaction();
    const bool mayPublish = oldest && oldest->identity == transaction.identity;
    const auto reconciled = ReconcileFusedOutput(transaction, mayPublish);
    if (reconciled == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    {
      // The exact publication now owns the completed output lease and carries all metadata
      // needed by presentation/disposition. Retire the execution transaction record at this
      // transfer boundary so the next completed lane can progress without waiting for WSI
      // consumption of the single-current publication.
      retireTransaction();
    }
    else if (reconciled == VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED)
    {
      m_state = reconciled;
      if (!transaction.outputPublished && !transaction.completedForRetirement &&
          !transaction.pqOutputForRetirement &&
          executor->State() == VulkanFusedOutputExecutorStatus::IDLE)
        retireTransaction();
    }
  }

  SyncFusedTransactionSummary();
  if (HasPendingFusedTransactions())
    return m_state;
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
  {
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
    if (!ActivatePendingVideoGraph())
      m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus
VulkanRuntimeFrameCoordinator::ReconcileFusedOutput(
    PendingFusedOutputTransaction& transaction, bool mayPublish) noexcept
{
  if (!m_composition ||
      (transaction.pq ? (!m_pqOutput || !transaction.input.outputTransform.logicalComposition)
                      : (!m_output || !transaction.input.outputTransform.logicalComposition)))
  {
    m_lastFusedOutputJoinFailureForDiagnostics =
        "FUSED_TRANSACTION_OR_OUTPUT_GRAPH_UNAVAILABLE";
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }

  if (!transaction.outputPublished)
  {
    if (!mayPublish)
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    const auto progress = transaction.pq
                              ? m_pqOutput->PublishCompletedFused(
                                    transaction.outputLane, transaction.pqPublicationReservation)
                              : m_output->PublishCompletedFused(transaction.outputLane);
    if (progress == VulkanFusedOutputProgressStatus::PUBLICATION_OCCUPIED)
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    if (progress != VulkanFusedOutputProgressStatus::COMPLETE)
    {
      m_lastFusedOutputJoinFailureForDiagnostics = "FUSED_PUBLICATION_FAILED";
      return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
    }
    transaction.outputPublished = true;
  }

  const auto& input = transaction.input;
  const auto expectedSource = input.videoFrame
                                  ? std::optional{input.videoFrame->source}
                                  : std::nullopt;
  const auto expectedTicket = input.videoFrame ? input.videoFrame->workTicket : std::nullopt;
  const auto expectedField = input.videoFrame ? input.videoFrame->fieldOperation : std::nullopt;
  const auto exactCommon = [&](const auto& output) -> const char* {
    if (!output.IsValid())
      return "COMPLETED_PUBLICATION_INVALID";
    if (output.source.IsValid())
      return "UNEXPECTED_SOURCE_LEVEL_IDENTITY";
    if (output.logicalComposition != input.outputTransform.logicalComposition)
      return "LOGICAL_COMPOSITION_MISMATCH";
    if (output.videoSourceIdentity != expectedSource)
      return "VIDEO_SOURCE_IDENTITY_MISMATCH";
    if (output.workTicket != expectedTicket)
      return "WORK_TICKET_MISMATCH";
    if (output.fieldOutputOperation != expectedField)
      return "FIELD_OPERATION_MISMATCH";
    if (output.guiContentIdentity != transaction.expectedGuiContent)
      return "GUI_CONTENT_IDENTITY_MISMATCH";
    if (output.executionContext != m_composition->ExecutionContext() ||
        output.view.handle.executionContext != m_composition->ExecutionContext())
      return "EXECUTION_CONTEXT_MISMATCH";
    if (output.view.handle != transaction.outputHandle)
      return "OUTPUT_TARGET_IDENTITY_MISMATCH";
    if (output.completion != transaction.completion)
      return "COMPLETION_TOKEN_MISMATCH";
    if (output.outputTransformGeneration != input.outputTransformGeneration)
      return "OUTPUT_TRANSFORM_GENERATION_MISMATCH";
    if (output.realizationGeneration != input.realizationGeneration)
      return "REALIZATION_GENERATION_MISMATCH";
    if (output.view.extent.width != input.outputTransform.outputWidth ||
        output.view.extent.height != input.outputTransform.outputHeight)
      return "OUTPUT_EXTENT_MISMATCH";
    return nullptr;
  };

  const bool cancelledFirstCandidate =
      !transaction.pq && m_firstCandidateSdrCancellationRequested &&
      m_firstCandidateSdrObservationBinding &&
      m_firstCandidateSdrObservationBinding->IsValid() &&
      !m_firstCandidateSdrPublishedBinding && !m_firstCandidateSdrPublication.Current();
  const auto failJoin = [&](const char* failure) noexcept {
    m_lastFusedOutputJoinFailureForDiagnostics = failure;
    CLog::Log(LOGERROR,
              "VULKAN_FUSED_OUTPUT result=REJECTED boundary=COMPLETED_PUBLICATION_JOIN "
              "reason={} transaction={} source={}:{}:{} ticket={} pq={} realization={} "
              "runtime={}",
              failure, transaction.identity, expectedSource ? expectedSource->epoch : 0,
              expectedSource ? expectedSource->sequence : 0,
              expectedSource ? expectedSource->timelineGeneration : 0,
              expectedTicket ? expectedTicket->identity.value : 0, transaction.pq,
              input.realizationGeneration,
              expectedTicket ? expectedTicket->runtimeGeneration : 0);
    return VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  };

  if (transaction.pq)
  {
    const auto& publication = m_pqOutput->Publication().Current();
    const char* failure = publication ? exactCommon(*publication) : "PQ_PUBLICATION_ABSENT";
    if (!failure && transaction.pqPublicationReservation &&
        publication->ExactPresentationOutputIdentity() != transaction.pqPublicationReservation)
      failure = "PQ_RESERVED_PUBLICATION_IDENTITY_MISMATCH";
    if (!failure && publication->candidate != m_pqOutput->CandidateIdentity())
      failure = "CANDIDATE_IDENTITY_MISMATCH";
    if (!failure && publication->runtimeGeneration != m_pqOutput->RuntimeGeneration())
      failure = "RUNTIME_GENERATION_MISMATCH";
    if (!failure && publication->transfer != input.outputTransform.transfer)
      failure = "TRANSFER_MISMATCH";
    if (!failure && publication->primaries != input.outputTransform.primaries)
      failure = "PRIMARIES_MISMATCH";
    if (!failure && publication->range != input.outputTransform.range)
      failure = "RANGE_MISMATCH";
    if (failure)
    {
      if (!publication)
        return failJoin(failure);
      auto invalid = m_pqOutput->Publication().Take();
      if (!invalid)
        return failJoin(failure);
      transaction.outputPublished = false;
      if (invalid->lease.IsValid() &&
          invalid->lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED)
        return failJoin(failure);
      transaction.pqOutputForRetirement.emplace(std::move(*invalid));
      return failJoin(failure);
    }
  }
  else
  {
    const auto& publication = m_output->Publication().Current();
    const char* failure = publication ? exactCommon(*publication) : "SDR_PUBLICATION_ABSENT";
    if (!failure && publication->view.format != m_output->Targets().Format())
      failure = "OUTPUT_FORMAT_MISMATCH";
    if (failure)
    {
      if (publication && m_output->Publication().Retire())
        transaction.outputPublished = false;
      return failJoin(failure);
    }
  }

  if (cancelledFirstCandidate)
  {
    if (!m_output || m_firstCandidateSdrObservationBinding == std::nullopt ||
        m_output->Publication().ReaderCount() != 0 ||
        !m_output->Publication().Retire())
      return VulkanRuntimeFrameCoordinatorStatus::PENDING;
    transaction.outputPublished = false;
    m_firstCandidateSdrObservationBinding.reset();
    m_firstCandidateSdrCancellationRequested = false;
  }
  return VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
}

bool VulkanRuntimeFrameCoordinator::HasValidPendingTransaction() const noexcept
{
  // Deferred video attachment is authorized only by the exact accepted GUI-only
  // fused transaction. An obsolete intermediate or separate encoder cannot
  // supply execution authority.
  if (!m_composition || m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return false;

  const auto* const transaction = OldestPendingFusedTransaction();
  const bool fusedGuiOnlyInput = transaction && PendingFusedTransactionCount() == 1 &&
      m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING &&
      transaction->input.compositionMode == VulkanCompositionMode::GUI_ONLY &&
      !transaction->input.videoExpected && !transaction->input.videoFrame &&
      transaction->input.outputTransform.IsValid() &&
      transaction->input.outputTransform.logicalComposition &&
      transaction->input.outputTransformGeneration != 0 &&
      transaction->input.realizationGeneration != 0 &&
      transaction->expectedGuiContent && transaction->expectedGuiContent->IsValid();
  const bool fusedDomainMatches =
      transaction && transaction->pq
          ? m_pqOutput && transaction->input.outputTransform.surfaceEncoding ==
                              KODI::VIDEO::OutputSurfaceEncoding::PQ
          : m_output && transaction && transaction->input.outputTransform.surfaceEncoding ==
                            KODI::VIDEO::OutputSurfaceEncoding::SDR;
  const auto* fusedExecutor =
      transaction && transaction->pq
          ? (m_pqOutput ? m_pqOutput->FusedExecutor(transaction->outputLane) : nullptr)
          : (transaction && m_output ? m_output->FusedExecutor(transaction->outputLane) : nullptr);
  const bool fusedExecutorOwnsExactInput =
      fusedGuiOnlyInput && fusedExecutor && transaction->expectedGuiContent &&
      ((fusedExecutor->State() == VulkanFusedOutputExecutorStatus::PENDING &&
        fusedExecutor->HasOutputLease() && fusedExecutor->CompletionToken().IsValid() &&
        fusedExecutor->HasAcceptedGuiReadFor(*transaction->expectedGuiContent)) ||
       (fusedExecutor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
        fusedExecutor->HasCompletedResult() &&
        fusedExecutor->HasGuiLeaseFor(*transaction->expectedGuiContent)));
  return fusedGuiOnlyInput && fusedDomainMatches && fusedExecutorOwnsExactInput;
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
      !m_preparedVideoGui && !m_fusedOutputPending &&
      !FusedLanesOwnWork(m_output, m_pqOutput);
  if (transactionIdle)
  {
    // Only the fused execution lanes consume video. A not-yet-realized output
    // binds the active provider at realization, before exposing execution authority.
    const bool sdrBound = !m_output || m_output->BindVideoProvider(video);
    const bool pqBound = sdrBound && (!m_pqOutput || m_pqOutput->BindVideoProvider(video));
    if (!pqBound)
    {
      if (sdrBound && m_output)
        static_cast<void>(m_output->UnbindVideoProvider(video));
      static_cast<void>(video.CancelPendingAttachment());
      return {VulkanRuntimeVideoGraphAttachDisposition::REJECTED,
              "IMMEDIATE_FUSED_PROVIDER_BIND_FAILED"};
    }
    if (!video.ActivateAttachment())
    {
      if (m_pqOutput)
        static_cast<void>(m_pqOutput->UnbindVideoProvider(video));
      if (m_output)
        static_cast<void>(m_output->UnbindVideoProvider(video));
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
      m_fusedOutputPending || m_preparedVideoGui ||
      FusedLanesOwnWork(nullptr, &output) ||
      output.HasOutstandingOwnership() || !output.CanAcceptComposition())
    return false;
  // PQ preparation can be attached after the runtime's video graph is already ACTIVE. Mirror
  // the provider binding performed by ActivatePendingVideoGraph() for the opposite attachment
  // order so fused VIDEO_GUI execution has the same exact source-read authority either way.
  if (m_video && !output.BindVideoProvider(*m_video))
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
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
      m_preparedVideoGui || m_fusedOutputPending ||
      FusedLanesOwnWork(m_output, m_pqOutput))
    return false;

  const bool sdrBound = !m_output || m_output->BindVideoProvider(*video);
  const bool pqBound = sdrBound && (!m_pqOutput || m_pqOutput->BindVideoProvider(*video));
  if (!pqBound)
  {
    if (sdrBound && m_output)
      static_cast<void>(m_output->UnbindVideoProvider(*video));
    return false;
  }
  if (!video->ActivateAttachment())
  {
    if (m_pqOutput)
      static_cast<void>(m_pqOutput->UnbindVideoProvider(*video));
    if (m_output)
      static_cast<void>(m_output->UnbindVideoProvider(*video));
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

bool VulkanRuntimeFrameCoordinator::RevokePendingVideoTransactionsForDetach(
    VulkanRuntimeVideoGraph& video) noexcept
{
  if (!m_composition || video.ExecutionContext() != m_composition->ExecutionContext())
    return false;
  // A queued graph attachment has no accepted source transaction in the active fused ledger;
  // its preparation owner is drained immediately below this boundary by the runtime.
  if (m_video != &video)
    return m_pendingVideo == &video;

  // Validate the whole bounded set before changing any record. Detachment revokes future
  // publication of accepted source work, but does not release a GPU-referenced resource or
  // rewrite a publication that already transferred to the output graph.
  const auto matchesAcceptedExecution = [this, &video](
      const PendingFusedOutputTransaction& transaction) noexcept {
    if (!transaction.input.videoExpected || !transaction.input.videoFrame ||
        !IsVideoCompositionMode(transaction.input.compositionMode) ||
        !transaction.input.videoFrame->workTicket ||
        !transaction.input.videoFrame->workTicket->IsValid() ||
        transaction.input.videoFrame->workTicket->source !=
            transaction.input.videoFrame->source ||
        transaction.input.videoFrame->runtimeGeneration != video.RuntimeGeneration())
      return false;

    const auto& ticket = *transaction.input.videoFrame->workTicket;
    const auto* const executor = transaction.pq
                                     ? (m_pqOutput
                                            ? m_pqOutput->FusedExecutor(transaction.outputLane)
                                            : nullptr)
                                     : (m_output ? m_output->FusedExecutor(transaction.outputLane)
                                                 : nullptr);
    if (!executor || !executor->VideoProviderMatches(&video))
      return false;
    if (transaction.completedForRetirement)
      return transaction.completedForRetirement->videoSourceIdentity ==
                 std::optional{transaction.input.videoFrame->source} &&
             transaction.completedForRetirement->workTicket == std::optional{ticket} &&
             transaction.completedForRetirement->view.handle == transaction.outputHandle &&
             transaction.completedForRetirement->completion == transaction.completion;
    if (executor->OutputHandle() != transaction.outputHandle ||
        executor->CompletionToken() != transaction.completion ||
        executor->AcceptedCompletion() != transaction.completionDependency ||
        !transaction.completionDependency.IsValid() ||
        transaction.completionDependency.Token() != transaction.completion)
      return false;
    if (executor->State() == VulkanFusedOutputExecutorStatus::PENDING)
      return executor->HasAcceptedVideoRead(ticket, false);
    return executor->State() == VulkanFusedOutputExecutorStatus::COMPLETE &&
           executor->HasCompletedResult();
  };

  for (const auto& slot : m_fusedTransactions)
  {
    if (!slot || slot->outputPublished || slot->publicationRevokedForVideoDetach ||
        !slot->input.videoExpected || !slot->input.videoFrame ||
        !IsVideoCompositionMode(slot->input.compositionMode))
      continue;
    if (!matchesAcceptedExecution(*slot))
    {
      if (m_lastVideoDetachBlocker != 16)
      {
        const auto& frame = *slot->input.videoFrame;
        CLog::Log(LOGERROR,
                  "VULKAN-VIDEO-DETACH result=BLOCKED reason=FUSED_TRANSACTION_IDENTITY "
                  "runtimeGeneration={} source={}:{}:{} ticket={} transaction={} lane={}",
                  video.RuntimeGeneration(), frame.source.epoch, frame.source.sequence,
                  frame.source.timelineGeneration,
                  frame.workTicket ? frame.workTicket->identity.value : 0,
                  slot->identity, slot->outputLane);
        m_lastVideoDetachBlocker = 16;
      }
      return false;
    }
  }

  for (auto& slot : m_fusedTransactions)
  {
    if (!slot || slot->outputPublished || slot->publicationRevokedForVideoDetach ||
        !slot->input.videoExpected || !slot->input.videoFrame ||
        !IsVideoCompositionMode(slot->input.compositionMode))
      continue;
    slot->publicationRevokedForVideoDetach = true;
  }
  if (m_lastVideoDetachBlocker == 16)
    m_lastVideoDetachBlocker = -1;
  return true;
}

int VulkanRuntimeFrameCoordinator::VideoGraphDetachBlockerForDiagnostics(
    const VulkanRuntimeVideoGraph& video) const noexcept
{
  const auto* normal = m_pqOutput ? m_pqOutput->ActiveNormalExecutorForDiagnostics()
                                  : (m_output ? m_output->ActiveNormalExecutorForDiagnostics()
                                              : nullptr);
  const auto* preparation = m_pqOutput ? m_pqOutput->FusedPreparationExecutor()
                                       : (m_output ? &m_output->FusedPreparationExecutor() : nullptr);
  return
      m_video != &video                              ? 0
      : m_pendingVideo                              ? 1
      : video.HasOutstandingOwnership()             ? 2
      : m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ? 3
      : m_preparedVideoGui                          ? 14
      : m_compositionDescriptor                     ? 6
      : !m_composition                              ? 8
      : m_fusedOutputPending || FusedExecutionOwnsWork(normal) ? 9
      : FusedExecutionOwnsWork(preparation) ? 15
                                                   : -1;
}

bool VulkanRuntimeFrameCoordinator::DetachActiveVideoGraph(VulkanRuntimeVideoGraph& video) noexcept
{
  const auto blocker = VideoGraphDetachBlockerForDiagnostics(video);
  if (blocker >= 0)
  {
    if (m_lastVideoDetachBlocker != blocker)
    {
      const auto* normal = m_pqOutput ? m_pqOutput->ActiveNormalExecutorForDiagnostics()
                                     : (m_output ? m_output->ActiveNormalExecutorForDiagnostics()
                                                 : nullptr);
      const auto* preparation = m_pqOutput ? m_pqOutput->FusedPreparationExecutor()
                                           : (m_output ? &m_output->FusedPreparationExecutor() : nullptr);
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-VIDEO-DETACH state=WAITING blocker={} coordinatorState={} videoOwned={} "
          "pendingVideo={} compositionTarget={} pendingCompositionTarget={} "
          "compositionDescriptor={} outputDescriptor={} fusedPending={} "
          "normalState={} normalToken={} normalGuiLease={} normalVideoLease={} normalOutputLease={} "
          "preparationState={} preparationToken={} preparationGuiLease={} "
          "preparationVideoLease={} preparationOutputLease={}",
          blocker, static_cast<int>(m_state), video.HasOutstandingOwnership(),
          m_pendingVideo != nullptr, false,
          false, m_compositionDescriptor != nullptr,
          false, m_fusedOutputPending,
          normal ? static_cast<int>(normal->State()) : -1,
          normal ? normal->PendingCompletionValue() : 0,
          normal && normal->HasGuiLease(), normal && normal->HasVideoLease(),
          normal && normal->HasOutputLease(),
          preparation ? static_cast<int>(preparation->State()) : -1,
          preparation ? preparation->PendingCompletionValue() : 0,
          preparation && preparation->HasGuiLease(), preparation && preparation->HasVideoLease(),
          preparation && preparation->HasOutputLease());
      m_lastVideoDetachBlocker = blocker;
    }
    return false;
  }

  // The graph is destroyed by VulkanRuntimeBundle only after both actual execution
  // lanes have released their provider references. Failed unbinding retains the
  // graph and coordinator authority for the next legitimate owner opportunity.
  if (m_pqOutput && !m_pqOutput->UnbindVideoProvider(video))
    return false;
  if (m_output && !m_output->UnbindVideoProvider(video))
  {
    if (m_pqOutput)
      static_cast<void>(m_pqOutput->BindVideoProvider(video));
    return false;
  }

  m_video = nullptr;
  m_lastVideoDetachBlocker = -1;
  m_input.videoExpected = false;
  m_input.videoFrame.reset();
  m_lastSubmittedJoinedOutput.reset();
  m_retiredJoinedLookahead.reset();
  m_lastDirectPresentation.reset();
  m_input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  return true;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileRevokedCandidate(
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // Revocation removes admission/presentation eligibility, not accepted GPU ownership.
  // Reconcile the same fused completion and publication join. The runtime drain owns
  // retirement of unpresented output; this call must not acquire a new input or issue work.
  return Reconcile(diagnosticOpportunityIdentity);
}

void VulkanRuntimeFrameCoordinator::ResetTransient() noexcept
{
  m_compositionDescriptor.reset();
  m_diagnosticTransactionIdentity = 0;
}

} // namespace KODI::RENDERING::VULKAN
