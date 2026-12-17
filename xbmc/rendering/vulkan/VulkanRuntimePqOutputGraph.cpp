#include "VulkanRuntimePqOutputGraph.h"

#include "VulkanRuntimeCompositionGraph.h"

#include "VulkanOutputNumericalPolicy.h"

#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{
namespace
{
//! The graph's physical target selects the fused encoding: packed ST 2084 or native linear FP16
//! of the same logical PQ signal. There is no third HDR storage.
std::optional<VulkanFusedOutputEncoding> HdrEncodingForFormat(VkFormat format) noexcept
{
  const auto transfer = VulkanHdrPixelTransferForFormat(format);
  if (!transfer)
    return std::nullopt;
  return *transfer == VulkanHdrPixelTransfer::LINEAR ? VulkanFusedOutputEncoding::HDR_LINEAR
                                                     : VulkanFusedOutputEncoding::PQ_ST2084;
}
} // namespace

VulkanRuntimePqOutputGraph::VulkanRuntimePqOutputGraph(
    VulkanDevice& device,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    std::unique_ptr<VulkanOutputTargetPool> targets,
    VulkanGuiTargetPool& guiPool,
    VulkanFusedOutputPipelineSet fusedPipelines,
    VulkanDescriptorNativeApi descriptorApi,
    VulkanFusedOutputNativeApi fusedOutputApi,
    GraphicsExecutionContextIdentity identity,
    KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
    uint64_t runtimeGeneration,
    KODI::VIDEO::OutputPolicyGenerationIdentity policy) noexcept
  : m_device(&device),
    m_guiPool(&guiPool),
    m_policy(policy),
    m_targets(std::move(targets)),
    m_fusedPipelines(std::move(fusedPipelines)),
    m_descriptorApi(descriptorApi),
    m_identity(identity),
    m_candidate(candidate),
    m_runtimeGeneration(runtimeGeneration)
{
  for (auto& executor : m_fusedExecutors)
    executor = std::make_unique<VulkanFusedOutputExecutor>(
        nullptr, guiPool, *m_targets, commands, completion, m_fusedPipelines,
        m_fusedPipelines[0].encoding, identity, fusedOutputApi);
  m_fusedPreparationExecutor = std::make_unique<VulkanFusedOutputExecutor>(
      nullptr, guiPool, *m_targets, commands, completion, m_fusedPipelines,
      m_fusedPipelines[0].encoding, identity, fusedOutputApi);
}

VulkanRuntimePqOutputGraph::~VulkanRuntimePqOutputGraph()
{
  m_fusedPreparationExecutor.reset();
  for (auto& executor : m_fusedExecutors)
    executor.reset();
  if (m_device)
    DestroyVulkanFusedOutputPipelineSet(*m_device, m_fusedPipelines, m_descriptorApi);
}

