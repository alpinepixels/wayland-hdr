#pragma once

#include "VulkanCompositionFrameExecutor.h"
#include "VulkanFusedOutputPipeline.h"
#include "VulkanFusedOutputPrimitive.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanOutputTransformContract.h"
#include "VulkanLibplaceboProducerBundle.h"
#include "VulkanPqPresentationRpuEvidence.h"

#include <array>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanFusedOutputExecutorStatus : uint8_t
{
  IDLE,
  PENDING,
  COMPLETE,
  CONTAINED,
  INVALID_INPUT,
  SOURCE_READ_UNAVAILABLE,
  OUTPUT_UNAVAILABLE,
  COMMAND_BEGIN_FAILED,
  RECORD_FAILED,
  COMMAND_END_FAILED,
  SUBMIT_FAILED,
  OWNERSHIP_MARKER_FAILED,
  UNKNOWN_PQ_INPUT_ENVELOPE,
  PQ_INPUT_OUT_OF_SIGNAL_DOMAIN,
};

enum class VulkanFusedOutputProgressStatus : uint8_t
{
  SUBMITTED,
  PENDING,
  COMPLETE,
  PUBLICATION_OCCUPIED,
  INVALID_INPUT,
  EXECUTION_FAILED,
};

struct VulkanFusedOutputRequest
{
  VulkanCompositionFrameInput composition;
  VulkanOutputTransformContract transform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanFusedOutputEncoding encoding{VulkanFusedOutputEncoding::SDR_BT1886};
};

//! One actual fused GPU result. `logicalComposition` describes the colour input contract and
//! carries no image identity; `view` is the only physical output image produced by this work.
struct VulkanCompletedFusedOutput
{
  VulkanOutputTargetLease lease;
  VulkanOutputTargetView view;
  VulkanLogicalCompositionContract logicalComposition;
  VulkanCompositionMode compositionMode{VulkanCompositionMode::GUI_ONLY};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  VulkanOutputTransformContract transform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompletionToken completion;
  uint64_t commandRecordingIdentity{};
  std::optional<VideoPictureIdentity> videoSourceIdentity;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey;
  std::optional<bool> qualifiedRpuRenderInputAttached;
  //! Joined production has no separate native composition command or raw video publication.
  std::optional<VulkanJoinedProducerCompletion> joinedProducer{};

  [[nodiscard]] const char* ValidationFailure() const noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return ValidationFailure() == nullptr; }
};

//! Adapt a terminal joined producer result into the existing output publication product.
//! No presentation authority is granted. Failure preserves the caller's output lease.
[[nodiscard]] std::optional<VulkanCompletedFusedOutput> MakeCompletedJoinedOutput(
    const VulkanJoinedProducerCompletion& receipt,
    VulkanOutputTargetLease& lease,
    const VulkanOutputTransformContract& transform,
    uint64_t outputTransformGeneration,
    uint64_t realizationGeneration) noexcept;

class VulkanFusedOutputExecutor final
{
public:
  VulkanFusedOutputExecutor(VulkanRuntimeVideoGraphProvider* videoProvider,
                            VulkanGuiTargetPool& guiPool,
                            VulkanOutputTargetPool& outputPool,
                            VulkanCommandPool& commands,
                            VulkanCompletionAuthority& completion,
                            const std::array<VulkanFusedOutputPipelineResult, 3>& pipelines,
                            VulkanFusedOutputEncoding encoding,
                            GraphicsExecutionContextIdentity executionContext,
                            VulkanFusedOutputNativeApi api = {}) noexcept;
  ~VulkanFusedOutputExecutor();

  VulkanFusedOutputExecutor(const VulkanFusedOutputExecutor&) = delete;
  VulkanFusedOutputExecutor& operator=(const VulkanFusedOutputExecutor&) = delete;

