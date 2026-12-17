#include "VulkanFusedOutputExecutor.h"

#include "VulkanCompositionColor.h"
#include "VulkanOutputNumericalPolicy.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool ValidGuiColor(const KODI::VIDEO::GuiCompositionColorDomain& color,
                   VulkanCompositionWorkingMode mode) noexcept
{
  using namespace KODI::VIDEO;
  return color.model == GuiColorModel::RGB &&
         color.primaries == GuiColorPrimaries::BT709 &&
         color.transfer == GuiColorTransfer::LINEAR &&
         color.qualification == GuiColorDomainQualification::QUALIFIED &&
         (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
          mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
}

KODI::VIDEO::LinearSignalEnvelope FusedSignalEnvelope(
    const VulkanCompositionFrameInput& input,
    const VulkanCompletedVideoTargetView& video,
    const VulkanGuiCurrentContentIdentity& gui,
    uint64_t outputTargetGeneration) noexcept
{
  using namespace KODI::VIDEO;
  const GuiCompositionColorDomain workingDomain{
      GuiColorModel::RGB,
      input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 ? GuiColorPrimaries::BT2020
                                                                    : GuiColorPrimaries::BT709,
      GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
  auto guiEnvelope = input.guiSignalEnvelope;
  if (input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      HasGuiCompositionInput(input.compositionMode))
  {
    const auto mapped = MapGuiSignalEnvelopeToHdrWorking(
        guiEnvelope, *input.guiReferenceWhiteNits, gui.target.targetGeneration,
        outputTargetGeneration);
    if (!mapped)
      return LinearSignalEnvelope::Unknown(workingDomain, outputTargetGeneration);
    guiEnvelope = *mapped;
  }
  const auto blend = LinearSignalBlendContract{
      input.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709
          ? GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                      GuiColorTransfer::LINEAR,
                                      GuiColorDomainQualification::QUALIFIED}
          : GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                      GuiColorTransfer::LINEAR,
                                      GuiColorDomainQualification::QUALIFIED},
      GuiBlendOperator::SOURCE_OVER,
      input.guiPremultipliedAlpha,
      input.guiPremultipliedAlpha,
      0.0F,
      1.0F,
      outputTargetGeneration};
  if (input.compositionMode == VulkanCompositionMode::GUI_ONLY)
  {
    if (input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
      return guiEnvelope.IsKnown() ? guiEnvelope
                                   : LinearSignalEnvelope::Unknown(workingDomain,
                                                                   outputTargetGeneration);
    return LinearSignalEnvelope::Proven(
        blend.workingDomain, 0.0F, 1.0F, input.guiSignalEnvelope.sdrReferenceWhiteNits,
        LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, outputTargetGeneration);
  }
  const auto sourceEnvelope = video.signalEnvelope;
  if (input.compositionMode == VulkanCompositionMode::VIDEO_ONLY)
  {
    if (!sourceEnvelope.IsKnown() || sourceEnvelope.domain != blend.workingDomain)
      return LinearSignalEnvelope::Unknown(workingDomain, outputTargetGeneration);
    return LinearSignalEnvelope::Proven(
        blend.workingDomain, std::min(0.0F, sourceEnvelope.minimumLinearComponent),
        std::max(0.0F, sourceEnvelope.maximumLinearComponent),
        sourceEnvelope.sdrReferenceWhiteNits,
        LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, outputTargetGeneration);
  }
  const auto derived = DeriveCompositionSignalEnvelope(sourceEnvelope, guiEnvelope, blend);
  if (derived.status != LinearSignalEnvelopeStatus::VALID)
    return LinearSignalEnvelope::Unknown(workingDomain, outputTargetGeneration);
  return derived.envelope;
}
} // namespace