std::pair<VulkanRuntimePqOutputGraphStatus, std::unique_ptr<VulkanRuntimePqOutputGraph>>
VulkanRuntimePqOutputGraph::Create(const VulkanRuntimePqOutputGraphInput& input)
{
  const auto identity = input.device.ExecutionContext();
  const auto source = input.composition.ObserveLogicalPreparation();
  if (input.device.Get() == VK_NULL_HANDLE || !input.candidate.IsValid() ||
      input.runtimeGeneration == 0 || !source || !source->IsValid() ||
      source->executionContext != identity ||
      source->workingDomain.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      &input.composition.CompletionAuthority() != &input.completion ||
      input.extent.width == 0 || input.extent.height == 0 ||
      input.extent.width != source->extent.width || input.extent.height != source->extent.height ||
      !input.guiPool || input.guiPool->ExecutionContext() != identity ||
      input.guiPool->CompletionAuthority() != &input.completion ||
      input.poolGeneration == 0 ||
      !HdrEncodingForFormat(input.format) || input.targetCount == 0 || input.targetCount > 3)
    return {VulkanRuntimePqOutputGraphStatus::INVALID_INPUT, nullptr};

  VulkanFusedOutputPipelineSet fusedPipelines;
  if (!CreateVulkanFusedOutputPipelineSet(input.device, input.format,
                                        *HdrEncodingForFormat(input.format),
                                          fusedPipelines, input.pipelineApi,
                                          input.descriptorApi))
  {
    return {VulkanRuntimePqOutputGraphStatus::PIPELINE_FAILED, nullptr};
  }
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.device.PhysicalDevice(), input.device.Get(),
      {identity, input.format, input.extent,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
           VK_IMAGE_USAGE_SAMPLED_BIT});
  if (!image.image)
  {
    DestroyVulkanFusedOutputPipelineSet(input.device, fusedPipelines, input.descriptorApi);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.reserve(input.targetCount);
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), input.commands, input.completion, identity,
      input.offscreenApi));
  for (std::size_t slot = 1; slot < input.targetCount; ++slot)
  {
    auto additionalImage = CreateVulkanOwnedImage(
        input.imageApi, input.device.PhysicalDevice(), input.device.Get(),
        {identity, input.format, input.extent,
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_SAMPLED_BIT});
    if (!additionalImage.image)
    {
      DestroyVulkanFusedOutputPipelineSet(input.device, fusedPipelines, input.descriptorApi);
      return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
    }
    targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
        std::move(additionalImage.image), input.commands, input.completion, identity,
        input.offscreenApi));
  }
  auto targetPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(targets), input.completion, identity, input.extent, input.format,
      input.poolGeneration);
  if (!targetPool->IsValid())
  {
    DestroyVulkanFusedOutputPipelineSet(input.device, fusedPipelines, input.descriptorApi);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  return {VulkanRuntimePqOutputGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePqOutputGraph>(new VulkanRuntimePqOutputGraph(
              input.device, input.commands, input.completion, std::move(targetPool), *input.guiPool,
              std::move(fusedPipelines),
              input.descriptorApi, input.fusedOutputApi, identity, input.candidate,
              input.runtimeGeneration, source->workingDomain.policy))};
}

std::optional<VulkanCompletedPqOutput> VulkanRuntimePqOutputGraph::WrapFusedOutput(
    VulkanCompletedFusedOutput&& output) const noexcept
{
  return WrapFusedOutput(std::move(output), m_identity, m_candidate, m_runtimeGeneration);
}

