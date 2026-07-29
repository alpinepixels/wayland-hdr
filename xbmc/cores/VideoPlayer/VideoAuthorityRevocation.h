/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <string>

namespace KODI::VIDEO
{

enum class VideoAuthorityRevocationEvent
{
  TIMELINE_INVALIDATION,
  PRESENTATION_RESET,
  RENDERER_RECONFIGURE,
  SHUTDOWN,
  COLOR_POLICY_CHANGE,
  OUTPUT_ADAPTER_CHANGE,
  CURRENT_PRESENTATION_LOST,
  OWNERSHIP_CONTAINMENT,
  NEWER_OUTPUT_AUTHORIZATION,
  PLATFORM_CAPABILITY_LOSS,
  SURFACE_REPLACEMENT,
};

enum class VideoAuthorityRevocationScope : uint32_t
{
  NONE = 0,
  PRESENTATION = 1U << 0,
  ADMISSION = 1U << 1,
  CURRENT_OUTPUT = 1U << 2,
  OUTPUT_SHADOW = 1U << 3,
  POLICY_QUALIFICATION = 1U << 4,
  OUTPUT_TRANSITION = 1U << 5,
  PLATFORM_PREPARATION = 1U << 6,
};

constexpr VideoAuthorityRevocationScope operator|(VideoAuthorityRevocationScope left,
                                                  VideoAuthorityRevocationScope right)
{
  return static_cast<VideoAuthorityRevocationScope>(static_cast<uint32_t>(left) |
                                                    static_cast<uint32_t>(right));
}

constexpr VideoAuthorityRevocationScope operator&(VideoAuthorityRevocationScope left,
                                                  VideoAuthorityRevocationScope right)
{
  return static_cast<VideoAuthorityRevocationScope>(static_cast<uint32_t>(left) &
                                                    static_cast<uint32_t>(right));
}

constexpr VideoAuthorityRevocationScope& operator|=(VideoAuthorityRevocationScope& left,
                                                    VideoAuthorityRevocationScope right)
{
  left = left | right;
  return left;
}

constexpr bool HasVideoAuthorityRevocationScopes(VideoAuthorityRevocationScope scopes,
                                                 VideoAuthorityRevocationScope required)
{
  return (scopes & required) == required;
}

struct VideoAuthorityRevocationRequest
{
  VideoAuthorityRevocationEvent event{VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION};
  VideoAuthorityRevocationScope scopes{VideoAuthorityRevocationScope::NONE};
};

enum class VideoAuthorityRevocationValidationStatus
{
  VALID,
  INVALID_EVENT,
  EMPTY_SCOPE,
  MISSING_REQUIRED_SCOPE,
};

[[nodiscard]] VideoAuthorityRevocationValidationStatus ValidateVideoAuthorityRevocationRequest(
    const VideoAuthorityRevocationRequest& request);

[[nodiscard]] const char* ToString(VideoAuthorityRevocationEvent event);
[[nodiscard]] std::string ToString(VideoAuthorityRevocationScope scopes);
[[nodiscard]] const char* ToString(VideoAuthorityRevocationValidationStatus status);

} // namespace KODI::VIDEO
