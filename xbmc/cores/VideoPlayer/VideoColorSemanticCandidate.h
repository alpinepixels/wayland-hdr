/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorPolicySnapshots.h"
#include "VideoRenderers/RenderFrameHandle.h"

#include <optional>
#include <string>

namespace KODI::VIDEO
{

enum class VideoColorSemanticCandidateStatus
{
  QUALIFIED_CANDIDATE,
  REJECTED_STALE_CANDIDATE,
};

struct VideoSourceSemanticObservation
{
  VideoSourceClassification classification{VideoSourceClassification::UNKNOWN};
  VideoSourceColorEncoding encoding;
  VideoSourceColorEncodingProvenance encodingProvenance;
  VideoStaticHdrMetadata staticMetadata;
  DynamicMetadataStatus hdr10Plus{DynamicMetadataStatus::ABSENT};
  DynamicMetadataStatus dolbyVisionRpu{DynamicMetadataStatus::ABSENT};
  DolbyVisionReshapeStatus dolbyVisionReshape{DolbyVisionReshapeStatus::ABSENT};
  DolbyVisionSignalMetadata dolbyVisionSignal;
  std::optional<uint8_t> dolbyVisionProfile;
};

struct VideoColorSemanticCandidate
{
  VideoColorSemanticCandidateStatus status{
      VideoColorSemanticCandidateStatus::REJECTED_STALE_CANDIDATE};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceSemanticObservation source;
  DisplayColorCapabilities display;
  VideoColorPolicyResult policy;
  bool qualifiedRequestPresent{false};
  bool qualifiedRequestValid{false};
};

[[nodiscard]] VideoColorSemanticCandidate BuildVideoColorSemanticCandidate(
    const VideoPictureIdentity& identity,
    const RenderFrameHandle& handle,
    const VideoSourceColorState& source,
    const VideoColorPolicySnapshots& publishedSnapshots,
    const VideoColorPolicyResult& policy,
    uint64_t currentTimelineGeneration);

[[nodiscard]] bool HasSameVideoColorSemanticCandidate(const VideoColorSemanticCandidate& left,
                                                      const VideoColorSemanticCandidate& right);
[[nodiscard]] std::string ToString(const VideoColorSemanticCandidate& candidate);

} // namespace KODI::VIDEO
