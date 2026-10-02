#include "VulkanCompositionPrimitive.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiWorkingTargetContract.h"

#include <algorithm>
#include <cmath>

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool ValidColor(const KODI::VIDEO::GuiCompositionColorDomain& color,
                KODI::VIDEO::GuiColorPrimaries primaries) noexcept
{
  return color.model == KODI::VIDEO::GuiColorModel::RGB &&
         color.primaries == primaries && color.transfer == KODI::VIDEO::GuiColorTransfer::LINEAR &&
         color.qualification == KODI::VIDEO::GuiColorDomainQualification::QUALIFIED;
}

bool FinitePositive(const VulkanCompositionVideoPlacement::Rect& rect) noexcept
{
  return std::isfinite(rect.x) && std::isfinite(rect.y) && std::isfinite(rect.width) &&
         std::isfinite(rect.height) && rect.width > 0.0F && rect.height > 0.0F;
}
} // namespace

bool VulkanCompositionVideoPlacement::IsStructurallyValid() const noexcept
{
  return FinitePositive(source) && FinitePositive(destination) && orientationDegrees == 0 &&
         sampling == SamplingPolicy::LINEAR_CLAMP;
}

bool VulkanCompositionVideoPlacement::IsValidFor(VkExtent2D sourceExtent,
                                                 VkExtent2D outputExtent) const noexcept
{
  if (!IsStructurallyValid() || sourceExtent.width == 0 || sourceExtent.height == 0 ||
      outputExtent.width == 0 || outputExtent.height == 0)
    return false;

  const double sourceRight = static_cast<double>(source.x) + static_cast<double>(source.width);
  const double sourceBottom = static_cast<double>(source.y) + static_cast<double>(source.height);
  const double destinationRight =
      static_cast<double>(destination.x) + static_cast<double>(destination.width);
  const double destinationBottom =
      static_cast<double>(destination.y) + static_cast<double>(destination.height);
  return source.x >= 0.0F && source.y >= 0.0F && source.width > 0.0F && source.height > 0.0F &&
         sourceRight <= sourceExtent.width && sourceBottom <= sourceExtent.height &&
         destination.x >= 0.0F && destination.y >= 0.0F && destinationRight <= outputExtent.width &&
         destinationBottom <= outputExtent.height;
}

std::optional<VulkanCompositionVideoPlacement> ResolveVulkanCompositionVideoPlacement(
    VulkanCompositionVideoPlacement::Rect source,
    VulkanCompositionVideoPlacement::Rect destination,
    uint32_t orientationDegrees,
    VkExtent2D outputExtent) noexcept
{
  using Placement = VulkanCompositionVideoPlacement;
  if (!FinitePositive(source) || !FinitePositive(destination) || orientationDegrees != 0 ||
      outputExtent.width == 0 || outputExtent.height == 0)
    return std::nullopt;

  const double destinationX = static_cast<double>(destination.x);
  const double destinationY = static_cast<double>(destination.y);
  const double destinationWidth = static_cast<double>(destination.width);
  const double destinationHeight = static_cast<double>(destination.height);
  const double left = std::max(0.0, destinationX);
  const double top = std::max(0.0, destinationY);
  const double right =
      std::min(static_cast<double>(outputExtent.width), destinationX + destinationWidth);
  const double bottom =
      std::min(static_cast<double>(outputExtent.height), destinationY + destinationHeight);
  if (!(right > left && bottom > top))
    return std::nullopt;

  const double leftRatio = (left - destinationX) / destinationWidth;
  const double topRatio = (top - destinationY) / destinationHeight;
  const double rightRatio = (right - destinationX) / destinationWidth;
  const double bottomRatio = (bottom - destinationY) / destinationHeight;

  Placement resolved;
  resolved.destination = {static_cast<float>(left), static_cast<float>(top),
                          static_cast<float>(right - left), static_cast<float>(bottom - top)};
  resolved.source = {source.x + static_cast<float>(leftRatio) * source.width,
                     source.y + static_cast<float>(topRatio) * source.height,
                     static_cast<float>(rightRatio - leftRatio) * source.width,
                     static_cast<float>(bottomRatio - topRatio) * source.height};
  resolved.orientationDegrees = orientationDegrees;
  resolved.sampling = Placement::SamplingPolicy::LINEAR_CLAMP;
  return resolved.IsStructurallyValid() ? std::optional<Placement>(resolved) : std::nullopt;
}

