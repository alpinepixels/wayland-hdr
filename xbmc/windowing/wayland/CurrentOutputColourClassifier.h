#pragma once

#include "ColorManager.h"

namespace KODI::WINDOWING::WAYLAND
{
// Classification is evidence only, never HDR policy or presentation authority.
enum class CurrentOutputColourClassification
{
  SDR_CLASSIFIED,
  HDR_CLASSIFIED,
  NOT_DETERMINED,
  NO_OBSERVATION
};

enum class CurrentOutputColourReason
{
  NO_OBSERVATION,
  PROFILE_NOT_QUALIFIED,
  INCOMPLETE_INFORMATION,
  UNSUPPORTED_CHARACTERISTICS,
  INVALID_LUMINANCE,
  NO_QUALIFIED_SIGNATURE,
  QUALIFIED_SDR_SIGNATURE,
  QUALIFIED_HDR_SIGNATURE
};

enum class CurrentOutputColourEvidenceProfile
{
  UNQUALIFIED,
  KWIN_REFERENCE_20261118
};

struct CurrentOutputColourClassificationResult
{
  CurrentOutputColourClassification classification{
      CurrentOutputColourClassification::NOT_DETERMINED};
  CurrentOutputColourReason reason{
      CurrentOutputColourReason::PROFILE_NOT_QUALIFIED};
  friend bool operator==(const CurrentOutputColourClassificationResult&,
                         const CurrentOutputColourClassificationResult&) = default;
};

// B1 validates observation lifetime and query identity.
// This pure classifier only accepts completed facts.
// B2-C will represent NO_OBSERVATION at the publication boundary.
// Explicit KWin reference values are fixtures, NOT general HDR thresholds.
[[nodiscard]] inline CurrentOutputColourClassificationResult
ClassifyCurrentOutputColour(
    const WaylandCurrentOutputImageDescriptionFacts& facts,
    CurrentOutputColourEvidenceProfile profile) noexcept
{
  using Class = CurrentOutputColourClassification;
  using Reason = CurrentOutputColourReason;
  if (profile != CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118)
    return {Class::NOT_DETERMINED, Reason::PROFILE_NOT_QUALIFIED};
  if (!facts.namedTransfer || !facts.namedPrimaries || !facts.hasLuminances ||
      !facts.hasTargetLuminance)
    return {Class::NOT_DETERMINED, Reason::INCOMPLETE_INFORMATION};
  if (facts.icc || facts.powerTransfer)
    return {Class::NOT_DETERMINED, Reason::UNSUPPORTED_CHARACTERISTICS};
  if (facts.maxLuminance == 0 || facts.referenceLuminance == 0 ||
      facts.referenceLuminance > facts.maxLuminance)
    return {Class::NOT_DETERMINED, Reason::INVALID_LUMINANCE};
  // Native KWin reference observations, 18 November 2026.
  // transfer=2 (gamma 2.2), primaries=1 (BT.709), primaries=6 (BT.2020)
  // Exact native reference signatures only. Primary and target luminance
  // are independent facts; neither implies physical display HDR signalling.
  if (facts.transfer == 2 && facts.primaries == 1 &&
      facts.minLuminanceTimes10000 == 100 &&
      facts.maxLuminance == 200 && facts.referenceLuminance == 200 &&
      facts.targetMinimumLuminanceTimes10000 == 100 &&
      facts.targetMaximumLuminance == 200)
    return {Class::SDR_CLASSIFIED, Reason::QUALIFIED_SDR_SIGNATURE};
  if (facts.transfer == 2 && facts.primaries == 6 &&
      facts.minLuminanceTimes10000 == 0 &&
      facts.maxLuminance == 1900 && facts.referenceLuminance == 970 &&
      facts.targetMinimumLuminanceTimes10000 == 50 &&
      facts.targetMaximumLuminance == 1900)
    return {Class::HDR_CLASSIFIED, Reason::QUALIFIED_HDR_SIGNATURE};
  return {Class::NOT_DETERMINED, Reason::NO_QUALIFIED_SIGNATURE};
}
} // namespace KODI::WINDOWING::WAYLAND
