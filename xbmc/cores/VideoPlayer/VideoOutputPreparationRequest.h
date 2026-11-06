/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoColorPolicy.h"
#include "VideoColorRenderExecution.h"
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
  VideoOutputColorState desiredOutputState;
  OutputEncoding desiredEncoding{OutputEncoding::INVALID};
  VideoOutputMode desiredMode{VideoOutputMode::INVALID};
  std::optional<OutputImageDescriptionContract> outputImageDescription;
  std::optional<VideoOutputProcessingIntent> outputProcessingIntent;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return sourceIdentity.IsPresentationAdmissible() && intentGeneration != 0 &&
           rendererLifecycleGeneration != 0 && rendererExecutionGeneration != 0 &&
           rendererPolicyGeneration != 0 && displayPolicyGeneration != 0 &&
           settingsPolicyGeneration != 0 && desiredEncoding == OutputEncoding::PQ_BT2020 &&
           desiredMode == VideoOutputMode::HDR_PQ && outputImageDescription &&
           IsVideoColorOutputStateValid(desiredOutputState) &&
           desiredOutputState.encoding == desiredEncoding && desiredOutputState.mode == desiredMode &&
           outputImageDescription->encoding == OutputSurfaceEncoding::PQ &&
           outputImageDescription->primaries == OutputColorPrimaries::BT2020 &&
           outputImageDescription->transfer == OutputColorTransfer::PQ &&
           (outputImageDescription->range == OutputColorRange::FULL ||
            outputImageDescription->range == OutputColorRange::LIMITED) &&
           HasSameStaticHdrMetadata(desiredOutputState.outputSignal.staticMetadata,
                                    outputImageDescription->staticMetadata) &&
           outputImageDescription->staticMetadata.IsStructurallyValid() &&
           (!outputProcessingIntent ||
            (outputProcessingIntent->IsValid() &&
             outputProcessingIntent->preparationIntentGeneration == intentGeneration &&
             outputProcessingIntent->sourceRequirement.sourceEpoch == sourceIdentity.epoch &&
             outputProcessingIntent->sourceRequirement.sourceSequence ==
                 sourceIdentity.sequence &&
             outputProcessingIntent->sourceRequirement.timelineGeneration ==
                 sourceIdentity.timelineGeneration &&
             outputProcessingIntent->sourceRequirement.rendererLifecycleGeneration ==
                 rendererLifecycleGeneration &&
             outputProcessingIntent->sourceRequirement.rendererExecutionGeneration ==
                 rendererExecutionGeneration &&
             outputProcessingIntent->sourceRequirement.rendererPolicyGeneration ==
                 rendererPolicyGeneration &&
             outputProcessingIntent->sourceRequirement.displayPolicyGeneration ==
                 displayPolicyGeneration &&
             outputProcessingIntent->sourceRequirement.settingsPolicyGeneration ==
                 settingsPolicyGeneration &&
             outputProcessingIntent->outputEnvironment.displayGeneration ==
                 displayPolicyGeneration && outputProcessingIntent->outputRange ==
                 outputImageDescription->range &&
             desiredOutputState.renderTarget.mode ==
                 VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT &&
             desiredOutputState.renderTarget.peakLuminanceNits &&
             outputProcessingIntent->guiReferenceWhiteNits <=
                 *desiredOutputState.renderTarget.peakLuminanceNits));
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
           desiredOutputState.encoding == other.desiredOutputState.encoding &&
           desiredOutputState.mode == other.desiredOutputState.mode &&
           desiredOutputState.renderTarget.mode == other.desiredOutputState.renderTarget.mode &&
           desiredOutputState.renderTarget.minimumLuminanceNits ==
               other.desiredOutputState.renderTarget.minimumLuminanceNits &&
           desiredOutputState.renderTarget.peakLuminanceNits ==
               other.desiredOutputState.renderTarget.peakLuminanceNits &&
           desiredOutputState.renderTarget.luminanceSource ==
               other.desiredOutputState.renderTarget.luminanceSource &&
           desiredOutputState.outputSignal.decision ==
               other.desiredOutputState.outputSignal.decision &&
           desiredOutputState.outputSignal.equivalence ==
               other.desiredOutputState.outputSignal.equivalence &&
           HasSameStaticHdrMetadata(desiredOutputState.outputSignal.staticMetadata,
                                    other.desiredOutputState.outputSignal.staticMetadata) &&
           desiredEncoding == other.desiredEncoding && desiredMode == other.desiredMode &&
           outputImageDescription.has_value() == other.outputImageDescription.has_value() &&
           (!outputImageDescription ||
            HasSameOutputImageDescriptionContract(*outputImageDescription,
                                                  *other.outputImageDescription)) &&
           outputProcessingIntent == other.outputProcessingIntent;
  }

  // Preparation equivalence is not exact request identity.
  // A new picture/publication may share the same physical output
  // preparation, while retaining its own exact source provenance.
  [[nodiscard]] bool SamePreparationContract(
      const VideoOutputPreparationRequest& other) const
  {
    if (!outputProcessingIntent || !other.outputProcessingIntent)
      return SameIntent(other);

    auto comparison = *this;

    // These fields identify an individual publication, picture and preparation request,
    // not a change to the HDR execution or output contract.
    comparison.outputProcessingIntent->sourceRequirement.publicationGeneration =
        other.outputProcessingIntent->sourceRequirement.publicationGeneration;
    comparison.outputProcessingIntent->sourceRequirement.sourceSequence =
        other.outputProcessingIntent->sourceRequirement.sourceSequence;
    comparison.outputProcessingIntent->preparationIntentGeneration =
        other.outputProcessingIntent->preparationIntentGeneration;

    return comparison.SameIntent(other);
  }

  friend bool operator==(const VideoOutputPreparationRequest& left,
                         const VideoOutputPreparationRequest& right)
  {
    return left.intentGeneration == right.intentGeneration && left.SameIntent(right);
  }
};

} // namespace KODI::VIDEO