const char* VulkanCompletedFusedOutput::ValidationFailure() const noexcept
{
  const bool hasVideo = IsVideoCompositionMode(compositionMode);
  const bool hasGui = HasGuiCompositionInput(compositionMode);
  const bool encodingFormatMatches = transform.surfaceEncoding ==
                                            KODI::VIDEO::OutputSurfaceEncoding::SDR
                                        ? transform.MatchesSdrOutputFormat(view.format)
                                        : transform.IsLinearHdr()
                                              ? transform.MatchesHdrOutputFormat(view.format)
                                              : (view.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
                                                 view.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32);
  if (!lease.IsValid())
    return "OUTPUT_LEASE_INVALID";
  if (!view.IsValid())
    return "OUTPUT_VIEW_INVALID";
  if (!encodingFormatMatches)
    return "OUTPUT_FORMAT_MISMATCH";
  if (!logicalComposition.IsValid())
    return "LOGICAL_COMPOSITION_INVALID";
  if (!transform.IsValid())
    return "OUTPUT_TRANSFORM_INVALID";
  if (!transform.logicalComposition)
    return "TRANSFORM_LOGICAL_COMPOSITION_ABSENT";
  if (*transform.logicalComposition != logicalComposition)
    return "TRANSFORM_LOGICAL_COMPOSITION_MISMATCH";
  if (logicalComposition.executionContext != view.handle.executionContext)
    return "LOGICAL_COMPOSITION_EXECUTION_CONTEXT_MISMATCH";
  if (logicalComposition.extent.width != view.extent.width ||
      logicalComposition.extent.height != view.extent.height)
    return "LOGICAL_COMPOSITION_EXTENT_MISMATCH";
  if (logicalComposition.workingMode != transform.inputMode)
    return "LOGICAL_COMPOSITION_WORKING_MODE_MISMATCH";
  if (transform.outputWidth != view.extent.width || transform.outputHeight != view.extent.height)
    return "TRANSFORM_OUTPUT_EXTENT_MISMATCH";
  if (outputTransformGeneration == 0)
    return "OUTPUT_TRANSFORM_GENERATION_INVALID";
  if (realizationGeneration == 0)
    return "REALIZATION_GENERATION_INVALID";
  if (!completion.IsValid())
    return "COMPLETION_TOKEN_INVALID";
  if (completion.executionContext != view.handle.executionContext)
    return "COMPLETION_EXECUTION_CONTEXT_MISMATCH";
  if (completion.semaphore == VK_NULL_HANDLE || completion.timelineValue == 0)
    return "COMPLETION_TIMELINE_INVALID";
  if (joinedProducer)
  {
    const auto& joined = *joinedProducer;
    if (transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
        !QualifyVulkanPqInputEnvelope(transform, joined.signalEnvelope,
                                     view.handle.targetGeneration,
                                     view.handle.targetGeneration).IsValid())
      return "JOINED_PQ_SIGNAL_ENVELOPE_UNQUALIFIED";
    if (commandRecordingIdentity != 0 || videoPublicationKey || fieldOutputOperation ||
        compositionMode != VulkanCompositionMode::VIDEO_GUI ||
        !joined.Matches(view, lease, workTicket, guiContentIdentity, completion,
                        outputTransformGeneration, realizationGeneration) ||
        videoSourceIdentity != std::optional{joined.ticket.source} ||
        !SameOutputTransform(joined.binding.transform, transform) ||
        joined.signalEnvelope != signalEnvelope ||
        joined.qualifiedRpuRenderInputAttached != qualifiedRpuRenderInputAttached)
      return "JOINED_PRODUCER_EVIDENCE_MISMATCH";
  }
  else if (commandRecordingIdentity == 0)
    return "COMMAND_RECORDING_IDENTITY_INVALID";
  if (view.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return "OUTPUT_LAYOUT_MISMATCH";
  if (lease.Handle() != view.handle)
    return "OUTPUT_LEASE_VIEW_MISMATCH";
  if (!signalEnvelope.IsAssociatedWith(view.handle.targetGeneration))
    return "SIGNAL_ENVELOPE_TARGET_MISMATCH";
  if (hasVideo != (videoSourceIdentity && videoSourceIdentity->IsPresentationAdmissible()))
    return "VIDEO_SOURCE_IDENTITY_INVALID";
  if (hasVideo && (!workTicket || !workTicket->IsValid() ||
                   workTicket->source != *videoSourceIdentity))
    return "VIDEO_WORK_TICKET_MISMATCH";
  if (fieldOutputOperation &&
      (!hasVideo || !workTicket || !fieldOutputOperation->IsValid() ||
       fieldOutputOperation->source != *videoSourceIdentity ||
       fieldOutputOperation->runtimeGeneration != workTicket->runtimeGeneration ||
       fieldOutputOperation->rendererExecutionGeneration !=
           workTicket->rendererExecutionGeneration))
    return "FIELD_OUTPUT_OPERATION_MISMATCH";
  if (hasGui != (guiContentIdentity && guiContentIdentity->IsValid()))
    return "GUI_CONTENT_IDENTITY_INVALID";
  if (videoPublicationKey &&
      (!hasVideo || !videoPublicationKey->IsValid() ||
       videoPublicationKey->source != *videoSourceIdentity ||
       videoPublicationKey->workTicket != workTicket ||
       videoPublicationKey->fieldOutputOperation != fieldOutputOperation))
    return "VIDEO_PUBLICATION_KEY_MISMATCH";
  if (qualifiedRpuRenderInputAttached && (!hasVideo || !workTicket))
    return "RPU_INPUT_WITHOUT_VIDEO_AUTHORITY";
  return nullptr;
}

std::optional<VulkanCompletedFusedOutput> MakeCompletedJoinedOutput(
    const VulkanJoinedProducerCompletion& receipt,
    VulkanOutputTargetLease& lease,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) noexcept
{
  if (!lease.IsValid() || lease.Handle() != receipt.outputHandle ||
      !lease.HasCompletedLibplaceboWrite(receipt.completion) || !transform.IsValid() ||
      !transform.logicalComposition || !receipt.binding.IsValid() ||
      !SameOutputTransform(receipt.binding.transform, transform) ||
      receipt.binding.outputTransformGeneration != outputTransformGeneration ||
      receipt.binding.realizationGeneration != realizationGeneration)
    return std::nullopt;
  VulkanCompletedFusedOutput result;
  result.view = lease.View();
  result.logicalComposition = *transform.logicalComposition;
  result.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  result.signalEnvelope = receipt.signalEnvelope;
  result.transform = transform;
  result.outputTransformGeneration = outputTransformGeneration;
  result.realizationGeneration = realizationGeneration;
  result.completion = receipt.completion;
  result.videoSourceIdentity = receipt.ticket.source;
  result.workTicket = receipt.ticket;
  result.guiContentIdentity = receipt.guiContent;
  result.qualifiedRpuRenderInputAttached = receipt.qualifiedRpuRenderInputAttached;
  result.joinedProducer = receipt;
  // Do not grant PQ publication with an unqualified blend interval.
  if (transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      !QualifyVulkanPqInputEnvelope(transform, receipt.signalEnvelope,
                                   receipt.outputHandle.targetGeneration,
                                   receipt.outputHandle.targetGeneration).IsValid())
    return std::nullopt;
  result.lease = std::move(lease);
  if (!result.IsValid())
  {
    lease = std::move(result.lease);
    return std::nullopt;
  }
  return result;
}

VulkanFusedOutputExecutor::VulkanFusedOutputExecutor(
    VulkanRuntimeVideoGraphProvider* videoProvider,
    VulkanGuiTargetPool& guiPool,
    VulkanOutputTargetPool& outputPool,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    const std::array<VulkanFusedOutputPipelineResult, 3>& pipelines,
    VulkanFusedOutputEncoding encoding,
    GraphicsExecutionContextIdentity executionContext,
    VulkanFusedOutputNativeApi api) noexcept
  : m_videoProvider(videoProvider),
    m_guiPool(&guiPool),
    m_outputPool(&outputPool),
    m_commands(&commands),
    m_completion(&completion),
    m_pipelines(&pipelines),
    m_encoding(encoding),
    m_executionContext(executionContext),
    m_api(api)
{
}

VulkanFusedOutputExecutor::~VulkanFusedOutputExecutor()
{
  if (m_state == VulkanFusedOutputExecutorStatus::PENDING)
    ContainIssued();
  else
    ReleasePreIssue();
}

const VulkanFusedOutputPipelineResult* VulkanFusedOutputExecutor::PipelineFor(
    VulkanCompositionMode mode) const noexcept
{
  if (!m_pipelines || mode > VulkanCompositionMode::VIDEO_ONLY)
    return nullptr;
  const auto& pipeline = (*m_pipelines)[static_cast<std::size_t>(mode)];
  return pipeline.pipeline && pipeline.pipeline->IsValid() ? &pipeline : nullptr;
}

bool VulkanFusedOutputExecutor::HasVideoLease() const noexcept
{
  return (m_videoLease && m_videoLease->IsValid()) ||
         (m_preparationVideoLease && m_preparationVideoLease->IsValid());
}

bool VulkanFusedOutputExecutor::HasAcceptedVideoRead(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket, bool preparation) const noexcept
{
  if (!ticket.IsValid() || m_state != VulkanFusedOutputExecutorStatus::PENDING ||
      !m_completionDependency.IsValid() || m_completionDependency.Token() != m_token ||
      !m_recording.IsValid() || !m_outputLease.IsValid() || !m_outputPool || !m_videoProvider ||
      !IsVideoCompositionMode(m_request.composition.compositionMode) ||
      m_request.composition.source != ticket.source ||
      m_request.composition.workTicket != std::optional{ticket})
    return false;
  if (!HasExactOutputOwnership())
    return false;
  if (preparation)
    return m_request.composition.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
           m_preparationVideoLease && !m_preparationVideoLease->IsValid() && !m_videoLease &&
           m_preparationVideoLease->WorkTicket() == ticket;
  return m_videoLease && !m_videoLease->IsValid() && !m_preparationVideoLease &&
         m_videoLease->View().workTicket == std::optional{ticket} &&
         m_videoLease->View().source == ticket.source;
}

std::optional<VulkanPqPresentationRpuEvidence>
VulkanFusedOutputExecutor::ObservePendingPqRpuEvidence(
    const KODI::VIDEO::VideoPresentationPermit& permit) const noexcept
{
  if (!permit.IsValid() || permit.outputRetentionLeaseIdentity ||
      permit.output.fieldOutputOperation ||
      (!HasAcceptedVideoRead(permit.workTicket, false) &&
       !HasAcceptedVideoRead(permit.workTicket, true)))
    return std::nullopt;
  const auto& handle = m_outputLease.Handle();
  const auto& input = m_request.composition;
  const auto& output = permit.output;
  if (output.poolGeneration != handle.poolGeneration || output.slot != handle.slot ||
      output.slotGeneration != handle.slotGeneration ||
      output.targetGeneration != handle.targetGeneration ||
      output.imageGeneration != handle.imageGeneration ||
      output.executionContextGeneration != handle.executionContext.contextGeneration ||
      output.completionTimelineValue != m_token.timelineValue ||
      output.outputTransformGeneration != m_request.outputTransformGeneration ||
      input.fieldOutputOperation)
    return std::nullopt;
  const auto acceptedRpu = m_preparationVideoLease
      ? m_preparationVideoLease->View().qualifiedRpuRenderInputAttached
      : (m_videoLease ? m_videoLease->View().qualifiedRpuRenderInputAttached : std::nullopt);
  VulkanPqPresentationRpuEvidence evidence{
      permit.feedbackId, handle, output.publicationGeneration,
      KODI::VIDEO::OutputOwnerInstanceIdentity{output.runtimeOwnerIdentity},
      output.runtimeGeneration, handle.executionContext, permit.source, permit.workTicket,
      input.fieldOutputOperation,
      input.videoTargetSnapshot ? std::optional{input.videoTargetSnapshot->key} : std::nullopt,
      acceptedRpu};
  return evidence.IsValid() ? std::optional{std::move(evidence)} : std::nullopt;
}

bool VulkanFusedOutputExecutor::HasAcceptedGuiReadFor(
    const VulkanGuiCurrentContentIdentity& identity) const noexcept
{
  if (!identity.IsValid() || m_state != VulkanFusedOutputExecutorStatus::PENDING ||
      !m_guiPool || !m_guiLease || m_guiLease->IsValid() ||
      m_guiLease->ConsumerLeaseIdentity() == 0 || m_guiLease->Identity() != identity.target ||
      m_guiContentIdentity != std::optional{identity} || !m_completion ||
      !m_completionDependency.IsValid() || m_completionDependency.Token() != m_token ||
      !m_recording.IsValid() || !m_outputLease.IsValid() || !m_outputPool)
    return false;
  if (!HasExactOutputOwnership())
    return false;
  // A missing pending reader is not itself proof of completion. The exact accepted
  // submission must be complete according to its original completion authority.
  return OwnsPendingGuiReadFor(identity) ||
         m_completion->Poll(m_token) == VulkanCompletionPollStatus::COMPLETE;
}

bool VulkanFusedOutputExecutor::HasExactOutputOwnership() const noexcept
{
  if (!m_outputPool || !m_outputLease.IsValid())
    return false;
  const auto slot = m_outputPool->ObserveSlot(m_outputLease.Handle().slot);
  const auto& expected = m_pendingOutputReadCompletion.IsValid()
                             ? m_pendingOutputReadCompletion : m_token;
  return slot && slot->targetValid && slot->handle == m_outputLease.Handle() &&
         ((slot->state == VulkanOutputTargetState::PENDING && slot->completion == expected) ||
          (slot->state == VulkanOutputTargetState::COMPLETE && !slot->completion.IsValid()));
}

bool VulkanFusedOutputExecutor::ReservePendingOutputRead(
    const VulkanOutputTargetHandle& handle, const VulkanGpuCompletionDependency& producer,
    VulkanOutputTargetView& view) noexcept
{
  view = {};
  if (m_state != VulkanFusedOutputExecutorStatus::PENDING || m_producerSettled ||
      m_pendingOutputReadReserved || m_pendingOutputReadCompletion.IsValid() ||
      !producer.IsValid() || producer != m_completionDependency || producer.Token() != m_token ||
      !HasExactOutputOwnership() || m_outputLease.Handle() != handle ||
      !m_outputLease.ReserveDependentRead(producer))
    return false;
  m_pendingOutputReadReserved = true;
  view = m_outputLease.View();
  // This is the planned source layout for a GPU-dependent transfer, not a completed view.
  view.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  return true;
}

bool VulkanFusedOutputExecutor::RecordPendingOutputReadBarrier(
    const VulkanCommandRecording& recording, VkImageLayout oldLayout,
    VkImageLayout newLayout) noexcept
{
  return m_state == VulkanFusedOutputExecutorStatus::PENDING && m_pendingOutputReadReserved &&
         m_outputLease.RecordDependentReadLayoutBarrier(recording, oldLayout, newLayout);
}

bool VulkanFusedOutputExecutor::CancelUnsubmittedPendingOutputRead() noexcept
{
  if (m_state != VulkanFusedOutputExecutorStatus::PENDING || !m_pendingOutputReadReserved ||
      !m_outputLease.CancelUnsubmittedDependentRead())
    return false;
  m_pendingOutputReadReserved = false;
  return true;
}

bool VulkanFusedOutputExecutor::MarkPendingOutputReadSubmitted(
    const VulkanAcceptedTransferContinuation& accepted) noexcept
{
  if (m_state != VulkanFusedOutputExecutorStatus::PENDING || !m_pendingOutputReadReserved)
    return false;
  if (m_outputLease.MarkDependentReadSubmitted(accepted) != VulkanOutputTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return false;
  }
  m_pendingOutputReadReserved = false;
  m_pendingOutputReadCompletion = accepted.Consumer().Token();
  return true;
}

void VulkanFusedOutputExecutor::ContainPendingOutputReadAfterIssue() noexcept
{
  if (m_state == VulkanFusedOutputExecutorStatus::PENDING &&
      (m_pendingOutputReadReserved || m_pendingOutputReadCompletion.IsValid()))
    ContainIssued();
}

VulkanCompletedVideoTargetView VulkanFusedOutputExecutor::VideoView() const noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->View();
  return m_videoLease && m_videoLease->IsValid() ? m_videoLease->View()
                                                  : VulkanCompletedVideoTargetView{};
}

