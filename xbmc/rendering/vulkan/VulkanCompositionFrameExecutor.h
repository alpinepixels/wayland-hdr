#pragma once

#include "VulkanCompletedVideoTargetPublication.h"
#include "VulkanRuntimeVideoGraphProvider.h"
#include "VulkanCompositionPrimitive.h"
#include "VulkanCompositionTargetPool.h"
#include "VulkanCommandPool.h"
#include "VulkanGuiTargetPool.h"

#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanCompositionFrameStatus
{
  SUCCESS,
  PENDING,
  COMPLETE,
  CONTAINED,
  INVALID_STATE,
  INVALID_INPUT,
  VIDEO_ACQUIRE_FAILED,
  GUI_ACQUIRE_FAILED,
  OUTPUT_ACQUIRE_FAILED,
  COMMAND_BEGIN_FAILED,
  COMPOSITION_RECORD_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  MARKER_ATTACHMENT_FAILED,
};

struct VulkanCompositionFrameInput
{
  VideoPictureIdentity source;
  VulkanGuiCompletedTargetLease guiLease;
  VulkanCompositionDescriptorBinding descriptors;
  VulkanCompositionVideoPlacement videoPlacement;
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  KODI::VIDEO::GuiCompositionColorDomain guiColor;
  bool guiReferenceWhiteIsSdr{false};
  bool guiPremultipliedAlpha{false};
  std::optional<float> guiReferenceWhiteNits;
  KODI::VIDEO::LinearSignalEnvelope guiSignalEnvelope;
  VulkanCompositionMode compositionMode{VulkanCompositionMode::VIDEO_GUI};
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  // Present-source work normally acquires its read from the CURRENT publication. Queued
  // preparation may instead transfer the exact producer-owned, ticket-bound preparation read.
  // The executor treats both as GPU consumers and attaches the same exact completion token.
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> preparationVideoLease{};
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation{};
  std::optional<VulkanCompletedVideoTargetSnapshot> videoTargetSnapshot{};
  std::optional<VulkanCompletedVideoTargetReadLease> videoLease{};
  bool linearFp16Output{false};
};

//! Outcome of an Execute() refused at its admission gates. Nothing was recorded, submitted or
//! transferred into the executor: the input leases were still the caller's transaction. The
//! executor returns them to their exact owners instead of letting their destructors abandon
//! them (an abandoned GUI read contains the current GUI slot).
struct VulkanCompositionAdmissionReject
{
  uint16_t failedGate{};
  //! Gate 21 sub-predicate: which exact current-read identity disagreed with the request.
  uint16_t videoReadPredicate{};
  bool guiLeasePresent{};
  bool guiLeaseReturned{};
  bool videoLeasePresent{};
  bool videoLeaseReturned{};

  [[nodiscard]] bool ReturnedEveryInputLease() const noexcept
  {
    return (!guiLeasePresent || guiLeaseReturned) && (!videoLeasePresent || videoLeaseReturned);
  }
};

struct VulkanCompletedCompositionTarget
{
  VulkanCompositionTargetLease lease;
  VulkanCompositionTargetView view;
  GraphicsExecutionContextIdentity executionContext;
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool referenceWhiteIsSdr{false};
  bool alphaPremultiplied{false};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  std::optional<VideoPictureIdentity> videoSourceIdentity;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  VulkanCompletionToken producerCompletion;
  VulkanGpuCompletionDependency producerDependency;
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation{};
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey{};
  // Exact video render-input observation, not a physical-presentation acknowledgement.
  std::optional<bool> qualifiedRpuRenderInputAttached{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() && executionContext.IsValid() &&
           view.identity.executionContext == executionContext && view.mode == mode &&
           referenceWhiteIsSdr && alphaPremultiplied &&
           producerCompletion.IsValid() && producerDependency.IsValid() &&
           producerDependency.Token() == producerCompletion &&
           producerCompletion.executionContext == executionContext &&
           signalEnvelope.IsAssociatedWith(view.identity.targetGeneration) &&
           (!qualifiedRpuRenderInputAttached || (videoSourceIdentity && workTicket)) &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible()) &&
           (!workTicket || (videoSourceIdentity && workTicket->IsValid() &&
                            workTicket->source == *videoSourceIdentity)) &&
           (!fieldOutputOperation ||
            (videoSourceIdentity && workTicket && fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == *videoSourceIdentity &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket->rendererExecutionGeneration &&
             fieldOutputOperation->runtimeGeneration == workTicket->runtimeGeneration)) &&
           (!videoPublicationKey ||
            (videoSourceIdentity && videoPublicationKey->IsValid() &&
             videoPublicationKey->source == *videoSourceIdentity &&
             videoPublicationKey->workTicket == workTicket &&
             videoPublicationKey->fieldOutputOperation == fieldOutputOperation));
  }
};