std::optional<VulkanCompletedPqOutput> VulkanRuntimePqOutputGraph::WrapFusedOutput(
    VulkanCompletedFusedOutput&& output, const GraphicsExecutionContextIdentity& identity,
      KODI::VIDEO::OutputOwnerInstanceIdentity candidate, uint64_t runtimeGeneration) noexcept
{
  if (!output.IsValid() || output.transform.surfaceEncoding !=
                               KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      output.transform.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020 ||
      output.transform.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      output.transform.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      !output.transform.MatchesHdrOutputFormat(output.view.format) ||
      output.view.handle.executionContext != identity ||
      (output.joinedProducer &&
       (output.joinedProducer->ticket.runtimeOwnerIdentity != candidate.value ||
        output.joinedProducer->ticket.runtimeGeneration != runtimeGeneration)) ||
      !output.logicalComposition.IsValid() ||
      output.logicalComposition.workingMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return std::nullopt;

  const auto signal = QualifyVulkanPqInputEnvelope(
      output.transform, output.signalEnvelope, output.view.handle.targetGeneration,
      output.view.handle.targetGeneration);
  if (!signal.IsValid())
    return std::nullopt;

  VulkanCompletedPqOutput wrapped;
  wrapped.lease = std::move(output.lease);
  wrapped.view = output.view;
  wrapped.videoSourceIdentity = output.videoSourceIdentity;
  wrapped.executionContext = identity;
  wrapped.candidate = candidate;
  wrapped.runtimeGeneration = runtimeGeneration;
  wrapped.transfer = output.transform.transfer;
  wrapped.primaries = output.transform.primaries;
  wrapped.range = output.transform.range;
  wrapped.signalEnvelope = signal.outputEnvelope;
  wrapped.outputTransformGeneration = output.outputTransformGeneration;
  wrapped.completion = output.completion;
  wrapped.workTicket = output.workTicket;
  wrapped.guiContentIdentity = output.guiContentIdentity;
  wrapped.fieldOutputOperation = output.fieldOutputOperation;
  wrapped.videoPublicationKey = output.videoPublicationKey;
  wrapped.qualifiedRpuRenderInputAttached = output.qualifiedRpuRenderInputAttached;
  wrapped.logicalComposition = output.logicalComposition;
  wrapped.realizationGeneration = output.realizationGeneration;
  wrapped.joinedProducer = std::move(output.joinedProducer);
  return wrapped.IsValid() ? std::optional{std::move(wrapped)} : std::nullopt;
}

VulkanFusedOutputProgressStatus VulkanRuntimePqOutputGraph::ReconcileFused() noexcept
{
  return ReconcileFused(0);
}

VulkanFusedOutputProgressStatus
VulkanRuntimePqOutputGraph::ReconcileFused(std::size_t lane) noexcept
{
  const auto execution = ReconcileFusedExecution(lane);
  return execution == VulkanFusedOutputProgressStatus::COMPLETE
             ? PublishCompletedFused(lane)
             : execution;
}

VulkanFusedOutputProgressStatus
VulkanRuntimePqOutputGraph::ReconcileFusedExecution(std::size_t lane) noexcept
{
  auto* const executor = FusedExecutor(lane);
  if (!executor)
    return VulkanFusedOutputProgressStatus::INVALID_INPUT;
  const auto status = executor->Reconcile();
  if (status == VulkanFusedOutputExecutorStatus::PENDING)
    return VulkanFusedOutputProgressStatus::PENDING;
  if (status != VulkanFusedOutputExecutorStatus::COMPLETE)
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  if (!executor->HasCompletedResult())
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  return VulkanFusedOutputProgressStatus::COMPLETE;
}

VulkanFusedOutputProgressStatus
VulkanRuntimePqOutputGraph::PublishCompletedFused(
    std::size_t lane,
    const std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>& reservation) noexcept
{
  auto* const executor = FusedExecutor(lane);
  if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::COMPLETE ||
      !executor->HasCompletedResult())
    return VulkanFusedOutputProgressStatus::INVALID_INPUT;
  if (!m_publication.CanPublish(reservation))
    return VulkanFusedOutputProgressStatus::PUBLICATION_OCCUPIED;
  auto completed = executor->TakeCompleted();
  if (!completed || !completed->IsValid())
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  auto wrapped = WrapFusedOutput(std::move(*completed));
  if (!wrapped || m_publication.TryPublish(*wrapped, reservation) !=
                      VulkanCompletedPqOutputPublication::PublishResult::PUBLISHED)
  {
    if (wrapped && wrapped->lease.IsValid())
      static_cast<void>(wrapped->lease.RetireComplete());
    return VulkanFusedOutputProgressStatus::EXECUTION_FAILED;
  }
  return VulkanFusedOutputProgressStatus::COMPLETE;
}

