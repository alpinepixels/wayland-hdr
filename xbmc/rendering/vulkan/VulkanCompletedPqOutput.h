#pragma once

#include "VulkanCompletedSdrOutput.h"
#include "VulkanCompletedVideoTarget.h"
#include "VulkanOutputNumericalPolicy.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"

#include <optional>
#include <limits>
#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanPqOutputAlphaContract
{
  OPAQUE,
};

//! Completed, internally owned PQ pixels. This is not a presentable/SDR output type.
struct VulkanCompletedPqOutput
{
  VulkanOutputTargetLease lease;
  VulkanOutputTargetView view;
  VulkanCompositionTargetIdentity source;
  std::optional<::VideoPictureIdentity> videoSourceIdentity;
  GraphicsExecutionContextIdentity executionContext;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  uint64_t runtimeGeneration{};
  KODI::VIDEO::OutputColorTransfer transfer{KODI::VIDEO::OutputColorTransfer::SDR};
  KODI::VIDEO::OutputColorPrimaries primaries{KODI::VIDEO::OutputColorPrimaries::BT709};
  KODI::VIDEO::OutputColorRange range{KODI::VIDEO::OutputColorRange::LIMITED};
  VulkanPqOutputAlphaContract alpha{VulkanPqOutputAlphaContract::OPAQUE};
  VulkanPqOutputSignalEnvelope signalEnvelope;
  uint64_t outputTransformGeneration{};
  VulkanCompletionToken completion;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  uint64_t publicationGeneration{};
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  // Retained with the exact PQ output transaction. Not a PRESENTED acknowledgement.
  std::optional<VulkanCompletedVideoTargetPublicationKey> videoPublicationKey{};
  std::optional<bool> qualifiedRpuRenderInputAttached{};

  [[nodiscard]] bool HasConsistentVideoEvidence() const noexcept
  {
    return (!qualifiedRpuRenderInputAttached || (videoSourceIdentity && workTicket)) &&
           (!videoPublicationKey ||
            (videoPublicationKey->IsValid() && videoSourceIdentity && workTicket &&
             videoPublicationKey->source == *videoSourceIdentity &&
             videoPublicationKey->workTicket == workTicket &&
             videoPublicationKey->fieldOutputOperation == fieldOutputOperation &&
             videoPublicationKey->executionContext == executionContext));
  }

  std::optional<KODI::VIDEO::VideoPresentationOutputRetentionLease>
      presentationOutputRetentionLease{};
  //! Present for fused output. The physical composition target is intentionally absent.
  std::optional<VulkanLogicalCompositionContract> logicalComposition;
  //! Fused output realization identity; legacy PQ output remains tied to its source target.
  uint64_t realizationGeneration{};
  std::optional<VulkanJoinedProducerCompletion> joinedProducer{};