VulkanCompositionRecordStatus RecordVulkanComposition(
    VkCommandBuffer commandBuffer,
    const VulkanGraphicsPipeline& pipeline,
    const VulkanCompositionRequest& request,
    const VulkanCompositionNativeApi& api) noexcept
{
  if (commandBuffer == VK_NULL_HANDLE)
    return VulkanCompositionRecordStatus::INVALID_REQUEST;
  if (!pipeline.IsValid() || pipeline.Layout() == VK_NULL_HANDLE)
    return VulkanCompositionRecordStatus::INVALID_PIPELINE;
  if (request.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (!request.video.IsStructurallyValid() ||
       (request.video.usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0))
    return VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT;
  if (!request.gui.IsValid() || request.gui.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      (request.gui.usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0)
    return VulkanCompositionRecordStatus::INVALID_GUI_CONTRACT;
  if (!request.output.IsValid() || request.output.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      request.output.format != VulkanGuiWorkingTargetContract::FORMAT ||
      request.output.mode != request.mode)
    return VulkanCompositionRecordStatus::INVALID_OUTPUT_CONTRACT;
  if (request.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      (!request.guiReferenceWhiteNits ||
       !ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)))
    return VulkanCompositionRecordStatus::INVALID_REQUEST;
  if (!request.descriptors.IsValid(request.compositionMode) ||
      request.descriptors.executionContext != request.output.identity.executionContext ||
      request.descriptors.guiImageView != request.gui.imageView ||
      request.descriptors.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING;
  if (request.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (request.descriptors.videoImageView != request.video.imageView ||
       request.descriptors.videoLayout != VK_IMAGE_LAYOUT_GENERAL ||
       request.descriptors.videoSampling != request.videoPlacement.sampling))
    return VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING;
  if (pipeline.ExecutionContext() != request.output.identity.executionContext ||
      (request.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       request.video.executionContext != pipeline.ExecutionContext()) ||
      request.gui.executionContext != pipeline.ExecutionContext())
    return VulkanCompositionRecordStatus::INVALID_EXECUTION_DOMAIN;
  if (request.output.extent.width == 0 || request.output.extent.height == 0 ||
      request.gui.extent.width != request.output.extent.width ||
      request.gui.extent.height != request.output.extent.height ||
      (request.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       !request.videoPlacement.IsValidFor(request.video.extent, request.output.extent)))
    return VulkanCompositionRecordStatus::INVALID_GEOMETRY;

  KODI::VIDEO::GuiColorPrimaries expectedVideoPrimaries;
  switch (request.mode)
  {
    case VulkanCompositionWorkingMode::SDR_LINEAR_BT709:
      expectedVideoPrimaries = KODI::VIDEO::GuiColorPrimaries::BT709;
      break;
    case VulkanCompositionWorkingMode::HDR_LINEAR_BT2020:
      expectedVideoPrimaries = KODI::VIDEO::GuiColorPrimaries::BT2020;
      break;
    default:
      return VulkanCompositionRecordStatus::UNSUPPORTED_WORKING_MODE;
  }
  if (request.compositionMode == VulkanCompositionMode::VIDEO_GUI &&
      (!ValidColor(request.video.color, expectedVideoPrimaries) ||
       !request.video.referenceWhiteIsSdr || !request.video.alphaOpaque))
    return VulkanCompositionRecordStatus::INCOMPATIBLE_COLOR_DOMAIN;

  if (!api.bindPipeline || !api.setViewport || !api.setScissor || !api.bindDescriptorSets ||
      !api.pushConstants || !api.draw)
    return VulkanCompositionRecordStatus::INVALID_REQUEST;

  VulkanCompositionPushConstants constants{};
  constants.videoRect[0] = request.videoPlacement.destination.x;
  constants.videoRect[1] = request.videoPlacement.destination.y;
  constants.videoRect[2] = request.videoPlacement.destination.width;
  constants.videoRect[3] = request.videoPlacement.destination.height;
  constants.sourceRect[0] = request.videoPlacement.source.x;
  constants.sourceRect[1] = request.videoPlacement.source.y;
  constants.sourceRect[2] = request.videoPlacement.source.width;
  constants.sourceRect[3] = request.videoPlacement.source.height;
  constants.videoExtent[0] = static_cast<float>(request.video.extent.width);
  constants.videoExtent[1] = static_cast<float>(request.video.extent.height);
  constants.outputExtent[0] = static_cast<float>(request.output.extent.width);
  constants.outputExtent[1] = static_cast<float>(request.output.extent.height);
  const auto matrix = request.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                          ? BT709_TO_BT2020_LINEAR
                          : std::array<float, 9>{1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F,
                                                 0.0F, 0.0F, 1.0F};
  for (size_t i = 0; i < matrix.size(); ++i)
    constants.guiToWorking[i] = matrix[i];
  constants.hdrMode = request.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  constants.guiWhiteScale = constants.hdrMode
                                ? *ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)
                                : 1.0F;
  constants.padding[0] = request.videoPlacement.orientationDegrees;
  constants.padding[1] = static_cast<uint32_t>(request.videoPlacement.sampling);

  api.bindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Pipeline());
  const VkViewport viewport{0.0F, static_cast<float>(request.output.extent.height),
                            static_cast<float>(request.output.extent.width),
                            -static_cast<float>(request.output.extent.height), 0.0F, 1.0F};
  api.setViewport(commandBuffer, 0, 1, &viewport);
  const VkRect2D scissor{{0, 0}, request.output.extent};
  api.setScissor(commandBuffer, 0, 1, &scissor);
  api.bindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.Layout(), 0, 1,
                         &request.descriptors.descriptorSet, 0, nullptr);
  api.pushConstants(commandBuffer, pipeline.Layout(),
                    VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                    sizeof(constants), &constants);
  api.draw(commandBuffer, 3, 1, 0, 0);
  return VulkanCompositionRecordStatus::SUCCESS;
}
} // namespace KODI::RENDERING::VULKAN