bool VulkanFusedOutputExecutor::ValidateRequest(
    const VulkanFusedOutputRequest& request) const noexcept
{
  m_lastFailureForDiagnostics = "NONE";
  const auto reject = [this](const char* reason) {
    m_lastFailureForDiagnostics = reason;
    return false;
  };
  const auto& input = request.composition;
  const auto* pipeline = PipelineFor(input.compositionMode);
  const bool hasVideo = IsVideoCompositionMode(input.compositionMode);
  const bool hasGui = HasGuiCompositionInput(input.compositionMode);
  if (!pipeline)
    return reject("PIPELINE_UNAVAILABLE");
  if (!m_guiPool || !m_outputPool || !m_commands || !m_completion ||
      !m_executionContext.IsValid())
    return reject("EXECUTOR_DEPENDENCY_UNAVAILABLE");
  if (m_guiPool->ExecutionContext() != m_executionContext ||
      m_outputPool->ExecutionContext() != m_executionContext ||
      m_guiPool->CompletionAuthority() != m_completion ||
      m_outputPool->CompletionAuthority() != m_completion)
    return reject("POOL_EXECUTION_AUTHORITY_MISMATCH");
  if (m_commands->QueueCoordinate() != m_completion->QueueCoordinate() ||
      m_commands->QueueAuthority() != m_completion->QueueAuthority())
    return reject("COMMAND_QUEUE_AUTHORITY_MISMATCH");
  if (request.encoding != m_encoding || pipeline->encoding != m_encoding)
    return reject("PIPELINE_ENCODING_MISMATCH");
  if (pipeline->compositionMode != input.compositionMode)
    return reject("PIPELINE_COMPOSITION_MODE_MISMATCH");
  if (pipeline->pipeline->ExecutionContext() != m_executionContext)
    return reject("PIPELINE_EXECUTION_CONTEXT_MISMATCH");
  if (pipeline->pipeline->ColorFormat() != m_outputPool->Format())
    return reject("PIPELINE_TARGET_FORMAT_MISMATCH");
  if (request.outputTransformGeneration == 0 || request.realizationGeneration == 0 ||
      !request.transform.IsValid() || !request.transform.logicalComposition)
    return reject("OUTPUT_TRANSFORM_INVALID");
  if (request.transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      (!request.transform.MatchesSdrOutputFormat(m_outputPool->Format()) ||
       (request.transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR) !=
           (m_encoding == VulkanFusedOutputEncoding::SDR_LINEAR)))
    return reject("SDR_PIXEL_TRANSFER_FORMAT_MISMATCH");
  if (request.transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
      (!IsVulkanFusedHdrOutputEncoding(m_encoding) ||
       request.transform.IsLinearHdr() != (m_encoding == VulkanFusedOutputEncoding::HDR_LINEAR) ||
       (request.transform.IsLinearHdr() &&
        !request.transform.MatchesHdrOutputFormat(m_outputPool->Format()))))
    return reject("HDR_PIXEL_TRANSFER_FORMAT_MISMATCH");
  if (request.transform.inputTarget.IsValid())
    return reject("FUSED_TRANSFORM_HAS_PHYSICAL_COMPOSITION_TARGET");
  if (request.transform.logicalComposition->executionContext != m_executionContext ||
      request.transform.logicalComposition->extent.width != m_outputPool->Extent().width ||
      request.transform.logicalComposition->extent.height != m_outputPool->Extent().height ||
      request.transform.logicalComposition->workingMode != input.mode ||
      request.transform.outputWidth != m_outputPool->Extent().width ||
      request.transform.outputHeight != m_outputPool->Extent().height)
    return reject("LOGICAL_OR_OUTPUT_EXTENT_MISMATCH");
  if (!input.descriptors.IsValid(input.compositionMode))
    return reject("INPUT_DESCRIPTOR_BINDING_INVALID");

  if (hasGui)
  {
    if (!input.guiLease.IsValid() ||
        input.guiLease.Identity().poolGeneration != m_guiPool->PoolGeneration() ||
        input.guiLease.Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        input.descriptors.guiImageView != input.guiLease.View().ImageView() ||
        input.descriptors.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        !input.guiReferenceWhiteIsSdr || !input.guiPremultipliedAlpha ||
        !ValidGuiColor(input.guiColor, input.mode))
      return reject("GUI_INPUT_LEASE_OR_COLOUR_CONTRACT_INVALID");
  }
  if (hasVideo)
  {
    if (!m_videoProvider)
      return reject("VIDEO_PROVIDER_ABSENT");
    if (!input.source.IsPresentationAdmissible())
      return reject("VIDEO_SOURCE_IDENTITY_INVALID");
    if (!input.workTicket)
      return reject("VIDEO_WORK_TICKET_ABSENT");
    if (!input.workTicket->IsValid())
      return reject("VIDEO_WORK_TICKET_INVALID");
    if (input.workTicket->source != input.source)
      return reject("VIDEO_WORK_TICKET_SOURCE_MISMATCH");
    if (m_videoProvider->ExecutionContext() != m_executionContext)
      return reject("VIDEO_PROVIDER_EXECUTION_CONTEXT_MISMATCH");
    VulkanCompletedVideoTargetView videoViewValue;
    if (input.preparationVideoLease)
    {
      if (!input.preparationVideoLease->IsValid() ||
          input.preparationVideoLease->WorkTicket() != *input.workTicket ||
          input.preparationVideoLease->View().source != input.source ||
          input.preparationVideoLease->View().workTicket != input.workTicket ||
          input.preparationVideoLease->View().fieldOutputOperation != input.fieldOutputOperation ||
          input.preparationVideoLease->PreparationSnapshot().geometry.frame != input.source ||
          input.preparationVideoLease->PreparationSnapshot().fieldOutputOperation !=
              input.fieldOutputOperation)
        return reject("PREPARATION_VIDEO_LEASE_IDENTITY_MISMATCH");
      videoViewValue = input.preparationVideoLease->View();
    }
    else
    {
      if (!input.videoTargetSnapshot || !input.videoLease || !input.videoLease->IsValid() ||
          input.videoTargetSnapshot->key.source != input.source ||
          input.videoTargetSnapshot->key.executionContext != m_executionContext ||
          input.videoTargetSnapshot->key.workTicket != input.workTicket ||
          input.videoTargetSnapshot->key.fieldOutputOperation != input.fieldOutputOperation ||
          m_videoProvider->ObserveReadLeaseOwnership(*input.videoTargetSnapshot,
                                                     *input.videoLease) !=
              VulkanVideoReadLeaseOwnership::OWNED)
        return reject("EXACT_VIDEO_READ_LEASE_IDENTITY_MISMATCH");
      videoViewValue = input.videoLease->View();
    }
    if (!videoViewValue.IsStructurallyValid() || videoViewValue.source != input.source ||
        videoViewValue.workTicket != input.workTicket ||
        videoViewValue.fieldOutputOperation != input.fieldOutputOperation ||
        videoViewValue.executionContext != m_executionContext ||
        videoViewValue.layout != VK_IMAGE_LAYOUT_GENERAL ||
        !videoViewValue.referenceWhiteIsSdr || !videoViewValue.alphaOpaque ||
        input.descriptors.videoImageView != videoViewValue.imageView ||
        input.descriptors.videoLayout != videoViewValue.layout ||
        !input.videoPlacement.IsValidFor(videoViewValue.extent, m_outputPool->Extent()))
      return reject("VIDEO_VIEW_OR_PLACEMENT_INVALID");
    if (input.fieldOutputOperation &&
        (!input.fieldOutputOperation->IsValid() ||
         input.fieldOutputOperation->source != input.source ||
         input.fieldOutputOperation->runtimeGeneration != input.workTicket->runtimeGeneration ||
         input.fieldOutputOperation->rendererExecutionGeneration !=
             input.workTicket->rendererExecutionGeneration))
      return reject("FIELD_OPERATION_IDENTITY_MISMATCH");
  }
  if (input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 && hasGui &&
      (!input.guiReferenceWhiteNits || !ResolveGuiHdrWhiteScale(*input.guiReferenceWhiteNits)))
    return reject("HDR_GUI_REFERENCE_WHITE_INVALID");
  return true;
}

