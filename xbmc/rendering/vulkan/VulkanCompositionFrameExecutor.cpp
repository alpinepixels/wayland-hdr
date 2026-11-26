#include "VulkanCompositionFrameExecutor.h"
#include "VulkanCompositionColor.h"
#include "VulkanGuiNavigationTrace.h"
#include "utils/VulkanDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"

#include "utils/FlightRecorder.h"

#include "utils/log.h"
#include "ServiceBroker.h"
#include "guilib/GUIWindowManager.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
void RecordCompositionTargetAdmission(const VulkanCompositionTargetPool& pool,
                                     const VulkanCompositionFrameInput& input,
                                     const VulkanCommandOrigin& origin,
                                     VulkanCompositionTargetPoolStatus result) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;

  const uint64_t attempt = KODI::UTILS::NextFlightDiagnosticIdentity();
  const auto capacity = pool.SlotCount();
  uint64_t compatibleFree = 0;
  for (std::size_t slot = 0; slot < capacity; ++slot)
  {
    const auto observation = pool.ObserveSlot(slot);
    if (observation && observation->state == VulkanCompositionTargetSlotState::FREE &&
        observation->targetValid && pool.Mode() == input.mode &&
        pool.Extent().width != 0 && pool.Extent().height != 0)
      ++compatibleFree;
  }

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::DEFER,
      static_cast<uint16_t>(result),
      static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::COMPOSITION_ATTEMPT),
      {attempt, static_cast<uint64_t>(input.compositionMode), input.source.epoch,
       input.source.sequence, input.source.timelineGeneration,
       input.workTicket ? input.workTicket->identity.authorityGeneration : 0,
       input.workTicket ? input.workTicket->identity.value : 0, origin.runtimeGeneration,
       pool.ExecutionContext().contextGeneration, capacity, compatibleFree,
       static_cast<uint64_t>(result)});

  for (std::size_t slot = 0; slot < capacity; ++slot)
  {
    const auto observation = pool.ObserveSlot(slot);
    if (!observation)
      continue;
    const uint64_t obligations =
        (observation->producerComplete ? 1ULL : 0ULL) |
        (observation->dependentReadReserved ? 1ULL << 1 : 0ULL) |
        (observation->dependentReadSubmitted ? 1ULL << 2 : 0ULL) |
        (observation->dependentComplete ? 1ULL << 3 : 0ULL) |
        (observation->targetPresent ? 1ULL << 4 : 0ULL) |
        (observation->targetValid ? 1ULL << 5 : 0ULL);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RESOURCE_ADMISSION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(observation->state),
        static_cast<uint16_t>(KODI::UTILS::FlightResourceAdmissionReason::COMPOSITION_TARGET),
        {attempt, slot, observation->identity.poolGeneration,
         observation->identity.slotGeneration, observation->identity.targetGeneration,
         static_cast<uint64_t>(observation->state),
         observation->producerCompletion.timelineValue,
         observation->producerCompletion.presentationGeneration,
         observation->dependentCompletion.timelineValue,
         observation->dependentCompletion.presentationGeneration, obligations,
         pool.ExecutionContext().contextGeneration});
  }
}
} // namespace

VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    const VulkanGraphicsPipeline* guiOnlyPipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : m_guiPool(&guiPool),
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
    VulkanRuntimeVideoGraphProvider& videoProvider,
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    const VulkanGraphicsPipeline* guiOnlyPipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : VulkanCompositionFrameExecutor(guiPool, outputPool, commandPool, completion, pipeline,
                                   guiOnlyPipeline, executionContext, compositionApi)
{
  if (!BindVideoProvider(videoProvider))
    m_state = VulkanCompositionFrameStatus::INVALID_INPUT;
}

VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanRuntimeVideoGraphProvider& videoProvider,
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : VulkanCompositionFrameExecutor(videoProvider, guiPool, outputPool, commandPool, completion,
                                   pipeline, nullptr, executionContext, compositionApi)
{
}

VulkanCompositionFrameExecutor::VulkanCompositionFrameExecutor(
    VulkanGuiTargetPool& guiPool,
    VulkanCompositionTargetPool& outputPool,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    const VulkanGraphicsPipeline& pipeline,
    GraphicsExecutionContextIdentity executionContext,
    VulkanCompositionNativeApi compositionApi) noexcept
  : VulkanCompositionFrameExecutor(guiPool, outputPool, commandPool, completion,
                                   pipeline, nullptr, executionContext, compositionApi)
{
}

bool VulkanCompositionFrameExecutor::SameAuthority() const noexcept
{
  return m_guiPool != nullptr && m_outputPool != nullptr &&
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
  const auto output = m_outputLease->View();
  const auto video = HasVideoReadLease() ? VideoReadView() : VulkanCompletedVideoTargetView{};
  VulkanCompositionGuiInput guiInput;
  if (m_guiLease)
  {
    const auto gui = m_guiLease->View();
    guiInput = {gui.Image(),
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
  }
  return {video, guiInput, output, m_input.descriptors, m_input.videoPlacement, m_input.mode,
          m_input.compositionMode, m_input.guiReferenceWhiteNits};
}

bool VulkanCompositionFrameExecutor::HasVideoReadLease() const noexcept
{
  return (m_videoLease && m_videoLease->IsValid()) ||
         (m_preparationVideoLease && m_preparationVideoLease->IsValid());
}

VulkanCompletedVideoTargetView VulkanCompositionFrameExecutor::VideoReadView() const noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->View();
  return m_videoLease && m_videoLease->IsValid() ? m_videoLease->View()
                                                  : VulkanCompletedVideoTargetView{};
}

std::optional<bool> VulkanCompositionFrameExecutor::QualifiedRpuInputForCurrentVideoRead() const noexcept
{
  if (!IsVideoCompositionMode(m_input.compositionMode) || !HasVideoReadLease() ||
      !m_input.workTicket || !m_input.workTicket->IsValid())
    return std::nullopt;
  const auto view = VideoReadView();
  if (!view.IsStructurallyValid() || view.source != m_input.source ||
      view.workTicket != m_input.workTicket ||
      view.executionContext != m_executionContext ||
      view.fieldOutputOperation != m_input.fieldOutputOperation)
    return std::nullopt;
  return view.qualifiedRpuRenderInputAttached;
}

