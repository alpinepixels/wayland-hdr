#pragma once

#include "VulkanOutputTargetPool.h"
#include "VulkanCompositionTargetPool.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanOutputTransformContract.h"
#include "VulkanLibplaceboProducerBundle.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"

#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
struct VulkanCompletedSdrOutput
{
  VulkanOutputTargetLease lease;
  VulkanOutputTargetView view;
  VulkanCompositionTargetIdentity source;
  std::optional<::VideoPictureIdentity> videoSourceIdentity;
  GraphicsExecutionContextIdentity executionContext;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompletionToken completion;
  std::optional<VulkanGuiCurrentContentIdentity> guiContentIdentity;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  //! Present when the output was rendered directly from the exact logical composition inputs.
  //! In that case `source` remains invalid: no physical composition image was produced.
  std::optional<VulkanLogicalCompositionContract> logicalComposition;
  std::optional<VulkanJoinedProducerCompletion> joinedProducer{};
  // Storage is not surface-description permission. Keep the exact pixel encoding
  // on the completed product through publication, selection and retirement.
  VulkanSdrPixelTransfer sdrPixelTransfer{VulkanSdrPixelTransfer::BT1886};
  float linearReferenceWhiteNits{};

  [[nodiscard]] bool HasValidSdrStorage() const noexcept
  {
    if (sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)
      return view.format == VK_FORMAT_R16G16B16A16_SFLOAT && !source.IsValid() &&
             logicalComposition.has_value() && std::isfinite(linearReferenceWhiteNits) &&
             linearReferenceWhiteNits > 0.0F;
    return sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886 &&
           IsVulkanSdrOutputTargetFormat(view.format) && linearReferenceWhiteNits == 0.0F;
  }

  [[nodiscard]] bool IsValid() const noexcept
  {
    return lease.IsValid() && view.IsValid() && HasValidSdrStorage() &&
           executionContext.IsValid() &&
           view.handle.executionContext == executionContext &&
           (source.IsValid() || logicalComposition.has_value()) &&
           (!logicalComposition ||
            (logicalComposition->IsValid() &&
             logicalComposition->executionContext == executionContext &&
             logicalComposition->extent.width == view.extent.width &&
             logicalComposition->extent.height == view.extent.height)) &&
           (!joinedProducer ||
            (!source.IsValid() && !fieldOutputOperation &&
             videoSourceIdentity == std::optional{joinedProducer->ticket.source} &&
             logicalComposition == joinedProducer->binding.transform.logicalComposition &&
             joinedProducer->encoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
             joinedProducer->binding.transform.sdrPixelTransfer == sdrPixelTransfer &&
             (sdrPixelTransfer != VulkanSdrPixelTransfer::LINEAR ||
              joinedProducer->binding.transform.sdrReferenceWhiteNits == linearReferenceWhiteNits) &&
             joinedProducer->Matches(view, lease, workTicket, guiContentIdentity, completion,
                                     outputTransformGeneration, realizationGeneration))) &&
           (!videoSourceIdentity || videoSourceIdentity->IsPresentationAdmissible()) &&
           (!guiContentIdentity || guiContentIdentity->IsValid()) &&
           (!source.IsValid() || source.executionContext == executionContext) &&
           outputTransformGeneration != 0 &&
           realizationGeneration != 0 && completion.IsValid() &&
           (!workTicket || (videoSourceIdentity && workTicket->IsValid() &&
                            workTicket->source == *videoSourceIdentity)) &&
           (!fieldOutputOperation ||
            (videoSourceIdentity && workTicket && fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == *videoSourceIdentity &&
             fieldOutputOperation->runtimeGeneration == workTicket->runtimeGeneration &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket->rendererExecutionGeneration)) &&
           completion.executionContext == executionContext &&
           view.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
};

//! Read-only identity of a completed video output held for its latch deadline.
//! Does not retain a lease or grant presentation permission.
struct VulkanHeldVideoOutputIdentity
{
  ::VideoPictureIdentity source;
  VulkanOutputTargetHandle target;
  VulkanCompletionToken completion;
  uint64_t outputTransformGeneration{};