//! Submitted composition target whose producer write is still pending. The exact mode and
//! optional video identity distinguish GUI_ONLY from VIDEO_GUI; only the latter carries a
//! source/ticket authority contract.
struct VulkanPendingCompositionTarget
{
  VulkanCompositionTargetLease lease;
  VulkanCompositionTargetView view;
  GraphicsExecutionContextIdentity executionContext;
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  bool referenceWhiteIsSdr{false};
  bool alphaPremultiplied{false};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  std::optional<VideoPictureIdentity> videoSourceIdentity;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  VulkanCompletionToken producerCompletion;
  VulkanGpuCompletionDependency producerDependency;
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation{};
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey{};
  // Exact video render-input observation, not a physical-presentation acknowledgement.
  std::optional<bool> qualifiedRpuRenderInputAttached{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() && executionContext.IsValid() &&
           view.identity.executionContext == executionContext && view.mode == mode &&
           referenceWhiteIsSdr && alphaPremultiplied && producerCompletion.IsValid() &&
           producerDependency.IsValid() && producerDependency.Token() == producerCompletion &&
           producerCompletion.executionContext == executionContext &&
           signalEnvelope.IsAssociatedWith(view.identity.targetGeneration) &&
           (!qualifiedRpuRenderInputAttached || (videoSourceIdentity && workTicket)) &&
           (videoSourceIdentity
                ? videoSourceIdentity->IsPresentationAdmissible() && workTicket &&
                      workTicket->IsValid() && workTicket->source == *videoSourceIdentity
                : !workTicket && (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
                                  mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)) &&
           (!fieldOutputOperation ||
            (videoSourceIdentity && workTicket && fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == *videoSourceIdentity &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket->rendererExecutionGeneration &&
             fieldOutputOperation->runtimeGeneration == workTicket->runtimeGeneration)) &&
           (!videoPublicationKey ||
            (videoSourceIdentity && videoPublicationKey->IsValid() &&
             videoPublicationKey->source == *videoSourceIdentity &&
             videoPublicationKey->workTicket == workTicket &&
             videoPublicationKey->fieldOutputOperation == fieldOutputOperation));
  }
};

class VulkanCompositionFrameExecutor final
{
public:
  VulkanCompositionFrameExecutor(
      VulkanGuiTargetPool& guiPool,
      VulkanCompositionTargetPool& outputPool,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      const VulkanGraphicsPipeline& pipeline,
      const VulkanGraphicsPipeline* guiOnlyPipeline,
      GraphicsExecutionContextIdentity executionContext,
      VulkanCompositionNativeApi compositionApi = {}) noexcept;

  //! Explicit construction-time binding for graphs that are active when the
  //! executor is created. Dynamic attachment continues to use BindVideoProvider.
  VulkanCompositionFrameExecutor(
      VulkanRuntimeVideoGraphProvider& videoProvider,
      VulkanGuiTargetPool& guiPool,
      VulkanCompositionTargetPool& outputPool,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      const VulkanGraphicsPipeline& pipeline,
      const VulkanGraphicsPipeline* guiOnlyPipeline,
      GraphicsExecutionContextIdentity executionContext,
      VulkanCompositionNativeApi compositionApi = {}) noexcept;

  VulkanCompositionFrameExecutor(
      VulkanRuntimeVideoGraphProvider& videoProvider,
      VulkanGuiTargetPool& guiPool,
      VulkanCompositionTargetPool& outputPool,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      const VulkanGraphicsPipeline& pipeline,
      GraphicsExecutionContextIdentity executionContext,
      VulkanCompositionNativeApi compositionApi = {}) noexcept;

  VulkanCompositionFrameExecutor(
      VulkanGuiTargetPool& guiPool,
      VulkanCompositionTargetPool& outputPool,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      const VulkanGraphicsPipeline& pipeline,
      GraphicsExecutionContextIdentity executionContext,
      VulkanCompositionNativeApi compositionApi = {}) noexcept;