bool VulkanRuntimePqOutputGraph::CanAcceptComposition() const noexcept
{
  const VulkanFusedOutputExecutor* pendingExecutor{};
  for (const auto& executor : m_fusedExecutors)
  {
    if (executor && (executor->HasOutputLease() || executor->HasCompletedResult() ||
                     executor->State() != VulkanFusedOutputExecutorStatus::IDLE))
    {
      pendingExecutor = executor.get();
      break;
    }
  }
  const bool leaseHeld = HasNormalOutputLease();
  const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
  const auto reason = static_cast<uint16_t>(AdmissionBlockerForDiagnostics(false));
  const auto* source = published;
  const auto* const activeSource = source && source->videoSourceIdentity
                                       ? &*source->videoSourceIdentity : nullptr;
  const auto pendingHandle = pendingExecutor ? pendingExecutor->OutputHandle()
                                             : VulkanOutputTargetHandle{};
  const auto* pendingToken = pendingExecutor ? &pendingExecutor->CompletionToken() : nullptr;
  AdmissionDiagnosticState diagnostic{reason,
                                      activeSource ? activeSource->epoch : 0,
                                      activeSource ? activeSource->sequence : 0,
                                      activeSource ? activeSource->timelineGeneration : 0,
                                      source ? source->view.handle.poolGeneration
                                             : pendingHandle.poolGeneration,
                                      source ? source->view.handle.slot : pendingHandle.slot,
                                      source ? source->view.handle.slotGeneration
                                             : pendingHandle.slotGeneration,
                                      source ? source->view.handle.targetGeneration
                                             : pendingHandle.targetGeneration,
                                      pendingToken ? pendingToken->timelineValue : 0};
  if (diagnostic != m_lastAdmissionDiagnostic)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        reason == 0 ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::DEFER,
        reason == 0 ? 1 : 0, 202,
        {diagnostic.epoch, diagnostic.sequence, diagnostic.timeline,
         diagnostic.poolGeneration, diagnostic.slot, diagnostic.slotGeneration,
         diagnostic.targetGeneration, diagnostic.reason,
         0, leaseHeld, // retired split state; lease refers to actual fused execution
         pendingToken ? pendingToken->timelineValue : 0});
    m_lastAdmissionDiagnostic = diagnostic;
  }
  return reason == 0;
}

namespace
{
bool FusedLaneIdle(const VulkanFusedOutputExecutor* executor) noexcept
{
  return executor && executor->State() == VulkanFusedOutputExecutorStatus::IDLE &&
         !executor->HasPendingCompletionToken() && !executor->HasOutputLease() &&
         !executor->HasCompletedResult() && !executor->HasGuiLease() &&
         !executor->HasVideoLease() && !executor->HasRecording();
}
} // namespace

bool VulkanRuntimePqOutputGraph::NormalExecutionIdle() const noexcept
{
  return std::all_of(m_fusedExecutors.begin(), m_fusedExecutors.end(), [](const auto& executor) {
    return FusedLaneIdle(executor.get());
  });
}

bool VulkanRuntimePqOutputGraph::HasOutstandingOwnership() const noexcept
{
  return (m_targets && m_targets->HasOutstandingOwnership()) || m_publication.HasCurrent() ||
         !NormalExecutionIdle() || !FusedLaneIdle(m_fusedPreparationExecutor.get());
}

bool VulkanRuntimePqOutputGraph::HasExecutionCapacity(bool sourceBearingVideo) const noexcept
{
  return AdmissionBlockerForDiagnostics(sourceBearingVideo) ==
         VulkanPqExecutionCapacityBlocker::NONE;
}

VulkanPqExecutionCapacityBlocker
VulkanRuntimePqOutputGraph::AdmissionBlockerForDiagnostics(bool sourceBearingVideo) const noexcept
{
  if (!m_targets || !FusedExecutor(0) || !FusedExecutor(1))
    return VulkanPqExecutionCapacityBlocker::GRAPH_UNAVAILABLE;
  if (!AvailableNormalLane())
  {
    if (HasNormalOutputLease())
      return VulkanPqExecutionCapacityBlocker::OUTPUT_LEASE_HELD;
    if (HasNormalCompletedResult())
      return VulkanPqExecutionCapacityBlocker::COMPLETED_RESULT_HELD;
    return VulkanPqExecutionCapacityBlocker::EXECUTOR_NOT_COMPLETE;
  }
  if (!sourceBearingVideo)
  {
    for (const auto& executor : m_fusedExecutors)
    {
      if (!executor || (executor->State() == VulkanFusedOutputExecutorStatus::IDLE &&
                        !executor->HasPendingCompletionToken() && !executor->HasOutputLease() &&
                        !executor->HasCompletedResult() && !executor->HasGuiLease() &&
                        !executor->HasVideoLease()))
        continue;
      if (executor->HasOutputLease())
        return VulkanPqExecutionCapacityBlocker::OUTPUT_LEASE_HELD;
      if (executor->HasCompletedResult())
        return VulkanPqExecutionCapacityBlocker::COMPLETED_RESULT_HELD;
      return VulkanPqExecutionCapacityBlocker::EXECUTOR_NOT_COMPLETE;
    }
  }
  if (!sourceBearingVideo && m_publication.Current())
    return VulkanPqExecutionCapacityBlocker::PUBLICATION_OCCUPIED;
  if (!m_targets->HasFreeTarget())
    return VulkanPqExecutionCapacityBlocker::NO_FREE_TARGET;
  return VulkanPqExecutionCapacityBlocker::NONE;
}

