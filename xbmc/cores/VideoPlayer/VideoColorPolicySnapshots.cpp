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

bool SameCapabilities(const CHDRCapabilities& left, const CHDRCapabilities& right)
{
  return left.SupportsHDR10() == right.SupportsHDR10() &&
         left.SupportsHLG() == right.SupportsHLG() &&
         left.SupportsHDR10Plus() == right.SupportsHDR10Plus() &&
         left.SupportsDolbyVision() == right.SupportsDolbyVision();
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
  return renderer.generation != 0 && display.generation != 0 && settings.generation != 0 &&
         (!hasOutputEnvironment ||
          (outputEnvironment.Identity().IsValid() &&
           outputEnvironment.displayGeneration == display.generation));
}

bool HasSameRendererColorCapabilities(const RendererColorCapabilities& left,
                                      const RendererColorCapabilities& right)
{
  return left.sourceImport == right.sourceImport && left.dolbyVision == right.dolbyVision &&
         left.renderTargetMode == right.renderTargetMode && left.hlg == right.hlg &&
         left.hdr10Plus == right.hdr10Plus && left.pqToneMapping == right.pqToneMapping &&
         left.toneMapMethods == right.toneMapMethods &&
         left.qualifiedOperations == right.qualifiedOperations &&
         left.hdr10SignalContainment == right.hdr10SignalContainment &&
         left.peakDetection == right.peakDetection &&
         left.scalerPresets == right.scalerPresets &&
         left.pictureAdjustments == right.pictureAdjustments &&
         left.debanding == right.debanding &&
         left.nativePlatformPresentation == right.nativePlatformPresentation;
}

bool HasSameDisplayColorCapabilities(const DisplayColorCapabilities& left,
                                     const DisplayColorCapabilities& right)
{
  return left.capabilityQueryStatus == right.capabilityQueryStatus &&
         left.hdrOutputRouteEnabled == right.hdrOutputRouteEnabled &&
         left.pqBt2020 == right.pqBt2020 &&
         left.compositorOutputHdrState == right.compositorOutputHdrState &&
         left.hlg == right.hlg && left.hdr10Plus == right.hdr10Plus &&
         left.nativeDolbyVision == right.nativeDolbyVision &&
         SameOptionalFloat(left.minimumLuminanceNits, right.minimumLuminanceNits) &&
         SameOptionalFloat(left.peakLuminanceNits, right.peakLuminanceNits) &&
         left.luminanceSource == right.luminanceSource;
}

namespace
{
bool HasSameDisplayColorPolicyCapabilities(const DisplayColorCapabilities& left,
                                          const DisplayColorCapabilities& right)
{
  // The compositor witness remains part of each published snapshot. It changes the policy
  // generation only when the HDR route is enabled and the compositor specifically witnesses
  // SDR, which is the condition that changes the selected output policy.
  auto leftPolicy = left;
  auto rightPolicy = right;
  const auto policyRelevantWitness = [](const DisplayColorCapabilities& display)
  {
    return display.hdrOutputRouteEnabled &&
                   display.compositorOutputHdrState == std::optional<bool>{false}
               ? std::optional<bool>{false}
               : std::optional<bool>{true};
  };
  leftPolicy.compositorOutputHdrState = policyRelevantWitness(left);
  rightPolicy.compositorOutputHdrState = policyRelevantWitness(right);
  return HasSameDisplayColorCapabilities(leftPolicy, rightPolicy);
}
} // namespace

VideoColorPolicySettings NormalizeVideoColorPolicySettings(VideoColorPolicySettings settings)
{
  settings.generation = 0;
  if (!std::isfinite(settings.toneMapParameter) ||
      settings.toneMapMethod == VideoToneMapMethod::OFF)
    settings.toneMapParameter = 1.0F;
  return settings;
}

