#include "VulkanRuntimePqOutputGraph.h"
#include "utils/VulkanDiagnosticControl.h"
#include "utils/FlightRecorder.h"
#include "utils/log.h"

#include <array>

namespace KODI::RENDERING::VULKAN
{
namespace
{
uint16_t PqAdmissionFailureCode(std::string_view reason) noexcept
{
  constexpr std::array<std::string_view, 20> reasons{
      "OUTPUT_EXECUTION_CAPACITY_UNAVAILABLE", "PENDING_TARGET_INVALID",
      "SOURCE_MODE_MISMATCH", "EXECUTION_CONTEXT_MISMATCH",
      "SOURCE_LEASE_IDENTITY_MISMATCH", "RUNTIME_GENERATION_MISMATCH",
      "EXECUTION_GENERATION_MISMATCH", "TRANSFORM_INVALID",
      "TRANSFORM_INPUT_TARGET_MISMATCH", "TRANSFORM_INPUT_MODE_MISMATCH",
      "TRANSFORM_INPUT_LAYOUT_MISMATCH", "SURFACE_ENCODING_MISMATCH",
      "TRANSFER_MISMATCH", "PRIMARIES_MISMATCH", "OUTPUT_ENCODING_MISMATCH",
      "CHANNEL_DEPTH_MISMATCH", "OUTPUT_TRANSFORM_GENERATION_MISSING",
      "DESCRIPTOR_UNAVAILABLE", "SOURCE_READ_LEASE_UNAVAILABLE", "UNKNOWN"};
  for (std::size_t index = 0; index < reasons.size(); ++index)
  {
    if (reason == reasons[index])
      return static_cast<uint16_t>(index + 1);
  }
  return 0;
}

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
  m_descriptorRecycler = std::make_unique<VulkanDescriptorSetRecycler>(
      device.Get(), descriptorLayout, &completion, VulkanDescriptorSetRecyclerConfig{1, 4, 4},
      descriptorApi);
}

VulkanRuntimePqOutputGraph::~VulkanRuntimePqOutputGraph()
{
  m_executor.reset();
  m_pipeline.reset();
  // Close reuse while the completion authority is alive; a still-held source descriptor
  // keeps its pool until it is released.
  m_descriptorRecycler.reset();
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
      !IsPackedTenBit(input.format) || input.targetCount == 0 || input.targetCount > 2)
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
      input.descriptorApi.destroyDescriptorSetLayout(input.device.Get(),
                                                     pipeline.descriptorLayout, nullptr);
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
      source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 || !m_descriptorRecycler ||
      !m_descriptorRecycler->IsValid())
    return nullptr;
  return VulkanRuntimePqOutputDescriptor::Create(*m_device, *m_descriptorRecycler, source,
                                                 m_descriptorApi);
}

