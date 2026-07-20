/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoRenderers/RenderFrameHandle.h"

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

struct VideoColorRenderRequest
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceColorState source;
  VideoProcessingColorState processing;
  VideoOutputColorState desiredOutput;
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  VideoVisibleCrop visibleCrop;

  [[nodiscard]] bool IsGenerationQualified() const
  {
    return identity.IsValid() && handle.index >= 0 && handle.HasGeneration() &&
           rendererGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0;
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
};

struct VideoColorRenderResult
{
  // HDRDV-06A defines transport vocabulary only. Live rendering must not
  // fabricate SUCCESS before HDRDV-06B executes the request.
  VideoColorRenderStatus status{VideoColorRenderStatus::STALE_PRESENTATION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
};

} // namespace KODI::VIDEO