DisplayColorCapabilities MakeConservativeDisplayColorCapabilities(
    const DisplayCapabilityQuery& query, bool hdrOutputRouteEnabled)
{
  DisplayColorCapabilities display;
  display.capabilityQueryStatus = query.status;
  display.hdrOutputRouteEnabled = query.status == DisplayCapabilityQueryStatus::AVAILABLE && hdrOutputRouteEnabled;
  display.pqBt2020 = query.capabilities.SupportsHDR10();
  if (display.hdrOutputRouteEnabled && display.pqBt2020)
  {
    if (query.peakLuminanceNits)
    {
      display.minimumLuminanceNits = query.minimumLuminanceNits;
      display.peakLuminanceNits = query.peakLuminanceNits;
      display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
    }
    else
    {
      // The Wayland colour-management protocol advertises PQ support but not
      // trustworthy active-output luminance. Keep the existing named fallback
      // rather than claiming that the query supplied a physical peak.
      display.peakLuminanceNits = CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS;
      display.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;
    }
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
         normalizedLeft.toneMapParameter == normalizedRight.toneMapParameter &&
         normalizedLeft.peakDetectionPreference ==
             normalizedRight.peakDetectionPreference;
}

bool HasSameVideoProcessingPreferences(const VideoColorPolicySettings& left,
                                       const VideoColorPolicySettings& right)
{
  return left.scalerPreset == right.scalerPreset && left.debandPreset == right.debandPreset &&
         left.pictureAdjustment == right.pictureAdjustment;
}

bool HasSameOutputEnvironmentSnapshot(const OutputEnvironmentSnapshot& left,
                                      const OutputEnvironmentSnapshot& right)
{
  return HasSameOutputEnvironmentDisplayFacts(left, right) &&
         HasSameOutputEnvironmentPolicyFacts(left, right);
}

bool HasSameOutputEnvironmentDisplayFacts(const OutputEnvironmentSnapshot& left,
                                          const OutputEnvironmentSnapshot& right)
{
  return left.hdrOutputRouteEnabled == right.hdrOutputRouteEnabled &&
         left.displayQuery.status == right.displayQuery.status &&
         SameCapabilities(left.displayQuery.capabilities, right.displayQuery.capabilities) &&
         SameOptionalFloat(left.displayQuery.minimumLuminanceNits,
                           right.displayQuery.minimumLuminanceNits) &&
         SameOptionalFloat(left.displayQuery.peakLuminanceNits,
                           right.displayQuery.peakLuminanceNits);
}

bool HasSameOutputEnvironmentPolicyFacts(const OutputEnvironmentSnapshot& left,
                                         const OutputEnvironmentSnapshot& right)
{
  return left.rangeStatus == right.rangeStatus && left.range == right.range &&
         left.guiReferenceWhiteStatus == right.guiReferenceWhiteStatus &&
         SameOptionalFloat(left.guiReferenceWhiteNits, right.guiReferenceWhiteNits) &&
         left.guiReferenceWhiteProvenance == right.guiReferenceWhiteProvenance;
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
  // Keep the standalone output-environment value aligned with the authoritative display-policy
  // snapshot. Consumers compare this immutable environment independently of the full snapshot.
  if (candidate.hasOutputEnvironment)
    candidate.outputEnvironment.hdrOutputRouteEnabled = candidate.display.hdrOutputRouteEnabled;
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
        HasSameDisplayColorPolicyCapabilities(candidate.display, m_published->display) &&
                candidate.hasOutputEnvironment == m_published->hasOutputEnvironment &&
                (!candidate.hasOutputEnvironment ||
                 HasSameOutputEnvironmentDisplayFacts(candidate.outputEnvironment,
                                                       m_published->outputEnvironment))
            ? m_published->display.generation
            : NextSemanticGeneration(m_published->display.generation);
    candidate.settings.generation =
        HasSameVideoColorPolicySettings(candidate.settings, m_published->settings) &&
                candidate.hasOutputEnvironment == m_published->hasOutputEnvironment &&
                (!candidate.hasOutputEnvironment ||
                 HasSameOutputEnvironmentPolicyFacts(candidate.outputEnvironment,
                                                      m_published->outputEnvironment))
            ? m_published->settings.generation
            : NextSemanticGeneration(m_published->settings.generation);
  }

  if (candidate.hasOutputEnvironment)
  {
    const bool sameEnvironmentSettings =
        m_state == VideoColorPolicySnapshotAuthorityState::CURRENT && m_published &&
        candidate.hasOutputEnvironment == m_published->hasOutputEnvironment &&
        (!candidate.hasOutputEnvironment ||
         HasSameOutputEnvironmentPolicyFacts(candidate.outputEnvironment,
                                             m_published->outputEnvironment));
    m_outputEnvironmentSettingsGeneration =
        sameEnvironmentSettings ? m_outputEnvironmentSettingsGeneration
                                : NextSemanticGeneration(m_outputEnvironmentSettingsGeneration);
    candidate.outputEnvironment.displayGeneration = candidate.display.generation;
    candidate.outputEnvironment.settingsGeneration = m_outputEnvironmentSettingsGeneration;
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
  const char* const compositorHdrWitness =
      snapshots.display.compositorOutputHdrState
          ? (*snapshots.display.compositorOutputHdrState ? "HDR" : "SDR")
          : "UNKNOWN";
  return StringUtils::Format(
      "rendererGen={} import={} targetMode={} dv={} hlg={} hdr10plus={} pqToneMap={} toneMaps={} "
      "hdr10Containment={} peakDetectCap={} native={} "
      "displayGen={} hdrRoute={} pqCapability={} compositorHdrWitness={} hlg={} hdr10plus={} dv={} min={} peak={} peakSource={} "
      "settingsGen={} rendererPref={} "
      "hdrPref={} p81={} toneMap={} peakDetect={}",
      snapshots.renderer.generation, static_cast<int>(snapshots.renderer.sourceImport),
      static_cast<int>(snapshots.renderer.renderTargetMode),
      static_cast<int>(snapshots.renderer.dolbyVision), static_cast<int>(snapshots.renderer.hlg),
      static_cast<int>(snapshots.renderer.hdr10Plus), snapshots.renderer.pqToneMapping,
      snapshots.renderer.toneMapMethods
          ? static_cast<int>(*snapshots.renderer.toneMapMethods)
          : -1,
      snapshots.renderer.hdr10SignalContainment, snapshots.renderer.peakDetection,
      snapshots.renderer.nativePlatformPresentation, snapshots.display.generation,
      snapshots.display.hdrOutputRouteEnabled, snapshots.display.pqBt2020,
      compositorHdrWitness, static_cast<int>(snapshots.display.hlg), snapshots.display.hdr10Plus,
      snapshots.display.nativeDolbyVision, snapshots.display.minimumLuminanceNits.value_or(0.0F),
      snapshots.display.peakLuminanceNits.value_or(0.0F),
      static_cast<int>(snapshots.display.luminanceSource), snapshots.settings.generation,
      static_cast<int>(snapshots.settings.rendererPreference),
      static_cast<int>(snapshots.settings.hdrOutputPreference),
      static_cast<int>(snapshots.settings.p81ReshapePreference),
      static_cast<int>(snapshots.settings.toneMapMethod),
      static_cast<int>(snapshots.settings.peakDetectionPreference));
}

VideoColorPolicySnapshots VideoColorPolicyAuthority::Publish(
    VideoColorPolicySnapshots candidate)
{
  std::scoped_lock lock(m_mutex);
  return m_owner.Publish(std::move(candidate));
}

VideoAuthorityTargetResult VideoColorPolicyAuthority::Revoke(
    const VideoAuthorityRevocationRequest& request,
    const VideoColorPolicySnapshotAuthorityTuple& expectedCurrent)
{
  std::scoped_lock lock(m_mutex);
  return m_owner.Revoke(request, expectedCurrent);
}

std::optional<VideoColorPolicySnapshots> VideoColorPolicyAuthority::GetPublished() const
{
  std::scoped_lock lock(m_mutex);
  return m_owner.GetPublished();
}

std::optional<VideoColorPolicySnapshots> VideoColorPolicyAuthority::GetLastPublished() const
{
  std::scoped_lock lock(m_mutex);
  return m_owner.GetLastPublished();
}

VideoColorPolicySnapshotAuthorityState VideoColorPolicyAuthority::GetAuthorityState() const
{
  std::scoped_lock lock(m_mutex);
  return m_owner.GetAuthorityState();
}

} // namespace KODI::VIDEO
