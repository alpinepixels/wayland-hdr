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

  [[nodiscard]] bool IsActive() const noexcept
  {
    return status == VideoRealizedOutputStatus::ACTIVE;
  }
};

} // namespace KODI::VIDEO
