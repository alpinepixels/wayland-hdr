#pragma once

#include "VulkanCompletedPqOutput.h"

#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
//! Value-only evidence bound to the precise PQ output selected for a native present attempt.
//! This is NOT compositor-presented evidence. Its lifetime is independent of the output lease.
struct VulkanPqPresentationRpuEvidence
{
  uint64_t feedbackId{};
  VulkanOutputTargetHandle outputHandle;
  uint64_t outputPublicationGeneration{};
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  uint64_t runtimeGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  VideoPictureIdentity source;
  KODI::VIDEO::VideoPresentationWorkTicket workTicket;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey;
  std::optional<bool> qualifiedRpuRenderInputAttached;
  // A direct output has no pool allocation or publication generation. Preserve the
  // exact output identity used by the native video permit, including acquire serial.
  std::optional<KODI::VIDEO::VideoPresentationOutputIdentity> directOutput{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool storageValid = directOutput
        ? directOutput->IsValid() && directOutput->directOutput &&
              outputHandle == VulkanOutputTargetHandle{} && !outputPublicationGeneration &&
              !fieldOutputOperation && !videoPublicationKey &&
              directOutput->workTicketIdentity == workTicket.identity &&
              directOutput->source == source &&
              directOutput->runtimeOwnerIdentity == candidate.value &&
              directOutput->runtimeGeneration == runtimeGeneration &&
              directOutput->executionContextGeneration == executionContext.contextGeneration &&
              directOutput->targetGeneration == workTicket.presentationTargetGeneration &&
              directOutput->directOutput->surfaceGeneration ==
                  workTicket.presentationTargetIdentity.surface.generation &&
              workTicket.runtimeOwnerIdentity == candidate.value &&
              workTicket.runtimeGeneration == runtimeGeneration &&
              workTicket.executionContextGeneration == executionContext.contextGeneration &&
              workTicket.presentationTargetIdentity.output.surfaceEncoding ==
                  KODI::VIDEO::OutputSurfaceEncoding::PQ
        : outputHandle.IsValid() && outputPublicationGeneration != 0 &&
              outputHandle.executionContext == executionContext;
    return feedbackId != 0 && storageValid &&
           candidate.IsValid() && runtimeGeneration != 0 && executionContext.IsValid() &&
           source.IsPresentationAdmissible() && workTicket.IsValid() &&
           workTicket.source == source &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket.rendererExecutionGeneration)) &&
           (!videoPublicationKey ||
            (videoPublicationKey->IsValid() && videoPublicationKey->source == source &&
             videoPublicationKey->workTicket == std::optional{workTicket} &&
             videoPublicationKey->fieldOutputOperation == fieldOutputOperation &&
             videoPublicationKey->executionContext == executionContext));
  }

  //! Only a PRESENTED outcome admitted by the existing exact video-permit authority may
  //! qualify this render-input observation. A false witness stays false; unknown stays unknown.
  [[nodiscard]] std::optional<std::optional<bool>> ResolvePresented(
      uint64_t observedFeedbackId,
      const VulkanOutputTargetHandle& observedOutput,
      uint64_t observedOutputPublicationGeneration,
      bool exactVideoPermitMatched,
      bool compositorPresented) const noexcept
  {
    if (!IsValid() || directOutput || !exactVideoPermitMatched || !compositorPresented ||
        observedFeedbackId != feedbackId || observedOutput != outputHandle ||
        observedOutputPublicationGeneration != outputPublicationGeneration)
      return std::nullopt;
    return std::optional<std::optional<bool>>{std::in_place, qualifiedRpuRenderInputAttached};
  }

  [[nodiscard]] std::optional<std::optional<bool>> ResolveDirectPresented(
      uint64_t observedFeedbackId,
      const KODI::VIDEO::VideoPresentationOutputIdentity& observedOutput,
      bool exactVideoPermitMatched,
      bool compositorPresented) const noexcept
  {
    if (!IsValid() || !directOutput || *directOutput != observedOutput ||
        observedFeedbackId != feedbackId || !exactVideoPermitMatched || !compositorPresented)
      return std::nullopt;
    return std::optional<std::optional<bool>>{std::in_place, qualifiedRpuRenderInputAttached};
  }
};

//! Snapshot the exact accepted direct video permit output, not a synthetic pool handle.
[[nodiscard]] inline std::optional<VulkanPqPresentationRpuEvidence>
MakeVulkanPqDirectPresentationRpuEvidence(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    const GraphicsExecutionContextIdentity& context,
    uint64_t feedbackId,
    std::optional<bool> qualifiedRpuRenderInputAttached) noexcept
{
  VulkanPqPresentationRpuEvidence evidence{
      feedbackId, {}, 0, {ticket.runtimeOwnerIdentity}, ticket.runtimeGeneration,
      context, ticket.source, ticket, {}, {}, qualifiedRpuRenderInputAttached, output};
  return evidence.IsValid() ? std::optional{std::move(evidence)} : std::nullopt;
}

//! Snapshot an already-owned output before native presentation can release its lease.
[[nodiscard]] inline std::optional<VulkanPqPresentationRpuEvidence>
MakeVulkanPqPresentationRpuEvidence(const VulkanCompletedPqOutput& output,
                                    uint64_t feedbackId) noexcept
{
  if (!output.IsValid() || !output.videoSourceIdentity || !output.workTicket ||
      feedbackId == 0 || !output.HasConsistentVideoEvidence())
    return std::nullopt;
  VulkanPqPresentationRpuEvidence evidence{
      feedbackId, output.view.handle, output.publicationGeneration, output.candidate,
      output.runtimeGeneration, output.executionContext, *output.videoSourceIdentity,
      *output.workTicket, output.fieldOutputOperation, output.videoPublicationKey,
      output.qualifiedRpuRenderInputAttached};
  return evidence.IsValid() ? std::optional{std::move(evidence)} : std::nullopt;
}
} // namespace KODI::RENDERING::VULKAN