void VulkanRuntimePqOutputGraph::RecordAdmissionObservation(
    const std::optional<VideoPictureIdentity>& source,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
    uint16_t path,
    uint16_t decision,
    uint16_t firstFailureCode) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;

  uint64_t blockers = 0;
  if (!m_executor || !m_targets)
    blockers |= 1ULL;
  if (m_executor && m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE)
    blockers |= 1ULL << 1;
  if (m_executor && m_executor->HasOutputLease())
    blockers |= 1ULL << 2;
  if (m_executor && m_executor->HasCompletedResult())
    blockers |= 1ULL << 3;
  const auto* const published = m_publication.Current() ? &*m_publication.Current() : nullptr;
  if (published)
    blockers |= 1ULL << 4;
  if (source && !source->IsPresentationAdmissible())
    blockers |= 1ULL << 5;
  if (source && (!ticket || !ticket->IsValid() || ticket->source != *source))
    blockers |= 1ULL << 6;

  const std::size_t capacity = m_targets ? m_targets->TargetCount() : 0;
  std::size_t available = 0;
  if (m_targets)
  {
    for (std::size_t slot = 0; slot < capacity; ++slot)
    {
      const auto observation = m_targets->ObserveSlot(slot);
      if (observation && observation->state == VulkanOutputTargetState::FREE &&
          observation->targetValid && observation->handle.executionContext == m_identity &&
          observation->handle.poolGeneration != 0)
        ++available;
    }
  }
  if (m_targets && available == 0)
    blockers |= 1ULL << 7;

  const uint64_t attempt = KODI::UTILS::NextFlightDiagnosticIdentity();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::DEFER,
      decision,
      static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::PQ_ATTEMPT),
      {attempt, source ? source->epoch : 0, source ? source->sequence : 0,
       source ? source->timelineGeneration : 0,
       ticket ? ticket->identity.authorityGeneration : 0,
       ticket ? ticket->identity.value : 0, m_runtimeGeneration,
       m_identity.contextGeneration,
       (static_cast<uint64_t>(path) << 32) | firstFailureCode,
       blockers, capacity, available});

  if (m_executor)
  {
    const auto& activeSource = m_executor->CurrentSourceIdentity();
    const auto& activeTicket = m_executor->CurrentWorkTicket();
    const auto activeTarget = m_executor->CurrentSourceTargetIdentity();
    const auto& token = m_executor->CompletionToken();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(m_executor->State()),
        static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::PQ_EXECUTOR),
        {attempt, static_cast<uint64_t>(m_executor->State()), m_executor->HasOutputLease(),
         m_executor->HasCompletedResult(), m_executor->HasPendingSourceRead(),
         activeSource ? activeSource->epoch : 0,
         activeSource ? activeSource->sequence : 0,
         activeSource ? activeSource->timelineGeneration : 0,
         activeTicket ? activeTicket->identity.authorityGeneration : 0,
         activeTicket ? activeTicket->identity.value : 0,
         activeTarget.targetGeneration, token.timelineValue});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::STATE,
        published ? 1 : 0,
        static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::PQ_PUBLICATION),
        {attempt, published != nullptr,
         published ? published->view.handle.poolGeneration : 0,
         published ? published->view.handle.slot : 0,
         published ? published->view.handle.slotGeneration : 0,
         published ? published->view.handle.targetGeneration : 0,
         published && published->videoSourceIdentity ? published->videoSourceIdentity->epoch : 0,
         published && published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
         published && published->videoSourceIdentity
             ? published->videoSourceIdentity->timelineGeneration
             : 0,
         published && published->workTicket
             ? published->workTicket->identity.authorityGeneration
             : 0,
         published && published->workTicket ? published->workTicket->identity.value : 0,
         published ? published->view.handle.imageGeneration : 0});
  }

  if (m_targets)
  {
    for (std::size_t slot = 0; slot < capacity; ++slot)
    {
      const auto observation = m_targets->ObserveSlot(slot);
      if (!observation)
        continue;
      const auto& token = observation->completion;
      const uint64_t validity = (observation->targetPresent ? 1ULL : 0ULL) |
                                (observation->targetValid ? 1ULL << 1 : 0ULL) |
                                (m_targets->IsExactHandleCurrent(observation->handle)
                                     ? 1ULL << 2
                                     : 0ULL);
      const uint64_t queue = (static_cast<uint64_t>(token.queue.family) << 32) |
                             static_cast<uint64_t>(token.queue.index);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(observation->state),
          static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::PQ_TARGET),
          {attempt, slot, observation->handle.poolGeneration,
           observation->handle.slotGeneration, observation->handle.targetGeneration,
           static_cast<uint64_t>(observation->state), token.timelineValue,
           token.presentationGeneration, validity, queue,
           m_targets->ExecutionContext().contextGeneration,
           observation->handle.imageGeneration});
    }
  }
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

bool VulkanRuntimePqOutputGraph::HasExecutionCapacity() const noexcept
{
  return m_executor && m_targets &&
         m_executor->State() == VulkanPqOutputExecutorStatus::COMPLETE &&
         !m_executor->HasOutputLease() && !m_executor->HasCompletedResult() &&
         m_targets->HasFreeTarget();
}

