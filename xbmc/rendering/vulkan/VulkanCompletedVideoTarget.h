#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/GuiCompositionColorDomain.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererWork.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"
#include "rendering/GraphicsExecutionContext.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"

#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
/*! Immutable producer result exposed to a future Vulkan compositor. */
struct VulkanCompletedVideoTarget
{
  VideoPictureIdentity source;
  GraphicsExecutionContextIdentity executionContext;
  VkImage image{};
  VkImageView consumerImageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout consumerLayout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  VkImageUsageFlags usage{};
  KODI::VIDEO::GuiCompositionColorDomain color;
  bool referenceWhiteIsSdr{false};
  bool alphaOpaque{false};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  VulkanCompletionToken producerCompletion;
  KODI::VIDEO::LinearSignalEnvelopePolicyIdentity signalEnvelopePolicy;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  // Present only for a colour-qualified Bob field output. The decoded source
  // identity remains unchanged; this distinguishes its two rendered samples.
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation{};
  KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
  // Monotonic identity for this retained publication entry. It is deliberately
  // per-entry: publishing FIELD1 must not invalidate a still-retained FIELD0.
  uint64_t publicationIdentity{};
  // Qualified libplacebo render-input observation; not physical presentation.
  // nullopt means the producer had no trustworthy execution observation.
  std::optional<bool> qualifiedRpuRenderInputAttached{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return source.IsPresentationAdmissible() && executionContext.IsValid() &&
           producerCompletion.IsValid() && producerCompletion.executionContext == executionContext &&
           image != VK_NULL_HANDLE && consumerImageView != VK_NULL_HANDLE &&
           format != VK_FORMAT_UNDEFINED && extent.width != 0 && extent.height != 0 &&
           (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 &&
           consumerLayout != VK_IMAGE_LAYOUT_UNDEFINED && targetGeneration != 0 &&
           imageGeneration != 0 && color.model == KODI::VIDEO::GuiColorModel::RGB &&
           (color.primaries == KODI::VIDEO::GuiColorPrimaries::BT709 ||
            color.primaries == KODI::VIDEO::GuiColorPrimaries::BT2020) &&
           color.transfer == KODI::VIDEO::GuiColorTransfer::LINEAR &&
           color.qualification == KODI::VIDEO::GuiColorDomainQualification::QUALIFIED &&
           referenceWhiteIsSdr && alphaOpaque && signalEnvelope.IsAssociatedWith(targetGeneration) &&
           (signalEnvelopePolicy.kind ==
                KODI::VIDEO::LinearSignalEnvelopePolicyKind::UNKNOWN ||
            (signalEnvelopePolicy.IsQualified() && signalEnvelope.IsKnown())) &&
           (!workTicket || (workTicket->IsValid() && workTicket->source == source &&
                            workTicket->executionContextGeneration ==
                                executionContext.contextGeneration)) &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             (!workTicket ||
              (fieldOutputOperation->rendererExecutionGeneration ==
                   workTicket->rendererExecutionGeneration &&
               fieldOutputOperation->runtimeGeneration == workTicket->runtimeGeneration))));
  }

  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& context,
                                  const VideoPictureIdentity& currentSource,
                                  uint64_t currentTargetGeneration,
                                  uint64_t currentImageGeneration) const noexcept
  {
    return !fieldOutputOperation &&
           IsCurrentFor(context, currentSource, currentTargetGeneration, currentImageGeneration,
                        false);
  }

  [[nodiscard]] bool IsCurrentFor(
      const GraphicsExecutionContextIdentity& context,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
      uint64_t currentTargetGeneration,
      uint64_t currentImageGeneration) const noexcept
  {
    return fieldOutputOperation == operation && operation.source == source &&
           IsCurrentFor(context, operation.source, currentTargetGeneration,
                        currentImageGeneration, true);
  }

private:
  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& context,
                                  const VideoPictureIdentity& currentSource,
                                  uint64_t currentTargetGeneration,
                                  uint64_t currentImageGeneration,
                                  bool allowFieldOperation) const noexcept
  {
    return (!fieldOutputOperation || allowFieldOperation) && IsStructurallyValid() &&
           executionContext == context && source.epoch == currentSource.epoch &&
           source.sequence == currentSource.sequence &&
           source.timelineGeneration == currentSource.timelineGeneration &&
           targetGeneration == currentTargetGeneration && imageGeneration == currentImageGeneration;
  }
};

