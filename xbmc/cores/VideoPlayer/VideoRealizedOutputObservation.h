/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoOutputAuthority.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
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

//! The last exact PQ output admitted by compositor PRESENTED and the native video permit.
//! An observed frame must still match the current RenderManager ticket. This is evidence of
//! libplacebo render-input attachment for that presented frame, not proof of DV signalling.
struct VideoPresentedRpuExecutionObservation
{
  VideoPictureIdentity source;
  VideoPresentationWorkTicket workTicket;
  // A known negative is different from unavailable evidence.
  std::optional<bool> qualifiedRpuRenderInputAttached;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return source.IsPresentationAdmissible() && workTicket.IsValid() &&
           workTicket.source == source;
  }
};

//! Native compositor-facing storage, independent of source depth, working-image
//! precision, colour transfer and the physical display link.
enum class VideoNativeOutputStorage
{
  BGRA8_UNORM,
  RGBA8_UNORM,
  A2B10G10R10_UNORM,
  A2R10G10B10_UNORM,
  RGBA16_UNORM,
  RGBA16_FLOAT,
};

//! Reporting-only observation copied by the native owner, never a presentation permit.
struct VideoNativeOutputStorageObservation
{
  PresentationTargetUseCorrelation target;
  uint64_t swapchainGeneration{};
  VideoNativeOutputStorage storage{};

  friend bool operator==(const VideoNativeOutputStorageObservation&,
                         const VideoNativeOutputStorageObservation&) = default;
};

//! Native Wayland PQ reporting proof. This is deliberately not a legacy
//! ColorManager binding/mailbox generation. The producer publishes it only
//! after exact physical promotion and committed description validation.
struct VideoNativePqOutputProof
{
  VideoNativeOutputStorageObservation storage;
  OutputActiveOwnerIdentity owner;
  uint64_t outputGeneration{};
  uint64_t descriptionResourceGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return storage.target.IsValid() && storage.swapchainGeneration != 0 &&
           storage.target.targetIdentity.output.surfaceEncoding == OutputSurfaceEncoding::PQ &&
           (storage.storage == VideoNativeOutputStorage::A2B10G10R10_UNORM ||
            storage.storage == VideoNativeOutputStorage::A2R10G10B10_UNORM ||
            storage.storage == VideoNativeOutputStorage::RGBA16_FLOAT) &&
           owner.IsValid() && outputGeneration != 0 && descriptionResourceGeneration != 0;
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
  // Exact, compositor-presented PQ render-input evidence; absent for SDR/other backends.
  std::optional<VideoPresentedRpuExecutionObservation> presentedRpuExecution;

  // Retain the complete existing output-authorization tuple so composition
  // does not reduce exact currentness to identity and slot handle alone.
  OutputPresentationAuthorization authorization;

  // Physical link characteristics are intentionally not observable here.
  bool physicalLinkCharacteristicsObservable{false};
  // Only the Wayland active-output owner may populate this immutable proof.
  std::optional<VideoRealizedSdrPhysicalCompletion> sdrPhysicalCompletion{};
  std::optional<VideoNativeOutputStorage> nativeStorage{};
  std::optional<VideoNativePqOutputProof> nativePqProof{};

  [[nodiscard]] bool IsActive() const noexcept
  {
    return status == VideoRealizedOutputStatus::ACTIVE;
  }
};

