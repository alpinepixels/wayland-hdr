#include "VulkanCompositionFrameExecutor.h"
#include "VulkanCompositionColor.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
} // namespace

VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanCompletedVideoTargetPublication& videoPublication,
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    const VulkanGraphicsPipeline* guiOnlyPipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : m_videoPublication(&videoPublication),
    m_guiPool(&guiPool),
    m_outputPool(&outputPool),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_pipeline(&pipeline),
    m_guiOnlyPipeline(guiOnlyPipeline),
    m_executionContext(executionContext),
    m_compositionApi(compositionApi)
{
}

VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanCompletedVideoTargetPublication& videoPublication,
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : VulkanCompositionFrameExecutor(videoPublication, guiPool, outputPool, commandPool, completion,
                                   pipeline, nullptr, executionContext, compositionApi)
{
}

bool VulkanCompositionFrameExecutor::SameAuthority() const noexcept
{
  return m_videoPublication != nullptr && m_guiPool != nullptr && m_outputPool != nullptr &&
         m_commandPool != nullptr && m_completion != nullptr &&
         m_guiPool->ExecutionContext() == m_executionContext &&
         m_outputPool->ExecutionContext() == m_executionContext &&
         m_guiPool->CompletionAuthority() == m_completion &&
         m_outputPool->CompletionAuthority() == m_completion &&
         m_commandPool->QueueCoordinate() == m_completion->QueueCoordinate() &&
         m_commandPool->QueueAuthority() == m_completion->QueueAuthority();
}

VulkanCompositionRequest VulkanCompositionFrameExecutor::MakeRequest() const noexcept
{
  const auto gui = m_guiLease->View();
  const auto output = m_outputLease->View();
  const auto video = m_videoLease ? m_videoLease->View() : VulkanCompletedVideoTargetView{};
  VulkanCompositionGuiInput guiInput{gui.Image(),
                                     gui.ImageView(),
                                     gui.Format(),
                                     gui.Extent(),
                                     gui.Layout(),
                                     gui.Usage(),
                                     gui.Identity().targetGeneration,
                                     gui.ImageGeneration(),
                                     m_input.guiColor,
                                     m_input.guiReferenceWhiteIsSdr,
                                     m_input.guiPremultipliedAlpha,
                                     m_executionContext,
                                     m_input.guiSignalEnvelope};
  return {video, guiInput, output, m_input.descriptors, m_input.videoPlacement, m_input.mode,
          m_input.compositionMode, m_input.guiReferenceWhiteNits};
}

void VulkanCompositionFrameExecutor::ReleasePreIssue() noexcept
{
  if (m_outputLease && m_outputLease->IsValid())
    static_cast<void>(m_outputLease->ReleaseUnconsumed());
  if (m_guiLease && m_guiLease->IsValid())
  {
    static_cast<void>(m_guiPool->ReleaseUnconsumed(*m_guiLease));
  }
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ReleaseUnconsumed());
  m_outputLease.reset();
  m_guiLease.reset();
  m_videoLease.reset();
}

bool AbortRecording(VulkanCommandPool& commandPool,
                    VulkanCommandRecording& recording,
                    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (!recording.IsValid())
    return true;
  if (commandPool.Abort(recording, identity) != VulkanCommandAbortStatus::SUCCESS)
    return false;
  recording = {};
  return true;
}

