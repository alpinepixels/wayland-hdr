#include "VulkanCompositionPrimitive.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiLegacyAppearance.h"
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
  if (!FinitePositive(source) || !FinitePositive(destination) ||
      (orientationDegrees != 0 && orientationDegrees != 90 && orientationDegrees != 180 &&
       orientationDegrees != 270) || sampling != SamplingPolicy::LINEAR_CLAMP)
    return false;
  if (!canonicalGeometry)
    return false;
  const auto& geometry = *canonicalGeometry;
  if (!geometry.visible || !geometry.frameIdentity.IsPresentationAdmissible() ||
      !geometry.semanticIdentity.IsValid() || !geometry.targetIdentity.IsValid() ||
      !geometry.targetGeneration.IsValid() || !geometry.compositionResourceExtent.IsValid() ||
      !geometry.compositionResourceIdentity.IsValid() ||
      !geometry.targetExtent.IsValid() ||
      geometry.warp != KODI::VIDEO::VideoSpatialWarp::LINEAR)
    return false;
  const double expectedDegrees = geometry.rotation == KODI::VIDEO::VideoQuarterTurn::DEG_0 ? 0
                                 : geometry.rotation == KODI::VIDEO::VideoQuarterTurn::DEG_90 ? 90
                                 : geometry.rotation == KODI::VIDEO::VideoQuarterTurn::DEG_180 ? 180
                                                                                             : 270;
  return orientationDegrees == expectedDegrees &&
         source == Rect{static_cast<float>(geometry.sample.x1),
                        static_cast<float>(geometry.sample.y1),
                        static_cast<float>(geometry.sample.x2 - geometry.sample.x1),
                        static_cast<float>(geometry.sample.y2 - geometry.sample.y1)} &&
         destination == Rect{static_cast<float>(geometry.destination.x1),
                             static_cast<float>(geometry.destination.y1),
                             static_cast<float>(geometry.destination.x2 - geometry.destination.x1),
                             static_cast<float>(geometry.destination.y2 - geometry.destination.y1)};
}

std::optional<VulkanCompositionVideoPlacement> MakeVulkanCompositionVideoPlacement(
    const KODI::VIDEO::ResolvedPresentationGeometry& geometry,
    VkExtent2D outputExtent) noexcept
{
  using KODI::VIDEO::VideoQuarterTurn;
  if (!geometry.visible || geometry.warp != KODI::VIDEO::VideoSpatialWarp::LINEAR ||
      !geometry.targetExtent.IsValid() || outputExtent.width != geometry.targetExtent.width ||
      outputExtent.height != geometry.targetExtent.height)
    return std::nullopt;
  const uint32_t degrees = geometry.rotation == VideoQuarterTurn::DEG_0   ? 0
                           : geometry.rotation == VideoQuarterTurn::DEG_90 ? 90
                           : geometry.rotation == VideoQuarterTurn::DEG_180 ? 180
                           : geometry.rotation == VideoQuarterTurn::DEG_270 ? 270
                                                                            : UINT32_MAX;
  if (degrees == UINT32_MAX)
    return std::nullopt;
  VulkanCompositionVideoPlacement placement;
  placement.source = {static_cast<float>(geometry.sample.x1),
                      static_cast<float>(geometry.sample.y1),
                      static_cast<float>(geometry.sample.x2 - geometry.sample.x1),
                      static_cast<float>(geometry.sample.y2 - geometry.sample.y1)};
  placement.destination = {static_cast<float>(geometry.destination.x1),
                           static_cast<float>(geometry.destination.y1),
                           static_cast<float>(geometry.destination.x2 - geometry.destination.x1),
                           static_cast<float>(geometry.destination.y2 - geometry.destination.y1)};
  placement.orientationDegrees = degrees;
  placement.sampling = VulkanCompositionVideoPlacement::SamplingPolicy::LINEAR_CLAMP;
  placement.canonicalGeometry = geometry;
  return placement.IsValidFor(
             {geometry.compositionResourceExtent.width, geometry.compositionResourceExtent.height},
             outputExtent)
             ? std::optional<VulkanCompositionVideoPlacement>(std::move(placement))
             : std::nullopt;
}