std::optional<std::size_t> VulkanRuntimePqOutputGraph::AvailableNormalLane() const noexcept
{
  for (std::size_t lane = 0; lane < m_fusedExecutors.size(); ++lane)
    if (FusedLaneIdle(m_fusedExecutors[lane].get()))
      return lane;
  return std::nullopt;
}

bool VulkanRuntimePqOutputGraph::HasNormalOutputLease() const noexcept
{
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(), [](const auto& executor) {
    return executor && executor->HasOutputLease();
  });
}

bool VulkanRuntimePqOutputGraph::HasNormalCompletedResult() const noexcept
{
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(), [](const auto& executor) {
    return executor && executor->HasCompletedResult();
  });
}

VulkanFusedOutputExecutorStatus VulkanRuntimePqOutputGraph::NormalExecutorState() const noexcept
{
  for (const auto& executor : m_fusedExecutors)
    if (executor && !FusedLaneIdle(executor.get()))
      return executor->State();
  return VulkanFusedOutputExecutorStatus::IDLE;
}

bool VulkanRuntimePqOutputGraph::OwnsPendingFrameCompletion(
    const VulkanCompletionToken& token) const noexcept
{
  if (!token.IsValid())
    return false;
  return std::any_of(m_fusedExecutors.begin(), m_fusedExecutors.end(),
                     [&token](const auto& executor) {
                       return executor && executor->State() ==
                                                  VulkanFusedOutputExecutorStatus::PENDING &&
                              executor->CompletionToken() == token;
                     });
}

VulkanFusedOutputExecutorStatus VulkanRuntimePqOutputGraph::ExecuteFused(
    VulkanFusedOutputRequest request, std::size_t& lane) noexcept
{
  const auto available = AvailableNormalLane();
  if (!available)
    return VulkanFusedOutputExecutorStatus::OUTPUT_UNAVAILABLE;
  lane = *available;
  auto* const executor = FusedExecutor(lane);
  return executor ? executor->Execute(std::move(request))
                  : VulkanFusedOutputExecutorStatus::INVALID_INPUT;
}

bool VulkanRuntimePqOutputGraph::RetireCompletedGuiOnlyOutputForVideoComposition() noexcept
{
  const auto* const current = m_publication.Current()
                                  ? &*m_publication.Current()
                                  : nullptr;
  if (!current || !current->IsValid() || current->videoSourceIdentity ||
      current->candidate != m_candidate || current->runtimeGeneration != m_runtimeGeneration ||
      current->executionContext != m_identity)
    return false;

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::OUTPUT_SLOT,
      KODI::UTILS::FlightEvent::RETIRE, 1, 11,
      {current->videoSourceIdentity ? current->videoSourceIdentity->epoch : 0,
       current->videoSourceIdentity ? current->videoSourceIdentity->sequence : 0,
       current->videoSourceIdentity ? current->videoSourceIdentity->timelineGeneration : 0,
       current->source.targetGeneration, current->source.slot,
       current->view.handle.poolGeneration, current->view.handle.slot,
       current->view.handle.slotGeneration, current->view.handle.targetGeneration,
       current->candidate.value, current->runtimeGeneration,
       current->completion.timelineValue});
  auto obsolete = m_publication.Take();
  if (!obsolete || obsolete->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
  {
    if (obsolete)
      static_cast<void>(m_publication.Publish(std::move(*obsolete)));
    return false;
  }
  return true;
}

