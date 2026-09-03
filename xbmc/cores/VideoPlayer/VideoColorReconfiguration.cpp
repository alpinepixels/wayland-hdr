/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoColorReconfiguration.h"

#include <tuple>

namespace KODI::VIDEO
{
namespace
{
bool HasSameDolbyVisionDescription(const std::optional<DolbyVisionSourceDescription>& left,
                                   const std::optional<DolbyVisionSourceDescription>& right)
{
  if (left.has_value() != right.has_value())
    return false;
  if (!left)
    return true;

  return std::tie(left->profile, left->level, left->compatibilityId, left->baseLayerPresent,
                  left->enhancementLayerPresent, left->residualRequirement,
                  left->baseLayerCompatibility) ==
         std::tie(right->profile, right->level, right->compatibilityId, right->baseLayerPresent,
                  right->enhancementLayerPresent, right->residualRequirement,
                  right->baseLayerCompatibility);
}

bool HasSameProcessingState(const VideoProcessingColorState& left,
                            const VideoProcessingColorState& right)
{
  return std::tie(left.path, left.dolbyVisionReshape, left.toneMap, left.dynamicMetadata,
                  left.colorMap.mode, left.colorMap.toneMapMethod, left.colorMap.toneMapParameter,
                  left.colorMap.peakDetection, left.fallback.mode, left.fallback.allowedTriggers) ==
         std::tie(right.path, right.dolbyVisionReshape, right.toneMap, right.dynamicMetadata,
                  right.colorMap.mode, right.colorMap.toneMapMethod,
                  right.colorMap.toneMapParameter, right.colorMap.peakDetection,
                  right.fallback.mode, right.fallback.allowedTriggers);
}

bool HasSameOutputState(const VideoOutputColorState& left, const VideoOutputColorState& right)
{
  return std::tie(left.encoding, left.mode, left.renderTarget.minimumLuminanceNits,
                  left.renderTarget.peakLuminanceNits, left.renderTarget.luminanceSource,
                  left.outputSignal.decision, left.outputSignal.equivalence) ==
             std::tie(right.encoding, right.mode, right.renderTarget.minimumLuminanceNits,
                      right.renderTarget.peakLuminanceNits, right.renderTarget.luminanceSource,
                      right.outputSignal.decision, right.outputSignal.equivalence) &&
         HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                  right.outputSignal.staticMetadata);
}

bool HasValidGenerations(const VideoColorReconfigurationState& state)
{
  return state.processing.rendererGeneration != 0 && state.processing.displayGeneration != 0 &&
         state.processing.settingsGeneration != 0 && state.output.displayGeneration != 0 &&
         state.output.settingsGeneration != 0 &&
         state.processing.displayGeneration == state.output.displayGeneration &&
         state.processing.settingsGeneration == state.output.settingsGeneration;
}

bool IsStale(const VideoColorReconfigurationState& current,
             const VideoColorReconfigurationState& proposed)
{
  return proposed.processing.rendererGeneration < current.processing.rendererGeneration ||
         proposed.processing.displayGeneration < current.processing.displayGeneration ||
         proposed.processing.settingsGeneration < current.processing.settingsGeneration ||
         proposed.output.displayGeneration < current.output.displayGeneration ||
         proposed.output.settingsGeneration < current.output.settingsGeneration;
}

VideoColorReconfigurationPlan RejectedPlan(ColorReconfigurationClass reason,
                                           const VideoColorReconfigurationState& proposed)
{
  return {reason,
          reason,
          reason,
          reason,
          proposed.processing.rendererGeneration,
          proposed.processing.displayGeneration,
          proposed.processing.settingsGeneration};
}
} // namespace

VideoSourceLayoutKey MakeVideoSourceLayoutKey(const VideoSourceLayout& layout,
                                              VideoSourceResourceClass resourceClass,
                                              SampleDepthResourceSensitivity sampleDepthSensitivity)
{
  const uint32_t width = layout.codedWidth != 0 ? layout.codedWidth : layout.decodedWidth;
  const uint32_t height = layout.codedHeight != 0 ? layout.codedHeight : layout.decodedHeight;
  const std::optional<uint8_t> sampleDepth =
      sampleDepthSensitivity == SampleDepthResourceSensitivity::PHYSICAL_REPRESENTATION
          ? std::optional<uint8_t>{layout.sampleDepth}
          : std::nullopt;
  return {layout.kind,
          resourceClass,
          width,
          height,
          layout.pixelFormat,
          layout.planeCount,
          sampleDepth,
          layout.storageDepth,
          layout.packing.bitShift,
          layout.packing.alignment};
}

VideoFrameColorMetadataKey MakeVideoFrameColorMetadataKey(const VideoSourceColorState& source,
                                                          SourceScanMode scanMode)
{
  return {source.classification,       source.encoding,
          source.staticMetadata,       source.dynamicMetadata,
          source.dolbyVisionLuminance, source.dolbyVisionSignal, source.dolbyVisionReshape,
          source.dolbyVision,          scanMode,
          source.layout.cropLeft,      source.layout.cropTop,
          source.layout.cropRight,     source.layout.cropBottom};
}