VulkanCompletedVideoTargetReadStatus VulkanCompositionFrameExecutor::MarkVideoReadPending(
    const VulkanCompletionToken& token) noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->MarkReadPending(token);
  return m_videoLease && m_videoLease->IsValid()
             ? m_videoLease->MarkReadPending(token)
             : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompositionFrameExecutor::ContainVideoRead() noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->ContainAfterIssue();
  return m_videoLease && m_videoLease->IsValid()
             ? m_videoLease->ContainAfterIssue()
             : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

VulkanCompletedVideoTargetReadStatus VulkanCompositionFrameExecutor::ReleaseVideoRead() noexcept
{
  if (m_preparationVideoLease && m_preparationVideoLease->IsValid())
    return m_preparationVideoLease->ReleaseUnconsumed();
  return m_videoLease && m_videoLease->IsValid()
             ? m_videoLease->ReleaseUnconsumed()
             : VulkanCompletedVideoTargetReadStatus::INVALID_LEASE;
}

void VulkanCompositionFrameExecutor::ReleasePreIssue() noexcept
{
  bool videoReadReleased = !HasVideoReadLease();
  if (m_outputLease && m_outputLease->IsValid())
    static_cast<void>(m_outputLease->ReleaseUnconsumed());
  if (m_guiLease && m_guiLease->IsValid())
  {
    static_cast<void>(m_guiPool->ReleaseUnconsumed(*m_guiLease));
  }
  if (HasVideoReadLease())
    videoReadReleased = ReleaseVideoRead() == VulkanCompletedVideoTargetReadStatus::ACQUIRED;
  m_outputLease.reset();
  m_guiLease.reset();
  // Keep the exact lease as a recovery handle if the provider did not confirm
  // pre-issue cancellation. Its provider-owned record remains authoritative.
  if (videoReadReleased)
  {
    m_videoLease.reset();
    m_preparationVideoLease.reset();
  }
  m_submittedQualifiedRpuRenderInputAttached.reset();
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
  bool videoReadContained = !HasVideoReadLease();
  if (HasVideoReadLease())
    videoReadContained =
        ContainVideoRead() == VulkanCompletedVideoTargetReadStatus::CONTAINED;
  m_guiLease.reset();
  m_outputLease.reset();
  // Do not destroy the caller's final recovery handle unless containment was
  // recorded for its exact provider-owned read identity.
  if (videoReadContained)
  {
    m_videoLease.reset();
    m_preparationVideoLease.reset();
  }
  m_submittedQualifiedRpuRenderInputAttached.reset();
  m_state = VulkanCompositionFrameStatus::CONTAINED;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Execute(
    VulkanCompositionFrameInput input) noexcept
{
  uint16_t failedGate{};
  // Ask the provider once. Its answer is a claim-ordered observation of the producer's
  // publication; asking again later on this thread cannot make it more exact, only race the
  // producer transaction a second time.
  const auto videoReadOwnership =
      IsVideoCompositionMode(input.compositionMode) && input.videoLease &&
              input.videoTargetSnapshot && input.videoLease->IsValid() && m_videoProvider
          ? m_videoProvider->ObserveReadLeaseOwnership(*input.videoTargetSnapshot,
                                                       *input.videoLease)
          : VulkanVideoReadLeaseOwnership::NOT_OWNED;
  if (m_state != VulkanCompositionFrameStatus::SUCCESS)
    failedGate = 1;
  else if (m_recording.IsValid())
    failedGate = 2;
  else if (m_completed)
    failedGate = 3;
  else if (!m_guiPool || !m_outputPool || !m_commandPool ||
           !m_completion || !m_pipeline)
    failedGate = 4;
  else if (IsVideoCompositionMode(input.compositionMode) &&
           (!m_videoProvider ||
            (!input.preparationVideoLease &&
             (!input.videoTargetSnapshot || !input.videoLease))))
    failedGate = 20;
  else if (input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
           HasGuiCompositionInput(input.compositionMode) &&
           (!input.guiReferenceWhiteNits ||
            !ResolveGuiHdrWhiteScale(*input.guiReferenceWhiteNits)))
    failedGate = 5;
  else if (input.compositionMode == VulkanCompositionMode::GUI_ONLY && !m_guiOnlyPipeline)
    failedGate = 6;
  else if (input.compositionMode == VulkanCompositionMode::VIDEO_ONLY && !m_videoOnlyPipeline)
    failedGate = 18;
  else if (!m_executionContext.IsValid())
    failedGate = 7;
  else if (!SameAuthority())
    failedGate = 8;
  else if (IsVideoCompositionMode(input.compositionMode) &&
           !input.source.IsPresentationAdmissible())
    failedGate = 9;
  else if (IsVideoCompositionMode(input.compositionMode) &&
           input.workTicket &&
           (!input.workTicket->IsValid() || input.workTicket->source != input.source))
    failedGate = 15;
  else if (IsVideoCompositionMode(input.compositionMode) && input.fieldOutputOperation &&
           (!input.fieldOutputOperation->IsValid() ||
            input.fieldOutputOperation->source != input.source || !input.workTicket ||
            input.fieldOutputOperation->rendererExecutionGeneration !=
                input.workTicket->rendererExecutionGeneration ||
            input.fieldOutputOperation->runtimeGeneration != input.workTicket->runtimeGeneration))
    failedGate = 19;
  else if (IsVideoCompositionMode(input.compositionMode) &&
           input.preparationVideoLease &&
           (!input.preparationVideoLease->IsValid() || !input.workTicket ||
            input.preparationVideoLease->WorkTicket() != *input.workTicket ||
            input.preparationVideoLease->View().source != input.source ||
            input.preparationVideoLease->View().workTicket != input.workTicket ||
            !input.preparationVideoLease->PreparationSnapshot().IsValid() ||
            input.preparationVideoLease->PreparationSnapshot().geometry.frame != input.source ||
            !input.videoPlacement.canonicalGeometry ||
            input.preparationVideoLease->PreparationSnapshot().geometry.frame !=
                input.videoPlacement.canonicalGeometry->frameIdentity ||
            input.preparationVideoLease->PreparationSnapshot().geometry.semantic.identity !=
                input.videoPlacement.canonicalGeometry->semanticIdentity ||
            input.preparationVideoLease->PreparationSnapshot().geometry.semantic.rotation !=
                input.videoPlacement.canonicalGeometry->rotation ||
            input.preparationVideoLease->PreparationSnapshot().geometry.semantic.warp !=
                input.videoPlacement.canonicalGeometry->warp ||
            input.workTicket->presentationTargetIdentity !=
                input.videoPlacement.canonicalGeometry->targetIdentity ||
            input.workTicket->presentationTargetGeneration !=
                input.videoPlacement.canonicalGeometry->targetGeneration.value ||
            input.preparationVideoLease->PreparationSnapshot().workTicket != *input.workTicket ||
            input.preparationVideoLease->PreparationSnapshot().fieldOutputOperation !=
                input.fieldOutputOperation ||
            input.preparationVideoLease->View().fieldOutputOperation !=
                input.fieldOutputOperation))
    failedGate = 16;
  else if (IsVideoCompositionMode(input.compositionMode) &&
           input.preparationVideoLease && input.preparationVideoLease->View().executionContext !=
                                               m_executionContext)
    failedGate = 17;
  else if (IsVideoCompositionMode(input.compositionMode) && input.videoLease &&
           !input.preparationVideoLease &&
           videoReadOwnership == VulkanVideoReadLeaseOwnership::BUSY)
    failedGate = 22;
  else if (IsVideoCompositionMode(input.compositionMode) && input.videoLease &&
           (input.preparationVideoLease || !input.videoTargetSnapshot || !input.videoLease->IsValid() ||
            !m_videoProvider ||
            videoReadOwnership != VulkanVideoReadLeaseOwnership::OWNED ||
            input.videoTargetSnapshot->key.source != input.source ||
            input.videoTargetSnapshot->key.executionContext != m_executionContext ||
            input.videoTargetSnapshot->key.workTicket != input.workTicket ||
            input.videoTargetSnapshot->key.fieldOutputOperation != input.fieldOutputOperation ||
            input.videoLease->View().workTicket != input.workTicket ||
            input.videoLease->View().fieldOutputOperation != input.fieldOutputOperation ||
            input.descriptors.videoImageView != input.videoLease->View().imageView ||
            input.descriptors.videoLayout != input.videoLease->View().layout))
    failedGate = 21;
  else if (HasGuiCompositionInput(input.compositionMode) && !input.guiLease.IsValid())
    failedGate = 10;
  else if (HasGuiCompositionInput(input.compositionMode) &&
           input.guiLease.Identity().poolGeneration != m_guiPool->PoolGeneration())
    failedGate = 11;
  else if (!input.descriptors.IsValid(input.compositionMode))
    failedGate = 12;
  else if (!m_compositionApi.beginRendering)
    failedGate = 13;
  else if (!m_compositionApi.endRendering)
    failedGate = 14;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto guiIdentity = HasGuiCompositionInput(input.compositionMode)
                                 ? input.guiLease.Identity()
                                 : VulkanGuiTargetSlotIdentity{};
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION,
        failedGate ? KODI::UTILS::FlightEvent::REJECT : KODI::UTILS::FlightEvent::ADMIT,
        failedGate, 310,
        {KODI::UTILS::CurrentFlightApplicationIteration(),
         static_cast<uint64_t>(input.compositionMode), input.source.epoch,
         input.source.sequence, input.source.timelineGeneration,
         input.workTicket ? input.workTicket->identity.authorityGeneration : 0,
         input.workTicket ? input.workTicket->identity.value : 0,
         guiIdentity.poolGeneration, guiIdentity.slot, guiIdentity.slotGeneration,
         m_commandOrigin.ownerIdentity, m_executionContext.contextGeneration});
  }
  if (failedGate != 0)
  {
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-COMPOSITION execute rejected failedGate={} state={} recordingValid={} "
        "completedResult={} authoritiesPresent={} contextValid={} guiPipelinePresent={} "
        "guiLeaseValid={} guiPoolGenerationMatch={} descriptorsValid={} beginApiPresent={} "
        "endApiPresent={} mode={}",
        failedGate, static_cast<int>(m_state), m_recording.IsValid(), m_completed.has_value(),
        m_guiPool && m_outputPool && m_commandPool && m_completion && m_pipeline,
        m_executionContext.IsValid(), m_guiOnlyPipeline != nullptr,
        HasGuiCompositionInput(input.compositionMode) && input.guiLease.IsValid(),
        HasGuiCompositionInput(input.compositionMode) && m_guiPool &&
            input.guiLease.Identity().poolGeneration == m_guiPool->PoolGeneration(),
        input.descriptors.IsValid(input.compositionMode), m_compositionApi.beginRendering != nullptr,
        m_compositionApi.endRendering != nullptr, static_cast<int>(input.compositionMode));
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::REJECT,
        failedGate, 0,
         {input.source.epoch, input.source.sequence, input.source.timelineGeneration,
         static_cast<uint64_t>(input.compositionMode),
         HasGuiCompositionInput(input.compositionMode) ? input.guiLease.Identity().poolGeneration : 0,
         HasGuiCompositionInput(input.compositionMode) ? input.guiLease.Identity().slot : 0,
         HasGuiCompositionInput(input.compositionMode) ? input.guiLease.Identity().slotGeneration : 0,
         HasGuiCompositionInput(input.compositionMode) ? input.guiLease.Identity().targetGeneration : 0,
         m_executionContext.contextGeneration,
         static_cast<uint64_t>(m_state)});
    VulkanCompositionAdmissionReject reject;
    reject.failedGate = failedGate;
    if (failedGate == 21)
    {
      // Telemetry only: name the exact current-read identity that disagreed. The admission
      // decision above remains the single owner of the gate.
      const auto& snapshot = input.videoTargetSnapshot;
      const auto& lease = input.videoLease;
      reject.videoReadPredicate =
          input.preparationVideoLease ? 1
          : !snapshot                 ? 2
          : !lease->IsValid()         ? 3
          : !m_videoProvider          ? 4
          : videoReadOwnership != VulkanVideoReadLeaseOwnership::OWNED       ? 5
          : snapshot->key.source != input.source                             ? 6
          : snapshot->key.executionContext != m_executionContext             ? 7
          : snapshot->key.workTicket != input.workTicket                     ? 8
          : snapshot->key.fieldOutputOperation != input.fieldOutputOperation ? 9
          : lease->View().workTicket != input.workTicket                     ? 10
          : lease->View().fieldOutputOperation != input.fieldOutputOperation ? 11
          : input.descriptors.videoImageView != lease->View().imageView      ? 12
          : input.descriptors.videoLayout != lease->View().layout            ? 13
                                                                             : 0;
    }
    // Nothing was admitted, so these leases are still this request's. Return each one to its
    // exact owner. Destroying them would abandon them instead, and an abandoned GUI read
    // contains the current GUI slot, forcing the runtime to rematerialize GUI content.
    // A lease from another pool generation is not ours to return; its own destructor
    // keeps the existing containment behaviour.
    reject.guiLeasePresent = input.guiLease.IsValid();
    if (reject.guiLeasePresent && m_guiPool &&
        input.guiLease.Identity().poolGeneration == m_guiPool->PoolGeneration())
      reject.guiLeaseReturned =
          m_guiPool->ReleaseUnconsumed(input.guiLease) == VulkanGuiTargetPoolStatus::ACQUIRED;
    if (input.videoLease && input.videoLease->IsValid())
    {
      reject.videoLeasePresent = true;
      reject.videoLeaseReturned = input.videoLease->ReleaseUnconsumed() ==
                                  VulkanCompletedVideoTargetReadStatus::ACQUIRED;
    }
    if (input.preparationVideoLease && input.preparationVideoLease->IsValid())
    {
      const bool returned = input.preparationVideoLease->ReleaseUnconsumed() ==
                            VulkanCompletedVideoTargetReadStatus::ACQUIRED;
      reject.videoLeaseReturned = (!reject.videoLeasePresent || reject.videoLeaseReturned) &&
                                  returned;
      reject.videoLeasePresent = true;
    }
    KODI_VULKAN_DIAGNOSTIC_LOG(
        LOGWARNING,
        "VULKAN-COMPOSITION admission-reject inputs failedGate={} videoReadPredicate={} "
        "source={}:{}:{} ticket={} guiLease={} guiReturned={} videoLease={} videoReturned={}",
        failedGate, reject.videoReadPredicate, input.source.epoch, input.source.sequence,
        input.source.timelineGeneration,
        input.workTicket ? input.workTicket->identity.value : 0, reject.guiLeasePresent,
        reject.guiLeaseReturned, reject.videoLeasePresent, reject.videoLeaseReturned);
    m_lastAdmissionReject = reject;
    return VulkanCompositionFrameStatus::INVALID_INPUT;
  }

  m_lastAdmissionReject.reset();
  m_input = std::move(input);
  m_submittedQualifiedRpuRenderInputAttached.reset();
  if (HasGuiCompositionInput(m_input.compositionMode))
  {
    m_guiIdentity = m_input.guiLease.Identity();
    m_guiLease.emplace(std::move(m_input.guiLease));
    const auto gui = m_guiLease->View();
    m_guiContentIdentity = VulkanGuiCurrentContentIdentity{
        m_guiIdentity, gui.ContentGeneration(), gui.ImageGeneration(),
        gui.NavigationMutationIdentity(), gui.InputIdentity(), gui.ApplicationIteration(),
        gui.NavigationEventWatermark(), gui.WatermarkInputIdentity(),
        gui.WatermarkApplicationIteration()};
  }

  VulkanCompletedVideoTargetReadStatus videoAcquire =
      VulkanCompletedVideoTargetReadStatus::ACQUIRED;
  if (IsVideoCompositionMode(m_input.compositionMode))
  {
    if (m_input.preparationVideoLease)
    {
      m_preparationVideoLease.emplace(std::move(*m_input.preparationVideoLease));
      m_input.preparationVideoLease.reset();
      if (!m_preparationVideoLease->IsValid() ||
          m_preparationVideoLease->WorkTicket() != *m_input.workTicket ||
          m_preparationVideoLease->View().source != m_input.source ||
          m_preparationVideoLease->View().workTicket != m_input.workTicket ||
          m_preparationVideoLease->View().fieldOutputOperation !=
              m_input.fieldOutputOperation)
      {
        const auto preparedView = m_preparationVideoLease->View();
        KODI_VULKAN_DIAGNOSTIC_LOG(
            LOGWARNING,
            "VULKAN-COMPOSITION preparation-read rejected source={}:{}:{} ticket={} "
            "leaseValid={} leaseTicketMatch={} viewSourceMatch={} viewTicketPresent={} "
            "viewTicketMatch={} snapshotValid={} snapshotTicketMatch={} viewContextMatch={}",
            m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
            m_input.workTicket->identity.value, m_preparationVideoLease->IsValid(),
            m_preparationVideoLease->WorkTicket() == *m_input.workTicket,
            preparedView.source == m_input.source, preparedView.workTicket.has_value(),
            preparedView.workTicket == m_input.workTicket,
            preparedView.fieldOutputOperation == m_input.fieldOutputOperation,
            m_preparationVideoLease->PreparationSnapshot().IsValid(),
            m_preparationVideoLease->PreparationSnapshot().workTicket == *m_input.workTicket,
            preparedView.executionContext == m_executionContext);
        videoAcquire = VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
      }
    }
    else if (m_input.videoLease && m_input.videoTargetSnapshot && m_videoProvider &&
             videoReadOwnership == VulkanVideoReadLeaseOwnership::OWNED)
    {
      m_videoLease.emplace(std::move(*m_input.videoLease));
      m_input.videoLease.reset();
    }
    else
      videoAcquire = VulkanCompletedVideoTargetReadStatus::STALE_PUBLICATION;
  }
  if (videoAcquire != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(videoAcquire), 20,
        {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
         static_cast<uint64_t>(m_input.compositionMode), m_guiIdentity.poolGeneration,
         m_guiIdentity.slot, m_guiIdentity.slotGeneration, m_guiIdentity.targetGeneration,
         m_executionContext.contextGeneration});
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::VIDEO_ACQUIRE_FAILED;
    return m_state;
  }
  if (IsVideoCompositionMode(m_input.compositionMode) &&
      VideoReadView().workTicket != m_input.workTicket)
  {
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::INVALID_INPUT;
    return m_state;
  }

  VulkanCompositionTargetLease output;
  const auto outputAcquire = m_outputPool->Acquire(output);
  if (outputAcquire != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    RecordCompositionTargetAdmission(*m_outputPool, m_input, m_commandOrigin, outputAcquire);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(outputAcquire), 21,
        {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
         static_cast<uint64_t>(m_input.compositionMode), m_guiIdentity.poolGeneration,
         m_guiIdentity.slot, m_guiIdentity.slotGeneration, m_guiIdentity.targetGeneration,
         m_executionContext.contextGeneration});
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::OUTPUT_ACQUIRE_FAILED;
    return m_state;
  }
  m_outputLease.emplace(std::move(output));

  const auto outputIdentity = m_outputLease->Identity();
  m_outputIdentity = outputIdentity;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE, 0, 311,
        {KODI::UTILS::CurrentFlightApplicationIteration(), m_commandOrigin.runtimeGeneration,
         m_commandOrigin.ownerIdentity, m_executionContext.contextGeneration,
         m_guiIdentity.poolGeneration, m_guiIdentity.slot, m_guiIdentity.slotGeneration,
         m_guiIdentity.targetGeneration, outputIdentity.poolGeneration, outputIdentity.slot,
         outputIdentity.slotGeneration, outputIdentity.targetGeneration});
    const uint64_t guiContentGeneration = m_guiLease
                                              ? m_guiLease->View().ContentGeneration()
                                              : 0;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE, 0, 313,
        {KODI::UTILS::CurrentFlightApplicationIteration(),
         static_cast<uint64_t>(m_input.compositionMode), m_input.source.epoch,
         m_input.source.sequence, m_input.source.timelineGeneration,
         m_input.workTicket ? m_input.workTicket->identity.authorityGeneration : 0,
         m_input.workTicket ? m_input.workTicket->identity.value : 0,
         guiContentGeneration, m_guiIdentity.poolGeneration, m_guiIdentity.slot,
         m_guiIdentity.slotGeneration, m_guiIdentity.targetGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE, 0, 338,
        {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(),
         static_cast<uint64_t>(m_input.compositionMode), m_input.source.epoch,
         m_input.source.sequence, m_input.source.timelineGeneration,
         m_input.workTicket ? m_input.workTicket->identity.authorityGeneration : 0,
         m_input.workTicket ? m_input.workTicket->identity.value : 0,
         guiContentGeneration, outputIdentity.poolGeneration, outputIdentity.slot,
         outputIdentity.slotGeneration, outputIdentity.targetGeneration});
  }
  if (m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI)
  {
    const auto gui = m_guiLease->View();
    const auto videoView = VideoReadView();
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
  if (m_input.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      HasGuiCompositionInput(m_input.compositionMode))
  {
    const auto mapped = MapGuiSignalEnvelopeToHdrWorking(
        m_input.guiSignalEnvelope, *m_input.guiReferenceWhiteNits, m_guiIdentity.targetGeneration,
        outputIdentity.targetGeneration);
    if (!mapped)
    {
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::REJECT, 0, 15,
          {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
           static_cast<uint64_t>(m_input.compositionMode), m_guiIdentity.poolGeneration,
           m_guiIdentity.slot, m_guiIdentity.slotGeneration, m_guiIdentity.targetGeneration,
           outputIdentity.targetGeneration,
           m_input.guiSignalEnvelope.IsKnown(),
           m_input.guiSignalEnvelope.compositionGeneration,
           m_executionContext.contextGeneration});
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
  const auto sourceEnvelope = HasVideoReadLease()
                                  ? VideoReadView().signalEnvelope
                                  : KODI::VIDEO::LinearSignalEnvelope::Unknown();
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
                        : m_input.compositionMode == VulkanCompositionMode::VIDEO_ONLY
                            ? KODI::VIDEO::LinearSignalEnvelopeDerivation{
                                  sourceEnvelope.IsKnown() &&
                                          sourceEnvelope.domain == blend.workingDomain
                                      ? KODI::VIDEO::LinearSignalEnvelopeStatus::VALID
                                      : KODI::VIDEO::LinearSignalEnvelopeStatus::UNKNOWN,
                                  sourceEnvelope.IsKnown() &&
                                          sourceEnvelope.domain == blend.workingDomain
                                      ? KODI::VIDEO::LinearSignalEnvelope::Proven(
                                            blend.workingDomain,
                                            std::min(0.0F,
                                                     sourceEnvelope.minimumLinearComponent),
                                            std::max(0.0F,
                                                     sourceEnvelope.maximumLinearComponent),
                                            sourceEnvelope.sdrReferenceWhiteNits,
                                            KODI::VIDEO::LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION,
                                            outputIdentity.targetGeneration)
                                      : KODI::VIDEO::LinearSignalEnvelope::Unknown(
                                            blend.workingDomain,
                                            outputIdentity.targetGeneration)}
                            : KODI::VIDEO::DeriveCompositionSignalEnvelope(
                                  VideoReadView().signalEnvelope, mappedGuiEnvelope,
                                  blend);
  const auto videoEnvelope = sourceEnvelope;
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
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::REJECT, 0, 16,
        {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
         static_cast<uint64_t>(m_input.compositionMode), m_guiIdentity.poolGeneration,
         m_guiIdentity.slot, m_guiIdentity.slotGeneration, m_guiIdentity.targetGeneration,
         outputIdentity.targetGeneration, videoEnvelope.IsKnown(),
         m_input.guiSignalEnvelope.IsKnown(),
         m_executionContext.contextGeneration});
    ReleasePreIssue();
    m_state = VulkanCompositionFrameStatus::COMPOSITION_RECORD_FAILED;
    return m_state;
  }
  m_compositionSignalEnvelope = envelope.envelope;

  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::ADMIT,
      static_cast<uint16_t>(envelope.status),
      static_cast<uint16_t>(m_input.compositionMode) + 1,
      {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
       m_guiIdentity.poolGeneration, m_guiIdentity.slot, m_guiIdentity.slotGeneration,
       m_guiIdentity.targetGeneration, outputIdentity.poolGeneration, outputIdentity.slot,
       outputIdentity.slotGeneration, outputIdentity.targetGeneration,
       m_executionContext.contextGeneration});

  if (m_commandPool->Begin(m_recording, m_executionContext, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::COMPOSITION) !=
      VulkanCommandBeginStatus::SUCCESS)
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
      m_input.compositionMode == VulkanCompositionMode::GUI_ONLY ? m_guiOnlyPipeline
      : m_input.compositionMode == VulkanCompositionMode::VIDEO_ONLY ? m_videoOnlyPipeline
                                                                    : m_pipeline;
  const auto compositionStatus = RecordVulkanComposition(
      m_recording.commandBuffer, *recordingPipeline, request, m_compositionApi);
  const auto compositionVideoView =
      HasVideoReadLease() ? VideoReadView() : VulkanCompletedVideoTargetView{};
  const bool videoInputAvailable = IsVideoCompositionMode(m_input.compositionMode) &&
                                   compositionVideoView.IsStructurallyValid();
  const bool videoDescriptorBound =
      videoInputAvailable && m_input.descriptors.videoImageView == compositionVideoView.imageView;
  const bool guiInputAvailable = HasGuiCompositionInput(m_input.compositionMode) &&
                                 m_guiLease.has_value();
  auto* const guiManager = CServiceBroker::GetGUI();
  auto* const winSystem = CServiceBroker::GetWinSystem();
  if (guiManager && winSystem)
  {
    const int activeWindow = guiManager->GetWindowManager().GetActiveWindow();
    const bool fullscreenVideo = winSystem->GetGfxContext().IsFullScreenVideo();
    if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
            KODI::UTILS::VulkanBackgroundVideoTraceSite::COMPOSITION, activeWindow,
            fullscreenVideo))
      CLog::Log(LOGDEBUG,
                "VULKAN-BACKGROUND-VIDEO stage=COMPOSITION_RECORD window={} fullscreenVideo={} "
                "mode={} source={}:{}:{} videoInputAvailable={} videoDescriptorBound={} "
                "guiInputAvailable={} videoSampledByRecordedComposition={} recordStatus={}",
                activeWindow, fullscreenVideo, static_cast<int>(m_input.compositionMode),
                m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
                videoInputAvailable, videoDescriptorBound, guiInputAvailable,
                compositionStatus == VulkanCompositionRecordStatus::SUCCESS &&
                    videoDescriptorBound,
                static_cast<int>(compositionStatus));
  }
  const auto guiContent = m_guiContentIdentity.value_or(VulkanGuiCurrentContentIdentity{});
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::COMPOSITION,
          MakeFlightGuiNavigationSnapshotIdentity(guiContent)))
  {
    const uint64_t compositionIdentity = m_recording.instance.value;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(compositionStatus),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_COMPOSITION),
        {guiContent.navigationEventWatermark, guiContent.watermarkInputIdentity,
         guiContent.watermarkApplicationIteration, compositionIdentity,
         static_cast<uint64_t>(m_input.compositionMode), m_input.source.epoch,
         m_input.source.sequence, m_input.source.timelineGeneration,
         guiContent.contentGeneration, guiContent.target.poolGeneration,
         guiContent.target.slot, guiContent.target.slotGeneration});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(compositionStatus),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_COMPOSITION),
        {guiContent.navigationEventWatermark, compositionIdentity,
         guiContent.target.targetGeneration, guiContent.imageGeneration,
         static_cast<uint64_t>(m_input.guiPremultipliedAlpha),
         static_cast<uint64_t>(KODI::VIDEO::GuiBlendOperator::SOURCE_OVER),
         static_cast<uint64_t>(videoInputAvailable),
         static_cast<uint64_t>(videoDescriptorBound),
         static_cast<uint64_t>(guiInputAvailable),
         1, // VIDEO is sampled first; source-over GUI is the top layer in VIDEO_GUI.
         static_cast<uint64_t>(compositionStatus),
         static_cast<uint64_t>(m_input.compositionMode)});
  }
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

  const auto submit = m_commandPool->Submit(m_recording, m_executionContext, *m_completion,
                                            m_token, m_completionDependency);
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
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::SUBMIT,
      static_cast<uint16_t>(submit), static_cast<uint16_t>(m_input.compositionMode) + 1,
      {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
       outputIdentity.poolGeneration, outputIdentity.slot, outputIdentity.slotGeneration,
       outputIdentity.targetGeneration, m_commandOrigin.ownerIdentity,
       m_commandOrigin.runtimeGeneration, m_executionContext.contextGeneration,
       m_token.timelineValue});
  if (m_input.workTicket && m_input.workTicket->IsValid())
  {
    // Joins the source/ticket transaction to the exact command instance and
    // completion token without changing the publication or permit contract.
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(submit), 3,
        {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
         m_input.workTicket->identity.authorityGeneration,
         m_input.workTicket->identity.value, m_token.timelineValue,
         m_recording.instance.value, outputIdentity.poolGeneration, outputIdentity.slot,
         outputIdentity.slotGeneration, outputIdentity.targetGeneration,
         m_executionContext.contextGeneration});
  }
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() &&
      m_guiContentIdentity &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::COMPOSITION_SUBMIT,
          MakeFlightGuiNavigationSnapshotIdentity(*m_guiContentIdentity)))
  {
    const auto& gui = *m_guiContentIdentity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::SUBMIT,
        static_cast<uint16_t>(submit),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_GPU_SUBMIT),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_recording.instance.value,
         m_token.timelineValue, outputIdentity.poolGeneration, outputIdentity.slot,
         outputIdentity.slotGeneration, outputIdentity.targetGeneration,
         gui.contentGeneration, gui.target.targetGeneration, gui.imageGeneration});
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    {
      const auto destination = MakeFlightGuiTargetResourceIdentity(outputIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(submit),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_COMPOSITION_TARGET),
          KODI::UTILS::MakeFlightGuiCompositionTargetCorrelationFacts(
              gui.navigationEventWatermark, m_recording.instance.value,
              m_token.timelineValue, destination,
              MakeFlightGuiNavigationSnapshotIdentity(gui)));
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(submit),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_COMPOSITION_SNAPSHOT),
          KODI::UTILS::MakeFlightGuiCompositionSnapshotCorrelationFacts(
              m_recording.instance.value, m_token.timelineValue,
              MakeFlightGuiNavigationSnapshotIdentity(gui)));
    }
  }

  // A video read may cease to be readable once its GPU dependency is marked pending.
  // Snapshot exact render-input evidence while the admitted lease is still readable.
  m_submittedQualifiedRpuRenderInputAttached = QualifiedRpuInputForCurrentVideoRead();
  if (IsVideoCompositionMode(m_input.compositionMode) &&
      MarkVideoReadPending(m_token) != VulkanCompletedVideoTargetReadStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  if (IsVideoCompositionMode(m_input.compositionMode))
    ++m_markerAttachmentCount;
  if (m_guiLease && m_guiPool->MarkConsumerPending(*m_guiLease, m_token) !=
                        VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  if (m_guiLease)
    ++m_markerAttachmentCount;
  if (m_outputLease->MarkPending(m_token, m_completionDependency) !=
      VulkanCompositionTargetPoolStatus::PENDING)
  {
    ContainIssued();
    return VulkanCompositionFrameStatus::MARKER_ATTACHMENT_FAILED;
  }
  ++m_markerAttachmentCount;
  m_state = VulkanCompositionFrameStatus::PENDING;
  return VulkanCompositionFrameStatus::SUCCESS;
}

bool VulkanCompositionFrameExecutor::BindVideoProvider(
    VulkanRuntimeVideoGraphProvider& videoProvider) noexcept
{
  const bool pendingNonGui = m_state == VulkanCompositionFrameStatus::PENDING &&
                             m_input.compositionMode != VulkanCompositionMode::GUI_ONLY;
  if (!videoProvider.ExecutionContext().IsValid() ||
      videoProvider.ExecutionContext() != m_executionContext ||
      videoProvider.RuntimeGeneration() == 0 ||
      (m_videoProvider && m_videoProvider != &videoProvider) ||
      m_videoLease || m_preparationVideoLease || m_completed ||
      m_state == VulkanCompositionFrameStatus::COMPLETE ||
      m_state == VulkanCompositionFrameStatus::CONTAINED || pendingNonGui)
  {
    const char* reason = (m_videoLease || m_preparationVideoLease)
                             ? "VIDEO_LEASE_ALREADY_HELD" :
                         m_completed ? "COMPLETED_TARGET_ALREADY_HELD" :
                         m_state == VulkanCompositionFrameStatus::COMPLETE ? "EXECUTOR_COMPLETE" :
                         m_state == VulkanCompositionFrameStatus::CONTAINED ? "EXECUTOR_CONTAINED" :
                                                                            "PENDING_NON_GUI_TRANSACTION";
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PROVIDER status=REJECTED "
              "reason={} executorState={} compositionMode={} videoLease={} completed={}",
              reason, static_cast<int>(m_state), static_cast<int>(m_input.compositionMode),
              m_videoLease.has_value() || m_preparationVideoLease.has_value(),
              m_completed.has_value());
    return false;
  }
  m_videoProvider = &videoProvider;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PROVIDER status=SUCCESS "
            "executorState={} compositionMode={}",
            static_cast<int>(m_state), static_cast<int>(m_input.compositionMode));
  return true;
}