void VulkanCompositionFrameExecutor::ContainIssued() noexcept
{
  if (m_videoLease && m_videoLease->IsValid())
    static_cast<void>(m_videoLease->ContainAfterIssue());
  m_guiLease.reset();
  m_outputLease.reset();
  m_videoLease.reset();
  m_state = VulkanCompositionFrameStatus::CONTAINED;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Execute(
    VulkanCompositionFrameInput input) noexcept
{
  if (m_state != VulkanCompositionFrameStatus::SUCCESS || m_recording.IsValid() ||
      m_completed || !m_videoPublication || !m_guiPool || !m_outputPool || !m_commandPool ||
      !m_completion || !m_pipeline ||
      (input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
       (!input.guiReferenceWhiteNits ||
        !ResolveGuiHdrWhiteScale(*input.guiReferenceWhiteNits))) ||
      (input.compositionMode == VulkanCompositionMode::GUI_ONLY && !m_guiOnlyPipeline) ||
      !m_executionContext.IsValid() || !SameAuthority() ||
      (input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       !input.source.IsPresentationAdmissible()) || !input.guiLease.IsValid() ||
      !input.descriptors.IsValid(input.compositionMode) || !m_compositionApi.beginRendering ||
      !m_compositionApi.endRendering)
  {
    return VulkanCompositionFrameStatus::INVALID_INPUT;
  }

  m_input = std::move(input);
  m_guiIdentity = m_input.guiLease.Identity();
  m_guiLease.emplace(std::move(m_input.guiLease));

  VulkanCompletedVideoTargetReadLease video;
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      m_videoPublication->AcquireStableRead(m_executionContext, m_input.source, *m_completion,
                                            video) != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::VIDEO_ACQUIRE_FAILED;
    return m_state;
  }
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
    m_videoLease.emplace(std::move(video));

  VulkanCompositionTargetLease output;
  if (m_outputPool->Acquire(output) != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED;
    return m_state;
  }
  m_outputLease.emplace(std::move(output));

  const auto outputIdentity = m_outputLease->Identity();
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    const auto gui = m_guiLease->View();
    const auto videoView = m_videoLease->View();
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-VIDEO-GUI phase=COMPOSITION_INPUT mode=VIDEO_GUI "
        "guiPoolGeneration={} guiSlot={} guiSlotGeneration={} guiTargetGeneration={} "
        "guiImageGeneration={} guiExtent={}x{} guiLayout={} guiFormat={} "
        "guiViewValid={} guiPremultiplied={} guiReferenceWhiteIsSdr={} "
        "guiDescriptorMatches={} guiEnvelopeKnown={} "
        "videoSource={}:{}:{} videoTargetGeneration={} videoImageGeneration={} "
        "videoExtent={}x{} videoLayout={} videoViewValid={} videoDescriptorMatches={} "
        "videoSourceRect=({},{} {}x{}) videoDestination=({},{} {}x{}) "
        "videoOrientation={} videoSampling={} outputPoolGeneration={} outputSlot={} "
        "outputSlotGeneration={} outputTargetGeneration={} outputImageGeneration={} "
        "outputExtent={}x{} executionContextGeneration={}",
        gui.Identity().poolGeneration, gui.Identity().slot, gui.Identity().slotGeneration,
        gui.Identity().targetGeneration, gui.ImageGeneration(), gui.Extent().width,
        gui.Extent().height, static_cast<int>(gui.Layout()), static_cast<int>(gui.Format()),
        gui.IsValid(), m_input.guiPremultipliedAlpha, m_input.guiReferenceWhiteIsSdr,
        m_input.descriptors.guiImageView == gui.ImageView(), m_input.guiSignalEnvelope.IsKnown(),
        videoView.source.epoch, videoView.source.sequence, videoView.source.timelineGeneration,
        videoView.targetGeneration, videoView.imageGeneration, videoView.extent.width,
        videoView.extent.height, static_cast<int>(videoView.layout),
        videoView.IsStructurallyValid(), m_input.descriptors.videoImageView == videoView.imageView,
        m_input.videoPlacement.source.x, m_input.videoPlacement.source.y,
        m_input.videoPlacement.source.width, m_input.videoPlacement.source.height,
        m_input.videoPlacement.destination.x, m_input.videoPlacement.destination.y,
        m_input.videoPlacement.destination.width, m_input.videoPlacement.destination.height,
        m_input.videoPlacement.orientationDegrees,
        static_cast<int>(m_input.videoPlacement.sampling), outputIdentity.poolGeneration,
        outputIdentity.slot, outputIdentity.slotGeneration, outputIdentity.targetGeneration,
        outputIdentity.imageGeneration, m_outputLease->View().extent.width,
        m_outputLease->View().extent.height, m_executionContext.contextGeneration);
  }
  auto mappedGuiEnvelope = m_input.guiSignalEnvelope;
  if (m_input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
  {
    const auto mapped = MapGuiSignalEnvelopeToHdrWorking(
        m_input.guiSignalEnvelope, *m_input.guiReferenceWhiteNits, m_guiIdentity.targetGeneration,
        outputIdentity.targetGeneration);
    if (!mapped)
    {
      ReleasePreIssue();
      m_state = VulkanCompositionFrameStatus::INVALID_INPUT;
      return m_state;
    }
    mappedGuiEnvelope = *mapped;
  }
  const auto blend = KODI::VIDEO::LinearSignalBlendContract{
      m_input.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709
          ? KODI::VIDEO::GuiCompositionColorDomain{KODI::VIDEO::GuiColorModel::RGB,
                                                   KODI::VIDEO::GuiColorPrimaries::BT709,
                                                   KODI::VIDEO::GuiColorTransfer::LINEAR,
                                                   KODI::VIDEO::GuiColorDomainQualification::QUALIFIED}
          : KODI::VIDEO::GuiCompositionColorDomain{KODI::VIDEO::GuiColorModel::RGB,
                                                   KODI::VIDEO::GuiColorPrimaries::BT2020,
                                                   KODI::VIDEO::GuiColorTransfer::LINEAR,
                                                   KODI::VIDEO::GuiColorDomainQualification::QUALIFIED},
      KODI::VIDEO::GuiBlendOperator::SOURCE_OVER,
      m_input.guiPremultipliedAlpha,
      m_input.guiPremultipliedAlpha,
      0.0F,
      1.0F,
      outputIdentity.targetGeneration};
  const auto envelope = m_input.compositionMode == VulkanCompositionMode::GUI_ONLY
                            ? KODI::VIDEO::LinearSignalEnvelopeDerivation{
                                  KODI::VIDEO::LinearSignalEnvelopeStatus::VALID,
                                  m_input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                                      ? mappedGuiEnvelope
                                      : KODI::VIDEO::LinearSignalEnvelope::Proven(
                                            blend.workingDomain, 0.0F, 1.0F,
                                            m_input.guiSignalEnvelope.sdrReferenceWhiteNits,
                                            KODI::VIDEO::LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION,
                                            outputIdentity.targetGeneration)}
                            : KODI::VIDEO::DeriveCompositionSignalEnvelope(
                                  m_videoLease->View().signalEnvelope, mappedGuiEnvelope,
                                  blend);
  const auto& videoEnvelope = m_videoLease ? m_videoLease->View().signalEnvelope
                                           : KODI::VIDEO::LinearSignalEnvelope::Unknown();
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-SIGNAL-ENVELOPE COMPOSITION mode={} targetGeneration={} status={} "
            "videoKnown={} videoMinimum={} videoMaximum={} videoUnit={} videoProvenance={} "
            "videoEnvelopeGeneration={} guiKnown={} guiMinimum={} guiMaximum={} "
            "guiUnit={} guiProvenance={} guiEnvelopeGeneration={} resultKnown={} "
            "resultMinimum={} resultMaximum={} resultUnit={} resultProvenance={} "
            "resultEnvelopeGeneration={}",
            static_cast<int>(m_input.compositionMode), outputIdentity.targetGeneration,
            static_cast<int>(envelope.status), videoEnvelope.IsKnown(),
            videoEnvelope.minimumLinearComponent, videoEnvelope.maximumLinearComponent,
            static_cast<int>(videoEnvelope.unit), static_cast<int>(videoEnvelope.provenance),
            videoEnvelope.compositionGeneration, m_input.guiSignalEnvelope.IsKnown(),
            m_input.guiSignalEnvelope.minimumLinearComponent,
            m_input.guiSignalEnvelope.maximumLinearComponent,
            static_cast<int>(m_input.guiSignalEnvelope.unit),
            static_cast<int>(m_input.guiSignalEnvelope.provenance),
            m_input.guiSignalEnvelope.compositionGeneration, envelope.envelope.IsKnown(),
            envelope.envelope.minimumLinearComponent, envelope.envelope.maximumLinearComponent,
            static_cast<int>(envelope.envelope.unit),
            static_cast<int>(envelope.envelope.provenance),
            envelope.envelope.compositionGeneration);
  if (envelope.status == KODI::VIDEO::LinearSignalEnvelopeStatus::INVALID_CONTRACT)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::INVALID_INPUT;
    return m_state;
  }
  m_compositionSignalEnvelope = envelope.envelope;

  if (m_commandPool->Begin(m_recording, m_executionContext) != VulkanCommandBeginStatus::SUCCESS)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::COMMAND_BEGIN_FAILED;
    return m_state;
  }

  const auto abortAndRelease = [this]() noexcept {
    const bool aborted = AbortRecording(*m_commandPool, m_recording, m_executionContext);
    if (!aborted)
      ContainIssued();
    else
      ReleasePreIssue();
    return aborted;
  };

  const auto initialOutputLayout = m_outputLease->View().layout;
  if (initialOutputLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      !m_outputLease->RecordAcquiredLayoutBarrier(m_recording.commandBuffer,
                                                  initialOutputLayout,
                                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    abortAndRelease();
    m_state = VulkanCompositionFrameStatus::COMPOSITION_RECORD_FAILED;
    return m_state;
  }

  const auto outputView = m_outputLease->View();
  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = outputView.imageView;
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = outputView.extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_compositionApi.beginRendering(m_recording.commandBuffer, &rendering);

  const auto request = MakeRequest();
  const auto* recordingPipeline =
      m_input.compositionMode == VulkanCompositionMode::GUI_ONLY ? m_guiOnlyPipeline : m_pipeline;
  const auto compositionStatus = RecordVulkanComposition(
      m_recording.commandBuffer, *recordingPipeline, request, m_compositionApi);
  if (compositionStatus != VulkanCompositionRecordStatus::SUCCESS)
  {
    m_compositionApi.endRendering(m_recording.commandBuffer);
    abortAndRelease();
    m_state = VulkanCompositionFrameStatus::COMPOSITION_RECORD_FAILED;
    return m_state;
  }
  ++m_recordCount;

  m_compositionApi.endRendering(m_recording.commandBuffer);

  if (m_commandPool->End(m_recording, m_executionContext) != VulkanCommandEndStatus::SUCCESS)
  {
    abortAndRelease();
    m_state = VulkanCompositionFrameStatus::COMMAND_END_FAILED;
    return m_state;
  }

  const auto submit = m_commandPool->Submit(m_recording, m_executionContext, *m_completion, m_token);
  if (submit != VulkanCommandSubmitStatus::SUCCESS)
  {
    if (submit == VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED)
      ContainIssued();
    else
    {
      ReleasePreIssue();
      m_state = VulkanCompositionFrameStatus::SUBMIT_FAILED;
    }
    return m_state;
  }
  ++m_submissionCount;

  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      m_videoLease->MarkReadPending(m_token) != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
    ++m_markerAttachmentCount;
  if (m_guiPool->MarkConsumerPending(*m_guiLease, m_token) !=
      VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  if (m_outputLease->MarkPending(m_token) != VulkanCompositionTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  m_state = VulkanCompositionFrameStatus::PENDING;
  return VulkanCompositionFrameStatus::SUCCESS;
}

bool VulkanCompositionFrameExecutor::BindVideoPublication(
    VulkanCompletedVideoTargetPublication& videoPublication) noexcept
{
  const bool pendingNonGui = m_state == VulkanCompositionFrameStatus::PENDING &&
                             m_input.compositionMode != VulkanCompositionMode::GUI_ONLY;
  if (m_videoLease || m_completed || m_state == VulkanCompositionFrameStatus::COMPLETE ||
      m_state == VulkanCompositionFrameStatus::CONTAINED || pendingNonGui)
  {
    const char* reason = m_videoLease ? "VIDEO_LEASE_ALREADY_HELD" :
                         m_completed ? "COMPLETED_TARGET_ALREADY_HELD" :
                         m_state == VulkanCompositionFrameStatus::COMPLETE ? "EXECUTOR_COMPLETE" :
                         m_state == VulkanCompositionFrameStatus::CONTAINED ? "EXECUTOR_CONTAINED" :
                                                                            "PENDING_NON_GUI_TRANSACTION";
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=REJECTED "
              "reason={} executorState={} compositionMode={} videoLease={} completed={}",
              reason, static_cast<int>(m_state), static_cast<int>(m_input.compositionMode),
              m_videoLease.has_value(), m_completed.has_value());
    return false;
  }
  m_videoPublication = &videoPublication;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION status=SUCCESS "
            "executorState={} compositionMode={}",
            static_cast<int>(m_state), static_cast<int>(m_input.compositionMode));
  return true;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Reconcile() noexcept
{
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH COMPOSITION_RECONCILE_ENTER state={} tokenValid={} "
            "tokenValue={} recording={} outputLease={} videoLease={} guiLease={}",
            static_cast<int>(m_state), m_token.IsValid(), m_token.timelineValue,
            m_recording.IsValid(), m_outputLease.has_value(), m_videoLease.has_value(),
            m_guiLease.has_value());
  if (m_state == VulkanCompositionFrameStatus::COMPLETE)
    return m_state;
  if (m_state != VulkanCompositionFrameStatus::PENDING || !m_outputLease || !m_token.IsValid())
    return m_state == VulkanCompositionFrameStatus::CONTAINED
               ? m_state
               : VulkanCompositionFrameStatus::INVALID_STATE;

  const auto command = m_commandPool->Poll(m_recording, m_executionContext);
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH COMPOSITION_RECONCILE_COMMAND status={} tokenValid={} "
            "tokenValue={}",
            static_cast<int>(command), m_token.IsValid(), m_token.timelineValue);
  if (command == VulkanCommandPollStatus::PENDING)
    return m_state;
  if (command != VulkanCommandPollStatus::COMPLETE)
  {
    ContainIssued();
    return m_state;
  }

  if ((m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       m_videoPublication->PollReadCompletions() == VulkanCompletedVideoTargetReadStatus::CONTAINED) ||
      m_outputPool->Poll() == VulkanCompositionTargetPoolStatus::CONTAINED)
  {
    ContainIssued();
    return m_state;
  }
  static_cast<void>(m_guiPool->Poll());
  if (m_guiPool->State(m_guiIdentity.slot) == VulkanGuiTargetSlotState::CONTAINED)
  {
    ContainIssued();
    return m_state;
  }
  if (m_outputPool->State(m_outputLease->Identity().slot) !=
      VulkanCompositionTargetSlotState::COMPLETE)
  {
    ContainIssued();
    return m_state;
  }

  const auto view = m_outputLease->View();
  m_completed.emplace(VulkanCompletedCompositionTarget{std::move(*m_outputLease), view,
                                                       m_executionContext, m_input.mode, true,
                                                       true, m_compositionSignalEnvelope,
                                                       m_input.compositionMode ==
                                                               VulkanCompositionMode::VIDEO_GUI
                                                           ? std::optional{m_input.source}
                                                           : std::nullopt});
  m_outputLease.reset();
  m_guiLease.reset();
  m_videoLease.reset();
  m_state = VulkanCompositionFrameStatus::COMPLETE;
  return m_state;
}

std::optional<VulkanCompletedCompositionTarget> VulkanCompositionFrameExecutor::TakeCompleted() noexcept
{
  if (!m_completed)
    return std::nullopt;
  auto result = std::move(m_completed);
  m_completed.reset();
  return result;
}

bool VulkanCompositionFrameExecutor::RearmForNextFrame() noexcept
{
  if (m_state != VulkanCompositionFrameStatus::COMPLETE || m_completed || m_guiLease ||
      m_outputLease || m_videoLease)
    return false;
  m_recording = {};
  m_input = {};
  m_guiIdentity = {};
  m_compositionSignalEnvelope = {};
  m_state = VulkanCompositionFrameStatus::SUCCESS;
  return true;
}
} // namespace KODI::RENDERING::VULKAN