VulkanPqExecutionCapacityBlocker
VulkanRuntimePqOutputGraph::AdmissionBlockerForDiagnostics(bool sourceBearingVideo) const noexcept
{
  if (!m_executor || !m_targets)
    return VulkanPqExecutionCapacityBlocker::GRAPH_UNAVAILABLE;
  if (m_executor->State() != VulkanPqOutputExecutorStatus::COMPLETE)
    return VulkanPqExecutionCapacityBlocker::EXECUTOR_NOT_COMPLETE;
  if (m_executor->HasOutputLease())
    return VulkanPqExecutionCapacityBlocker::OUTPUT_LEASE_HELD;
  if (m_executor->HasCompletedResult())
    return VulkanPqExecutionCapacityBlocker::COMPLETED_RESULT_HELD;
  if (!sourceBearingVideo && m_publication.Current())
    return VulkanPqExecutionCapacityBlocker::PUBLICATION_OCCUPIED;
  if (!m_targets->HasFreeTarget())
    return VulkanPqExecutionCapacityBlocker::NO_FREE_TARGET;
  return VulkanPqExecutionCapacityBlocker::NONE;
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
  const bool executionEligible = source.videoSourceIdentity
                                     ? HasExecutionCapacity()
                                     : CanAcceptComposition();
  if (!executionEligible)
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
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 0,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::NO_TARGET),
                               static_cast<uint16_t>(100 + reason));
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
  {
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 0,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::INVALID_INPUT),
                               20);
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  }

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
  {
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 0,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::DESCRIPTOR_UNAVAILABLE),
                               21);
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  }

  VulkanPqOutputRequest request{std::move(source.lease), source.view, source.signalEnvelope,
                               transform, outputTransformGeneration, descriptor->Binding(),
                               source.videoSourceIdentity, source.workTicket, {},
                               source.guiContentIdentity, source.fieldOutputOperation,
                               source.videoPublicationKey,
                               source.qualifiedRpuRenderInputAttached};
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
  m_lastPendingCompositionRejection = "NONE";
  const char* rejection =
      !source.IsValid() ? "PENDING_TARGET_INVALID"
      : source.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
          ? "SOURCE_MODE_MISMATCH"
      : source.executionContext != m_identity ? "EXECUTION_CONTEXT_MISMATCH"
      : source.lease.Identity() != source.view.identity ? "SOURCE_LEASE_IDENTITY_MISMATCH"
      : source.workTicket->runtimeGeneration != m_runtimeGeneration
          ? "RUNTIME_GENERATION_MISMATCH"
      : source.workTicket->executionContextGeneration != m_identity.contextGeneration
          ? "EXECUTION_GENERATION_MISMATCH"
      : !transform.IsValid() ? "TRANSFORM_INVALID"
      : transform.inputTarget != source.view.identity ? "TRANSFORM_INPUT_TARGET_MISMATCH"
      : transform.inputMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
          ? "TRANSFORM_INPUT_MODE_MISMATCH"
      : transform.inputLayout != source.view.layout ? "TRANSFORM_INPUT_LAYOUT_MISMATCH"
      : transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ
          ? "SURFACE_ENCODING_MISMATCH"
      : transform.transfer != KODI::VIDEO::OutputColorTransfer::PQ
          ? "TRANSFER_MISMATCH"
      : transform.primaries != KODI::VIDEO::OutputColorPrimaries::BT2020
          ? "PRIMARIES_MISMATCH"
      : transform.encoding != KODI::VIDEO::OutputEncoding::PQ_BT2020
          ? "OUTPUT_ENCODING_MISMATCH"
      : transform.channelDepth != 10 ? "CHANNEL_DEPTH_MISMATCH"
      : outputTransformGeneration == 0 ? "OUTPUT_TRANSFORM_GENERATION_MISSING"
      : !HasExecutionCapacity() ? "OUTPUT_EXECUTION_CAPACITY_UNAVAILABLE"
                                : nullptr;
  if (rejection)
  {
    m_lastPendingCompositionRejection = rejection;
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGERROR,
        "VULKAN-PQ-PENDING-INPUT result=REJECTED reason={} source={}:{}:{} ticket={} "
        "runtimeGeneration={} ticketRuntimeGeneration={} executionContext={} "
        "ticketExecutionContext={} sourceTarget={}:{}:{}:{} transformTarget={}:{}:{}:{} "
        "sourceLayout={} transformLayout={} transformMode={} surfaceEncoding={} transfer={} "
        "primaries={} encoding={} depth={} outputTransformGeneration={} executorState={} "
        "outputLease={} completedResult={} targetFree={} pendingTargetValid={}",
        rejection, source.videoSourceIdentity ? source.videoSourceIdentity->epoch : 0,
        source.videoSourceIdentity ? source.videoSourceIdentity->sequence : 0,
        source.videoSourceIdentity ? source.videoSourceIdentity->timelineGeneration : 0,
        source.workTicket ? source.workTicket->identity.value : 0, m_runtimeGeneration,
        source.workTicket ? source.workTicket->runtimeGeneration : 0,
        m_identity.contextGeneration,
        source.workTicket ? source.workTicket->executionContextGeneration : 0,
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration,
        transform.inputTarget.poolGeneration, transform.inputTarget.slot,
        transform.inputTarget.slotGeneration, transform.inputTarget.targetGeneration,
        static_cast<int>(source.view.layout), static_cast<int>(transform.inputLayout),
        static_cast<int>(transform.inputMode), static_cast<int>(transform.surfaceEncoding),
        static_cast<int>(transform.transfer), static_cast<int>(transform.primaries),
        static_cast<int>(transform.encoding), transform.channelDepth,
        outputTransformGeneration, m_executor ? static_cast<int>(m_executor->State()) : -1,
        m_executor && m_executor->HasOutputLease(),
        m_executor && m_executor->HasCompletedResult(),
        m_targets && m_targets->HasFreeTarget(), source.IsValid());
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 1,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::INVALID_INPUT),
                               PqAdmissionFailureCode(rejection));
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  }

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
  {
    m_lastPendingCompositionRejection = "DESCRIPTOR_UNAVAILABLE";
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-PQ-PENDING-INPUT result=REJECTED reason=DESCRIPTOR_UNAVAILABLE "
        "source={}:{}:{} ticket={} target={}:{}:{}:{}",
        source.videoSourceIdentity->epoch, source.videoSourceIdentity->sequence,
        source.videoSourceIdentity->timelineGeneration, source.workTicket->identity.value,
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration);
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 1,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::DESCRIPTOR_UNAVAILABLE),
                               PqAdmissionFailureCode("DESCRIPTOR_UNAVAILABLE"));
    return VulkanRuntimePqOutputProgressStatus::DESCRIPTOR_UNAVAILABLE;
  }

  VulkanCompositionTargetReadLease readLease;
  if (!source.lease.ReserveDependentRead(source.producerDependency, readLease))
  {
    m_lastPendingCompositionRejection = "SOURCE_READ_LEASE_UNAVAILABLE";
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-PQ-PENDING-INPUT result=REJECTED reason=SOURCE_READ_LEASE_UNAVAILABLE "
        "source={}:{}:{} ticket={} target={}:{}:{}:{} producerCompletion={} "
        "producerDependency={}",
        source.videoSourceIdentity->epoch, source.videoSourceIdentity->sequence,
        source.videoSourceIdentity->timelineGeneration, source.workTicket->identity.value,
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration,
        source.producerCompletion.timelineValue, source.producerDependency.Token().timelineValue);
    RecordAdmissionObservation(source.videoSourceIdentity, source.workTicket, 1,
                               static_cast<uint16_t>(VulkanRuntimePqOutputProgressStatus::SOURCE_READ_LEASE_UNAVAILABLE),
                               PqAdmissionFailureCode("SOURCE_READ_LEASE_UNAVAILABLE"));
    return VulkanRuntimePqOutputProgressStatus::SOURCE_READ_LEASE_UNAVAILABLE;
  }

  VulkanPqOutputRequest request{{}, source.view, source.signalEnvelope, transform,
                                outputTransformGeneration, descriptor->Binding(),
                                source.videoSourceIdentity, source.workTicket,
                                std::move(readLease), source.guiContentIdentity,
                                source.fieldOutputOperation,
                                source.videoPublicationKey,
                                source.qualifiedRpuRenderInputAttached};
  const auto status = m_executor->Execute(std::move(request));
  m_lastPendingExecutorStatus = status;
  if (status != VulkanPqOutputExecutorStatus::SUCCESS)
  {
    const auto& sourceIdentity = source.view.identity;
    const uint64_t epoch = source.videoSourceIdentity ? source.videoSourceIdentity->epoch : 0;
    const uint64_t timeline = source.videoSourceIdentity
                                  ? source.videoSourceIdentity->timelineGeneration
                                  : 0;
    const ExecutorFailureDiagnosticState failure{
        status, epoch, timeline, sourceIdentity.targetGeneration,
        m_identity.contextGeneration};
    if (!m_lastExecutorFailureDiagnostic || *m_lastExecutorFailureDiagnostic != failure)
    {
      m_lastExecutorFailureDiagnostic = failure;
      const uint64_t sequence = source.videoSourceIdentity
                                    ? source.videoSourceIdentity->sequence
                                    : 0;
      const uint64_t ticket = source.workTicket ? source.workTicket->identity.value : 0;
      CLog::Log(LOGERROR,
                "VULKAN-PQ-EXECUTOR-FAILURE stage=ExecutePendingComposition innerStatus={}({}) "
                "source={}:{}:{} ticket={} candidate={} runtimeGeneration={} executionContext={} "
                "sourceTarget={}:{}:{}:{} envelopeKnown={} envelopeDomain={} envelopeGeneration={} "
                "envelopeMin={} envelopeMax={} outputEncoding={} transformGeneration={} "
                "executorState={} outputLease={}",
                static_cast<int>(status), VulkanPqOutputExecutorStatusName(status), epoch,
                sequence, timeline, ticket, m_candidate.value, m_runtimeGeneration,
                m_identity.contextGeneration, sourceIdentity.poolGeneration, sourceIdentity.slot,
                sourceIdentity.slotGeneration, sourceIdentity.targetGeneration,
                source.signalEnvelope.IsKnown(),
                static_cast<int>(source.signalEnvelope.domain.transfer),
                source.signalEnvelope.compositionGeneration,
                source.signalEnvelope.minimumLinearComponent,
                source.signalEnvelope.maximumLinearComponent, static_cast<int>(transform.encoding),
                outputTransformGeneration, static_cast<int>(m_executor->State()),
                m_executor->HasOutputLease());
      // OWNER_PROGRESS retains OUTPUT_SLOT events. Reason 280 is a sparse exact inner-result
      // record, distinct from the high-volume admission observations and outer graph status.
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(status), 280,
          {epoch, sequence, timeline, ticket, m_candidate.value, m_runtimeGeneration,
           m_identity.contextGeneration, sourceIdentity.poolGeneration, sourceIdentity.slot,
           sourceIdentity.slotGeneration, sourceIdentity.targetGeneration,
           outputTransformGeneration});
    }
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

