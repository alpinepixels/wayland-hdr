#include "VulkanRuntimePqOutputGraph.h"
#include "utils/FlightRecorder.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool IsPackedTenBit(VkFormat format) noexcept
{
  return format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
}
} // namespace

VulkanRuntimePqOutputGraph::VulkanRuntimePqOutputGraph(
    VulkanDevice& device,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    VulkanCompositionTargetPool& sourceTargets,
    std::unique_ptr<VulkanOutputTargetPool> targets,
    std::unique_ptr<VulkanGraphicsPipeline> pipeline,
    VkDescriptorSetLayout descriptorLayout,
    VulkanPqOutputNativeApi outputApi,
    VulkanDescriptorNativeApi descriptorApi,
    GraphicsExecutionContextIdentity identity,
    KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
    uint64_t runtimeGeneration) noexcept
  : m_device(&device),
    m_commands(&commands),
    m_completion(&completion),
    m_sourceTargets(&sourceTargets),
    m_targets(std::move(targets)),
    m_pipeline(std::move(pipeline)),
    m_descriptorLayout(descriptorLayout),
    m_outputApi(outputApi),
    m_descriptorApi(descriptorApi),
    m_identity(identity),
    m_candidate(candidate),
    m_runtimeGeneration(runtimeGeneration)
{
  m_executor = std::make_unique<VulkanPqOutputExecutor>(
      sourceTargets, *m_targets, commands, completion, *m_pipeline,
      identity, candidate, runtimeGeneration, outputApi);
}

VulkanRuntimePqOutputGraph::~VulkanRuntimePqOutputGraph()
{
  m_executor.reset();
  m_pipeline.reset();
  if (m_descriptorLayout != VK_NULL_HANDLE && m_device && m_device->Get())
    m_descriptorApi.destroyDescriptorSetLayout(m_device->Get(), m_descriptorLayout,
                                               nullptr);
}

std::pair<VulkanRuntimePqOutputGraphStatus, std::unique_ptr<VulkanRuntimePqOutputGraph>>
VulkanRuntimePqOutputGraph::Create(const VulkanRuntimePqOutputGraphInput& input)
{
  const auto identity = input.device.ExecutionContext();
  const auto sourceExtent = input.sourceTargets.Extent();
  if (input.device.Get() == VK_NULL_HANDLE || !input.candidate.IsValid() ||
      input.runtimeGeneration == 0 || !input.sourceTargets.ObservePreparation() ||
      input.sourceTargets.ExecutionContext() != identity ||
      input.sourceTargets.Mode() != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      input.sourceTargets.CompletionAuthority() != &input.completion ||
      input.extent.width == 0 || input.extent.height == 0 || input.extent.width != sourceExtent.width ||
      input.extent.height != sourceExtent.height || input.poolGeneration == 0 ||
      !IsPackedTenBit(input.format))
    return {VulkanRuntimePqOutputGraphStatus::INVALID_INPUT, nullptr};

  auto pipeline = CreateVulkanPqOutputPipeline(input.device, input.format,
                                               input.pipelineApi, input.descriptorApi);
  if (!pipeline.pipeline)
    return {VulkanRuntimePqOutputGraphStatus::PIPELINE_FAILED, nullptr};
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.device.PhysicalDevice(), input.device.Get(),
      {identity, input.format, input.extent,
       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
           VK_IMAGE_USAGE_SAMPLED_BIT});
  if (!image.image)
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.device.Get(),
                                                   pipeline.descriptorLayout, nullptr);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), input.commands, input.completion, identity,
      input.offscreenApi));
  auto targetPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(targets), input.completion, identity, input.extent, input.format,
      input.poolGeneration);
  if (!targetPool->IsValid())
  {
    input.descriptorApi.destroyDescriptorSetLayout(input.device.Get(),
                                                   pipeline.descriptorLayout, nullptr);
    return {VulkanRuntimePqOutputGraphStatus::TARGET_FAILED, nullptr};
  }
  return {VulkanRuntimePqOutputGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePqOutputGraph>(new VulkanRuntimePqOutputGraph(
              input.device, input.commands, input.completion, input.sourceTargets,
              std::move(targetPool),
              std::move(pipeline.pipeline), pipeline.descriptorLayout, input.outputApi,
              input.descriptorApi, identity, input.candidate, input.runtimeGeneration))};
}