//! Pointer-free identity for one exact completed-video publication entry.
//! The Vulkan semaphore handle is intentionally omitted; the exact read lease
//! remains the only authority to consume the underlying image.
struct VulkanCompletedVideoTargetPublicationKey
{
  uint64_t publicationIdentity{};
  VideoPictureIdentity source;
  GraphicsExecutionContextIdentity executionContext;
  KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation;
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeGeneration{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  uint64_t producerCompletionValue{};
  uint64_t producerCompletionGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return publicationIdentity != 0 && source.IsPresentationAdmissible() &&
           executionContext.IsValid() && work.IsValid() && targetGeneration != 0 &&
           imageGeneration != 0 && producerCompletionValue != 0 &&
           rendererExecutionGeneration != 0 && runtimeGeneration != 0 &&
           (!workTicket || (workTicket->IsValid() && workTicket->source == source &&
                            workTicket->rendererExecutionGeneration ==
                                rendererExecutionGeneration &&
                            workTicket->runtimeGeneration == runtimeGeneration)) &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 rendererExecutionGeneration &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration));
  }
  friend bool operator==(const VulkanCompletedVideoTargetPublicationKey&,
                         const VulkanCompletedVideoTargetPublicationKey&) = default;
};

//! Immutable metadata copied from one publication. It contains no image, image-view,
//! semaphore or owner pointer and does not authorize physical image use.
struct VulkanCompletedVideoTargetSnapshot
{
  VulkanCompletedVideoTargetPublicationKey key;
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  VkImageUsageFlags usage{};
  KODI::VIDEO::GuiCompositionColorDomain color;
  bool referenceWhiteIsSdr{};
  bool alphaOpaque{};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  KODI::VIDEO::LinearSignalEnvelopePolicyIdentity signalEnvelopePolicy;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return key.IsValid() && format != VK_FORMAT_UNDEFINED && extent.width != 0 &&
           extent.height != 0 && (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 &&
           layout != VK_IMAGE_LAYOUT_UNDEFINED &&
           color.model == KODI::VIDEO::GuiColorModel::RGB &&
           (color.primaries == KODI::VIDEO::GuiColorPrimaries::BT709 ||
            color.primaries == KODI::VIDEO::GuiColorPrimaries::BT2020) &&
           color.transfer == KODI::VIDEO::GuiColorTransfer::LINEAR &&
           color.qualification == KODI::VIDEO::GuiColorDomainQualification::QUALIFIED &&
           referenceWhiteIsSdr && alphaOpaque &&
           signalEnvelope.IsAssociatedWith(key.targetGeneration) &&
           (signalEnvelopePolicy.kind ==
                KODI::VIDEO::LinearSignalEnvelopePolicyKind::UNKNOWN ||
            (signalEnvelopePolicy.IsQualified() && signalEnvelope.IsKnown()));
  }
  [[nodiscard]] bool IsCurrentFor(const GraphicsExecutionContextIdentity& context,
                                  const VideoPictureIdentity& currentSource,
                                  uint64_t currentTargetGeneration,
                                  uint64_t currentImageGeneration) const noexcept
  {
    return !key.fieldOutputOperation && IsStructurallyValid() && key.executionContext == context &&
           key.source == currentSource && key.targetGeneration == currentTargetGeneration &&
           key.imageGeneration == currentImageGeneration;
  }
  [[nodiscard]] bool IsCurrentFor(
      const GraphicsExecutionContextIdentity& context,
      const KODI::VIDEO::VideoFieldOutputOperationIdentity& operation,
      uint64_t currentTargetGeneration,
      uint64_t currentImageGeneration) const noexcept
  {
    return key.fieldOutputOperation == operation && operation.source == key.source &&
           IsStructurallyValid() && key.executionContext == context &&
           key.targetGeneration == currentTargetGeneration &&
           key.imageGeneration == currentImageGeneration;
  }

  //! Match the current frame identity without allowing source-only consumers to select a Bob
  //! field implicitly. Runtime handoff gates use this overload for both progressive and field
  //! outputs so the selected operation is checked at the same boundary as source identity.
  [[nodiscard]] bool IsCurrentFor(
      const GraphicsExecutionContextIdentity& context,
      const VideoPictureIdentity& currentSource,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& operation,
      uint64_t currentTargetGeneration,
      uint64_t currentImageGeneration) const noexcept
  {
    if (!operation)
      return IsCurrentFor(context, currentSource, currentTargetGeneration,
                          currentImageGeneration);
    return operation->source == currentSource &&
           IsCurrentFor(context, *operation, currentTargetGeneration, currentImageGeneration);
  }
};