bool VulkanCompositionFrameExecutor::UnbindVideoProvider(
    const VulkanRuntimeVideoGraphProvider& videoProvider) noexcept
{
  if (m_videoProvider != &videoProvider || m_videoLease || m_preparationVideoLease ||
      m_completed || m_outputLease || m_recording.IsValid() || m_outputTransferred ||
      m_state != VulkanCompositionFrameStatus::SUCCESS || m_token.IsValid())
    return false;
  m_videoProvider = nullptr;
  return true;
}

VulkanCompositionFrameStatus VulkanCompositionFrameExecutor::Reconcile() noexcept
{
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-FRAME-DISPATCH COMPOSITION_RECONCILE_ENTER state={} tokenValid={} "
            "tokenValue={} recording={} outputLease={} videoLease={} guiLease={}",
            static_cast<int>(m_state), m_token.IsValid(), m_token.timelineValue,
            m_recording.IsValid(), m_outputLease.has_value(), HasVideoReadLease(),
            m_guiLease.has_value());
  if (m_state == VulkanCompositionFrameStatus::COMPLETE)
    return m_state;
  if (m_state != VulkanCompositionFrameStatus::PENDING ||
      (!m_outputLease && !m_outputTransferred) || !m_token.IsValid())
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
    CLog::Log(LOGERROR,
              "VULKAN-COMPOSITION-TERMINAL stage=COMMAND_POLL pollStatus={} "
              "token={} recording={} outputTransferred={} outputLease={} guiLease={} "
              "mode={} source={}:{}:{} context={}",
              static_cast<int>(command), m_token.timelineValue, m_recording.IsValid(),
              m_outputTransferred, m_outputLease.has_value(), m_guiLease.has_value(),
              static_cast<int>(m_input.compositionMode), m_input.source.epoch,
              m_input.source.sequence, m_input.source.timelineGeneration,
              m_executionContext.contextGeneration);
    ContainIssued();
    return m_state;
  }

  const auto outputPoll = m_outputPool->Poll();
  const bool videoReadContained = IsVideoCompositionMode(m_input.compositionMode) &&
      m_videoProvider && m_videoProvider->PollReadCompletions() ==
                             VulkanCompletedVideoTargetReadStatus::CONTAINED;
  if (videoReadContained || outputPoll == VulkanCompositionTargetPoolStatus::CONTAINED)
  {
    CLog::Log(LOGERROR,
              "VULKAN-COMPOSITION-TERMINAL stage=RESOURCE_POLL videoReadContained={} "
              "outputPoll={} token={} mode={} context={}",
              videoReadContained, static_cast<int>(outputPoll), m_token.timelineValue,
              static_cast<int>(m_input.compositionMode),
              m_executionContext.contextGeneration);
    ContainIssued();
    return m_state;
  }
  if (m_guiLease)
  {
    static_cast<void>(m_guiPool->Poll());
    if (m_guiPool->State(m_guiIdentity.slot) == VulkanGuiTargetSlotState::CONTAINED)
    {
      CLog::Log(LOGERROR,
                "VULKAN-COMPOSITION-TERMINAL stage=GUI_TARGET token={} guiSlot={} mode={} context={}",
                m_token.timelineValue, m_guiIdentity.slot,
                static_cast<int>(m_input.compositionMode),
                m_executionContext.contextGeneration);
      ContainIssued();
      return m_state;
    }
  }
  if (!m_outputTransferred &&
      m_outputPool->State(m_outputLease->Identity().slot) !=
          VulkanCompositionTargetSlotState::COMPLETE)
  {
    CLog::Log(LOGERROR,
              "VULKAN-COMPOSITION-TERMINAL stage=OUTPUT_TARGET token={} "
              "targetSlot={} targetState={} mode={} context={}",
              m_token.timelineValue, m_outputLease->Identity().slot,
              static_cast<int>(m_outputPool->State(m_outputLease->Identity().slot)),
              static_cast<int>(m_input.compositionMode),
              m_executionContext.contextGeneration);
    ContainIssued();
    return m_state;
  }

  if (!m_outputTransferred)
  {
    const auto view = m_outputLease->View();
    m_completed.emplace(VulkanCompletedCompositionTarget{std::move(*m_outputLease), view,
                                                         m_executionContext, m_input.mode, true,
                                                         true, m_compositionSignalEnvelope,
                                                         IsVideoCompositionMode(
                                                             m_input.compositionMode)
                                                             ? std::optional{m_input.source}
                                                             : std::nullopt,
                                                         m_input.workTicket, m_token,
                                                         m_completionDependency,
                                                         m_guiContentIdentity,
                                                         m_input.fieldOutputOperation,
                                                         m_input.videoTargetSnapshot
                                                             ? std::optional{
                                                                   m_input.videoTargetSnapshot->key}
                                                             : std::nullopt,
                                                         m_submittedQualifiedRpuRenderInputAttached});
    m_outputLease.reset();
  }
  m_guiLease.reset();
  m_videoLease.reset();
  m_preparationVideoLease.reset();
  m_state = VulkanCompositionFrameStatus::COMPLETE;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::COMPLETE,
      static_cast<uint16_t>(m_state), static_cast<uint16_t>(m_input.compositionMode) + 1,
      {m_input.source.epoch, m_input.source.sequence, m_input.source.timelineGeneration,
       m_outputIdentity.poolGeneration, m_outputIdentity.slot,
       m_outputIdentity.slotGeneration, m_outputIdentity.targetGeneration,
       m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
       m_executionContext.contextGeneration, m_token.timelineValue});
  if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled() && m_guiContentIdentity &&
      KODI::UTILS::ShouldRecordFlightGuiNavigationSnapshotSample(
          KODI::UTILS::FlightGuiNavigationTraceStage::COMPOSITION_COMPLETE,
          MakeFlightGuiNavigationSnapshotIdentity(*m_guiContentIdentity)))
  {
    const auto& gui = *m_guiContentIdentity;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::COMPLETE,
        static_cast<uint16_t>(m_state),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::GUI_NAVIGATION_GPU_COMPLETE),
        {gui.navigationEventWatermark, gui.watermarkInputIdentity,
         gui.watermarkApplicationIteration, m_recording.instance.value,
         m_token.timelineValue, m_outputIdentity.poolGeneration, m_outputIdentity.slot,
         m_outputIdentity.slotGeneration, m_outputIdentity.targetGeneration,
         gui.contentGeneration, gui.target.targetGeneration, gui.imageGeneration});
    if (KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled())
    {
      const auto destination = MakeFlightGuiTargetResourceIdentity(m_outputIdentity);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(m_state),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_COMPOSITION_TARGET_COMPLETE),
          KODI::UTILS::MakeFlightGuiCompositionTargetCorrelationFacts(
              gui.navigationEventWatermark, m_recording.instance.value,
              m_token.timelineValue, destination,
              MakeFlightGuiNavigationSnapshotIdentity(gui)));
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(m_state),
          static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::
                                    GUI_NAVIGATION_COMPOSITION_SNAPSHOT_COMPLETE),
          KODI::UTILS::MakeFlightGuiCompositionSnapshotCorrelationFacts(
              m_recording.instance.value, m_token.timelineValue,
              MakeFlightGuiNavigationSnapshotIdentity(gui)));
    }
  }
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

