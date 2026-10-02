/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoOutputCoordinator.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

//! Backend-neutral request to prepare an execution route for an already-qualified video output.
//! It grants neither frame admission nor presentation authority.
struct VideoOutputPreparationRequest
{
  VideoPictureIdentity sourceIdentity;
  uint64_t intentGeneration{};
  uint64_t rendererLifecycleGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t rendererPolicyGeneration{};
  uint64_t displayPolicyGeneration{};
  uint64_t settingsPolicyGeneration{};
  OutputEncoding desiredEncoding{OutputEncoding::INVALID};
  VideoOutputMode desiredMode{VideoOutputMode::INVALID};
  std::optional<OutputImageDescriptionContract> outputImageDescription;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return sourceIdentity.IsPresentationAdmissible() && intentGeneration != 0 &&
           rendererLifecycleGeneration != 0 && rendererExecutionGeneration != 0 &&
           rendererPolicyGeneration != 0 && displayPolicyGeneration != 0 &&
           settingsPolicyGeneration != 0 && desiredEncoding == OutputEncoding::PQ_BT2020 &&
           desiredMode == VideoOutputMode::HDR_PQ && outputImageDescription &&
           outputImageDescription->encoding == OutputSurfaceEncoding::PQ &&
           outputImageDescription->primaries == OutputColorPrimaries::BT2020 &&
           outputImageDescription->transfer == OutputColorTransfer::PQ &&
           (outputImageDescription->range == OutputColorRange::FULL ||
            outputImageDescription->range == OutputColorRange::LIMITED) &&
           outputImageDescription->staticMetadata.IsStructurallyValid();
  }

  [[nodiscard]] bool SameIntent(const VideoOutputPreparationRequest& other) const
  {
    // This identifies a playback/runtime preparation, not the individual decoded frame that
    // happened to request it. Keep stream and timeline boundaries exact, but let consecutive
    // pictures share one in-flight runtime preparation.
    return sourceIdentity.epoch == other.sourceIdentity.epoch &&
           sourceIdentity.timelineGeneration == other.sourceIdentity.timelineGeneration &&
           rendererLifecycleGeneration == other.rendererLifecycleGeneration &&
           rendererExecutionGeneration == other.rendererExecutionGeneration &&
           rendererPolicyGeneration == other.rendererPolicyGeneration &&
           displayPolicyGeneration == other.displayPolicyGeneration &&
           settingsPolicyGeneration == other.settingsPolicyGeneration &&
           desiredEncoding == other.desiredEncoding && desiredMode == other.desiredMode &&
           outputImageDescription.has_value() == other.outputImageDescription.has_value() &&
           (!outputImageDescription ||
            HasSameOutputImageDescriptionContract(*outputImageDescription,
                                                  *other.outputImageDescription));
  }

  friend bool operator==(const VideoOutputPreparationRequest& left,
                         const VideoOutputPreparationRequest& right)
  {
    return left.intentGeneration == right.intentGeneration && left.SameIntent(right);
  }
};

} // namespace KODI::VIDEO