VulkanRuntimePqOutputProgressStatus
VulkanRuntimePqOutputGraph::ExecutePendingGuiOnlyComposition(
    VulkanPendingCompositionTarget& source,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration,
    uint64_t diagnosticOpportunityIdentity) noexcept
{
  // This is deliberately separate from ExecutePendingComposition(): the latter is VIDEO_GUI
  // admission and requires an exact source/ticket. GUI_ONLY carries neither and must not gain
  // either merely to use the same GPU dependency mechanism.
  const bool exactGuiOnlyProducer =
      source.IsValid() && !source.videoSourceIdentity && !source.workTicket &&
      source.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      source.executionContext == m_identity && source.lease.Identity() == source.view.identity &&
      source.producerDependency.IsValid() &&
      source.producerDependency.Token() == source.producerCompletion &&
      source.producerCompletion.executionContext == m_identity;
  const bool exactPqTransform =
      transform.IsValid() && transform.inputTarget == source.view.identity &&
      transform.inputExecutionContext == m_identity &&
      transform.inputExtent.width == source.view.extent.width &&
      transform.inputExtent.height == source.view.extent.height &&
      transform.inputFormat == source.view.format &&
      transform.inputLayout == source.view.layout &&
      transform.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      transform.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
      transform.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
      transform.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
      transform.channelDepth == 10 && outputTransformGeneration != 0;
  if (!exactGuiOnlyProducer || !exactPqTransform || !CanAcceptComposition())
  {
    m_lastPendingCompositionRejection = !exactGuiOnlyProducer ? "GUI_ONLY_PRODUCER_MISMATCH"
                                       : !exactPqTransform ? "PQ_TRANSFORM_MISMATCH"
                                                           : "PQ_CAPACITY_UNAVAILABLE";
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-PQ-PENDING-GUI result=REJECTED reason={} videoIdentityPresent={} "
        "ticketPresent={} producerToken={} dependencyToken={} target={}:{}:{}:{} "
        "capacity={} publicationOccupied={}",
        m_lastPendingCompositionRejection, source.videoSourceIdentity.has_value(),
        source.workTicket.has_value(), source.producerCompletion.timelineValue,
        source.producerDependency.IsValid() ? source.producerDependency.Token().timelineValue : 0,
        source.view.identity.poolGeneration, source.view.identity.slot,
        source.view.identity.slotGeneration, source.view.identity.targetGeneration,
        CanAcceptComposition(), m_publication.HasCurrent());
    return VulkanRuntimePqOutputProgressStatus::INVALID_INPUT;
  }

  auto descriptor = CreateDescriptor(source.view);
  if (!descriptor)
  {
    m_lastPendingCompositionRejection = "DESCRIPTOR_UNAVAILABLE";
    return VulkanRuntimePqOutputProgressStatus::DESCRIPTOR_UNAVAILABLE;
  }
  VulkanCompositionTargetReadLease readLease;
  if (!source.lease.ReserveDependentRead(source.producerDependency, readLease))
  {
    m_lastPendingCompositionRejection = "SOURCE_READ_LEASE_UNAVAILABLE";
    return VulkanRuntimePqOutputProgressStatus::SOURCE_READ_LEASE_UNAVAILABLE;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_ONLY_PQ_HANDOFF,
        KODI::UTILS::FlightEvent::ADMIT, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOnlyPqHandoffReason::DEPENDENT_READ_RESERVED),
        {diagnosticOpportunityIdentity, source.view.identity.poolGeneration,
         source.view.identity.slot, source.view.identity.slotGeneration,
         source.view.identity.targetGeneration, source.producerCompletion.timelineValue,
         source.producerDependency.Token().timelineValue,
         m_identity.contextGeneration, m_candidate.value, m_runtimeGeneration, 0, 0});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::ADMIT, 1, 8,
      {source.view.identity.poolGeneration, source.view.identity.slot,
       source.view.identity.slotGeneration, source.view.identity.targetGeneration,
       source.producerCompletion.timelineValue, source.producerDependency.Token().timelineValue,
       m_identity.contextGeneration, m_candidate.value, m_runtimeGeneration,
       outputTransformGeneration, 0, 0});

  VulkanPqOutputRequest request{{}, source.view, source.signalEnvelope, transform,
                                outputTransformGeneration, descriptor->Binding(),
                                std::nullopt, std::nullopt, std::move(readLease),
                                source.guiContentIdentity, std::nullopt};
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
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::SUBMIT, 1, 9,
      {source.view.identity.poolGeneration, source.view.identity.slot,
       source.view.identity.slotGeneration, source.view.identity.targetGeneration,
       source.producerCompletion.timelineValue, m_executor->CompletionToken().timelineValue,
       m_candidate.value, m_runtimeGeneration, m_identity.contextGeneration,
       outputTransformGeneration, 0, 0});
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

  // Keep a completed result in its executor-owned lease until the single
  // consumer publication mailbox is free. The result is not discarded and
  // cannot be mistaken for presentation-ready output before this transfer.
  if (m_executor->HasCompletedResult() && !HasPublicationCapacity())
    return VulkanRuntimePqOutputProgressStatus::PUBLICATION_OCCUPIED;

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
  if (published && KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_OUTPUT,
        KODI::UTILS::FlightEvent::TRANSFER, 1, 280,
        {published->videoSourceIdentity ? published->videoSourceIdentity->epoch : 0,
         published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
         published->videoSourceIdentity ? published->videoSourceIdentity->timelineGeneration : 0,
         published->workTicket ? published->workTicket->identity.authorityGeneration : 0,
         published->workTicket ? published->workTicket->identity.value : 0,
         published->publicationGeneration, published->view.handle.poolGeneration,
         published->view.handle.slot, published->view.handle.slotGeneration,
         published->view.handle.targetGeneration, published->completion.timelineValue,
         published->candidate.value});
    const auto gui = published->guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
        KODI::UTILS::FlightEvent::TRANSFER, 1,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOutputLifecycleReason::PQ_PUBLICATION),
        {published->publicationGeneration, published->view.handle.poolGeneration,
         published->view.handle.slot, published->view.handle.slotGeneration,
         published->view.handle.targetGeneration, published->view.handle.imageGeneration,
         gui.target.poolGeneration, gui.target.slot, gui.target.slotGeneration,
         gui.target.targetGeneration, gui.contentGeneration, gui.navigationMutationIdentity});
  }
  if (published)
  {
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
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::TRANSFER,
          1, 262,
          {published->videoSourceIdentity ? published->videoSourceIdentity->epoch : 0,
           published->videoSourceIdentity ? published->videoSourceIdentity->sequence : 0,
           published->videoSourceIdentity ? published->videoSourceIdentity->timelineGeneration : 0,
           published->workTicket ? published->workTicket->identity.authorityGeneration : 0,
           published->workTicket ? published->workTicket->identity.value : 0,
           published->publicationGeneration, published->view.handle.poolGeneration,
           published->view.handle.slot, published->view.handle.slotGeneration,
           published->view.handle.targetGeneration, published->candidate.value,
           published->runtimeGeneration});
  }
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
      current->runtimeGeneration,
      current->fieldOutputOperation};
  if (!disposition.IsFor(*current->workTicket, exactOutput))
    return false;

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
