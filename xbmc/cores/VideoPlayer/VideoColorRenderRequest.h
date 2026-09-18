/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoRenderers/RenderFrameHandle.h"

#include <array>
#include <cstdint>

namespace KODI::VIDEO
{

struct VideoVisibleCrop
{
  unsigned int left{0};
  unsigned int top{0};
  unsigned int right{0};
  unsigned int bottom{0};
};

struct VideoColorImportedPlane
{
  uint8_t componentCount{0};
  uint8_t widthShift{0};
  uint8_t heightShift{0};
};

struct VideoColorImportedLayout
{
  uint8_t importedTextureCount{0};
  uint8_t libplaceboPlaneCount{0};
  std::array<VideoColorImportedPlane, 3> planes{};
  VideoStoragePacking packing;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (importedTextureCount == 0 || importedTextureCount > planes.size() ||
        libplaceboPlaneCount != importedTextureCount || !packing.IsStructurallyValid())
      return false;
    for (size_t index = 0; index < importedTextureCount; ++index)
    {
      if (planes[index].componentCount == 0 || planes[index].componentCount > 4 ||
          planes[index].widthShift > 2 || planes[index].heightShift > 2)
        return false;
    }
    return true;
  }
};

struct VideoColorRenderRequest
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceColorState source;
  VideoProcessingColorState processing;
  VideoOutputColorState desiredOutput;
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  VideoVisibleCrop visibleCrop;
  VideoColorImportedLayout importedLayout;
  std::optional<float> displayPeakLuminanceNits;
  std::optional<OutputEnvironmentSnapshot> outputEnvironment;

  [[nodiscard]] bool IsGenerationQualified() const
  {
    return identity.IsValid() && handle.index >= 0 && handle.HasGeneration() &&
           rendererGeneration != 0 && rendererExecutionGeneration != 0 &&
           displayGeneration != 0 && settingsGeneration != 0;
  }
};

enum class VideoColorRenderStatus
{
  SUCCESS,
  SAFE_FALLBACK_USED,
  UNSUPPORTED_MANDATORY_PROCESSING,
  STALE_PRESENTATION,
  SOURCE_IMPORT_FAILURE,
  METADATA_MAPPING_FAILURE,
  RENDER_FAILURE,
  TARGET_RESOURCE_FAILURE,
  INVALID_REQUEST,
};

struct VideoColorRenderResult
{
  // HDRDV-06A defines transport vocabulary only. Live rendering must not
  // fabricate SUCCESS before HDRDV-06B executes the request.
  VideoColorRenderStatus status{VideoColorRenderStatus::STALE_PRESENTATION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

} // namespace KODI::VIDEO
