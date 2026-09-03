/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoColorPolicy.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

enum class ColorReconfigurationClass
{
  NONE,
  FRAME_METADATA_UPDATE,
  PROCESSING_PARAMETER_UPDATE,
  RENDER_TARGET_REBUILD,
  RENDERER_RECONFIGURE,
  OUTPUT_CONTRACT_CHANGE,
  DECODER_REOPEN,
  STALE_INPUT,
  INVALID_INPUT,
};

enum class VideoSourceResourceClass
{
  UNKNOWN,
  SOFTWARE_PLANES,
  HARDWARE_PLANES,
  PLATFORM_OPAQUE,
};

enum class SampleDepthResourceSensitivity
{
  IGNORED,
  PHYSICAL_REPRESENTATION,
};

enum class RenderTargetResourceClass
{
  DEFAULT,
  HIGH_PRECISION,
};

struct VideoSourceLayoutKey
{
  VideoSourceLayoutKind layoutKind{VideoSourceLayoutKind::UNKNOWN};
  VideoSourceResourceClass resourceClass{VideoSourceResourceClass::UNKNOWN};
  uint32_t allocationWidth{0};
  uint32_t allocationHeight{0};
  AVPixelFormat pixelFormat{AV_PIX_FMT_NONE};
  uint8_t planeCount{0};
  std::optional<uint8_t> resourceSampleDepth;
  uint8_t storageDepth{0};
  uint8_t bitShift{0};
  VideoSamplePacking alignment{VideoSamplePacking::UNKNOWN};
};

struct VideoFrameColorMetadataKey
{
  VideoSourceClassification classification{VideoSourceClassification::UNKNOWN};
  VideoSourceColorEncoding encoding;
  VideoStaticHdrMetadata staticMetadata;
  VideoDynamicHdrMetadata dynamicMetadata;
  DolbyVisionLuminanceState dolbyVisionLuminance;
  DolbyVisionSignalMetadata dolbyVisionSignal;
  DolbyVisionReshapeState dolbyVisionReshape;
  std::optional<DolbyVisionSourceDescription> dolbyVision;
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  uint32_t cropLeft{0};
  uint32_t cropTop{0};
  uint32_t cropRight{0};
  uint32_t cropBottom{0};
};

struct VideoProcessingKey
{
  VideoProcessingColorState state;
  RenderTargetResourceClass renderTarget{RenderTargetResourceClass::DEFAULT};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

struct VideoOutputContractKey
{
  VideoOutputColorState state;
  DynamicMetadataMode outputDynamicMetadata{DynamicMetadataMode::NONE};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

struct VideoColorReconfigurationState
{
  VideoSourceLayoutKey sourceLayout;
  VideoFrameColorMetadataKey frameMetadata;
  VideoProcessingKey processing;
  VideoOutputContractKey output;
};

struct VideoColorReconfigurationPlan
{
  ColorReconfigurationClass frameAction{ColorReconfigurationClass::NONE};
  ColorReconfigurationClass processingAction{ColorReconfigurationClass::NONE};
  ColorReconfigurationClass rendererAction{ColorReconfigurationClass::NONE};
  ColorReconfigurationClass outputAction{ColorReconfigurationClass::NONE};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

[[nodiscard]] VideoSourceLayoutKey MakeVideoSourceLayoutKey(
    const VideoSourceLayout& layout,
    VideoSourceResourceClass resourceClass,
    SampleDepthResourceSensitivity sampleDepthSensitivity =
        SampleDepthResourceSensitivity::IGNORED);

[[nodiscard]] VideoFrameColorMetadataKey MakeVideoFrameColorMetadataKey(
    const VideoSourceColorState& source, SourceScanMode scanMode);

[[nodiscard]] VideoProcessingKey MakeVideoProcessingKey(
    const VideoColorPolicyResult& policy,
    const VideoColorPolicySettings& settings,
    RenderTargetResourceClass renderTarget = RenderTargetResourceClass::DEFAULT);

[[nodiscard]] VideoOutputContractKey MakeVideoOutputContractKey(
    const VideoColorPolicyResult& policy);

[[nodiscard]] bool HasSameVideoSourceLayoutKey(const VideoSourceLayoutKey& left,
                                               const VideoSourceLayoutKey& right);
[[nodiscard]] bool HasSameVideoFrameColorMetadataKey(const VideoFrameColorMetadataKey& left,
                                                     const VideoFrameColorMetadataKey& right);
[[nodiscard]] bool HasSameVideoProcessingKey(const VideoProcessingKey& left,
                                             const VideoProcessingKey& right);
[[nodiscard]] bool HasSameVideoOutputContractKey(const VideoOutputContractKey& left,
                                                 const VideoOutputContractKey& right);

[[nodiscard]] VideoColorReconfigurationPlan ClassifyVideoColorReconfiguration(
    const VideoColorReconfigurationState& current, const VideoColorReconfigurationState& proposed);

} // namespace KODI::VIDEO