  [[nodiscard]] VulkanFusedOutputExecutorStatus Execute(
      VulkanFusedOutputRequest request) noexcept;
  [[nodiscard]] VulkanFusedOutputExecutorStatus Reconcile() noexcept;
  [[nodiscard]] std::optional<VulkanCompletedFusedOutput> TakeCompleted() noexcept;
  //! Reserve one transfer read on the exact accepted output. The returned view describes
  //! the recorded producer-final layout, not observed completion or a publication.
  [[nodiscard]] bool ReservePendingOutputRead(const VulkanOutputTargetHandle& handle,
      const VulkanGpuCompletionDependency& producer, VulkanOutputTargetView& view) noexcept;
  [[nodiscard]] bool RecordPendingOutputReadBarrier(const VulkanCommandRecording& recording,
      VkImageLayout oldLayout, VkImageLayout newLayout) noexcept;
  //! The caller must first establish that its recording was never submitted.
  [[nodiscard]] bool CancelUnsubmittedPendingOutputRead() noexcept;
  [[nodiscard]] bool MarkPendingOutputReadSubmitted(
      const VulkanAcceptedTransferContinuation& accepted) noexcept;
  //! An ambiguous or unmarked issued consumer must never recycle the source image.
  void ContainPendingOutputReadAfterIssue() noexcept;
  [[nodiscard]] bool ProducerSettled() const noexcept { return m_producerSettled; }
  [[nodiscard]] bool BindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept;
  [[nodiscard]] bool UnbindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept;
  //! Observe exact provider binding without admitting work or acquiring a read lease.
  [[nodiscard]] bool VideoProviderMatches(
      const VulkanRuntimeVideoGraphProvider* provider) const noexcept
  {
    return m_videoProvider == provider;
  }
  [[nodiscard]] bool HasPendingCompletionToken() const noexcept { return m_token.IsValid(); }
  [[nodiscard]] bool HasRecording() const noexcept { return m_recording.IsValid(); }
  [[nodiscard]] const VulkanCompletionToken& CompletionToken() const noexcept { return m_token; }
  //! Unlike a reserved timeline value, this witnesses an accepted completion marker.
  [[nodiscard]] const VulkanGpuCompletionDependency& AcceptedCompletion() const noexcept
  {
    return m_completionDependency;
  }
  [[nodiscard]] VulkanFusedOutputExecutorStatus State() const noexcept { return m_state; }
  [[nodiscard]] const char* LastFailureForDiagnostics() const noexcept
  {
    return m_lastFailureForDiagnostics;
  }
  [[nodiscard]] bool HasOutputLease() const noexcept { return m_outputLease.IsValid(); }
  [[nodiscard]] bool HasCompletedResult() const noexcept { return m_completed.has_value(); }
  [[nodiscard]] bool HasVideoLease() const noexcept;
  //! PENDING witnesses successful transfer of all required resource markers.
  //! The provisional video lease is invalid after that transfer; its identity remains.
  [[nodiscard]] bool HasAcceptedVideoRead(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket, bool preparation) const noexcept;
  //! Snapshot the exact accepted source before a dependent native issue.
  //! This is render-input provenance, not completed output or PRESENTED evidence.
  [[nodiscard]] std::optional<VulkanPqPresentationRpuEvidence> ObservePendingPqRpuEvidence(
      const KODI::VIDEO::VideoPresentationPermit& permit) const noexcept;
  [[nodiscard]] bool HasGuiLease() const noexcept
  {
    return m_guiLease && m_guiLease->IsValid();
  }
  [[nodiscard]] uint64_t PendingCompletionValue() const noexcept
  {
    return m_token.IsValid() ? m_token.timelineValue : 0;
  }
  [[nodiscard]] uint64_t CommandRecordingIdentity() const noexcept
  {
    return m_recording.instance.value;
  }
  //! Count of native command submissions issued by this executor, including a submission whose
  //! completion marker failed and is therefore contained rather than reusable.
  [[nodiscard]] uint64_t SubmissionCount() const noexcept { return m_submissionCount; }
  [[nodiscard]] bool HasGuiLeaseFor(
      const VulkanGuiCurrentContentIdentity& identity) const noexcept
  {
    if (m_guiLease && m_guiLease->IsValid())
    {
      const auto view = m_guiLease->View();
      return m_guiLease->Identity() == identity.target &&
             view.ContentGeneration() == identity.contentGeneration &&
             view.ImageGeneration() == identity.imageGeneration;
    }
    return m_completed && m_completed->guiContentIdentity == std::optional{identity};
  }
  //! Exact accepted GUI read, including a consumer independently settled before
  //! the fused command is reconciled. This is provenance, not permission to read again.
  [[nodiscard]] bool HasAcceptedGuiReadFor(
      const VulkanGuiCurrentContentIdentity& identity) const noexcept;
  //! Exact GUI read ownership after submission moved the lease into the GUI pool's pending
  //! consumer record. The completion token is ownership evidence, not GPU completion evidence.
  [[nodiscard]] bool OwnsPendingGuiReadFor(
      const VulkanGuiCurrentContentIdentity& identity) const noexcept
  {
    return m_state == VulkanFusedOutputExecutorStatus::PENDING && m_guiPool && m_guiLease &&
           m_guiContentIdentity == std::optional{identity} &&
           m_guiLease->Identity() == identity.target && m_token.IsValid() &&
           m_guiPool->HasPendingConsumerUse(m_guiLease->Identity(),
                                            m_guiLease->ConsumerLeaseIdentity(), m_token);
  }
  [[nodiscard]] const VulkanOutputTargetHandle& OutputHandle() const noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }

private:
  [[nodiscard]] const VulkanFusedOutputPipelineResult* PipelineFor(
      VulkanCompositionMode mode) const noexcept;
  [[nodiscard]] bool ValidateRequest(const VulkanFusedOutputRequest& request) const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetView VideoView() const noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus MarkVideoReadPending() noexcept;
  void ReleasePreIssue() noexcept;
  void ContainIssued() noexcept;
  [[nodiscard]] bool HasExactOutputOwnership() const noexcept;

  VulkanRuntimeVideoGraphProvider* m_videoProvider{};
  VulkanGuiTargetPool* m_guiPool{};
  VulkanOutputTargetPool* m_outputPool{};
  VulkanCommandPool* m_commands{};
  VulkanCompletionAuthority* m_completion{};
  const std::array<VulkanFusedOutputPipelineResult, 3>* m_pipelines{};
  VulkanFusedOutputEncoding m_encoding{VulkanFusedOutputEncoding::SDR_BT1886};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanFusedOutputNativeApi m_api;
  VulkanCommandOrigin m_commandOrigin;
  VulkanFusedOutputExecutorStatus m_state{VulkanFusedOutputExecutorStatus::IDLE};
  mutable const char* m_lastFailureForDiagnostics{"NONE"};
  VulkanFusedOutputRequest m_request;
  std::optional<VulkanCompletedVideoTargetReadLease> m_videoLease;
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> m_preparationVideoLease;
  std::optional<VulkanGuiCompletedTargetLease> m_guiLease;
  std::optional<VulkanGuiCurrentContentIdentity> m_guiContentIdentity;
  KODI::VIDEO::LinearSignalEnvelope m_signalEnvelope;
  VulkanOutputTargetLease m_outputLease;
  VulkanCommandRecording m_recording;
  VulkanCompletionToken m_token;
  VulkanGpuCompletionDependency m_completionDependency;
  std::optional<VulkanCompletedFusedOutput> m_completed;
  bool m_pendingOutputReadReserved{};
  VulkanCompletionToken m_pendingOutputReadCompletion;
  bool m_producerSettled{};
  VkImageLayout m_outputInitialLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t m_submissionCount{};
};
} // namespace KODI::RENDERING::VULKAN