  [[nodiscard]] bool AttachPresentationRetentionLease(
      const KODI::VIDEO::VideoPresentationOutputRetentionLease& retentionLease) noexcept
  {
    if (presentationOutputRetentionLease || !retentionLease.IsValid() || !workTicket)
      return false;
    const auto exactOutput = ExactPresentationOutputIdentity();
    const auto* const retainedTicket = retentionLease.WorkTicket();
    const auto* const retainedOutput = retentionLease.Output();
    if (!exactOutput || !retainedTicket || *retainedTicket != *workTicket || !retainedOutput ||
        *retainedOutput != *exactOutput)
      return false;
    presentationOutputRetentionLease = retentionLease;
    if (IsValid())
      return true;
    presentationOutputRetentionLease.reset();
    return false;
  }

  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ExactPresentationOutputIdentity() const noexcept
  {
    return ExactPresentationOutputIdentityForGeneration(publicationGeneration);
  }

  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ExactPresentationOutputIdentityForGeneration(uint64_t generation) const noexcept
  {
    if (!workTicket || !videoSourceIdentity || generation == 0 ||
        !view.handle.IsValid())
      return std::nullopt;
    const auto& handle = view.handle;
    KODI::VIDEO::VideoPresentationOutputIdentity identity{
        workTicket->identity, *videoSourceIdentity, generation,
        handle.poolGeneration, static_cast<uint64_t>(handle.slot), handle.slotGeneration,
        handle.targetGeneration, handle.imageGeneration,
        handle.executionContext.contextGeneration, candidate.value, runtimeGeneration,
        fieldOutputOperation, completion.timelineValue, outputTransformGeneration};
    return identity.IsValid() ? std::optional{identity} : std::nullopt;
  }

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool retentionLeaseMatches = [&]()
    {
      if (!presentationOutputRetentionLease)
        return true;
      if (!presentationOutputRetentionLease->IsValid() || !workTicket ||
          !videoSourceIdentity)
        return false;
      const auto* const retainedTicket = presentationOutputRetentionLease->WorkTicket();
      const auto* const retainedOutput = presentationOutputRetentionLease->Output();
      const auto exactOutput = ExactPresentationOutputIdentity();
      return retainedTicket && *retainedTicket == *workTicket && retainedOutput &&
             exactOutput && *retainedOutput == *exactOutput;
    }();
    return lease.IsValid() && view.IsValid() &&
           (view.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
            view.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ||
            view.format == VK_FORMAT_R16G16B16A16_SFLOAT) &&
           executionContext.IsValid() && view.handle.executionContext == executionContext &&
           (source.IsValid() || logicalComposition.has_value()) &&
           (!source.IsValid() || source.executionContext == executionContext) &&
           (!logicalComposition ||
            (logicalComposition->IsValid() &&
             logicalComposition->executionContext == executionContext &&
             logicalComposition->extent.width == view.extent.width &&
             logicalComposition->extent.height == view.extent.height &&
             realizationGeneration != 0)) &&
           candidate.IsValid() && runtimeGeneration != 0 &&
           transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           (range == KODI::VIDEO::OutputColorRange::FULL ||
            range == KODI::VIDEO::OutputColorRange::LIMITED) &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible()) &&
           (!guiContentIdentity || guiContentIdentity->IsValid()) &&
           HasConsistentVideoEvidence() &&
           (!joinedProducer ||
            (!source.IsValid() && !videoPublicationKey && !fieldOutputOperation &&
             videoSourceIdentity == std::optional{joinedProducer->ticket.source} &&
             logicalComposition == joinedProducer->binding.transform.logicalComposition &&
             joinedProducer->encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
             candidate.value == joinedProducer->ticket.runtimeOwnerIdentity &&
             runtimeGeneration == joinedProducer->ticket.runtimeGeneration &&
             range == joinedProducer->binding.transform.range &&
             qualifiedRpuRenderInputAttached == joinedProducer->qualifiedRpuRenderInputAttached &&
             joinedProducer->Matches(view, lease, workTicket, guiContentIdentity, completion,
                                     outputTransformGeneration, realizationGeneration))) &&
           (!workTicket || (videoSourceIdentity && workTicket->IsValid() &&
                            workTicket->source == *videoSourceIdentity)) &&
           (!fieldOutputOperation ||
            (videoSourceIdentity && workTicket && fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == *videoSourceIdentity &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket->rendererExecutionGeneration)) &&
           signalEnvelope.IsValid() &&
           retentionLeaseMatches &&
           alpha == VulkanPqOutputAlphaContract::OPAQUE &&
           signalEnvelope.targetGeneration == view.handle.targetGeneration &&
           outputTransformGeneration != 0 && completion.IsValid() &&
           completion.executionContext == executionContext &&
           completion.semaphore != VK_NULL_HANDLE &&
           completion.timelineValue != 0 &&
           view.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
           lease.Handle() == view.handle;
  }
};

