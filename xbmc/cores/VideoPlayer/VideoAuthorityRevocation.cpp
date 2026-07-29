/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoAuthorityRevocation.h"

#include <array>
#include <optional>

namespace KODI::VIDEO
{
namespace
{
constexpr VideoAuthorityRevocationScope PRESENTATION_OUTPUT_SCOPES =
    VideoAuthorityRevocationScope::PRESENTATION | VideoAuthorityRevocationScope::CURRENT_OUTPUT |
    VideoAuthorityRevocationScope::OUTPUT_SHADOW;

constexpr std::optional<VideoAuthorityRevocationScope> RequiredScopes(
    VideoAuthorityRevocationEvent event)
{
  switch (event)
  {
    case VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION:
    case VideoAuthorityRevocationEvent::PRESENTATION_RESET:
    case VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST:
      return PRESENTATION_OUTPUT_SCOPES;
    case VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE:
      return PRESENTATION_OUTPUT_SCOPES | VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
    case VideoAuthorityRevocationEvent::SHUTDOWN:
    case VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT:
      return PRESENTATION_OUTPUT_SCOPES | VideoAuthorityRevocationScope::ADMISSION;
    case VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE:
      return VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             VideoAuthorityRevocationScope::OUTPUT_SHADOW |
             VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
    case VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE:
    case VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION:
      return VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             VideoAuthorityRevocationScope::OUTPUT_SHADOW |
             VideoAuthorityRevocationScope::OUTPUT_TRANSITION;
    case VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS:
    case VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT:
      return VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             VideoAuthorityRevocationScope::OUTPUT_SHADOW |
             VideoAuthorityRevocationScope::PLATFORM_PREPARATION;
  }
  return std::nullopt;
}

struct ScopeName
{
  VideoAuthorityRevocationScope scope;
  const char* name;
};

constexpr std::array<ScopeName, 7> SCOPE_NAMES{{
    {VideoAuthorityRevocationScope::PRESENTATION, "PRESENTATION"},
    {VideoAuthorityRevocationScope::ADMISSION, "ADMISSION"},
    {VideoAuthorityRevocationScope::CURRENT_OUTPUT, "CURRENT_OUTPUT"},
    {VideoAuthorityRevocationScope::OUTPUT_SHADOW, "OUTPUT_SHADOW"},
    {VideoAuthorityRevocationScope::POLICY_QUALIFICATION, "POLICY_QUALIFICATION"},
    {VideoAuthorityRevocationScope::OUTPUT_TRANSITION, "OUTPUT_TRANSITION"},
    {VideoAuthorityRevocationScope::PLATFORM_PREPARATION, "PLATFORM_PREPARATION"},
}};
} // namespace

VideoAuthorityRevocationValidationStatus ValidateVideoAuthorityRevocationRequest(
    const VideoAuthorityRevocationRequest& request)
{
  const auto requiredScopes = RequiredScopes(request.event);
  if (!requiredScopes)
    return VideoAuthorityRevocationValidationStatus::INVALID_EVENT;

  if (request.scopes == VideoAuthorityRevocationScope::NONE)
    return VideoAuthorityRevocationValidationStatus::EMPTY_SCOPE;

  if (!HasVideoAuthorityRevocationScopes(request.scopes, *requiredScopes))
    return VideoAuthorityRevocationValidationStatus::MISSING_REQUIRED_SCOPE;

  return VideoAuthorityRevocationValidationStatus::VALID;
}

const char* ToString(VideoAuthorityRevocationEvent event)
{
  switch (event)
  {
    case VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION:
      return "TIMELINE_INVALIDATION";
    case VideoAuthorityRevocationEvent::PRESENTATION_RESET:
      return "PRESENTATION_RESET";
    case VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE:
      return "RENDERER_RECONFIGURE";
    case VideoAuthorityRevocationEvent::SHUTDOWN:
      return "SHUTDOWN";
    case VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE:
      return "COLOR_POLICY_CHANGE";
    case VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE:
      return "OUTPUT_ADAPTER_CHANGE";
    case VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST:
      return "CURRENT_PRESENTATION_LOST";
    case VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT:
      return "OWNERSHIP_CONTAINMENT";
    case VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION:
      return "NEWER_OUTPUT_AUTHORIZATION";
    case VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS:
      return "PLATFORM_CAPABILITY_LOSS";
    case VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT:
      return "SURFACE_REPLACEMENT";
  }
  return "UNKNOWN";
}

std::string ToString(VideoAuthorityRevocationScope scopes)
{
  if (scopes == VideoAuthorityRevocationScope::NONE)
    return "NONE";

  std::string result;
  uint32_t remaining = static_cast<uint32_t>(scopes);
  for (const auto& [scope, name] : SCOPE_NAMES)
  {
    if (!HasVideoAuthorityRevocationScopes(scopes, scope))
      continue;

    if (!result.empty())
      result += '|';
    result += name;
    remaining &= ~static_cast<uint32_t>(scope);
  }

  if (remaining != 0)
  {
    if (!result.empty())
      result += '|';
    result += "UNKNOWN";
  }
  return result;
}

const char* ToString(VideoAuthorityRevocationValidationStatus status)
{
  switch (status)
  {
    case VideoAuthorityRevocationValidationStatus::VALID:
      return "VALID";
    case VideoAuthorityRevocationValidationStatus::INVALID_EVENT:
      return "INVALID_EVENT";
    case VideoAuthorityRevocationValidationStatus::EMPTY_SCOPE:
      return "EMPTY_SCOPE";
    case VideoAuthorityRevocationValidationStatus::MISSING_REQUIRED_SCOPE:
      return "MISSING_REQUIRED_SCOPE";
  }
  return "UNKNOWN";
}

} // namespace KODI::VIDEO