void VulkanFusedOutputExecutor::ReleasePreIssue() noexcept
{
  if (m_recording.IsValid() && m_commands &&
      m_commands->DiscardUnsubmitted(m_recording, m_executionContext))
    m_recording = {};
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.ReleaseAcquired());
  if (m_guiLease && m_guiLease->IsValid() && m_guiPool)
    static_cast<void>(m_guiPool->ReleaseUnconsumed(*m_guiLease));
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    static_cast<void>(m_preparationVideoLease->ReleaseUnconsumed());
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ReleaseUnconsumed());
  m_outputLease = {};
  m_guiLease.reset();
  m_preparationVideoLease.reset();
  m_videoLease.reset();
  m_guiContentIdentity.reset();
  m_signalEnvelope = {};
}

void VulkanFusedOutputExecutor::ContainIssued() noexcept
{
  if (m_outputLease.IsValid())
    static_cast<void>(m_outputLease.ContainAfterIssue());
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    static_cast<void>(m_preparationVideoLease->ContainAfterIssue());
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ContainAfterIssue());
  // Normal lease destruction cannot distinguish a provisional read from an accepted
  // command whose ownership registration failed. Preserve the exact image explicitly.
  if (m_guiLease && m_guiLease->IsValid() && m_guiPool)
    static_cast<void>(m_guiPool->ContainConsumerAfterIssue(*m_guiLease, m_completionDependency));
  m_guiLease.reset();
  m_preparationVideoLease.reset();
  m_videoLease.reset();
  m_outputLease = {};
  m_state = VulkanFusedOutputExecutorStatus::CONTAINED;
}