  bool operator==(const VulkanHeldVideoOutputIdentity&) const = default;
};

template<typename Output>
[[nodiscard]] std::optional<VulkanHeldVideoOutputIdentity> ObserveHeldVideoOutput(
    const Output* output) noexcept
{
  if (!output || !output->videoSourceIdentity ||
      !output->videoSourceIdentity->IsPresentationAdmissible() ||
      !output->view.handle.IsValid() || !output->completion.IsValid() ||
      output->view.handle.executionContext != output->completion.executionContext ||
      output->outputTransformGeneration == 0)
    return std::nullopt;
  return VulkanHeldVideoOutputIdentity{*output->videoSourceIdentity, output->view.handle,
                                      output->completion, output->outputTransformGeneration};
}

class VulkanCompletedSdrOutputPublication;

class VulkanCompletedSdrOutputReadLease final
{
public:
  VulkanCompletedSdrOutputReadLease() = default;
  ~VulkanCompletedSdrOutputReadLease();
  VulkanCompletedSdrOutputReadLease(const VulkanCompletedSdrOutputReadLease&) = delete;
  VulkanCompletedSdrOutputReadLease& operator=(const VulkanCompletedSdrOutputReadLease&) = delete;
  VulkanCompletedSdrOutputReadLease(VulkanCompletedSdrOutputReadLease&&) noexcept;
  VulkanCompletedSdrOutputReadLease& operator=(VulkanCompletedSdrOutputReadLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept { return m_owner != nullptr && m_active; }
  [[nodiscard]] VulkanOutputTargetView View() const noexcept { return m_view; }
  [[nodiscard]] const VulkanOutputTargetHandle& Handle() const noexcept { return m_handle; }
  void Release() noexcept;

private:
  friend class VulkanCompletedSdrOutputPublication;
  VulkanCompletedSdrOutputReadLease(VulkanCompletedSdrOutputPublication* owner,
                                    VulkanOutputTargetHandle handle,
                                    VulkanOutputTargetView view) noexcept;
  VulkanCompletedSdrOutputPublication* m_owner{};
  VulkanOutputTargetHandle m_handle;
  VulkanOutputTargetView m_view;
  bool m_active{};
};

class VulkanCompletedSdrOutputPublication final
{
public:
  enum class PublishResult
  {
    PUBLISHED,
    OCCUPIED,
    INVALID_OUTPUT,
  };

  [[nodiscard]] bool Publish(VulkanCompletedSdrOutput output) noexcept;
  //! On rejection the caller retains the original completed output and its exact lease.
  [[nodiscard]] PublishResult TryPublish(VulkanCompletedSdrOutput& output) noexcept;
  [[nodiscard]] bool TransferCurrentTo(VulkanCompletedSdrOutputPublication& destination) noexcept;
  [[nodiscard]] bool AcquireRead(VulkanCompletedSdrOutputReadLease& lease) noexcept;
  [[nodiscard]] bool RecordReadLayoutBarrier(const VulkanCompletedSdrOutputReadLease& lease,
                                             VkCommandBuffer commandBuffer,
                                             VkImageLayout oldLayout,
                                             VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool CommitReadLayout(const VulkanCompletedSdrOutputReadLease& lease,
                                      VkImageLayout expectedOld,
                                      VkImageLayout newLayout) noexcept;
  [[nodiscard]] bool Retire() noexcept;
  [[nodiscard]] const std::optional<VulkanCompletedSdrOutput>& Current() const noexcept
  {
    return m_current;
  }
  //! Read-only publication ownership observation; this does not acquire or release a lease.
  [[nodiscard]] uint32_t ReaderCount() const noexcept { return m_readers; }

private:
  friend class VulkanCompletedSdrOutputReadLease;
  void ReleaseRead(VulkanCompletedSdrOutputReadLease& lease) noexcept;
  std::optional<VulkanCompletedSdrOutput> m_current;
  uint32_t m_readers{};
};
} // namespace KODI::RENDERING::VULKAN
