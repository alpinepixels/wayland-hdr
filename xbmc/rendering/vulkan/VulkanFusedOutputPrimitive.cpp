#include "VulkanFusedOutputPrimitive.h"

#include "VulkanCompositionColor.h"
#include "VulkanGuiLegacyAppearance.h"
#include "VulkanOutputNumericalPolicy.h"

#include <array>
#include <cmath>

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool ValidGuiColor(const KODI::VIDEO::GuiCompositionColorDomain& color,
                   VulkanCompositionWorkingMode mode) noexcept
{
  using namespace KODI::VIDEO;
  return color.model == GuiColorModel::RGB &&
         color.primaries == GuiColorPrimaries::BT709 &&
         color.transfer == GuiColorTransfer::LINEAR &&
         color.qualification == GuiColorDomainQualification::QUALIFIED &&
         (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
          mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
}
}

VulkanFusedOutputRecordStatus RecordVulkanFusedOutput(
    VkCommandBuffer commandBuffer,
    const VulkanFusedOutputPipelineResult& pipeline,
    VulkanFusedOutputEncoding encoding,
    const VulkanFusedOutputRecordRequest& request,
    const VulkanFusedOutputNativeApi& api) noexcept
{
  if (commandBuffer == VK_NULL_HANDLE || !request.output.IsValid())
    return VulkanFusedOutputRecordStatus::INVALID_REQUEST;
  if (!request.output.executionContext.IsValid())
    return VulkanFusedOutputRecordStatus::INVALID_EXECUTION_DOMAIN;
  if (!pipeline.pipeline || !pipeline.pipeline->IsValid() ||
      pipeline.pipeline->ColorFormat() != request.output.format ||
      pipeline.descriptorLayout == VK_NULL_HANDLE ||
      pipeline.compositionMode != request.compositionMode || pipeline.encoding != encoding)
    return VulkanFusedOutputRecordStatus::INVALID_PIPELINE;
  if (pipeline.pipeline->ExecutionContext() != request.output.executionContext)
    return VulkanFusedOutputRecordStatus::INVALID_EXECUTION_DOMAIN;
  if (request.compositionMode != VulkanCompositionMode::GUI_ONLY &&
      request.compositionMode != VulkanCompositionMode::VIDEO_ONLY &&
      request.compositionMode != VulkanCompositionMode::VIDEO_GUI)
    return VulkanFusedOutputRecordStatus::INVALID_REQUEST;
  if (!request.descriptors.IsValid(request.compositionMode))
    return VulkanFusedOutputRecordStatus::INVALID_DESCRIPTOR_BINDING;
  const auto& transform = request.transform;
  if (!transform.IsValid() || !transform.logicalComposition ||
      transform.logicalComposition->executionContext != request.output.executionContext ||
      transform.logicalComposition->extent.width != request.output.extent.width ||
      transform.logicalComposition->extent.height != request.output.extent.height ||
      transform.logicalComposition->workingMode != request.workingMode ||
      transform.outputWidth != request.output.extent.width ||
      transform.outputHeight != request.output.extent.height)
    return VulkanFusedOutputRecordStatus::INVALID_OUTPUT_CONTRACT;
  if (transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR &&
      transform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
    return VulkanFusedOutputRecordStatus::UNSUPPORTED_OUTPUT_ENCODING;
  const bool expectedPq = transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
  const bool linear = transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR;
  const bool linearHdr = expectedPq && transform.IsLinearHdr();
  const auto expectedEncoding = linearHdr ? VulkanFusedOutputEncoding::HDR_LINEAR
      : expectedPq ? VulkanFusedOutputEncoding::PQ_ST2084
      : linear ? VulkanFusedOutputEncoding::SDR_LINEAR
               : VulkanFusedOutputEncoding::SDR_BT1886;
  if (encoding != expectedEncoding ||
      (linearHdr ? !transform.MatchesHdrOutputFormat(request.output.format)
       : expectedPq ? (request.output.format != VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                       request.output.format != VK_FORMAT_A2R10G10B10_UNORM_PACK32)
                    : !transform.MatchesSdrOutputFormat(request.output.format)))
    return VulkanFusedOutputRecordStatus::UNSUPPORTED_OUTPUT_ENCODING;

  const bool hasVideo = IsVideoCompositionMode(request.compositionMode);
  const bool hasGui = HasGuiCompositionInput(request.compositionMode);
  const bool legacyAppearance = ResolveVulkanGuiLegacyAppearanceActivation(
      GetVulkanGuiLegacyAppearance(), hasGui, linear || linearHdr);
  if (hasVideo && (!request.video.IsStructurallyValid() ||
                   request.video.executionContext != request.output.executionContext ||
                   request.video.layout != VK_IMAGE_LAYOUT_GENERAL ||
                   !request.video.referenceWhiteIsSdr || !request.video.alphaOpaque ||
                   request.descriptors.videoImageView != request.video.imageView ||
                   request.descriptors.videoLayout != request.video.layout))
    return VulkanFusedOutputRecordStatus::INVALID_VIDEO_CONTRACT;
  if (hasGui && (!request.gui.IsValid() ||
                 request.gui.executionContext != request.output.executionContext ||
                 request.gui.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                 !request.gui.referenceWhiteIsSdr || !request.gui.premultipliedAlpha ||
                 request.descriptors.guiImageView != request.gui.imageView ||
                 request.descriptors.guiLayout != request.gui.layout ||
                 !ValidGuiColor(request.gui.color, request.workingMode)))
    return VulkanFusedOutputRecordStatus::INVALID_GUI_CONTRACT;
  if (hasVideo &&
      (!request.videoPlacement.IsValidFor(request.video.extent, request.output.extent) ||
       request.video.color.primaries !=
           (request.workingMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709
                ? KODI::VIDEO::GuiColorPrimaries::BT709
                : KODI::VIDEO::GuiColorPrimaries::BT2020)))
    return VulkanFusedOutputRecordStatus::INVALID_GEOMETRY;
  if (request.workingMode != VulkanCompositionWorkingMode::SDR_LINEAR_BT709 &&
      request.workingMode != VulkanCompositionWorkingMode::HDR_LINEAR_BT2020)
    return VulkanFusedOutputRecordStatus::UNSUPPORTED_WORKING_MODE;
  if (request.workingMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 && hasGui &&
      (!request.guiReferenceWhiteNits ||
       !ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)))
    return VulkanFusedOutputRecordStatus::INCOMPATIBLE_COLOR_DOMAIN;

  const auto bt1886 = (expectedPq || linear) ? std::optional<VulkanSdrBt1886Parameters>{}
                                               : ResolveVulkanSdrBt1886Parameters(transform);
  if (!expectedPq && !linear && !bt1886)
    return VulkanFusedOutputRecordStatus::UNSUPPORTED_OUTPUT_ENCODING;
  if (!api.beginRendering || !api.endRendering || !api.bindPipeline || !api.setViewport ||
      !api.setScissor || !api.bindDescriptorSets || !api.pushConstants || !api.draw)
    return VulkanFusedOutputRecordStatus::INVALID_REQUEST;

  VulkanFusedOutputPushConstants constants{};
  constants.videoRect[0] = request.videoPlacement.destination.x;
  constants.videoRect[1] = request.videoPlacement.destination.y;
  constants.videoRect[2] = request.videoPlacement.destination.width;
  constants.videoRect[3] = request.videoPlacement.destination.height;
  constants.sourceRect[0] = request.videoPlacement.source.x;
  constants.sourceRect[1] = request.videoPlacement.source.y;
  constants.sourceRect[2] = request.videoPlacement.source.width;
  constants.sourceRect[3] = request.videoPlacement.source.height;
  constexpr std::array<float, 9> identity{1.0F, 0.0F, 0.0F, 0.0F, 1.0F,
                                          0.0F, 0.0F, 0.0F, 1.0F};
  const auto& matrix = request.workingMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                           ? BT709_TO_BT2020_LINEAR
                           : identity;
  for (std::size_t index = 0; index < matrix.size(); ++index)
    constants.guiToWorking[index] = matrix[index];
  constants.hdrMode = MakeVulkanGuiCompositionFlags(
      request.workingMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, legacyAppearance);
  constants.guiWhiteScale =
      (constants.hdrMode & VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020) != 0 && hasGui
          ? *ResolveGuiHdrWhiteScale(*request.guiReferenceWhiteNits)
          : 1.0F;
  constants.rotationDegrees = request.videoPlacement.orientationDegrees;
  constants.limitedRange = transform.range == KODI::VIDEO::OutputColorRange::LIMITED;
  constants.outputWidth = request.output.extent.width;
  constants.outputHeight = request.output.extent.height;
  if (expectedPq)
  {
    const auto pq = GetVulkanPqOetfConstants();
    constants.nitsPerWorkingUnit = pq.nitsPerWorkingUnit;
    constants.maximumNits = pq.maximumNits;
    constants.m1 = pq.m1;
    constants.m2 = pq.m2;
    constants.c1 = pq.c1;
    constants.c2 = pq.c2;
    constants.c3 = pq.c3;
  }
  else if (bt1886)
  {
    constants.bt1886A = bt1886->a;
    constants.bt1886B = bt1886->b;
  }
  if (legacyAppearance)
  {
    constants.bt1886A = VULKAN_GUI_LEGACY_BT1886_A;
    constants.bt1886B = VULKAN_GUI_LEGACY_BT1886_B;
    LogVulkanGuiLegacyAppearanceActivation(VulkanGuiLegacyAppearanceRoute::FUSED_OUTPUT);
  }

  const auto& output = request.output;
  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = output.imageView;
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = output.extent;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  api.beginRendering(commandBuffer, &rendering);
  api.bindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.pipeline->Pipeline());
  const VkViewport viewport{0.0F, static_cast<float>(output.extent.height),
                            static_cast<float>(output.extent.width),
                            -static_cast<float>(output.extent.height), 0.0F, 1.0F};
  api.setViewport(commandBuffer, 0, 1, &viewport);
  const VkRect2D scissor{{0, 0}, output.extent};
  api.setScissor(commandBuffer, 0, 1, &scissor);
  api.bindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                         pipeline.pipeline->Layout(), 0, 1,
                         &request.descriptors.descriptorSet, 0, nullptr);
  api.pushConstants(commandBuffer, pipeline.pipeline->Layout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                    0, sizeof(constants), &constants);
  api.draw(commandBuffer, 3, 1, 0, 0);
  api.endRendering(commandBuffer);
  return VulkanFusedOutputRecordStatus::SUCCESS;
}
} // namespace KODI::RENDERING::VULKAN
