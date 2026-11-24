/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace VAAPI
{

enum class DecoderSelectionPath
{
  LEGACY_PLATFORM,
  INTEGRATED_WAYLAND_PLAYBACK,
  INTEGRATED_WAYLAND_INSPECTION,
};

//! Legacy per-codec VAAPI preferences apply only to the pre-C4 platform route.
[[nodiscard]] constexpr bool UsesLegacyDecoderPreferences(DecoderSelectionPath path) noexcept
{
  return path != DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK;
}

//! The old toggles are surfaced only for the legacy renderer/decoder path. XML visibility
//! dependencies additionally prevent any callback from exposing them in an integrated session.
[[nodiscard]] constexpr bool ShouldExposeLegacySettings(DecoderSelectionPath path) noexcept
{
  return path == DecoderSelectionPath::LEGACY_PLATFORM;
}

//! Saved settings cannot veto a candidate selected by the integrated runtime policy.
[[nodiscard]] constexpr bool IsAllowedByLegacyPreferences(DecoderSelectionPath path,
                                                           bool globalEnabled,
                                                           bool codecEnabled,
                                                           bool settingVisible) noexcept
{
  if (path == DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK)
    return true;
  if (path == DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION)
    return globalEnabled && codecEnabled;
  return globalEnabled && codecEnabled && settingVisible;
}

//! Keep the legacy inspection/decoder registry from bypassing the integrated playback candidate.
[[nodiscard]] inline std::vector<std::string> FilterHardwareAccelIdsForSelectionPath(
    std::vector<std::string> ids, DecoderSelectionPath path)
{
  const auto shouldRemove = [path](const std::string& id)
  {
    return path == DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK ? id == "vaapi"
                                                                      : id == "vaapi-integrated";
  };
  ids.erase(std::remove_if(ids.begin(), ids.end(), shouldRemove), ids.end());
  return ids;
}

} // namespace VAAPI