VideoProcessingKey MakeVideoProcessingKey(const VideoColorPolicyResult& policy,
                                          const VideoColorPolicySettings& /*settings*/,
                                          RenderTargetResourceClass renderTarget)
{
  return {policy.processing, renderTarget, policy.rendererGeneration, policy.displayGeneration,
          policy.settingsGeneration};
}

VideoOutputContractKey MakeVideoOutputContractKey(const VideoColorPolicyResult& policy)
{
  const DynamicMetadataMode outputDynamicMetadata =
      policy.processing.dynamicMetadata == DynamicMetadataMode::NATIVE_OUTPUT
          ? DynamicMetadataMode::NATIVE_OUTPUT
          : DynamicMetadataMode::NONE;
  return {policy.desiredOutput, outputDynamicMetadata, policy.displayGeneration,
          policy.settingsGeneration};
}

bool HasSameVideoSourceLayoutKey(const VideoSourceLayoutKey& left,
                                 const VideoSourceLayoutKey& right)
{
  return std::tie(left.layoutKind, left.resourceClass, left.allocationWidth, left.allocationHeight,
                  left.pixelFormat, left.planeCount, left.resourceSampleDepth, left.storageDepth) ==
             std::tie(right.layoutKind, right.resourceClass, right.allocationWidth,
                      right.allocationHeight, right.pixelFormat, right.planeCount,
                      right.resourceSampleDepth, right.storageDepth) &&
         std::tie(left.bitShift, left.alignment) == std::tie(right.bitShift, right.alignment);
}

bool HasSameVideoFrameColorMetadataKey(const VideoFrameColorMetadataKey& left,
                                       const VideoFrameColorMetadataKey& right)
{
  return left.classification == right.classification &&
         HasSameSourceColorEncoding(left.encoding, right.encoding) &&
         HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata) &&
         HasSameDynamicHdrMetadata(left.dynamicMetadata, right.dynamicMetadata) &&
         HasSameDolbyVisionLuminanceState(left.dolbyVisionLuminance, right.dolbyVisionLuminance) &&
         HasSameDolbyVisionSignalMetadata(left.dolbyVisionSignal, right.dolbyVisionSignal) &&
         HasSameDolbyVisionReshapeState(left.dolbyVisionReshape, right.dolbyVisionReshape) &&
         HasSameDolbyVisionDescription(left.dolbyVision, right.dolbyVision) &&
         std::tie(left.scanMode, left.cropLeft, left.cropTop, left.cropRight, left.cropBottom) ==
             std::tie(right.scanMode, right.cropLeft, right.cropTop, right.cropRight,
                      right.cropBottom);
}

bool HasSameVideoProcessingKey(const VideoProcessingKey& left, const VideoProcessingKey& right)
{
  return HasSameProcessingState(left.state, right.state) &&
         std::tie(left.renderTarget, left.rendererGeneration, left.displayGeneration,
                  left.settingsGeneration) == std::tie(right.renderTarget, right.rendererGeneration,
                                                       right.displayGeneration,
                                                       right.settingsGeneration);
}

bool HasSameVideoOutputContractKey(const VideoOutputContractKey& left,
                                   const VideoOutputContractKey& right)
{
  return HasSameOutputState(left.state, right.state) &&
         std::tie(left.outputDynamicMetadata, left.displayGeneration, left.settingsGeneration) ==
             std::tie(right.outputDynamicMetadata, right.displayGeneration,
                      right.settingsGeneration);
}

VideoColorReconfigurationPlan ClassifyVideoColorReconfiguration(
    const VideoColorReconfigurationState& current, const VideoColorReconfigurationState& proposed)
{
  if (!HasValidGenerations(current) || !HasValidGenerations(proposed))
    return RejectedPlan(ColorReconfigurationClass::INVALID_INPUT, proposed);
  if (IsStale(current, proposed))
    return RejectedPlan(ColorReconfigurationClass::STALE_INPUT, proposed);

  VideoColorReconfigurationPlan plan;
  plan.rendererGeneration = proposed.processing.rendererGeneration;
  plan.displayGeneration = proposed.processing.displayGeneration;
  plan.settingsGeneration = proposed.processing.settingsGeneration;
  if (!HasSameVideoFrameColorMetadataKey(current.frameMetadata, proposed.frameMetadata))
    plan.frameAction = ColorReconfigurationClass::FRAME_METADATA_UPDATE;
  if (!HasSameVideoProcessingKey(current.processing, proposed.processing))
    plan.processingAction = ColorReconfigurationClass::PROCESSING_PARAMETER_UPDATE;
  if (!HasSameVideoSourceLayoutKey(current.sourceLayout, proposed.sourceLayout))
    plan.rendererAction = ColorReconfigurationClass::RENDERER_RECONFIGURE;
  else if (current.processing.renderTarget != proposed.processing.renderTarget)
    plan.rendererAction = ColorReconfigurationClass::RENDER_TARGET_REBUILD;
  if (!HasSameVideoOutputContractKey(current.output, proposed.output))
    plan.outputAction = ColorReconfigurationClass::OUTPUT_CONTRACT_CHANGE;
  return plan;
}

} // namespace KODI::VIDEO