std::optional<VulkanPendingCompositionTarget>
VulkanCompositionFrameExecutor::TakePendingVideoGui() noexcept
{
  if (m_state != VulkanCompositionFrameStatus::PENDING || m_outputTransferred ||
      !IsVideoCompositionMode(m_input.compositionMode) || !m_outputLease ||
      !m_token.IsValid() || !m_input.workTicket || !m_input.workTicket->IsValid() ||
      m_input.workTicket->source != m_input.source)
    return std::nullopt;
  const auto view = m_outputLease->View();
  VulkanPendingCompositionTarget pending{std::move(*m_outputLease), view, m_executionContext,
                                         m_input.mode, true, true,
                                         m_compositionSignalEnvelope, m_input.source,
                                         m_input.workTicket, m_token, m_completionDependency,
                                         m_guiContentIdentity, m_input.fieldOutputOperation,
                                         m_input.videoTargetSnapshot
                                             ? std::optional{m_input.videoTargetSnapshot->key}
                                             : std::nullopt,
                                             m_submittedQualifiedRpuRenderInputAttached};
  m_outputLease.reset();
  if (!pending.IsValid())
  {
    static_cast<void>(pending.lease.ReleaseUnconsumed());
    ContainIssued();
    return std::nullopt;
  }
  m_outputTransferred = true;
  return pending;
}

