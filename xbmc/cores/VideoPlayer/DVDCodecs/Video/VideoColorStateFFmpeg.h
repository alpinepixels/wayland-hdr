/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoColorState.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}

class CDVDStreamInfo;

namespace KODI::VIDEO
{

// Resolve the pixel layout actually consumed from a decoded frame. A concrete
// frame resource format is authoritative. For an opaque hardware wrapper, an
// explicit producer resource format is preferred over codec sw_pix_fmt fallback.
// The opaque hardware wrapper itself is never returned.
[[nodiscard]] AVPixelFormat ResolveNormalizedResourceFormat(
    const AVFrame& frame,
    const AVCodecContext& codecContext,
    AVPixelFormat decoderProvidedFormat = AV_PIX_FMT_NONE);

// Validate every offset used by FFmpeg's offset-based AVDOVIMetadata value
// before a typed accessor is called.
[[nodiscard]] bool IsDoviMetadataSideDataStructurallyValid(const AVFrameSideData& sideData);
[[nodiscard]] bool IsVideoEncParamsSideDataStructurallyValid(const AVFrameSideData& sideData);
[[nodiscard]] bool IsMasteringDisplaySideDataStructurallyValid(const AVFrameSideData& sideData);
[[nodiscard]] bool IsContentLightSideDataStructurallyValid(const AVFrameSideData& sideData);

// Construct a fresh, owned semantic source state for one exact decoded frame.
// Frame fields take precedence over codec and immutable stream defaults.
[[nodiscard]] VideoSourceColorState BuildVideoSourceColorState(
    const AVFrame& frame,
    const AVCodecContext& codecContext,
    const CDVDStreamInfo& streamInfo,
    AVPixelFormat decoderProvidedFormat = AV_PIX_FMT_NONE);

// Minimal deterministic contract for non-FFmpeg producers that expose a
// reliable CPU/resource format but no exact dynamic metadata.
[[nodiscard]] VideoSourceColorState BuildUnknownVideoSourceColorState(
    uint32_t visibleWidth,
    uint32_t visibleHeight,
    uint32_t codedWidth,
    uint32_t codedHeight,
    AVPixelFormat resourceFormat,
    const VideoSourceColorEncoding& encoding = {});

[[nodiscard]] VideoSourceColorState BuildOpaqueVideoSourceColorState(
    uint32_t decodedWidth,
    uint32_t decodedHeight,
    const VideoSourceColorEncoding& encoding = {},
    VideoSourceClassification classification = VideoSourceClassification::UNKNOWN);
[[nodiscard]] VideoSourceColorState BuildOpaqueVideoSourceColorState(
    uint32_t decodedWidth, uint32_t decodedHeight, const CDVDStreamInfo& streamInfo);

} // namespace KODI::VIDEO