std::unique_ptr<VulkanRuntimePqOutputDescriptor> VulkanRuntimePqOutputGraph::CreateDescriptor(
    const VulkanCompositionTargetView& source) const noexcept
{
  if (!m_device || !m_pipeline || m_descriptorLayout == VK_NULL_HANDLE ||
      source.identity.executionContext != m_identity ||
      source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return nullptr;
  return VulkanRuntimePqOutputDescriptor::Create(*m_device, m_descriptorLayout,
                                                 source, m_descriptorApi);
}

bool VulkanRuntimePqOutputGraph::CanAcceptComposition() const noexcept
{
  const bool executorReady = m_executor &&
                             m_executor->State() == VulkanPqOutputExecutorStatus::COMPLETE;
  const bool leaseHeld = m_executor && m_executor->HasOutputLease();
  const bool resultHeld = m_executor && m_executor->HasCompletedResult();
  const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
  const bool publicationOccupied = published != nullptr;
  const bool freeTarget = m_targets && m_targets->HasFreeTarget();
  const uint16_t reason = !m_executor || !m_targets ? 1 : !executorReady ? 2 : leaseHeld ? 3
                            : resultHeld ? 4 : publicationOccupied ? 5 : !freeTarget ? 6 : 0;
  const auto* source = published;
  const auto* const activeSource = source && source->videoSourceIdentity
                                       ? &*source->videoSourceIdentity
                                       : !source && m_executor &&
                                                 m_executor->CurrentSourceIdentity()
                                             ? &*m_executor->CurrentSourceIdentity()
                                             : nullptr;
  const auto pendingHandle = m_executor ? m_executor->OutputHandle() : VulkanOutputTargetHandle{};
  const auto* pendingToken = m_executor ? &m_executor->CompletionToken() : nullptr;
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
         m_executor ? static_cast<uint64_t>(m_executor->State()) : 0, leaseHeld,
         pendingToken ? pendingToken->timelineValue : 0});
    m_lastAdmissionDiagnostic = diagnostic;
  }
  return reason == 0;
}