//! Single-consumer handoff for one completed PQ output. The contained output owns
//! its target lease; presentation must take that exact object and retain it until
//! copy completion. Unlike the SDR read publication, this is intentionally not
//! multi-reader because the packed target has one representation-preserving consumer.
class VulkanCompletedPqOutputPublication final
{
public:
  enum class PublishResult
  {
    PUBLISHED,
    OCCUPIED,
    INVALID_OUTPUT,
    GENERATION_EXHAUSTED,
  };

  [[nodiscard]] bool Publish(VulkanCompletedPqOutput output) noexcept
  {
    return TryPublish(output) == PublishResult::PUBLISHED;
  }

  // A reservation names future pixels; it is not a completed publication or a permit.
  // It occupies the single publication frontier, not the completed-output mailbox.
  using Identity = KODI::VIDEO::VideoPresentationOutputIdentity;

  [[nodiscard]] std::optional<Identity> ReservePendingIdentity(Identity identity) noexcept
  {
    if (m_current || m_reserved || identity.publicationGeneration != 0 ||
        identity.completionTimelineValue == 0 || identity.outputTransformGeneration == 0 ||
        m_nextPublicationGeneration == std::numeric_limits<uint64_t>::max())
      return std::nullopt;
    identity.publicationGeneration = m_nextPublicationGeneration + 1;
    if (!identity.IsValid())
      return std::nullopt;
    ++m_nextPublicationGeneration;
    m_reserved = identity;
    return m_reserved;
  }

  [[nodiscard]] bool CancelReservedIdentity(const Identity& identity) noexcept
  {
    if (m_reserved != std::optional{identity})
      return false;
    m_reserved.reset(); // A cancelled generation is never reused.
    return true;
  }

  [[nodiscard]] const std::optional<Identity>& ReservedIdentity() const noexcept
  {
    return m_reserved;
  }

  [[nodiscard]] bool CanPublish(const std::optional<Identity>& reservation = {}) const noexcept
  {
    return !m_current && m_reserved == reservation;
  }

  //! A rejected attempt leaves the exact completed output and its lease with the caller.
  [[nodiscard]] PublishResult TryPublish(
      VulkanCompletedPqOutput& output, const std::optional<Identity>& reservation = {}) noexcept
  {
    if (!CanPublish(reservation))
      return PublishResult::OCCUPIED;
    if (!output.IsValid())
      return PublishResult::INVALID_OUTPUT;
    if (reservation)
    {
      if (output.publicationGeneration != 0 ||
          output.ExactPresentationOutputIdentityForGeneration(reservation->publicationGeneration) !=
              reservation)
        return PublishResult::INVALID_OUTPUT;
      output.publicationGeneration = reservation->publicationGeneration;
      m_reserved.reset();
    }
    else
    {
      if (m_nextPublicationGeneration == std::numeric_limits<uint64_t>::max())
        return PublishResult::GENERATION_EXHAUSTED;
      output.publicationGeneration = ++m_nextPublicationGeneration;
    }
    m_current.emplace(std::move(output));
    return PublishResult::PUBLISHED;
  }

  [[nodiscard]] std::optional<VulkanCompletedPqOutput> Take() noexcept
  {
    if (!m_current)
      return std::nullopt;
    auto result = std::move(m_current);
    m_current.reset();
    return result;
  }

  [[nodiscard]] bool HasCurrent() const noexcept { return m_current.has_value(); }
  [[nodiscard]] const std::optional<VulkanCompletedPqOutput>& Current() const noexcept
  {
    return m_current;
  }

  [[nodiscard]] bool AttachPresentationRetentionLease(
      const KODI::VIDEO::VideoPresentationOutputRetentionLease& retentionLease) noexcept
  {
    return m_current && m_current->AttachPresentationRetentionLease(retentionLease);
  }

private:
  std::optional<VulkanCompletedPqOutput> m_current;
  std::optional<Identity> m_reserved;
  uint64_t m_nextPublicationGeneration{};
};

static_assert(!std::is_convertible_v<VulkanCompletedPqOutput, VulkanCompletedSdrOutput>);
} // namespace KODI::RENDERING::VULKAN