bool VulkanCompositionVideoPlacement::IsValidFor(VkExtent2D sourceExtent,
                                                 VkExtent2D outputExtent) const noexcept
{
  if (!IsStructurallyValid() || sourceExtent.width == 0 || sourceExtent.height == 0 ||
      outputExtent.width == 0 || outputExtent.height == 0)
    return false;
  if (canonicalGeometry &&
      (canonicalGeometry->compositionResourceExtent.width != sourceExtent.width ||
       canonicalGeometry->compositionResourceExtent.height != sourceExtent.height ||
       canonicalGeometry->targetExtent.width != outputExtent.width ||
       canonicalGeometry->targetExtent.height != outputExtent.height))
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
  if (IsVideoCompositionMode(request.compositionMode) &&
      (!request.videoPlacement.canonicalGeometry ||
       request.videoPlacement.canonicalGeometry->frameIdentity != request.video.source ||
       request.videoPlacement.canonicalGeometry->compositionResourceIdentity.targetGeneration !=
           request.video.targetGeneration ||
       request.videoPlacement.canonicalGeometry->compositionResourceIdentity.imageGeneration !=
           request.video.imageGeneration ||
       request.videoPlacement.canonicalGeometry->compositionResourceExtent.width !=
           request.video.extent.width ||
       request.videoPlacement.canonicalGeometry->compositionResourceExtent.height !=
           request.video.extent.height ||
       !request.video.IsStructurallyValid() ||
       (request.video.usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0))
    return VulkanCompositionRecordStatus::INVALID_VIDEO_CONTRACT;
  if (HasGuiCompositionInput(request.compositionMode) &&
      (!request.gui.IsValid() || request.gui.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
       (request.gui.usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0))
    return VulkanCompositionRecordStatus::INVALID_GUI_CONTRACT;
  if (!request.output.IsValid() || request.output.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
      request.output.format != VulkanGuiWorkingTargetContract::FORMAT ||
      request.output.mode != request.mode)
    return VulkanCompositionRecordStatus::INVALID_OUTPUT_CONTRACT;
  if (HasGuiCompositionInput(request.compositionMode) &&
      request.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
      (!request.guiReferenceWhiteNits ||
       !ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)))
    return VulkanCompositionRecordStatus::INVALID_REQUEST;
  if (!request.descriptors.IsValid(request.compositionMode) ||
      request.descriptors.executionContext != request.output.identity.executionContext ||
      (HasGuiCompositionInput(request.compositionMode) &&
       (request.descriptors.guiImageView != request.gui.imageView ||
        request.descriptors.guiLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) ||
      (IsVideoCompositionMode(request.compositionMode) &&
       (request.descriptors.videoImageView != request.video.imageView ||
        request.descriptors.videoLayout != VK_IMAGE_LAYOUT_GENERAL ||
        request.descriptors.videoSampling != request.videoPlacement.sampling)))
    return VulkanCompositionRecordStatus::INVALID_DESCRIPTOR_BINDING;
  if (pipeline.ExecutionContext() != request.output.identity.executionContext ||
      (IsVideoCompositionMode(request.compositionMode) &&
       request.video.executionContext != pipeline.ExecutionContext()) ||
      (HasGuiCompositionInput(request.compositionMode) &&
       request.gui.executionContext != pipeline.ExecutionContext()))
    return VulkanCompositionRecordStatus::INVALID_EXECUTION_DOMAIN;
  if (request.output.extent.width == 0 || request.output.extent.height == 0 ||
      (HasGuiCompositionInput(request.compositionMode) &&
       (request.gui.extent.width != request.output.extent.width ||
        request.gui.extent.height != request.output.extent.height)) ||
      (IsVideoCompositionMode(request.compositionMode) &&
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
  if (IsVideoCompositionMode(request.compositionMode) &&
      (!ValidColor(request.video.color, expectedVideoPrimaries) ||
       !request.video.referenceWhiteIsSdr || !request.video.alphaOpaque))
    return VulkanCompositionRecordStatus::INCOMPATIBLE_COLOR_DOMAIN;

  if (!api.bindPipeline || !api.setViewport || !api.setScissor || !api.bindDescriptorSets ||
      !api.pushConstants || !api.draw)
    return VulkanCompositionRecordStatus::INVALID_REQUEST;

  const bool legacyAppearance = ResolveVulkanGuiLegacyAppearanceActivation(
      GetVulkanGuiLegacyAppearance(), HasGuiCompositionInput(request.compositionMode),
      request.linearFp16Output);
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
  constants.hdrMode = MakeVulkanGuiCompositionFlags(
      request.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, legacyAppearance);
  constants.guiWhiteScale =
      (constants.hdrMode & VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020) != 0 &&
              HasGuiCompositionInput(request.compositionMode)
          ? *ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)
          : 1.0F;
  constants.padding[0] = request.videoPlacement.orientationDegrees;
  constants.padding[1] = static_cast<uint32_t>(request.videoPlacement.sampling);
  if (legacyAppearance)
  {
    constants.bt1886A = VULKAN_GUI_LEGACY_BT1886_A;
    constants.bt1886B = VULKAN_GUI_LEGACY_BT1886_B;
    LogVulkanGuiLegacyAppearanceActivation(
        VulkanGuiLegacyAppearanceRoute::SPLIT_COMPOSITION);
  }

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