VulkanRuntimePqOutputProgressStatus VulkanRuntimePqOutputGraph::ExecuteComposition(
    VulkanCompletedCompositionTarget source,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration) noexcept
{
  const auto* const ticket = source.workTicket ? &*source.workTicket : nullptr;
  const auto* const videoSource = source.videoSourceIdentity ? &*source.videoSourceIdentity : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      videoSource ? videoSource->epoch : 0,
      videoSource ? videoSource->sequence : 0,
      videoSource ? videoSource->timelineGeneration : 0,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
      ticket ? ticket->handle.generation : 0,
      ticket ? ticket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_identity.contextGeneration,
      source.view.identity.targetGeneration,
      0};
  KODI::UTILS::FlightVideoSpan graphExecuteSpan{
      KODI::UTILS::FlightVideoStage::PQ_GRAPH_EXECUTE, traceIdentity};
  if (!CanAcceptComposition())
  {
    const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
    const uint16_t reason = !m_executor || !m_targets ? 1
                            : m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE ? 2
                            : m_executor->HasOutputLease() ? 3
                            : m_executor->HasCompletedResult() ? 4
                            : published ? 5 : !m_targets->HasFreeTarget() ? 6 : 7;
    const auto& incoming = source.videoSourceIdentity;
    const auto& held = published ? published->videoSourceIdentity : std::nullopt;
    const BlockedInputDiagnosticState state{incoming ? incoming->epoch : 0,
                                             incoming ? incoming->sequence : 0,
                                             incoming ? incoming->timelineGeneration : 0,
                                             held ? held->sequence : 0, reason};
    if (state != m_lastBlockedInputDiagnostic)
    {
      const auto handle = published ? published->view.handle : VulkanOutputTargetHandle{};
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::DEFER, 0, 204,
          {state.epoch, state.sequence, state.timeline,
           held ? held->epoch : 0, held ? held->sequence : 0,
           held ? held->timelineGeneration : 0, m_candidate.value,
           m_runtimeGeneration,
           handle.slot, reason, handle.slotGeneration, handle.targetGeneration});
      m_lastBlockedInputDiagnostic = state;
    }
    return published ? VulkanRuntimePqOutputProgressStatus::PUBLICATION_OCCUPIED
                      : VulkanRuntimePqOutputProgressStatus::NO_TARGET;
  }
  if (!source.IsValid() || source.view.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      !transform.IsValid() || transform.inputTarget != source.view.identity ||
      transform.inputMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      transform.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      transform.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      transform.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020 ||
      transform.channelDepth != 10 || outputTransformGeneration == 0)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  VulkanPqOutputRequest request{std::move(source.lease), source.view, source.signalEnvelope,
                               transform, outputTransformGeneration, descriptor->Binding(),
                               source.videoSourceIdentity, source.workTicket, {}};
  KODI::UTILS::FlightVideoSpan executorSpan{
      KODI::UTILS::FlightVideoStage::PQ_EXECUTOR_EXECUTE, traceIdentity};
  const auto status = m_executor->Execute(std::move(request));
  executorSpan.SetResult(static_cast<uint16_t>(status));
  executorSpan.Finish();
  graphExecuteSpan.SetResult(static_cast<uint16_t>(status));
  graphExecuteSpan.Finish();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
      status == VulkanPqOutputExecutorStatus::SUCCESS
          ? KODI::UTILS::FlightEvent::SUBMIT
          : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(status), 0,
      {source.videoSourceIdentity ? source.videoSourceIdentity->epoch : 0,
       source.videoSourceIdentity ? source.videoSourceIdentity->sequence : 0,
       source.videoSourceIdentity ? source.videoSourceIdentity->timelineGeneration : 0,
       source.view.identity.targetGeneration, source.view.identity.slot,
       m_candidate.value, m_runtimeGeneration, m_identity.contextGeneration,
       source.workTicket ? source.workTicket->identity.authorityGeneration : 0,
       source.workTicket ? source.workTicket->identity.value : 0,
       m_executor->CompletionToken().timelineValue,
       m_executor->CommandRecordingInstance()});
  if (status != VulkanPqOutputExecutorStatus::SUCCESS)
  {
    if (m_executor->State() == VulkanPqOutputExecutorStatus::PENDING ||
        m_executor->State() == VulkanPqOutputExecutorStatus::CONTAINED ||
        m_executor->HasOutputLease())
      m_sourceDescriptor = std::move(descriptor);
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }
  m_sourceDescriptor = std::move(descriptor);
  return VulkanRuntimePqOutputProgressStatus::SUBMITTED;
}

