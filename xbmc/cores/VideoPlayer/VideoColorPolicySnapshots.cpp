/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoColorPolicySnapshots.h"

#include "utils/HDRCapabilities.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace KODI::VIDEO
{

namespace
{
bool SameOptionalFloat(const std::optional<float>& left, const std::optional<float>& right)
{
  return left.has_value() == right.has_value() && (!left || *left == *right);
}

VideoAuthorityTargetResult NoPolicyInputObligation()
{
  return {VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY,
          VideoAuthorityTargetOutcome::NO_OBLIGATION, VideoAuthorityTargetObligation::NONE,
          VideoAuthorityTargetFailureReason::NONE, std::nullopt};
}

VideoAuthorityTargetResult FailedPolicyInputRevocation()
{
  return {VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY,
          VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::LOGICAL_AUTHORITY,
          VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
}
} // namespace

VideoColorPolicySnapshotAuthorityTuple GetAuthorityTuple(const VideoColorPolicySnapshots& snapshots)
{
  return {snapshots.renderer.generation, snapshots.display.generation,
          snapshots.settings.generation};
}

bool VideoColorPolicySnapshots::HasValidGenerations() const
{
  return renderer.generation != 0 && display.generation != 0 && settings.generation != 0;
}

bool HasSameRendererColorCapabilities(const RendererColorCapabilities& left,
                                      const RendererColorCapabilities& right)
{
  return left.sourceImport == right.sourceImport && left.dolbyVision == right.dolbyVision &&
         left.hlg == right.hlg && left.hdr10Plus == right.hdr10Plus &&
         left.pqToneMapping == right.pqToneMapping &&
         left.nativePlatformPresentation == right.nativePlatformPresentation;
}

bool HasSameDisplayColorCapabilities(const DisplayColorCapabilities& left,
                                     const DisplayColorCapabilities& right)
{
  return left.hdrEnabled == right.hdrEnabled && left.pqBt2020 == right.pqBt2020 &&
         left.hlg == right.hlg && left.hdr10Plus == right.hdr10Plus &&
         left.nativeDolbyVision == right.nativeDolbyVision &&
         SameOptionalFloat(left.minimumLuminanceNits, right.minimumLuminanceNits) &&
         SameOptionalFloat(left.peakLuminanceNits, right.peakLuminanceNits) &&
         left.luminanceSource == right.luminanceSource;
}

VideoColorPolicySettings NormalizeVideoColorPolicySettings(VideoColorPolicySettings settings)
{
  settings.generation = 0;
  if (!std::isfinite(settings.toneMapParameter) ||
      settings.toneMapMethod == VideoToneMapMethod::OFF)
    settings.toneMapParameter = 1.0F;
  return settings;
}

DisplayColorCapabilities MakeConservativeDisplayColorCapabilities(
    const CHDRCapabilities& capabilities, bool hdrEnabled)
{
  DisplayColorCapabilities display;
  display.hdrEnabled = hdrEnabled;
  display.pqBt2020 = capabilities.SupportsHDR10();
  if (display.hdrEnabled && display.pqBt2020)
  {
    // The current Wayland colour-management protocol adapter advertises PQ support but does not
    // expose trustworthy active-output luminance. Publish a conservative generic HDR10 target
    // explicitly rather than leaving successful qualified HDR requests with an unknown peak.
    display.peakLuminanceNits = CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS;
    display.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  }
  // Display advertisement alone does not prove an implemented native end-to-end path.
  return display;
}

bool IsHdrPolicyOutputEnabled(const CHDRCapabilities& capabilities,
                              bool outputActive,
                              bool settingEnabled)
{
  return outputActive || (settingEnabled && capabilities.SupportsHDR10());
}

bool HasSameVideoColorPolicySettings(const VideoColorPolicySettings& left,
                                     const VideoColorPolicySettings& right)
{
  const auto normalizedLeft = NormalizeVideoColorPolicySettings(left);
  const auto normalizedRight = NormalizeVideoColorPolicySettings(right);
  return normalizedLeft.rendererPreference == normalizedRight.rendererPreference &&
         normalizedLeft.hdrOutputPreference == normalizedRight.hdrOutputPreference &&
         normalizedLeft.p81ReshapePreference == normalizedRight.p81ReshapePreference &&
         normalizedLeft.toneMapMethod == normalizedRight.toneMapMethod &&
         normalizedLeft.toneMapParameter == normalizedRight.toneMapParameter;
}

uint64_t NextSemanticGeneration(uint64_t current)
{
  if (current == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("video color semantic generation exhausted");
  return current + 1;
}

VideoColorPolicySnapshots VideoColorPolicySnapshotOwner::Publish(
    VideoColorPolicySnapshots candidate)
{
  candidate.settings = NormalizeVideoColorPolicySettings(candidate.settings);
  if (m_state == VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED)
  {
    candidate.renderer.generation = 1;
    candidate.display.generation = 1;
    candidate.settings.generation = 1;
  }
  else if (m_state == VideoColorPolicySnapshotAuthorityState::REVOKED)
  {
    if (!m_lastPublished || !m_lastPublished->HasValidGenerations())
      throw std::logic_error("revoked video color policy snapshot authority has no history");
    candidate.renderer.generation = NextSemanticGeneration(m_lastPublished->renderer.generation);
    candidate.display.generation = NextSemanticGeneration(m_lastPublished->display.generation);
    candidate.settings.generation = NextSemanticGeneration(m_lastPublished->settings.generation);
  }
  else
  {
    if (!m_published || !m_published->HasValidGenerations())
      throw std::logic_error("current video color policy snapshot authority is malformed");
    candidate.renderer.generation =
        HasSameRendererColorCapabilities(candidate.renderer, m_published->renderer)
            ? m_published->renderer.generation
            : NextSemanticGeneration(m_published->renderer.generation);
    candidate.display.generation =
        HasSameDisplayColorCapabilities(candidate.display, m_published->display)
            ? m_published->display.generation
            : NextSemanticGeneration(m_published->display.generation);
    candidate.settings.generation =
        HasSameVideoColorPolicySettings(candidate.settings, m_published->settings)
            ? m_published->settings.generation
            : NextSemanticGeneration(m_published->settings.generation);
  }

  m_published = candidate;
  m_lastPublished = candidate;
  m_state = VideoColorPolicySnapshotAuthorityState::CURRENT;
  return candidate;
}

VideoAuthorityTargetResult VideoColorPolicySnapshotOwner::Revoke(
    const VideoAuthorityRevocationRequest& request,
    const VideoColorPolicySnapshotAuthorityTuple& expectedCurrent)
{
  if (ValidateVideoAuthorityRevocationRequest(request) !=
      VideoAuthorityRevocationValidationStatus::VALID)
    return FailedPolicyInputRevocation();

  const auto* rules = GetVideoAuthorityRevocationTargetRules(request.event);
  if (!rules)
    return FailedPolicyInputRevocation();
  const bool applicable = std::any_of(
      rules->begin(), rules->end(), [](const auto& rule)
      { return rule.target == VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY; });
  if (!applicable)
    return NoPolicyInputObligation();

  if (m_state == VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED ||
      m_state == VideoColorPolicySnapshotAuthorityState::REVOKED)
  {
    if (m_published)
      return FailedPolicyInputRevocation();
    return NoPolicyInputObligation();
  }
  if (!expectedCurrent.IsValid())
    return FailedPolicyInputRevocation();
  if (!m_published || !m_published->HasValidGenerations() || !m_lastPublished ||
      GetAuthorityTuple(*m_published) != GetAuthorityTuple(*m_lastPublished))
    return FailedPolicyInputRevocation();
  if (GetAuthorityTuple(*m_published) != expectedCurrent)
    return NoPolicyInputObligation();

  m_published.reset();
  m_state = VideoColorPolicySnapshotAuthorityState::REVOKED;
  return {VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY,
          VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
          VideoAuthorityTargetObligation::LOGICAL_AUTHORITY,
          VideoAuthorityTargetFailureReason::NONE, std::nullopt};
}

std::string ToString(const VideoColorPolicySnapshots& snapshots)
{
  return StringUtils::Format(
      "rendererGen={} import={} dv={} hlg={} hdr10plus={} pqToneMap={} native={} "
      "displayGen={} hdr={} pq={} hlg={} hdr10plus={} dv={} min={} peak={} peakSource={} "
      "settingsGen={} rendererPref={} "
      "hdrPref={} p81={} toneMap={}",
      snapshots.renderer.generation, static_cast<int>(snapshots.renderer.sourceImport),
      static_cast<int>(snapshots.renderer.dolbyVision), static_cast<int>(snapshots.renderer.hlg),
      static_cast<int>(snapshots.renderer.hdr10Plus), snapshots.renderer.pqToneMapping,
      snapshots.renderer.nativePlatformPresentation, snapshots.display.generation,
      snapshots.display.hdrEnabled, snapshots.display.pqBt2020,
      static_cast<int>(snapshots.display.hlg), snapshots.display.hdr10Plus,
      snapshots.display.nativeDolbyVision, snapshots.display.minimumLuminanceNits.value_or(0.0F),
      snapshots.display.peakLuminanceNits.value_or(0.0F),
      static_cast<int>(snapshots.display.luminanceSource), snapshots.settings.generation,
      static_cast<int>(snapshots.settings.rendererPreference),
      static_cast<int>(snapshots.settings.hdrOutputPreference),
      static_cast<int>(snapshots.settings.p81ReshapePreference),
      static_cast<int>(snapshots.settings.toneMapMethod));
}

} // namespace KODI::VIDEO
