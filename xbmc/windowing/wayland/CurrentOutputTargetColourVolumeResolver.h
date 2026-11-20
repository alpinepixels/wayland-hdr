#pragma once

#include "CurrentOutputColourPublication.h"

#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class CurrentOutputTargetColourVolumeStatus
{
  AVAILABLE,
  INCOMPLETE,
  STALE,
  UNQUALIFIED,
  UNSUPPORTED
};

// These are compositor-reported image-description quantities.
// Neither the primary maximum nor the target maximum is a measured
// physical-display peak or permission to change video output policy.
struct CurrentOutputTargetColourVolume
{
  uint32_t outputGlobalName{};
  uint64_t outputLifetimeGeneration{};
  uint64_t queryGeneration{};
  uint64_t semanticGeneration{};

  CurrentOutputColourClassification classification{
      CurrentOutputColourClassification::NOT_DETERMINED};

  // Primary colour-volume description and reference white.
  float primaryMinimumNits{};
  float primaryMaximumNits{};
  float referenceWhiteNits{};

  // Distinct target colour-volume description.
  float targetMinimumNits{};
  float targetMaximumNits{};
};

struct CurrentOutputTargetColourVolumeResult
{
  CurrentOutputTargetColourVolumeStatus status{
      CurrentOutputTargetColourVolumeStatus::INCOMPLETE};
  std::optional<CurrentOutputTargetColourVolume> volume;

  [[nodiscard]] bool IsAvailable() const noexcept
  {
    return status == CurrentOutputTargetColourVolumeStatus::AVAILABLE &&
           volume.has_value();
  }
};

// Pure resolver. No Wayland dispatch, policy publication, output
// mutation, display-capability promotion or presentation authority.
[[nodiscard]] inline CurrentOutputTargetColourVolumeResult
ResolveCurrentOutputTargetColourVolume(
    const CurrentOutputColourPublicationSnapshot& publication,
    const WaylandCurrentOutputCapabilityQuerySnapshot& query) noexcept
{
  using Status = CurrentOutputTargetColourVolumeStatus;
  using Freshness = CurrentOutputColourFreshness;
  using QueryStatus = WaylandCurrentOutputCapabilityQueryStatus;
  using Classification = CurrentOutputColourClassification;

  if (publication.freshness == Freshness::PREVIOUS_OUTPUT ||
      publication.freshness == Freshness::REFRESHING)
    return {Status::STALE, std::nullopt};

  if (publication.freshness != Freshness::CURRENT ||
      !publication.observation)
    return {Status::INCOMPLETE, std::nullopt};

  const auto& observation = *publication.observation;

  // A completed observation is only current for the exact query
  // that produced it, including the physical output lifetime.
  if (query.status != QueryStatus::READY ||
      query.outputGlobalName == 0 ||
      query.outputLifetimeGeneration == 0 ||
      query.queryGeneration == 0 ||
      observation.outputGlobalName != query.outputGlobalName ||
      observation.outputLifetimeGeneration != query.outputLifetimeGeneration ||
      observation.queryGeneration != query.queryGeneration)
    return {Status::STALE, std::nullopt};

  if (publication.profile !=
      CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118)
    return {Status::UNQUALIFIED, std::nullopt};

  const auto& facts = observation.facts;

  if (facts.icc || facts.powerTransfer)
    return {Status::UNSUPPORTED, std::nullopt};

  if (!facts.namedTransfer || !facts.namedPrimaries ||
      !facts.hasLuminances || !facts.hasTargetLuminance)
    return {Status::INCOMPLETE, std::nullopt};

  if (facts.maxLuminance == 0 || facts.referenceLuminance == 0 ||
      facts.targetMaximumLuminance == 0 ||
      facts.referenceLuminance > facts.maxLuminance)
    return {Status::UNSUPPORTED, std::nullopt};

  constexpr float scale = 1.0F / 10000.0F;
  const float primaryMin = facts.minLuminanceTimes10000 * scale;
  const float primaryMax = static_cast<float>(facts.maxLuminance);
  const float targetMin = facts.targetMinimumLuminanceTimes10000 * scale;
  const float targetMax = static_cast<float>(facts.targetMaximumLuminance);

  if (!std::isfinite(primaryMin) || !std::isfinite(primaryMax) ||
      !std::isfinite(targetMin) || !std::isfinite(targetMax) ||
      primaryMin > primaryMax || targetMin > targetMax)
    return {Status::UNSUPPORTED, std::nullopt};

  // An explicit test reference profile does not qualify arbitrary
  // KWin outputs. Require the exact existing B2 classifier result
  // and independently reproduce that classification from the facts.
  const auto checked = ClassifyCurrentOutputColour(
      facts, publication.profile);

  if (checked.classification != publication.result.classification ||
      checked.reason != publication.result.reason ||
      (checked.classification != Classification::SDR_CLASSIFIED &&
       checked.classification != Classification::HDR_CLASSIFIED))
    return {Status::UNQUALIFIED, std::nullopt};

  CurrentOutputTargetColourVolume volume;
  volume.outputGlobalName = observation.outputGlobalName;
  volume.outputLifetimeGeneration = observation.outputLifetimeGeneration;
  volume.queryGeneration = observation.queryGeneration;
  volume.semanticGeneration = publication.semanticGeneration;
  volume.classification = checked.classification;

  volume.primaryMinimumNits = primaryMin;
  volume.primaryMaximumNits = primaryMax;
  volume.referenceWhiteNits =
      static_cast<float>(facts.referenceLuminance);

  volume.targetMinimumNits = targetMin;
  volume.targetMaximumNits = targetMax;

  return {Status::AVAILABLE, volume};
}

} // namespace KODI::WINDOWING::WAYLAND