VulkanRuntimePqOutputProgressStatus VulkanRuntimePqOutputGraph::ExecutePendingComposition(
    VulkanPendingCompositionTarget& source,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration) noexcept
{
  if (!source.IsValid() || source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      source.executionContext != m_identity || source.lease.Identity() != source.view.identity ||
      source.workTicket->runtimeGeneration != m_runtimeGeneration ||
      source.workTicket->executionContextGeneration != m_identity.contextGeneration ||
      !transform.IsValid() || transform.inputTarget != source.view.identity ||
      transform.inputMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ||
      transform.inputLayout != source.view.layout ||
      transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ ||
      transform.transfer != KODI::VIDEO::OutputColorTransfer::PQ ||
      transform.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020 ||
      transform.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020 ||
      transform.channelDepth != 10 || outputTransformGeneration == 0 ||
      !CanAcceptComposition())
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  VulkanCompositionTargetReadLease readLease;
  if (!source.lease.ReserveDependentRead(source.producerDependency, readLease))
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;

  VulkanPqOutputRequest request{{}, source.view, source.signalEnvelope, transform,
                                outputTransformGeneration, descriptor->Binding(),
                                source.videoSourceIdentity, source.workTicket,
                                std::move(readLease)};
  const auto status = m_executor->Execute(std::move(request));
  if (status != VulkanPqOutputExecutorStatus::SUCCESS)
  {
    if (m_executor->State() == VulkanPqOutputExecutorStatus::PENDING ||
        m_executor->State() == VulkanPqOutputExecutorStatus::CONTAINED ||
        m_executor->HasOutputLease())
      m_sourceDescriptor = std::move(descriptor);
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }
  m_sourceDescriptor = std::move(descriptor);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::SUBMIT, 1, 7,
      {source.videoSourceIdentity->epoch, source.videoSourceIdentity->sequence,
       source.videoSourceIdentity->timelineGeneration,
       source.workTicket->identity.authorityGeneration, source.workTicket->identity.value,
       source.view.identity.poolGeneration, source.view.identity.slot,
       source.view.identity.slotGeneration, source.view.identity.targetGeneration,
       source.producerCompletion.timelineValue, m_executor->CompletionToken().timelineValue,
       m_candidate.value});
  return VulkanRuntimePqOutputProgressStatus::SUBMITTED;
}

