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

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() &&
           (view.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
            view.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) &&
           executionContext.IsValid() && view.handle.executionContext == executionContext &&
           source.IsValid() && source.executionContext == executionContext &&
           candidate.IsValid() && runtimeGeneration != 0 &&
           transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           (range == KODI::VIDEO::OutputColorRange::FULL ||
            range == KODI::VIDEO::OutputColorRange::LIMITED) &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible()) &&
           (!guiContentIdentity || guiContentIdentity->IsValid()) &&
           HasConsistentVideoEvidence() &&
           (!workTicket || (videoSourceIdentity && workTicket->IsValid() &&
                            workTicket->source == *videoSourceIdentity)) &&
           (!fieldOutputOperation ||
            (videoSourceIdentity && workTicket && fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == *videoSourceIdentity &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket->rendererExecutionGeneration)) &&
           signalEnvelope.IsValid() &&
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
  [[nodiscard]] bool Publish(VulkanCompletedPqOutput output) noexcept
  {
    if (m_current || !output.IsValid() ||
        m_nextPublicationGeneration == std::numeric_limits<uint64_t>::max())
      return false;
    output.publicationGeneration = ++m_nextPublicationGeneration;
    m_current.emplace(std::move(output));
    return true;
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

private:
  std::optional<VulkanCompletedPqOutput> m_current;
  uint64_t m_nextPublicationGeneration{};
};

static_assert(!std::is_convertible_v<VulkanCompletedPqOutput, VulkanCompletedSdrOutput>);
} // namespace KODI::RENDERING::VULKAN