  VulkanCompositionFrameExecutor(const VulkanCompositionFrameExecutor&) = delete;
  VulkanCompositionFrameExecutor& operator=(const VulkanCompositionFrameExecutor&) = delete;

  [[nodiscard]] VulkanCompositionFrameStatus Execute(VulkanCompositionFrameInput input) noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanCompositionFrameStatus Reconcile() noexcept;
  [[nodiscard]] bool HasPendingCompletionToken() const noexcept
  {
    return m_state == VulkanCompositionFrameStatus::PENDING && m_token.IsValid();
  }
  //! The exact issued marker, not the next hypothetical timeline value.
  [[nodiscard]] std::optional<VulkanCompletionToken> PendingCompletionToken() const noexcept
  {
    return HasPendingCompletionToken() ? std::optional{m_token} : std::nullopt;
  }
  [[nodiscard]] uint64_t PendingCompletionValue() const noexcept
  {
    return HasPendingCompletionToken() ? m_token.timelineValue : 0;
  }
  [[nodiscard]] bool HasDependentCommandCapacity() const noexcept
  {
    return m_commandPool && m_commandPool->FreeSlots() != 0;
  }
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency> ObservePendingCompositionContinuation(
      const VulkanCompletionToken& producer,
      const VulkanCompletionToken& consumer,
      KODI::UTILS::FlightVulkanCommandStage outputStage) const noexcept
  {
    if (!m_commandPool || !m_outputTransferred || !m_completionDependency.IsValid() ||
        PendingCompletionToken() != std::optional{producer} ||
        m_completionDependency.Token() != producer)
      return std::nullopt;
    return m_commandPool->ObservePendingCompositionContinuation(m_commandOrigin, producer, consumer,
                                                                outputStage);
  }
  //! Binds the active graph provider when a video graph is admitted after a
  //! GUI-only transaction has already been accepted.
  [[nodiscard]] bool BindVideoProvider(VulkanRuntimeVideoGraphProvider& videoProvider) noexcept;
  [[nodiscard]] bool UnbindVideoProvider(
      const VulkanRuntimeVideoGraphProvider& videoProvider) noexcept;
  void SetVideoOnlyPipeline(const VulkanGraphicsPipeline* pipeline) noexcept
  {
    m_videoOnlyPipeline = pipeline;
  }
  [[nodiscard]] std::optional<VulkanCompletedCompositionTarget> TakeCompleted() noexcept;
  [[nodiscard]] std::optional<VulkanPendingCompositionTarget> TakePendingVideoGui() noexcept;
  [[nodiscard]] std::optional<VulkanPendingCompositionTarget> TakePendingGuiOnly() noexcept;
  [[nodiscard]] bool RearmForNextFrame() noexcept;