VulkanRuntimePqOutputProgressStatus VulkanRuntimePqOutputGraph::Reconcile() noexcept
{
  if (!m_executor)
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  const auto status = m_executor->Reconcile();
  if (status == VulkanPqOutputExecutorStatus::PENDING)
    return VulkanRuntimePqOutputProgressStatus::PENDING;
  if (status != VulkanPqOutputExecutorStatus::COMPLETE)
  {
    if (status != VulkanPqOutputExecutorStatus::CONTAINED &&
        !m_executor->HasOutputLease())
      m_sourceDescriptor.reset();
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }

  auto completed = m_executor->TakeCompleted();
  if (!completed)
  {
    const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
    const ReconcileDiagnosticState diagnostic{
        m_candidate.value,
        m_runtimeGeneration,
        published && published->videoSourceIdentity ? published->videoSourceIdentity->epoch : 0,
        published && published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
        published && published->videoSourceIdentity
            ? published->videoSourceIdentity->timelineGeneration
            : 0,
        published ? published->view.handle.poolGeneration : 0,
        published ? published->view.handle.slot : 0,
        published ? published->view.handle.slotGeneration : 0,
        published ? published->view.handle.targetGeneration : 0,
        static_cast<uint64_t>(status),
        published != nullptr};
    if (diagnostic != m_lastReconcileDiagnostic)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::OUTPUT_SLOT,
          published ? KODI::UTILS::FlightEvent::DEFER : KODI::UTILS::FlightEvent::REJECT,
          published ? 0 : 1, 201,
          {diagnostic.publicationEpoch, diagnostic.publicationSequence,
           diagnostic.publicationTimeline, diagnostic.poolGeneration, diagnostic.slot,
           diagnostic.slotGeneration, diagnostic.targetGeneration, diagnostic.candidate,
           diagnostic.runtimeGeneration, m_identity.contextGeneration,
           diagnostic.publicationPresent, diagnostic.executorStatus});
      m_lastReconcileDiagnostic = diagnostic;
    }
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
      completed ? KODI::UTILS::FlightEvent::COMPLETE : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(status), 1,
      {completed && completed->videoSourceIdentity ? completed->videoSourceIdentity->epoch : 0,
       completed && completed->videoSourceIdentity ? completed->videoSourceIdentity->sequence : 0,
       completed && completed->videoSourceIdentity
           ? completed->videoSourceIdentity->timelineGeneration : 0,
       completed ? completed->view.handle.targetGeneration : 0,
       completed ? completed->view.handle.slot : 0, m_candidate.value, m_runtimeGeneration,
       m_identity.contextGeneration,
       completed && completed->workTicket
           ? completed->workTicket->identity.authorityGeneration : 0,
       completed && completed->workTicket ? completed->workTicket->identity.value : 0,
       completed ? completed->completion.timelineValue : 0,
       m_executor->CommandRecordingInstance()});
  if (!completed->IsValid() || completed->candidate != m_candidate ||
      completed->runtimeGeneration != m_runtimeGeneration)
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  const auto incomingSource = completed->videoSourceIdentity;
  const auto incomingHandle = completed->view.handle;
  const auto incomingCompletion = completed->completion.timelineValue;
  if (!m_publication.Publish(std::move(*completed)))
  {
    const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::REJECT, 0, 209,
        {incomingSource ? incomingSource->epoch : 0,
         incomingSource ? incomingSource->sequence : 0,
         incomingSource ? incomingSource->timelineGeneration : 0,
         incomingHandle.poolGeneration, incomingHandle.slot, incomingHandle.slotGeneration,
         incomingHandle.targetGeneration,
         published && published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
         published ? published->view.handle.targetGeneration : 0,
         m_candidate.value, incomingCompletion, 1});
    return VulkanRuntimePqOutputProgressStatus::EXECUTION_FAILED;
  }
  const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
  if (published)
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::TRANSFER, 1, 205,
        {published->videoSourceIdentity ? published->videoSourceIdentity->epoch : 0,
         published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
         published->videoSourceIdentity ? published->videoSourceIdentity->timelineGeneration : 0,
         published->view.handle.poolGeneration, published->view.handle.slot,
         published->view.handle.slotGeneration, published->view.handle.targetGeneration,
         published->candidate.value, published->runtimeGeneration,
         published->executionContext.contextGeneration, published->completion.timelineValue,
         published->outputTransformGeneration});
  m_sourceDescriptor.reset();
  return VulkanRuntimePqOutputProgressStatus::COMPLETE;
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
           current->executionContext != m_identity || !m_executor || !m_targets)
    result = 3; // Do not retire an output outside this exact runtime graph.
  else if (currentVideoSource.epoch != current->videoSourceIdentity->epoch ||
           currentVideoSource.timelineGeneration !=
               current->videoSourceIdentity->timelineGeneration)
    result = 4; // A timeline discontinuity is not an ordering proof.
  else if (currentVideoSource.sequence <= current->videoSourceIdentity->sequence)
    result = 5; // Same or older source is not supersession evidence.
  else if (m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE ||
           m_executor->HasOutputLease() || m_executor->HasCompletedResult())
    result = 6; // Production-side output work still owns the graph.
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
      current->executionContext != m_identity || !m_executor || !m_targets)
    return false;

  const auto& handle = current->view.handle;
  const KODI::VIDEO::VideoPresentationOutputIdentity exactOutput{
      current->workTicket->identity,
      *current->videoSourceIdentity,
      current->publicationGeneration,
      handle.poolGeneration,
      static_cast<uint64_t>(handle.slot),
      handle.slotGeneration,
      handle.targetGeneration,
      handle.imageGeneration,
      handle.executionContext.contextGeneration,
      current->candidate.value,
      current->runtimeGeneration};
  if (!disposition.IsFor(*current->workTicket, exactOutput))
    return false;

  // The RenderManager disposition only revokes presentation opportunity. It does
  // not complete GPU work or release a consumer borrow; retain every existing
  // exact completion and target-pool guard before terminalizing the mailbox lease.
  if (m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE ||
      m_executor->HasOutputLease() || m_executor->HasCompletedResult() ||
      m_targets->State(handle.slot) != VulkanOutputTargetState::COMPLETE ||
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
      current->executionContext != m_identity || !m_executor ||
      m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE ||
      m_executor->HasOutputLease() || m_executor->HasCompletedResult())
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
