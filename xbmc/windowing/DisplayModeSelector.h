/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayAdaptation.h"

#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace KODI::WINDOWING
{

//! Values read from Kodi's existing display adaptation settings. The integer retains the
//! persisted setting contract (0=Off, 1=Always, 2=On start/stop, 3=On start).
struct DisplayAdaptationSettingsValues
{
  int refreshAdjustmentSetting{2};
  std::vector<std::string> resolutionWhitelist;
  bool doubleRefreshRatePreferred{};
  bool allowThreeToTwoPulldown{};
  std::vector<AdvancedDisplayRefreshOverride> advancedOverrides;
  bool automaticHdr{};
  bool automaticSdr{};

  bool operator==(const DisplayAdaptationSettingsValues&) const = default;
};

//! Tracks changes only to the relevant existing settings. This is not a playback/session ID.
class DisplayAdaptationPolicyRevisionTracker
{
public:
  [[nodiscard]] std::optional<DisplayAdaptationPolicyRevision> Observe(
      const DisplayAdaptationSettingsValues& values);

private:
  std::mutex m_mutex;
  std::optional<DisplayAdaptationSettingsValues> m_lastValues;
  std::uint64_t m_revision{};
};

//! Resolve a legacy whitelist value to an exact width/height/milli-Hz key.
struct LegacyPhysicalModeValue
{
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  bool operator==(const LegacyPhysicalModeValue&) const = default;
};

//! One persisted numerical whitelist option and all exact physical identities represented by
//! it. Multiple candidates remain distinct; the projection is not an equivalence assertion.
struct LegacyPhysicalModeWhitelistOption
{
  LegacyPhysicalModeValue numericalValue;
  std::string persistedValue;
  std::vector<QualifiedPhysicalDisplayMode> nativeCandidates;

  [[nodiscard]] bool HasAmbiguousNativeIdentities() const noexcept
  {
    return nativeCandidates.size() > 1;
  }
};

[[nodiscard]] std::optional<LegacyPhysicalModeValue> ParseLegacyPhysicalModeValue(
    const std::string& value);
[[nodiscard]] std::optional<std::string> FormatLegacyPhysicalModeValue(
    const PhysicalDisplayMode& mode);
[[nodiscard]] std::vector<LegacyPhysicalModeWhitelistOption>
ProjectLegacyPhysicalModeWhitelistOptions(const QualifiedPhysicalModeInventory& inventory);

[[nodiscard]] std::optional<DisplayAdaptationPolicy> BuildDisplayAdaptationPolicy(
    const DisplayAdaptationSettingsValues& values,
    DisplayAdaptationPolicyRevision revision,
    const QualifiedPhysicalDisplaySnapshot* snapshot);

[[nodiscard]] inline std::optional<DisplayAdaptationPolicy> BuildDisplayAdaptationPolicy(
    const DisplayAdaptationSettingsValues& values,
    DisplayAdaptationPolicyRevision revision,
    const std::optional<QualifiedPhysicalDisplaySnapshot>& snapshot)
{
  return BuildDisplayAdaptationPolicy(values, revision, snapshot ? &*snapshot : nullptr);
}

//! One millihertz accommodates integer-mHz native catalogue quantization while keeping
//! 24/1 and 24000/1001 distinct.
inline constexpr std::uint64_t DISPLAY_CADENCE_TOLERANCE_MILLIHZ = 1;
inline constexpr auto DISPLAY_MODE_OBSERVATION_MAX_AGE = std::chrono::hours{24};

[[nodiscard]] PhysicalDisplayModeSelectionDecision SelectQualifiedPhysicalDisplayMode(
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const PlaybackVideoContentEvidence& content,
    const DisplayAdaptationPolicy& policy,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::duration maximumObservationAge = DISPLAY_MODE_OBSERVATION_MAX_AGE);

} // namespace KODI::WINDOWING