//! Construct a reporting observation from the committed native coordinator, not a
//! candidate or a requested format. The caller supplies the exact, already
//! committed Wayland description resource generation (zero means unavailable).
[[nodiscard]] inline std::optional<VideoRealizedOutputObservation> ObserveNativePqOutputForMediaInfo(
    const ActiveOutputRecord& active,
    const VideoNativeOutputStorageObservation& storage,
    uint64_t committedDescriptionResourceGeneration)
{
  const VideoNativePqOutputProof proof{storage, active.ownerIdentity,
                                      active.outputGeneration,
                                      committedDescriptionResourceGeneration};
  // The two native storages of the logical PQ output are not interchangeable evidence: packed
  // ST 2084 storage proves only a 10-bit active surface, FP16 only a native linear (16-bit) one.
  const bool linearStorage = storage.storage == VideoNativeOutputStorage::RGBA16_FLOAT;
  if (!proof.IsValid() || !active.IsDrawable() ||
      active.contracts.surface.encoding != OutputSurfaceEncoding::PQ ||
      active.contracts.surface.channelDepth != (linearStorage ? 16 : 10) ||
      active.contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      !active.contracts.videoRenderTargetRequired ||
      active.targetUse != std::optional{storage.target} ||
      !active.authorization.IsValid() ||
      active.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      active.authorization.targetUse != std::optional{storage.target})
    return std::nullopt;
  VideoRealizedOutputObservation observation;
  observation.status = VideoRealizedOutputStatus::ACTIVE;
  observation.encoding = OutputSurfaceEncoding::PQ;
  observation.authorization = active.authorization;
  observation.nativePqProof = proof;
  return observation;
}

//! Only the exact active native target may contribute a storage report. The SDR
//! activation command does not itself carry the successor target; use its existing
//! physical completion witness. RenderManager still joins the physical observation
//! with its current target and output authorization before reporting it to Media Info.
[[nodiscard]] inline std::optional<VideoNativeOutputStorage> ExactNativeOutputStorageForMediaInfo(
    const VideoRealizedOutputObservation& output,
    const VideoNativeOutputStorageObservation& native) noexcept
{
  if (output.nativePqProof)
  {
    const auto& proof = *output.nativePqProof;
    return output.IsActive() && output.encoding == OutputSurfaceEncoding::PQ &&
                   proof.IsValid() && proof.storage == native && output.authorization.IsValid() &&
                   output.authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
                   output.authorization.targetUse == std::optional{native.target}
               ? std::optional{native.storage} : std::nullopt;
  }
  if (!output.IsActive() || !output.encoding || !output.outputLifetimeGeneration ||
      !output.bindingGeneration || !native.target.IsValid() || !native.swapchainGeneration ||
      native.target.targetIdentity.output.surfaceEncoding != *output.encoding)
    return std::nullopt;
  if (*output.encoding == OutputSurfaceEncoding::SDR)
  {
    const auto& proof = output.sdrPhysicalCompletion;
    if (!proof || !proof->IsValid() ||
        proof->outputLifetimeGeneration != output.outputLifetimeGeneration ||
        proof->bindingGeneration != output.bindingGeneration ||
        proof->presentedTarget != std::optional{native.target})
      return std::nullopt;
  }
  else if (!output.authorization.IsValid() ||
           output.authorization.targetUse != std::optional{native.target})
    return std::nullopt;
  return native.storage;
}