[[nodiscard]] inline VulkanCompletedVideoTargetSnapshot MakeVulkanCompletedVideoTargetSnapshot(
    const VulkanCompletedVideoTarget& target,
    uint64_t runtimeGeneration,
    uint64_t rendererExecutionGeneration = 0) noexcept
{
  const auto rendererGeneration = rendererExecutionGeneration != 0
                                     ? rendererExecutionGeneration
                                     : target.workTicket
                                           ? target.workTicket->rendererExecutionGeneration
                                           : target.fieldOutputOperation
                                                 ? target.fieldOutputOperation
                                                       ->rendererExecutionGeneration
                                                 : 0;
  const auto runtime = runtimeGeneration != 0
                           ? runtimeGeneration
                           : target.workTicket
                                 ? target.workTicket->runtimeGeneration
                                 : target.fieldOutputOperation
                                       ? target.fieldOutputOperation->runtimeGeneration
                                       : 0;
  VulkanCompletedVideoTargetSnapshot snapshot;
  snapshot.key = {target.publicationIdentity,
                  target.source,
                  target.executionContext,
                  target.work,
                  target.workTicket,
                  target.fieldOutputOperation,
                  rendererGeneration,
                  runtime,
                  target.targetGeneration,
                  target.imageGeneration,
                  target.producerCompletion.timelineValue,
                  target.producerCompletion.presentationGeneration};
  snapshot.format = target.format;
  snapshot.extent = target.extent;
  snapshot.layout = target.consumerLayout;
  snapshot.usage = target.usage;
  snapshot.color = target.color;
  snapshot.referenceWhiteIsSdr = target.referenceWhiteIsSdr;
  snapshot.alphaOpaque = target.alphaOpaque;
  snapshot.signalEnvelope = target.signalEnvelope;
  snapshot.signalEnvelopePolicy = target.signalEnvelopePolicy;
  return snapshot;
}

/*! Narrow consumer-facing view; ownership and libplacebo-private state stay hidden. */
struct VulkanCompletedVideoTargetView
{
  VkImage image{};
  VkImageView imageView{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent2D extent{};
  VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
  GraphicsExecutionContextIdentity executionContext;
  VideoPictureIdentity source;
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  VkImageUsageFlags usage{};
  KODI::VIDEO::GuiCompositionColorDomain color;
  bool referenceWhiteIsSdr{false};
  bool alphaOpaque{false};
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  KODI::VIDEO::LinearSignalEnvelopePolicyIdentity signalEnvelopePolicy;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket{};
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOutputOperation{};
  uint64_t publicationIdentity{};
  // Qualified libplacebo render-input observation; not physical presentation.
  // nullopt means the producer had no trustworthy execution observation.
  std::optional<bool> qualifiedRpuRenderInputAttached{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return executionContext.IsValid() && image != VK_NULL_HANDLE && imageView != VK_NULL_HANDLE &&
           format != VK_FORMAT_UNDEFINED && extent.width != 0 && extent.height != 0 &&
           (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 &&
           layout != VK_IMAGE_LAYOUT_UNDEFINED && source.IsPresentationAdmissible() &&
           targetGeneration != 0 && imageGeneration != 0 &&
           color.model == KODI::VIDEO::GuiColorModel::RGB &&
           (color.primaries == KODI::VIDEO::GuiColorPrimaries::BT709 ||
            color.primaries == KODI::VIDEO::GuiColorPrimaries::BT2020) &&
           color.transfer == KODI::VIDEO::GuiColorTransfer::LINEAR &&
           color.qualification == KODI::VIDEO::GuiColorDomainQualification::QUALIFIED &&
           referenceWhiteIsSdr && alphaOpaque && signalEnvelope.IsAssociatedWith(targetGeneration) &&
           (signalEnvelopePolicy.kind ==
                KODI::VIDEO::LinearSignalEnvelopePolicyKind::UNKNOWN ||
            (signalEnvelopePolicy.IsQualified() && signalEnvelope.IsKnown())) &&
           (!workTicket || (workTicket->IsValid() && workTicket->source == source &&
                            workTicket->executionContextGeneration ==
                                executionContext.contextGeneration)) &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             (!workTicket ||
              (fieldOutputOperation->rendererExecutionGeneration ==
                   workTicket->rendererExecutionGeneration &&
               fieldOutputOperation->runtimeGeneration == workTicket->runtimeGeneration))));
  }
};

[[nodiscard]] inline VulkanCompletedVideoTargetView MakeVulkanCompletedVideoTargetView(
    const VulkanCompletedVideoTarget& target) noexcept
{
  return {target.image, target.consumerImageView, target.format, target.extent,
          target.consumerLayout, target.executionContext, target.source, target.targetGeneration,
          target.imageGeneration, target.usage, target.color, target.referenceWhiteIsSdr,
          target.alphaOpaque, target.signalEnvelope, target.signalEnvelopePolicy,
          target.workTicket, target.fieldOutputOperation, target.publicationIdentity,
          target.qualifiedRpuRenderInputAttached};
}
} // namespace KODI::RENDERING::VULKAN
