#pragma once

#include "VulkanCompletedVideoTargetPublication.h"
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

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() && executionContext.IsValid() &&
           view.identity.executionContext == executionContext && view.mode == mode &&
           referenceWhiteIsSdr && alphaPremultiplied &&
           signalEnvelope.IsAssociatedWith(view.identity.targetGeneration) &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible());
  }
};

class VulkanCompositionFrameExecutor final
{
public:
  VulkanCompositionFrameExecutor(
      VulkanCompletedVideoTargetPublication& videoPublication,
      VulkanGuiTargetPool& guiPool,
      VulkanCompositionTargetPool& outputPool,
      VulkanCommandPool& commandPool,
      VulkanCompletionAuthority& completion,
      const VulkanGraphicsPipeline& pipeline,
      const VulkanGraphicsPipeline* guiOnlyPipeline,
      GraphicsExecutionContextIdentity executionContext,
      VulkanCompositionNativeApi compositionApi = {}) noexcept;

  VulkanCompositionFrameExecutor(
      VulkanCompletedVideoTargetPublication& videoPublication,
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
  [[nodiscard]] VulkanCompositionFrameStatus Reconcile() noexcept;
  [[nodiscard]] bool HasPendingCompletionToken() const noexcept
  {
    return m_state == VulkanCompositionFrameStatus::PENDING && m_token.IsValid();
  }
  [[nodiscard]] uint64_t PendingCompletionValue() const noexcept
  {
    return HasPendingCompletionToken() ? m_token.timelineValue : 0;
  }
  //! Rebinds the video publication when a video graph is admitted after a
  //! GUI-only transaction has already been accepted.
  [[nodiscard]] bool BindVideoPublication(
      VulkanCompletedVideoTargetPublication& videoPublication) noexcept;
  [[nodiscard]] std::optional<VulkanCompletedCompositionTarget> TakeCompleted() noexcept;
  [[nodiscard]] bool RearmForNextFrame() noexcept;

  [[nodiscard]] VulkanCompositionFrameStatus State() const noexcept { return m_state; }
  [[nodiscard]] bool HasCompletedResult() const noexcept { return m_completed.has_value(); }
  [[nodiscard]] bool HasVideoLease() const noexcept { return m_videoLease.has_value(); }
  [[nodiscard]] bool HasGuiLease() const noexcept { return m_guiLease.has_value(); }
  [[nodiscard]] bool HasOutputLease() const noexcept { return m_outputLease.has_value(); }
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
  [[nodiscard]] bool SameAuthority() const noexcept;
  [[nodiscard]] VulkanCompositionRequest MakeRequest() const noexcept;

  VulkanCompletedVideoTargetPublication* m_videoPublication{};
  VulkanGuiTargetPool* m_guiPool{};
  VulkanCompositionTargetPool* m_outputPool{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  const VulkanGraphicsPipeline* m_pipeline{};
  const VulkanGraphicsPipeline* m_guiOnlyPipeline{};
  GraphicsExecutionContextIdentity m_executionContext;
  VulkanCompositionNativeApi m_compositionApi;
  VulkanCompositionFrameStatus m_state{VulkanCompositionFrameStatus::SUCCESS};

  std::optional<VulkanCompletedVideoTargetReadLease> m_videoLease;
  std::optional<VulkanGuiCompletedTargetLease> m_guiLease;
  std::optional<VulkanCompositionTargetLease> m_outputLease;
  std::optional<VulkanCompletedCompositionTarget> m_completed;
  VulkanCompositionFrameInput m_input;
  VulkanCommandRecording m_recording;
  VulkanCompletionToken m_token;
  KODI::VIDEO::LinearSignalEnvelope m_compositionSignalEnvelope;
  VulkanGuiTargetSlotIdentity m_guiIdentity;
  uint32_t m_recordCount{};
  uint32_t m_submissionCount{};
  uint32_t m_markerAttachmentCount{};
};
} // namespace KODI::RENDERING::VULKAN