//! Reporting-only: the last compositor-PRESENTED video frame is not necessarily the
//! scheduler-current picture. Keep its qualified witness visible as that picture advances
//! within the same playback epoch/timeline. This never authorizes a future submission.
//! The platform owner still gates the witness by active PQ output/surface lifetime.
[[nodiscard]] inline std::optional<bool> ExactPresentedRpuInputForMediaInfo(
    const VideoRealizedOutputObservation& output,
    const VideoPictureIdentity& currentSource,
    const std::optional<VideoPresentationWorkTicket>& currentTicket) noexcept
{
  if (!output.IsActive() || output.encoding != OutputSurfaceEncoding::PQ ||
      !output.presentedRpuExecution || !output.presentedRpuExecution->IsValid() ||
      !currentSource.IsPresentationAdmissible())
    return std::nullopt;

  const auto& presented = *output.presentedRpuExecution;
  // A new playback, discontinuity timeline, or a rewind of presentation identity
  // must not inherit another session's last reported RPU execution state.
  if (currentSource.epoch != presented.source.epoch ||
      currentSource.timelineGeneration != presented.source.timelineGeneration ||
      currentSource.sequence < presented.source.sequence ||
      (currentTicket && (!currentTicket->IsValid() || currentTicket->source != currentSource)))
    return std::nullopt;
  return output.presentedRpuExecution->qualifiedRpuRenderInputAttached;
}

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
  const bool lifetimeProven = observed.nativePqProof
      ? observed.encoding == OutputSurfaceEncoding::PQ && observed.nativePqProof->IsValid() &&
            observed.nativePqProof->storage.target == activeTarget
      : observed.outputLifetimeGeneration != 0 && observed.bindingGeneration != 0 &&
            (observed.encoding == OutputSurfaceEncoding::SDR ||
             observed.imageDescriptionGeneration != 0);
  if (!observed.IsActive() || !observed.encoding || !lifetimeProven ||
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

// Reporting-only: a same-contract REBOUND_ACTIVE (for example a new playback epoch or timeline
// presented into the unchanged native PQ/linear lifetime) advances the coordinator's active
// authorization without a new physical activation, so the platform's activation-time native
// observation still names the predecessor authorization. Re-correlate it only with the exact
// coordinator active record that owns the same proven physical lifetime: the same active owner
// and output generation as the native proof, and the coordinator's retained exact target use
// equal to the proof's storage target and the current PTA active target. The retained command
// must be the very authorization the coordinator rebound to. Neither the target use nor the
// command is synthesized: the target use is the coordinator's own physical correlation of this
// active record, and the identity rules of IsActivePhysicalOutputEncodingForMediaInfo apply.
[[nodiscard]] inline bool IsReboundNativePqOutputForMediaInfo(
    const VideoRealizedOutputObservation& observed,
    const ActiveOutputRecord& active,
    const OutputPresentationAuthorization& retainedAuthorization,
    const PresentationTargetUseCorrelation& activeTarget,
    const VideoPictureIdentity& currentPicture,
    uint64_t rendererGeneration,
    uint64_t displayGeneration,
    uint64_t settingsGeneration)
{
  if (!observed.IsActive() || observed.encoding != OutputSurfaceEncoding::PQ ||
      !observed.nativePqProof || !observed.nativePqProof->IsValid() || !activeTarget.IsValid())
    return false;
  const auto& proof = *observed.nativePqProof;
  const bool linearStorage = proof.storage.storage == VideoNativeOutputStorage::RGBA16_FLOAT;
  if (proof.owner != active.ownerIdentity || proof.outputGeneration != active.outputGeneration ||
      proof.storage.target != activeTarget || !active.IsDrawable() ||
      active.targetUse != std::optional{activeTarget} ||
      active.contracts.surface.encoding != OutputSurfaceEncoding::PQ ||
      active.contracts.surface.channelDepth != (linearStorage ? 16 : 10) ||
      active.contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      !active.contracts.videoRenderTargetRequired ||
      activeTarget.targetIdentity.output.surfaceEncoding != OutputSurfaceEncoding::PQ)
    return false;
  // A rebind that names a target use must name this one; one without a target use is the
  // documented REQUEST_WITHOUT_TARGET_USE rebind that retains the active correlation.
  if ((active.authorization.targetUse && *active.authorization.targetUse != activeTarget) ||
      (retainedAuthorization.targetUse && *retainedAuthorization.targetUse != activeTarget))
    return false;
  if (!active.authorization.IsValid() || !retainedAuthorization.IsValid() ||
      active.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      retainedAuthorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      !HasSameQualifiedPhysicalAuthorization(active.authorization, retainedAuthorization) ||
      !currentPicture.IsPresentationAdmissible())
    return false;
  const auto& activated = active.authorization.identity;
  return activated.epoch == currentPicture.epoch &&
         activated.timelineGeneration == currentPicture.timelineGeneration &&
         activated.sequence <= currentPicture.sequence &&
         active.authorization.rendererGeneration == rendererGeneration &&
         active.authorization.displayGeneration == displayGeneration &&
         active.authorization.settingsGeneration == settingsGeneration;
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