bool VulkanRuntimePqOutputGraph::RetireSupersededCompletedVideoOutputForCurrentFrame(
    const VideoPictureIdentity& currentVideoSource) noexcept
{
  const auto* const current = m_publication.Current() ? &*m_publication.Current() : nullptr;
  uint64_t result{};
  if (!current)
    result = 1; // No mailbox-owned output to supersede.
  else if (!currentVideoSource.IsPresentationAdmissible() || !current->IsValid() ||
           !current->videoSourceIdentity)
    result = 2; // Both outputs must have exact decoded-frame identities.
  else if (current->candidate != m_candidate || current->runtimeGeneration != m_runtimeGeneration ||
           current->executionContext != m_identity || !m_targets)
    result = 3; // Do not retire an output outside this exact runtime graph.
  else if (currentVideoSource.epoch != current->videoSourceIdentity->epoch ||
           currentVideoSource.timelineGeneration !=
               current->videoSourceIdentity->timelineGeneration)
    result = 4; // A timeline discontinuity is not an ordering proof.
  else if (currentVideoSource.sequence <= current->videoSourceIdentity->sequence)
    result = 5; // Same or older source is not supersession evidence.
  else if (m_targets->State(current->view.handle.slot) != VulkanOutputTargetState::COMPLETE ||
           current->lease.Handle() != current->view.handle ||
           current->completion.executionContext != m_identity ||
           current->completion.timelineValue == 0)
    result = 7; // Producer/read completion or exact slot binding is not terminal.

  const auto recordResult = [&](const VulkanCompletedPqOutput* output,
                                uint64_t outcome) noexcept {
    const auto* oldSource = output && output->videoSourceIdentity
                                ? &*output->videoSourceIdentity
                                : nullptr;
    const SupersessionDiagnosticState diagnostic{
        oldSource ? oldSource->epoch : 0,
        oldSource ? oldSource->sequence : 0,
        oldSource ? oldSource->timelineGeneration : 0,
        currentVideoSource.epoch,
        currentVideoSource.sequence,
        currentVideoSource.timelineGeneration,
        output ? output->view.handle.poolGeneration : 0,
        output ? output->view.handle.slot : 0,
        output ? output->view.handle.slotGeneration : 0,
        output ? output->view.handle.targetGeneration : 0,
        output ? output->candidate.value : m_candidate.value,
        output ? output->runtimeGeneration : m_runtimeGeneration,
        output ? output->completion.timelineValue : 0,
        outcome};
    if (diagnostic == m_lastSupersessionDiagnostic)
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        outcome == 8 ? KODI::UTILS::FlightEvent::RETIRE : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(outcome), 211,
        {diagnostic.oldEpoch, diagnostic.oldSequence, diagnostic.oldTimeline,
         diagnostic.newEpoch, diagnostic.newSequence, diagnostic.newTimeline,
         diagnostic.poolGeneration, diagnostic.slot, diagnostic.slotGeneration,
         diagnostic.targetGeneration, diagnostic.owner, diagnostic.runtimeGeneration});
    m_lastSupersessionDiagnostic = diagnostic;
  };

  if (result != 0)
  {
    recordResult(current, result);
    return false;
  }

  const auto oldSourceIdentity = *current->videoSourceIdentity;
  auto obsolete = m_publication.Take();
  if (!obsolete || !obsolete->IsValid() || obsolete->candidate != m_candidate ||
      obsolete->runtimeGeneration != m_runtimeGeneration || obsolete->executionContext != m_identity ||
      !obsolete->videoSourceIdentity ||
      *obsolete->videoSourceIdentity != oldSourceIdentity)
  {
    if (obsolete)
      static_cast<void>(m_publication.Publish(std::move(*obsolete)));
    recordResult(m_publication.Current() ? &*m_publication.Current() : nullptr,
                 9); // Exact ownership changed; leave the publication intact.
    return false;
  }

  const auto retired = obsolete->lease.RetireComplete();
  if (retired != VulkanOutputTargetPoolStatus::RETIRED)
  {
    const auto restored = m_publication.Publish(std::move(*obsolete));
    recordResult(m_publication.Current() ? &*m_publication.Current() : nullptr,
                 restored ? 7 : 10);
    return false;
  }

  recordResult(&*obsolete, 8);
  return true;
}