  [[nodiscard]] VulkanCompositionFrameStatus State() const noexcept { return m_state; }
  //! Set when the most recent Execute() was refused before admission; cleared by an admitted one.
  [[nodiscard]] const std::optional<VulkanCompositionAdmissionReject>& LastAdmissionReject()
      const noexcept
  {
    return m_lastAdmissionReject;
  }
  [[nodiscard]] bool HasCompletedResult() const noexcept { return m_completed.has_value(); }
  [[nodiscard]] bool HasVideoLease() const noexcept { return m_videoLease.has_value(); }
  //! True while either the current-source or preparation-only video read is owned.
  [[nodiscard]] bool HasVideoReadLease() const noexcept;
  //! A queued preparation read is transferred to the publication owner on submission.
  //! PENDING is entered only after every required resource marker has been attached.
  //! This observes accepted submission identity, not readability or GPU completion.
  [[nodiscard]] bool HasAcceptedQueuedPreparationRead(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const VulkanCompletionToken& token) const noexcept
  {
    return ticket.IsValid() && PendingCompletionToken() == std::optional{token} &&
           m_completionDependency.IsValid() && m_completionDependency.Token() == token &&
           m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
           m_input.source == ticket.source && m_input.workTicket == std::optional{ticket} &&
           m_preparationVideoLease && !m_preparationVideoLease->IsValid() &&
           m_preparationVideoLease->WorkTicket() == ticket && !m_videoLease;
  }
  [[nodiscard]] bool HasGuiLease() const noexcept { return m_guiLease.has_value(); }
  //! Confirms that the in-flight GUI read is the exact immutable snapshot admitted for this
  //! composition. A newer current GUI snapshot does not revoke this lease.
  [[nodiscard]] bool HasGuiLeaseFor(
      const VulkanGuiCurrentContentIdentity& identity) const noexcept
  {
    return m_guiLease && m_guiLease->IsValid() && m_guiContentIdentity &&
           *m_guiContentIdentity == identity;
  }
  //! The accepted GUI read belongs to the pool until its exact marker is settled.
  //! Unlike HasGuiLeaseFor, this does not require a readable lease.
  [[nodiscard]] bool HasAcceptedQueuedPreparationGuiRead(
      const VulkanGuiCurrentContentIdentity& identity,
      const VulkanCompletionToken& token) const noexcept
  {
    return identity.IsValid() && PendingCompletionToken() == std::optional{token} &&
           m_completionDependency.IsValid() && m_completionDependency.Token() == token &&
           m_input.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
           m_preparationVideoLease && m_guiPool && m_guiLease && !m_guiLease->IsValid() &&
           m_guiContentIdentity == std::optional{identity} &&
           m_guiPool->HasPendingConsumerUse(*m_guiLease, token);
  }
  [[nodiscard]] bool HasOutputLease() const noexcept { return m_outputLease.has_value(); }
  [[nodiscard]] std::optional<VulkanCompositionTargetIdentity> OutputTargetIdentity() const noexcept
  {
    return m_outputLease ? std::optional{m_outputIdentity} : std::nullopt;
  }
  [[nodiscard]] uint64_t GuiGeneration() const noexcept { return m_guiIdentity.slotGeneration; }
  [[nodiscard]] uint32_t CompositionRecordCount() const noexcept { return m_recordCount; }
  [[nodiscard]] uint32_t SubmissionCount() const noexcept { return m_submissionCount; }
  [[nodiscard]] uint32_t MarkerAttachmentCount() const noexcept
  {
    return m_markerAttachmentCount;
  }

private:
  void ReleasePreIssue() noexcept;
  void ContainIssued() noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetView VideoReadView() const noexcept;
  [[nodiscard]] std::optional<bool> QualifiedRpuInputForCurrentVideoRead() const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkVideoReadPending(
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ContainVideoRead() noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus ReleaseVideoRead() noexcept;
  [[nodiscard]] bool SameAuthority() const noexcept;
  [[nodiscard]] VulkanCompositionRequest MakeRequest() const noexcept;

  VulkanRuntimeVideoGraphProvider* m_videoProvider{};
  VulkanGuiTargetPool* m_guiPool{};
  VulkanCompositionTargetPool* m_outputPool{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  const VulkanGraphicsPipeline* m_pipeline{};
  const VulkanGraphicsPipeline* m_guiOnlyPipeline{};
  const VulkanGraphicsPipeline* m_videoOnlyPipeline{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanCompositionNativeApi m_compositionApi;
  VulkanCompositionFrameStatus m_state{VulkanCompositionFrameStatus::SUCCESS};

  std::optional<VulkanCompletedVideoTargetReadLease> m_videoLease;
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> m_preparationVideoLease;
  std::optional<VulkanGuiCompletedTargetLease> m_guiLease;
  std::optional<VulkanCompositionTargetLease> m_outputLease;
  std::optional<VulkanCompletedCompositionTarget> m_completed;
  bool m_outputTransferred{};
  VulkanCompositionFrameInput m_input;
  VulkanCommandRecording m_recording;
  VulkanCommandOrigin m_commandOrigin;
  VulkanCompletionToken m_token;
  VulkanGpuCompletionDependency m_completionDependency;
  VulkanCompositionTargetIdentity m_outputIdentity;
  KODI::VIDEO::LinearSignalEnvelope m_compositionSignalEnvelope;
  VulkanGuiTargetSlotIdentity m_guiIdentity;
  std::optional<VulkanGuiCurrentContentIdentity> m_guiContentIdentity;
  std::optional<VulkanCompositionAdmissionReject> m_lastAdmissionReject;
  // Captured from the validated video read before it becomes GPU-pending.
  std::optional<bool> m_submittedQualifiedRpuRenderInputAttached{};
  uint32_t m_recordCount{};
  uint32_t m_submissionCount{};
  uint32_t m_markerAttachmentCount{};
};
} // namespace KODI::RENDERING::VULKAN