VulkanCompletedVideoTargetReadStatus VulkanFusedOutputExecutor::MarkVideoReadPending() noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->MarkReadPending(m_token);
  return m_videoLease && m_videoLease->IsValid()
             ? m_videoLease->MarkReadPending(m_token)
             : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanFusedOutputExecutorStatus VulkanFusedOutputExecutor::Execute(
    VulkanFusedOutputRequest request) noexcept
{
  const char* admissionFailure{};
  if (m_state != VulkanFusedOutputExecutorStatus::IDLE)
    admissionFailure = "EXECUTOR_NOT_IDLE";
  else if (m_recording.IsValid())
    admissionFailure = "COMMAND_RECORDING_ALREADY_OWNED";
  else if (m_completed)
    admissionFailure = "COMPLETED_OUTPUT_NOT_PUBLISHED";
  else if (m_outputLease.IsValid())
    admissionFailure = "OUTPUT_LEASE_ALREADY_OWNED";
  else if (!ValidateRequest(request))
    admissionFailure = m_lastFailureForDiagnostics;
  if (admissionFailure)
  {
    m_lastFailureForDiagnostics = admissionFailure;
    if (HasGuiCompositionInput(request.composition.compositionMode) &&
        request.composition.guiLease.IsValid() && m_guiPool &&
        request.composition.guiLease.Identity().poolGeneration == m_guiPool->PoolGeneration())
      static_cast<void>(m_guiPool->ReleaseUnconsumed(request.composition.guiLease));
    if (request.composition.preparationVideoLease &&
        request.composition.preparationVideoLease->IsValid())
      static_cast<void>(request.composition.preparationVideoLease->ReleaseUnconsumed());
    if (request.composition.videoLease && request.composition.videoLease->IsValid())
      static_cast<void>(request.composition.videoLease->ReleaseUnconsumed());
    return VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  }

  m_request = std::move(request);
  const auto mode = m_request.composition.compositionMode;
  if (HasGuiCompositionInput(mode))
  {
    m_guiLease.emplace(std::move(m_request.composition.guiLease));
    const auto gui = m_guiLease->View();
    const auto& identity = m_guiLease->Identity();
    m_guiContentIdentity = VulkanGuiCurrentContentIdentity{
        identity, gui.ContentGeneration(), gui.ImageGeneration(), gui.NavigationMutationIdentity(),
        gui.InputIdentity(), gui.ApplicationIteration(), gui.NavigationEventWatermark(),
        gui.WatermarkInputIdentity(), gui.WatermarkApplicationIteration()};
  }
  if (IsVideoCompositionMode(mode))
  {
    if (m_request.composition.preparationVideoLease)
      m_preparationVideoLease.emplace(
          std::move(*m_request.composition.preparationVideoLease));
    else if (m_request.composition.videoLease)
      m_videoLease.emplace(std::move(*m_request.composition.videoLease));
  }

  VulkanOutputTargetPoolStatus acquired{};
  acquired = m_outputPool->Acquire(m_outputLease);
  if (acquired != VulkanOutputTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::OUTPUT_UNAVAILABLE;
  }
  const auto output = m_outputLease.View();
  if (m_request.transform.outputWidth != output.extent.width ||
      m_request.transform.outputHeight != output.extent.height)
  {
    m_lastFailureForDiagnostics = "OUTPUT_TARGET_EXTENT_MISMATCH";
    ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  }
  if (!m_request.transform.logicalComposition ||
      m_request.transform.logicalComposition->extent.width != output.extent.width ||
      m_request.transform.logicalComposition->extent.height != output.extent.height)
  {
    m_lastFailureForDiagnostics = "LOGICAL_COMPOSITION_TARGET_EXTENT_MISMATCH";
    ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  }

  const auto pipeline = PipelineFor(mode);
  const auto outputTargetGeneration = output.handle.targetGeneration;
  const VulkanGuiCurrentContentIdentity guiIdentity =
      m_guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
  m_signalEnvelope = FusedSignalEnvelope(
      m_request.composition,
      HasVideoLease() ? VideoView() : VulkanCompletedVideoTargetView{}, guiIdentity,
      outputTargetGeneration);
  // Qualify the same envelope as WrapFusedOutput, before any command is issued.
  // Only the two explicit signal failures are discardable by the active owner.
  if (IsVulkanFusedHdrOutputEncoding(m_encoding))
  {
    const auto qualification = QualifyVulkanPqInputEnvelope(
        m_request.transform, m_signalEnvelope, outputTargetGeneration, outputTargetGeneration);
    if (!qualification.IsValid())
    {
      auto status = VulkanFusedOutputExecutorStatus::INVALID_INPUT;
      m_lastFailureForDiagnostics = "FUSED_PQ_ENVELOPE_INVALID";
      if (qualification.status == VulkanPqEnvelopeQualificationStatus::UNKNOWN)
      {
        status = VulkanFusedOutputExecutorStatus::UNKNOWN_PQ_INPUT_ENVELOPE;
        m_lastFailureForDiagnostics = "FUSED_SIGNAL_ENVELOPE_UNKNOWN";
      }
      else if (qualification.status == VulkanPqEnvelopeQualificationStatus::OUT_OF_SIGNAL_DOMAIN)
      {
        status = VulkanFusedOutputExecutorStatus::PQ_INPUT_OUT_OF_SIGNAL_DOMAIN;
        m_lastFailureForDiagnostics = "FUSED_PQ_ENVELOPE_OUT_OF_SIGNAL_DOMAIN";
      }
      ReleasePreIssue();
      return status;
    }
  }
  else if (!m_signalEnvelope.IsKnown() ||
           !m_signalEnvelope.IsAssociatedWith(outputTargetGeneration))
  {
    m_lastFailureForDiagnostics = !m_signalEnvelope.IsKnown()
                                      ? "FUSED_SIGNAL_ENVELOPE_UNKNOWN"
                                      : "FUSED_SIGNAL_ENVELOPE_TARGET_MISMATCH";
    ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  }
  m_token = {};
  m_completionDependency = {};
  if (m_commands->Begin(m_recording, m_executionContext, m_commandOrigin,
                        KODI::UTILS::FlightVulkanCommandStage::FUSED_COMPOSITION_OUTPUT) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::COMMAND_BEGIN_FAILED;
  }
  const auto abortAndRelease = [this]() noexcept
  {
    if (m_commands->DiscardUnsubmitted(m_recording, m_executionContext))
    {
      m_recording = {};
      ReleasePreIssue();
    }
    else
      ContainIssued();
  };
  const auto initialLayout = m_outputLease.View().layout;
  m_outputInitialLayout = initialLayout;
  if (initialLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      !m_outputLease.RecordLayoutBarrier(m_recording.commandBuffer, initialLayout,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    abortAndRelease();
    return VulkanFusedOutputExecutorStatus::RECORD_FAILED;
  }
  VulkanFusedOutputRecordRequest record;
  const auto video = HasVideoLease() ? VideoView() : VulkanCompletedVideoTargetView{};
  record.video = video;
  if (m_guiLease)
  {
    const auto view = m_guiLease->View();
    record.gui = {view.Image(), view.ImageView(), view.Format(), view.Extent(), view.Layout(),
                  view.Usage(), view.Identity().targetGeneration, view.ImageGeneration(),
                  m_request.composition.guiColor,
                  m_request.composition.guiReferenceWhiteIsSdr,
                  m_request.composition.guiPremultipliedAlpha, m_executionContext,
                  m_request.composition.guiSignalEnvelope};
  }
  record.output = VulkanFusedOutputAttachment::FromPool(output);
  record.descriptors = m_request.composition.descriptors;
  record.videoPlacement = m_request.composition.videoPlacement;
  record.workingMode = m_request.composition.mode;
  record.compositionMode = mode;
  record.guiReferenceWhiteNits = m_request.composition.guiReferenceWhiteNits;
  record.transform = m_request.transform;
  if (RecordVulkanFusedOutput(m_recording.commandBuffer, *pipeline, m_encoding, record, m_api) !=
      VulkanFusedOutputRecordStatus::SUCCESS ||
      !m_outputLease.RecordLayoutBarrier(m_recording.commandBuffer,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      m_commands->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    abortAndRelease();
    return VulkanFusedOutputExecutorStatus::RECORD_FAILED;
  }
  const auto submit = m_commands->Submit(m_recording, m_executionContext, *m_completion,
                                         m_token, m_completionDependency);
  if (submit != VulkanCommandSubmitStatus::SUCCESS)
  {
    if (submit == VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED)
    {
      if (m_commands->DiscardUnsubmitted(m_recording, m_executionContext))
      {
        m_recording = {};
        ReleasePreIssue();
        return VulkanFusedOutputExecutorStatus::SUBMIT_FAILED;
      }
      ++m_submissionCount;
      ContainIssued();
      return VulkanFusedOutputExecutorStatus::OWNERSHIP_MARKER_FAILED;
    }
    // The command pool distinguishes proven allocation rejection from unknown submission
    // disposition. Device loss and other ambiguous native errors are not proof of non-issue.
    if (submit == VulkanCommandSubmitStatus::DEVICE_LOST ||
        (submit == VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED &&
         m_commands->LastSubmitResult() != VK_ERROR_OUT_OF_HOST_MEMORY &&
         m_commands->LastSubmitResult() != VK_ERROR_OUT_OF_DEVICE_MEMORY))
      ContainIssued();
    else
      ReleasePreIssue();
    return VulkanFusedOutputExecutorStatus::SUBMIT_FAILED;
  }
  ++m_submissionCount;
  // Bind the output owner first. If any later marker fails, the output pool already owns the
  // exact completion token and ContainIssued() can prevent reuse without guessing GPU idleness.
  if (m_outputLease.MarkSubmitted(m_completionDependency,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) !=
          VulkanOutputTargetPoolStatus::PENDING ||
      (HasVideoLease() && MarkVideoReadPending() !=
                              VulkanCompletedVideoTargetReadStatus::ACQUIRED) ||
      (m_guiLease && m_guiPool->MarkConsumerPending(*m_guiLease, m_token) !=
                         VulkanGuiTargetPoolStatus::ACQUIRED))
  {
    ContainIssued();
    return VulkanFusedOutputExecutorStatus::OWNERSHIP_MARKER_FAILED;
  }
  m_state = VulkanFusedOutputExecutorStatus::PENDING;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::SUBMIT,
      static_cast<uint16_t>(submit),
      static_cast<uint16_t>(KODI::UTILS::FlightVulkanCommandStage::FUSED_COMPOSITION_OUTPUT),
      {m_token.timelineValue, m_recording.instance.value,
       static_cast<uint64_t>(mode),
       HasVideoLease() ? video.source.epoch : 0,
       HasVideoLease() ? video.source.sequence : 0,
       HasVideoLease() ? video.source.timelineGeneration : 0,
       HasVideoLease() && video.workTicket ? video.workTicket->identity.value : 0,
       m_guiContentIdentity ? m_guiContentIdentity->contentGeneration : 0,
       output.handle.poolGeneration, output.handle.slot,
       output.handle.slotGeneration, output.handle.targetGeneration});
  return VulkanFusedOutputExecutorStatus::PENDING;
}

VulkanFusedOutputExecutorStatus VulkanFusedOutputExecutor::Reconcile() noexcept
{
  if (m_state == VulkanFusedOutputExecutorStatus::COMPLETE ||
      m_state == VulkanFusedOutputExecutorStatus::CONTAINED)
    return m_state;
  if (m_state != VulkanFusedOutputExecutorStatus::PENDING || !m_token.IsValid() ||
      !m_recording.IsValid() || !m_outputLease.IsValid())
    return VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  // The image can now be owned by a later accepted transfer. Its completion is
  // not the producer's command/input settlement boundary.
  const auto output = m_outputLease.Poll();
  const bool dependent = m_pendingOutputReadReserved || m_pendingOutputReadCompletion.IsValid();
  if (output == VulkanOutputTargetPoolStatus::PENDING && !dependent)
    return m_state;
  if (!m_producerSettled)
  {
    const auto command = m_commands->Poll(m_recording, m_executionContext);
    if (command == VulkanCommandPollStatus::PENDING)
      return m_state;
    if (command != VulkanCommandPollStatus::COMPLETE)
    {
      ContainIssued();
      return m_state;
    }
    // Keep the immutable accepted read snapshots until the output result is assembled.
    const bool hasAcceptedVideo = m_videoLease.has_value() || m_preparationVideoLease.has_value();
    const bool videoContained = hasAcceptedVideo &&
        (!m_videoProvider ||
         m_videoProvider->PollReadCompletions() == VulkanCompletedVideoTargetReadStatus::CONTAINED);
    const auto gui = m_guiLease ? m_guiPool->Poll() : VulkanGuiTargetPoolStatus::ACQUIRED;
    if (videoContained || gui == VulkanGuiTargetPoolStatus::CONTAINED)
    {
      ContainIssued();
      return m_state;
    }
    m_producerSettled = true;
  }
  if (output == VulkanOutputTargetPoolStatus::PENDING)
    return m_state;
  if (output != VulkanOutputTargetPoolStatus::COMPLETE)
  {
    ContainIssued();
    return m_state;
  }
  // A dependent transfer restores and commits the producer-final layout in the pool.
  // Do not replay the original producer layout commit after that later command.
  const auto slot = m_outputPool->ObserveSlot(m_outputLease.Handle().slot);
  const bool layoutCommitted = m_pendingOutputReadCompletion.IsValid()
      ? slot && slot->targetValid && slot->handle == m_outputLease.Handle() &&
            slot->state == VulkanOutputTargetState::COMPLETE &&
            slot->committedLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
      : m_outputPool->CommitLayout(m_outputLease, m_outputInitialLayout,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (!layoutCommitted)
  {
    ContainIssued();
    return m_state;
  }
  const auto acceptedRpu = m_preparationVideoLease
      ? m_preparationVideoLease->View().qualifiedRpuRenderInputAttached
      : (m_videoLease ? m_videoLease->View().qualifiedRpuRenderInputAttached : std::nullopt);
  auto outputView = m_outputLease.View();
  // The lease view is a cached acquisition snapshot. CommitLayout updates the pool's
  // authoritative target record, not the lease copy, so publish the known post-barrier layout
  // alongside the exact image identity.
  outputView.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const auto& input = m_request.composition;
  VulkanLogicalCompositionContract logical{
      m_executionContext, outputView.extent, VulkanGuiWorkingTargetContract::FORMAT,
      input.mode, input.guiReferenceWhiteIsSdr, input.guiPremultipliedAlpha};
  m_completed.emplace(VulkanCompletedFusedOutput{
      std::move(m_outputLease), outputView, logical, input.compositionMode,
      m_signalEnvelope,
      m_request.transform, m_request.outputTransformGeneration, m_request.realizationGeneration,
      m_token, m_recording.instance.value,
      IsVideoCompositionMode(input.compositionMode) ? std::optional{input.source} : std::nullopt,
      input.workTicket, input.fieldOutputOperation, m_guiContentIdentity,
      input.videoTargetSnapshot ? std::optional{input.videoTargetSnapshot->key} : std::nullopt,
      acceptedRpu});
  m_outputLease = {};
  m_guiLease.reset();
  m_videoLease.reset();
  m_preparationVideoLease.reset();
  m_state = VulkanFusedOutputExecutorStatus::COMPLETE;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_OUTPUT, KODI::UTILS::FlightEvent::COMPLETE,
      static_cast<uint16_t>(m_state),
      static_cast<uint16_t>(KODI::UTILS::FlightVulkanCommandStage::FUSED_COMPOSITION_OUTPUT),
      {m_token.timelineValue, m_recording.instance.value,
       static_cast<uint64_t>(input.compositionMode),
       m_completed->view.handle.poolGeneration, m_completed->view.handle.slot,
       m_completed->view.handle.slotGeneration, m_completed->view.handle.targetGeneration,
       m_completed->view.handle.imageGeneration,
       m_completed->videoSourceIdentity ? m_completed->videoSourceIdentity->epoch : 0,
       m_completed->videoSourceIdentity ? m_completed->videoSourceIdentity->sequence : 0,
       m_completed->guiContentIdentity ? m_completed->guiContentIdentity->contentGeneration : 0,
       m_executionContext.contextGeneration});
  return m_state;
}

std::optional<VulkanCompletedFusedOutput> VulkanFusedOutputExecutor::TakeCompleted() noexcept
{
  if (m_state != VulkanFusedOutputExecutorStatus::COMPLETE || !m_completed)
    return std::nullopt;
  auto result = std::move(m_completed);
  m_completed.reset();
  // Reconcile has already observed command completion and the completed value carries the exact
  // recording identity. The executor is now reusable; retaining the old handle while setting
  // IDLE makes the next valid execution fail its own recording-ownership guard.
  m_recording = {};
  m_token = {};
  m_completionDependency = {};
  m_pendingOutputReadReserved = false;
  m_pendingOutputReadCompletion = {};
  m_producerSettled = false;
  m_request = {};
  m_guiContentIdentity.reset();
  m_signalEnvelope = {};
  m_state = VulkanFusedOutputExecutorStatus::IDLE;
  return result;
}

bool VulkanFusedOutputExecutor::BindVideoProvider(
    VulkanRuntimeVideoGraphProvider& provider) noexcept
{
  if (m_videoProvider && m_videoProvider != &provider)
    return false;
  if (provider.ExecutionContext() != m_executionContext || provider.RuntimeGeneration() == 0 ||
      HasVideoLease() || m_outputLease.IsValid() || m_completed || m_recording.IsValid() ||
      m_state == VulkanFusedOutputExecutorStatus::PENDING)
    return false;
  m_videoProvider = &provider;
  return true;
}

bool VulkanFusedOutputExecutor::UnbindVideoProvider(
    VulkanRuntimeVideoGraphProvider& provider) noexcept
{
  if (m_videoProvider != &provider || HasVideoLease() || m_outputLease.IsValid() || m_completed ||
      m_recording.IsValid() ||
      m_state == VulkanFusedOutputExecutorStatus::PENDING)
    return false;
  m_videoProvider = nullptr;
  return true;
}

const VulkanOutputTargetHandle& VulkanFusedOutputExecutor::OutputHandle() const noexcept
{
  static const VulkanOutputTargetHandle invalid{};
  if (m_outputLease.IsValid())
    return m_outputLease.Handle();
  return m_completed ? m_completed->view.handle : invalid;
}
} // namespace KODI::RENDERING::VULKAN