bool VulkanRuntimePqOutputGraph::RetireCompletedVideoOutputForDisposition(
    const KODI::VIDEO::VideoPresentationOutputDisposition& disposition) noexcept
{
  const auto* const current = m_publication.Current() ? &*m_publication.Current() : nullptr;
  if (disposition.state != KODI::VIDEO::VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE ||
      !current || !current->workTicket || !current->videoSourceIdentity || !current->IsValid() ||
      current->candidate != m_candidate || current->runtimeGeneration != m_runtimeGeneration ||
      current->executionContext != m_identity || !m_targets)
    return false;

  const auto exactOutput = current->ExactPresentationOutputIdentity();
  if (!exactOutput || !disposition.IsFor(*current->workTicket, *exactOutput))
    return false;

  const auto& handle = current->view.handle;

  // The RenderManager disposition only revokes presentation opportunity. It does
  // not complete GPU work or release a consumer borrow; retain every existing
  // exact completion and target-pool guard before terminalizing the mailbox lease.
  if (m_targets->State(handle.slot) != VulkanOutputTargetState::COMPLETE ||
      current->lease.Handle() != handle || current->completion.executionContext != m_identity ||
      current->completion.timelineValue == 0)
    return false;

  const auto expectedTicket = current->workTicket;
  const auto expectedHandle = handle;
  const uint64_t expectedPublicationGeneration = current->publicationGeneration;
  auto obsolete = m_publication.Take();
  if (!obsolete || !obsolete->IsValid() || obsolete->workTicket != expectedTicket ||
      obsolete->publicationGeneration != expectedPublicationGeneration ||
      obsolete->view.handle != expectedHandle)
  {
    if (obsolete)
      static_cast<void>(m_publication.Publish(std::move(*obsolete)));
    return false;
  }
  if (obsolete->lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED)
    return true;
  static_cast<void>(m_publication.Publish(std::move(*obsolete)));
  return false;
}

bool VulkanRuntimePqOutputGraph::RetireUnpresentedCompletedOutputForQuiesce() noexcept
{
  const auto* const current = m_publication.Current() ? &*m_publication.Current() : nullptr;
  if (!current || !current->IsValid() || current->candidate != m_candidate ||
      current->runtimeGeneration != m_runtimeGeneration ||
      current->executionContext != m_identity || !m_targets)
    return false;

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::OUTPUT_SLOT,
      KODI::UTILS::FlightEvent::RETIRE, 1, 12,
      {current->videoSourceIdentity ? current->videoSourceIdentity->epoch : 0,
       current->videoSourceIdentity ? current->videoSourceIdentity->sequence : 0,
       current->videoSourceIdentity ? current->videoSourceIdentity->timelineGeneration : 0,
       current->source.targetGeneration, current->source.slot,
       current->view.handle.poolGeneration, current->view.handle.slot,
       current->view.handle.slotGeneration, current->view.handle.targetGeneration,
       current->candidate.value, current->runtimeGeneration,
       current->completion.timelineValue});
  // A publication still in this single-consumer mailbox has not been taken by WSI. The
  // completion-qualified lease additionally refuses release while an exact consumer read is
  // pending or contained.
  auto obsolete = m_publication.Take();
  if (!obsolete || obsolete->candidate != m_candidate ||
      obsolete->runtimeGeneration != m_runtimeGeneration ||
      obsolete->executionContext != m_identity ||
      obsolete->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
  {
    if (obsolete)
      static_cast<void>(m_publication.Publish(std::move(*obsolete)));
    return false;
  }
  return true;
}
} // namespace KODI::RENDERING::VULKAN