std::optional<VulkanPendingCompositionTarget>
VulkanCompositionFrameExecutor::TakePendingGuiOnly() noexcept
{
  if (m_state != VulkanCompositionFrameStatus::PENDING || m_outputTransferred ||
      m_input.compositionMode != VulkanCompositionMode::GUI_ONLY || !m_outputLease ||
      !m_token.IsValid() ||
      (m_input.mode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
       m_input.mode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020) ||
      m_input.workTicket || m_input.source.IsPresentationAdmissible())
    return std::nullopt;

  const auto view = m_outputLease->View();
  VulkanPendingCompositionTarget pending{std::move(*m_outputLease), view, m_executionContext,
                                         m_input.mode, m_input.guiReferenceWhiteIsSdr,
                                         m_input.guiPremultipliedAlpha,
                                         m_compositionSignalEnvelope, std::nullopt, std::nullopt,
                                         m_token, m_completionDependency, m_guiContentIdentity,
                                         std::nullopt, std::nullopt};
  m_outputLease.reset();
  if (!pending.IsValid())
  {
    static_cast<void>(pending.lease.ReleaseUnconsumed());
    ContainIssued();
    return std::nullopt;
  }
  m_outputTransferred = true;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::COMPOSITION, KODI::UTILS::FlightEvent::TRANSFER, 1,
      static_cast<uint16_t>(KODI::UTILS::FlightSdrOutputReason::PENDING_COMPOSITION_HANDOFF),
      {pending.view.identity.poolGeneration, pending.view.identity.slot,
       pending.view.identity.slotGeneration, pending.view.identity.targetGeneration,
       pending.producerCompletion.timelineValue, pending.producerDependency.Token().timelineValue,
       m_executionContext.contextGeneration, m_commandOrigin.ownerIdentity,
       m_commandOrigin.runtimeGeneration, 0, 0, 0});
  return pending;
}

bool VulkanCompositionFrameExecutor::RearmForNextFrame() noexcept
{
  if (m_state != VulkanCompositionFrameStatus::COMPLETE || m_completed || m_guiLease ||
      m_outputLease || m_videoLease || m_preparationVideoLease)
    return false;
  m_recording = {};
  m_completionDependency = {};
  // Reconcile has established completion and TakeCompleted transferred the
  // output lease. The executor no longer owns an actionable use of this token;
  // retaining it would make an otherwise quiescent provider impossible to unbind.
  m_token = {};
  m_input = {};
  m_submittedQualifiedRpuRenderInputAttached.reset();
  m_guiIdentity = {};
  m_guiContentIdentity.reset();
  m_outputIdentity = {};
  m_outputTransferred = false;
  m_compositionSignalEnvelope = {};
  m_state = VulkanCompositionFrameStatus::SUCCESS;
  return true;
}
} // namespace KODI::RENDERING::VULKAN
