#pragma once

#include "VulkanCompletedVideoTarget.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
// Resolve shared output-preparation T facts from one exact completed Vulkan
// video target. The returned encoding/range describe the qualified output
// route; format/extent/context describe the actual linear working target.
[[nodiscard]] inline std::optional<KODI::VIDEO::VideoRenderTargetPreparationProducerFacts>
ResolveVulkanVideoRenderTargetPreparationFacts(
    const VulkanCompletedVideoTarget* target,
    const ::VideoPictureIdentity& source,
    const GraphicsExecutionContextIdentity& executionContext,
    KODI::VIDEO::OutputEncoding encoding,
    std::optional<KODI::VIDEO::OutputColorRange> range) noexcept
{
  using namespace KODI::VIDEO;

  if (!target || !target->IsStructurallyValid() || !source.IsPresentationAdmissible() ||
      !executionContext.IsValid() || !range ||
      (*range != OutputColorRange::FULL && *range != OutputColorRange::LIMITED) ||
      target->source.epoch != source.epoch || target->source.sequence != source.sequence ||
      target->source.timelineGeneration != source.timelineGeneration ||
      target->executionContext != executionContext ||
      target->format != VK_FORMAT_R16G16B16A16_SFLOAT ||
      target->color.model != GuiColorModel::RGB ||
      target->color.transfer != GuiColorTransfer::LINEAR ||
      target->color.qualification != GuiColorDomainQualification::QUALIFIED ||
      !target->referenceWhiteIsSdr || !target->alphaOpaque)
    return std::nullopt;

  switch (encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (target->color.primaries != GuiColorPrimaries::BT709)
        return std::nullopt;
      break;
    case OutputEncoding::PQ_BT2020:
      if (target->color.primaries != GuiColorPrimaries::BT2020)
        return std::nullopt;
      break;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return std::nullopt;
  }

  VideoRenderTargetPreparationProducerFacts facts;
  facts.availability = OutputPreparationAvailability::AVAILABLE;
  facts.executionContextGeneration = target->executionContext.contextGeneration;
  facts.encoding = encoding;
  facts.range = *range;
  facts.allocationWidth = target->extent.width;
  facts.allocationHeight = target->extent.height;
  facts.format = VideoRenderTargetFormat::RGBA16_FLOAT;
  facts.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  return facts.IsValid() ? std::optional{facts} : std::nullopt;
}

[[nodiscard]] inline std::optional<KODI::VIDEO::VideoRenderTargetPreparationProducerFacts>
ResolveVulkanVideoRenderTargetPreparationFacts(
    const VulkanCompletedVideoTargetSnapshot& target,
    const ::VideoPictureIdentity& source,
    const GraphicsExecutionContextIdentity& executionContext,
    KODI::VIDEO::OutputEncoding encoding,
    std::optional<KODI::VIDEO::OutputColorRange> range) noexcept
{
  using namespace KODI::VIDEO;
  if (!target.IsStructurallyValid() || !source.IsPresentationAdmissible() ||
      !executionContext.IsValid() || !range ||
      (*range != OutputColorRange::FULL && *range != OutputColorRange::LIMITED) ||
      target.key.source != source || target.key.executionContext != executionContext ||
      target.format != VK_FORMAT_R16G16B16A16_SFLOAT ||
      target.color.model != GuiColorModel::RGB ||
      target.color.transfer != GuiColorTransfer::LINEAR ||
      target.color.qualification != GuiColorDomainQualification::QUALIFIED ||
      !target.referenceWhiteIsSdr || !target.alphaOpaque)
    return std::nullopt;

  switch (encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (target.color.primaries != GuiColorPrimaries::BT709)
        return std::nullopt;
      break;
    case OutputEncoding::PQ_BT2020:
      if (target.color.primaries != GuiColorPrimaries::BT2020)
        return std::nullopt;
      break;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return std::nullopt;
  }

  VideoRenderTargetPreparationProducerFacts facts;
  facts.availability = OutputPreparationAvailability::AVAILABLE;
  facts.executionContextGeneration = target.key.executionContext.contextGeneration;
  facts.encoding = encoding;
  facts.range = *range;
  facts.allocationWidth = target.extent.width;
  facts.allocationHeight = target.extent.height;
  facts.format = VideoRenderTargetFormat::RGBA16_FLOAT;
  facts.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
  return facts.IsValid() ? std::optional{facts} : std::nullopt;
}
} // namespace KODI::RENDERING::VULKAN
