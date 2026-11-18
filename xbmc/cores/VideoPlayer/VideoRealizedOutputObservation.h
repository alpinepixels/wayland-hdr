/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputShadow.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "windowing/PresentationGeometry.h"
#include "windowing/PresentationSurfaceIdentity.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

//! Availability of platform state observed by the window-system owner.
enum class VideoRealizedOutputStatus
{
  UNKNOWN,
  ACTIVE,
  UNCORRELATED,
};

//! Value-only evidence for an exact physically committed SDR unset. The
//! platform fills this only from its native transition completion, not policy.
struct VideoRealizedSdrPhysicalCompletion
{
  uint64_t ticketId{0};
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  std::optional<PresentationTargetUseCorrelation> presentedTarget;

  [[nodiscard]] bool IsValid() const
  {
    return ticketId != 0 && surfaceMailboxRequestGeneration != 0 &&
           surfaceLifetimeToken != 0 && outputLifetimeGeneration != 0 &&
           bindingGeneration != 0 && surface.IsValid() && drawable.IsValid() &&
           (!presentedTarget ||
            (presentedTarget->IsValid() &&
             presentedTarget->targetIdentity.surface == surface &&
             presentedTarget->targetIdentity.drawable == drawable &&
             presentedTarget->targetIdentity.output.surfaceEncoding == OutputSurfaceEncoding::SDR));
  }
};

//! Value-only projection of the platform's realized output lifetime.
//!
//! The platform owns publication and lifetime. This value is only an
//! observation; it contains no native object, handle, or mutation authority.
struct VideoRealizedOutputObservation
{
  VideoRealizedOutputStatus status{VideoRealizedOutputStatus::UNKNOWN};
  std::optional<KODI::WINDOWING::PresentationSurfaceIdentity> surface;
  std::optional<KODI::WINDOWING::PresentationGeometry> geometry;
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  uint64_t imageDescriptionGeneration{0};
  // These remain absent unless the active platform owner itself proves them.
  // Preparation records are not realization evidence.
  std::optional<OutputSurfaceEncoding> encoding;
  std::optional<uint8_t> channelDepth;

  // Retain the complete existing output-authorization tuple so composition
  // does not reduce exact currentness to identity and slot handle alone.
  OutputPresentationAuthorization authorization;

  // Physical link characteristics are intentionally not observable here.
  bool physicalLinkCharacteristicsObservable{false};
  // Only the Wayland active-output owner may populate this immutable proof.
  std::optional<VideoRealizedSdrPhysicalCompletion> sdrPhysicalCompletion{};

  [[nodiscard]] bool IsActive() const noexcept
  {
    return status == VideoRealizedOutputStatus::ACTIVE;
  }
};

// Media Info ONLY: a committed, physically active colour description can persist
// across many video pictures. This predicate does not authorize presentation,
// reconstruct a missing frame target-use, or qualify an individual submission.
// It preserves exact command-to-physical authorization and active target
// identity while allowing the current picture's sequence/handle to advance.
[[nodiscard]] inline bool IsActivePhysicalOutputEncodingForMediaInfo(
    const VideoRealizedOutputObservation& observed,
    const OutputPresentationAuthorization& retainedAuthorization,
    const PresentationTargetUseCorrelation& activeTarget,
    const VideoPictureIdentity& currentPicture,
    uint64_t rendererGeneration,
    uint64_t displayGeneration,
    uint64_t settingsGeneration)
{
  if (!observed.IsActive() || !observed.encoding ||
      observed.outputLifetimeGeneration == 0 || observed.bindingGeneration == 0 ||
      (*observed.encoding != OutputSurfaceEncoding::SDR &&
       observed.imageDescriptionGeneration == 0) ||
      !activeTarget.IsValid() ||
      !currentPicture.IsPresentationAdmissible() ||
      !observed.authorization.IsValid() || !retainedAuthorization.IsValid() ||
      observed.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      retainedAuthorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      !HasSameQualifiedPhysicalAuthorization(observed.authorization, retainedAuthorization) ||
      !observed.authorization.targetUse || !retainedAuthorization.targetUse ||
      *observed.authorization.targetUse != activeTarget ||
      *retainedAuthorization.targetUse != activeTarget ||
      activeTarget.targetIdentity.output.surfaceEncoding != *observed.encoding)
    return false;

  // A new playback or clock timeline must not inherit an old physical report.
  // The activating picture is permitted to be older than the current one.
  const auto& activated = observed.authorization.identity;
  return activated.epoch == currentPicture.epoch &&
         activated.timelineGeneration == currentPicture.timelineGeneration &&
         activated.sequence <= currentPicture.sequence &&
         observed.authorization.rendererGeneration == rendererGeneration &&
         observed.authorization.displayGeneration == displayGeneration &&
         observed.authorization.settingsGeneration == settingsGeneration;
}

// Reporting-only: a native SDR unset is not an HDR image description and
// does not require its original authorization to have a targetUse. Require
// the physical completion's exact PRESENTED target for a per-video UI claim.
// A system-neutral idle SDR completion is separately observable, but cannot
// be upgraded into per-picture presentation evidence by this function.
[[nodiscard]] inline bool IsActivePhysicalSdrOutputForMediaInfo(
    const VideoRealizedOutputObservation& observed,
    const OutputPresentationAuthorization& retainedAuthorization,
    const PresentationTargetUseCorrelation& activeTarget,
    const VideoPictureIdentity& currentPicture,
    uint64_t rendererGeneration,
    uint64_t displayGeneration,
    uint64_t settingsGeneration)
{
  if (!observed.IsActive() || observed.encoding != OutputSurfaceEncoding::SDR ||
      observed.imageDescriptionGeneration != 0 ||
      !observed.sdrPhysicalCompletion || !observed.sdrPhysicalCompletion->IsValid() ||
      !activeTarget.IsValid() || !currentPicture.IsPresentationAdmissible() ||
      !observed.authorization.IsValid() || !retainedAuthorization.IsValid() ||
      observed.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      retainedAuthorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      !HasSameQualifiedPhysicalAuthorization(observed.authorization, retainedAuthorization))
    return false;

  const auto& proof = *observed.sdrPhysicalCompletion;
  const auto& target = activeTarget.targetIdentity;
  if (proof.outputLifetimeGeneration != observed.outputLifetimeGeneration ||
      proof.bindingGeneration != observed.bindingGeneration ||
      proof.surface != target.surface || proof.drawable != target.drawable ||
      !proof.presentedTarget || *proof.presentedTarget != activeTarget ||
      target.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      target.output.primaries != OutputColorPrimaries::BT709 ||
      target.output.transfer != OutputColorTransfer::SDR ||
      target.output.targetEncoding != OutputEncoding::SDR_BT709)
    return false;

  // Activation has durable output lifetime; the media picture may advance.
  const auto& activated = observed.authorization.identity;
  return activated.epoch == currentPicture.epoch &&
         activated.timelineGeneration == currentPicture.timelineGeneration &&
         activated.sequence <= currentPicture.sequence &&
         observed.authorization.rendererGeneration == rendererGeneration &&
         observed.authorization.displayGeneration == displayGeneration &&
         observed.authorization.settingsGeneration == settingsGeneration;
}

} // namespace KODI::VIDEO
