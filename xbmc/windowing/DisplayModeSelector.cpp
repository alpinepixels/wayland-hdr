/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplayModeSelector.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <tuple>

namespace KODI::WINDOWING
{
namespace
{
struct ExpectedMilliHz
{
  std::uint64_t whole{};
  std::uint64_t remainder{};
  std::uint64_t denominator{1};
};

// Returns floor(a*b/d) and its remainder without forming a*b. The quotient is exact and the
// routine fails closed if it cannot be represented in uint64_t.
bool MultiplyDivide(std::uint64_t a,
                    std::uint64_t b,
                    std::uint64_t d,
                    std::uint64_t& quotient,
                    std::uint64_t& remainder)
{
  if (d == 0)
    return false;

  quotient = 0;
  remainder = 0;
  const auto addRemainder = [&](std::uint64_t add, std::uint64_t& q, std::uint64_t& r)
  {
    if (add == 0)
      return true;
    if (r >= d - add)
    {
      r -= d - add;
      if (q == std::numeric_limits<std::uint64_t>::max())
        return false;
      ++q;
    }
    else
      r += add;
    return true;
  };

  const std::uint64_t wholeAdd = a / d;
  const std::uint64_t remainderAdd = a % d;
  for (int bit = 63; bit >= 0; --bit)
  {
    if (quotient > std::numeric_limits<std::uint64_t>::max() / 2)
      return false;
    quotient *= 2;
    if (remainder >= d - remainder)
    {
      remainder -= d - remainder;
      if (quotient == std::numeric_limits<std::uint64_t>::max())
        return false;
      ++quotient;
    }
    else
      remainder += remainder;

    if (((b >> bit) & 1u) == 0)
      continue;
    if (wholeAdd > std::numeric_limits<std::uint64_t>::max() - quotient)
      return false;
    quotient += wholeAdd;
    if (!addRemainder(remainderAdd, quotient, remainder))
      return false;
  }
  return true;
}

std::optional<ExpectedMilliHz> CadenceAtMultiple(const ExactPositiveRational& cadence,
                                                 std::uint64_t multiple)
{
  if (!cadence.IsValid() || multiple == 0)
    return std::nullopt;

  std::uint64_t numerator = cadence.numerator;
  std::uint64_t denominator = cadence.denominator;
  const auto rateDivisor = std::gcd(numerator, denominator);
  numerator /= rateDivisor;
  denominator /= rateDivisor;
  const auto multipleDivisor = std::gcd(multiple, denominator);
  multiple /= multipleDivisor;
  denominator /= multipleDivisor;

  std::uint64_t wholeHz{};
  std::uint64_t remainderHz{};
  if (!MultiplyDivide(numerator, multiple, denominator, wholeHz, remainderHz) ||
      wholeHz > std::numeric_limits<std::uint64_t>::max() / 1000)
    return std::nullopt;

  std::uint64_t fractionalMilliHz{};
  std::uint64_t fractionalRemainder{};
  if (!MultiplyDivide(remainderHz, 1000, denominator, fractionalMilliHz, fractionalRemainder))
    return std::nullopt;
  const auto wholeMilliHz = wholeHz * 1000;
  if (fractionalMilliHz > std::numeric_limits<std::uint64_t>::max() - wholeMilliHz)
    return std::nullopt;
  return ExpectedMilliHz{wholeMilliHz + fractionalMilliHz, fractionalRemainder, denominator};
}

std::optional<ExpectedMilliHz> ThreeToTwoCadence(const ExactPositiveRational& cadence)
{
  if (!cadence.IsValid())
    return std::nullopt;
  std::uint64_t numerator = cadence.numerator;
  std::uint64_t denominator = cadence.denominator;
  const auto divisor = std::gcd(numerator, denominator);
  numerator /= divisor;
  denominator /= divisor;
  // 3:2 pulldown is 2.5 Hz per source frame: 1000 * 5 / 2.
  const auto scaleDivisor = std::gcd<std::uint64_t>(2500, denominator);
  const auto scale = 2500 / scaleDivisor;
  denominator /= scaleDivisor;
  std::uint64_t whole{};
  std::uint64_t remainder{};
  if (!MultiplyDivide(numerator, scale, denominator, whole, remainder))
    return std::nullopt;
  return ExpectedMilliHz{whole, remainder, denominator};
}

int CompareExpectedToInteger(const ExpectedMilliHz& expected, std::uint64_t observed)
{
  if (expected.whole < observed)
    return -1;
  if (expected.whole > observed)
    return 1;
  return expected.remainder == 0 ? 0 : 1;
}

bool WithinTolerance(const ExpectedMilliHz& expected,
                     std::uint64_t observed,
                     std::uint64_t tolerance)
{
  if (observed >= expected.whole)
  {
    const auto difference = observed - expected.whole;
    if (expected.remainder == 0)
      return difference <= tolerance;
    return tolerance != 0 && difference <= tolerance;
  }

  const auto difference = expected.whole - observed;
  return difference < tolerance || (difference == tolerance && expected.remainder == 0);
}

long double ErrorMilliHz(const ExpectedMilliHz& expected, std::uint64_t observed)
{
  const long double expectedValue =
      static_cast<long double>(expected.whole) +
      static_cast<long double>(expected.remainder) / static_cast<long double>(expected.denominator);
  return std::fabs(expectedValue - static_cast<long double>(observed));
}

struct CadenceMatch
{
  std::uint64_t multiple{};
  long double error{};
};

std::optional<CadenceMatch> FindIntegerCadenceMatch(const ExactPositiveRational& cadence,
                                                    std::uint64_t refreshMilliHz)
{
  std::uint64_t low = 0;
  std::uint64_t high = std::numeric_limits<std::uint64_t>::max();
  while (low < high)
  {
    const auto distance = high - low;
    const auto middle = low + distance / 2 + distance % 2;
    const auto expected = CadenceAtMultiple(cadence, middle);
    if (expected && CompareExpectedToInteger(*expected, refreshMilliHz) <= 0)
      low = middle;
    else
      high = middle - 1;
  }

  std::optional<CadenceMatch> best;
  const auto consider = [&](std::uint64_t multiple, std::optional<CadenceMatch>& candidate)
  {
    if (multiple == 0)
      return;
    const auto expected = CadenceAtMultiple(cadence, multiple);
    if (!expected || !WithinTolerance(*expected, refreshMilliHz, DISPLAY_CADENCE_TOLERANCE_MILLIHZ))
      return;
    const auto error = ErrorMilliHz(*expected, refreshMilliHz);
    if (!candidate || error < candidate->error ||
        (error == candidate->error && multiple < candidate->multiple))
      candidate = CadenceMatch{multiple, error};
  };
  consider(low, best);
  if (low != std::numeric_limits<std::uint64_t>::max())
    consider(low + 1, best);
  return best;
}

bool ModeInRefreshRange(const QualifiedPhysicalDisplayMode& mode,
                        const AdvancedDisplayRefreshOverride& overrideValue)
{
  const double refreshHz = static_cast<double>(mode.mode.refreshMilliHz) / 1000.0;
  return refreshHz >= static_cast<double>(overrideValue.refreshRateMinimumHz) &&
         refreshHz <= static_cast<double>(overrideValue.refreshRateMaximumHz);
}

bool ResolveNativeIdentity(const QualifiedPhysicalDisplaySnapshot& snapshot,
                           const QualifiedPhysicalDisplayMode& mode,
                           const QualifiedPhysicalDisplayMode& currentMode,
                           bool& ambiguous)
{
  std::vector<const QualifiedPhysicalDisplayMode*> sameNumericalMode;
  for (const auto& candidate : snapshot.inventory.modes)
  {
    if (candidate.mode.pixelExtent == mode.mode.pixelExtent &&
        candidate.mode.refreshMilliHz == mode.mode.refreshMilliHz)
      sameNumericalMode.push_back(&candidate);
  }
  if (sameNumericalMode.size() <= 1 || mode.SameMode(currentMode))
    return true;

  const auto preferredCount = std::count_if(
      sameNumericalMode.begin(), sameNumericalMode.end(),
      [](const auto* candidate) { return candidate->mode.preferred; });
  if (preferredCount == 1)
  {
    const auto preferred = std::find_if(
        sameNumericalMode.begin(), sameNumericalMode.end(),
        [](const auto* candidate) { return candidate->mode.preferred; });
    return (*preferred)->SameMode(mode);
  }
  ambiguous = true;
  return false;
}

std::optional<QualifiedPhysicalDisplayMode> FindOverrideMode(
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const QualifiedPhysicalDisplayMode& currentMode,
    const AdvancedDisplayRefreshOverride& overrideValue,
    bool& ambiguous)
{
  std::vector<QualifiedPhysicalDisplayMode> matches;
  for (const auto& mode : snapshot.inventory.modes)
  {
    if (mode.mode.pixelExtent != currentMode.mode.pixelExtent ||
        !ModeInRefreshRange(mode, overrideValue))
      continue;
    matches.push_back(mode);
  }
  if (matches.empty())
    return std::nullopt;
  std::erase_if(matches, [&](const auto& mode)
                { return !ResolveNativeIdentity(snapshot, mode, currentMode, ambiguous); });
  if (matches.empty())
    return std::nullopt;
  std::ranges::sort(matches,
                    [&](const auto& lhs, const auto& rhs)
                    {
                      const bool lhsCurrent = lhs.SameMode(currentMode);
                      const bool rhsCurrent = rhs.SameMode(currentMode);
                      if (lhsCurrent != rhsCurrent)
                        return lhsCurrent;
                      if (lhs.mode.refreshMilliHz != rhs.mode.refreshMilliHz)
                        return lhs.mode.refreshMilliHz < rhs.mode.refreshMilliHz;
                      return false;
                    });
  return matches.front();
}

PhysicalDisplayModeSelectionDecision Decision(
    DisplayModeSelectionAction action,
    DisplayModeSelectionReason reason,
    const PlaybackVideoContentEvidence& content,
    const DisplayAdaptationPolicy& policy,
    const QualifiedPhysicalDisplaySnapshot* snapshot,
    std::optional<QualifiedPhysicalDisplayMode> selected = std::nullopt,
    std::optional<std::uint64_t> multiple = std::nullopt,
    bool pulldown = false)
{
  PhysicalDisplayModeSelectionDecision result;
  result.action = action;
  result.reason = reason;
  result.selectedMode = std::move(selected);
  result.cadenceMultiple = multiple;
  result.usedThreeToTwoPulldown = pulldown;
  if (content.session.IsValid())
    result.session = content.session;
  if (content.contentRevision.IsValid())
    result.contentRevision = content.contentRevision;
  if (policy.revision.IsValid())
    result.policyRevision = policy.revision;
  if (snapshot)
  {
    result.output = snapshot->inventory.association;
    result.catalogue = snapshot->inventory.catalogue;
  }
  return result;
}

bool IsCurrentGeometry(const QualifiedPhysicalDisplayMode& candidate,
                       const QualifiedPhysicalDisplayMode& current)
{
  return candidate.mode.pixelExtent == current.mode.pixelExtent;
}

struct Candidate
{
  QualifiedPhysicalDisplayMode mode;
  std::uint64_t multiple{};
  bool pulldown{};
  long double error{};
};

void SortCadenceCandidates(std::vector<Candidate>& candidates,
                           const QualifiedPhysicalDisplayMode& current,
                           bool preferDouble)
{
  std::ranges::sort(
      candidates,
      [&](const Candidate& lhs, const Candidate& rhs)
      {
        const bool lhsGeometry = IsCurrentGeometry(lhs.mode, current);
        const bool rhsGeometry = IsCurrentGeometry(rhs.mode, current);
        if (lhsGeometry != rhsGeometry)
          return lhsGeometry;
        const auto cadenceRank = [preferDouble](std::uint64_t multiple)
        {
          if (multiple == 1)
            return 0;
          if (preferDouble && multiple == 2)
            return 1;
          return 2;
        };
        const int lhsCadenceRank = cadenceRank(lhs.multiple);
        const int rhsCadenceRank = cadenceRank(rhs.multiple);
        if (lhsCadenceRank != rhsCadenceRank)
          return lhsCadenceRank < rhsCadenceRank;
        if (lhs.error != rhs.error)
          return lhs.error < rhs.error;
        // Native desktop preference is a tie-breaker, not a
        // substitute for matching the qualified playback cadence.
        if (lhs.mode.mode.preferred != rhs.mode.mode.preferred)
          return lhs.mode.mode.preferred;
        const auto lhsDistance =
            std::llabs(static_cast<long long>(lhs.mode.mode.pixelExtent.Width()) -
                       current.mode.pixelExtent.Width()) +
            std::llabs(static_cast<long long>(lhs.mode.mode.pixelExtent.Height()) -
                       current.mode.pixelExtent.Height());
        const auto rhsDistance =
            std::llabs(static_cast<long long>(rhs.mode.mode.pixelExtent.Width()) -
                       current.mode.pixelExtent.Width()) +
            std::llabs(static_cast<long long>(rhs.mode.mode.pixelExtent.Height()) -
                       current.mode.pixelExtent.Height());
        if (lhsDistance != rhsDistance)
          return lhsDistance < rhsDistance;
        if (lhs.mode.mode.refreshMilliHz != rhs.mode.mode.refreshMilliHz)
          return lhs.mode.mode.refreshMilliHz < rhs.mode.mode.refreshMilliHz;
        if (lhs.mode.mode.pixelExtent.Width() != rhs.mode.mode.pixelExtent.Width())
          return lhs.mode.mode.pixelExtent.Width() < rhs.mode.mode.pixelExtent.Width();
        return lhs.mode.mode.pixelExtent.Height() < rhs.mode.mode.pixelExtent.Height();
      });
}

bool ParseDigits(const std::string& value,
                 std::size_t offset,
                 std::size_t count,
                 std::uint64_t& result)
{
  if (offset + count > value.size())
    return false;
  result = 0;
  for (std::size_t i = offset; i < offset + count; ++i)
  {
    const char digit = value[i];
    if (digit < '0' || digit > '9')
      return false;
    const auto next = result * 10 + static_cast<unsigned int>(digit - '0');
    if (next < result)
      return false;
    result = next;
  }
  return true;
}

std::string ZeroPadded(std::uint64_t value, std::size_t width)
{
  auto digits = std::to_string(value);
  if (digits.size() < width)
    digits.insert(0, width - digits.size(), '0');
  return digits;
}

} // namespace

std::optional<DisplayAdaptationPolicyRevision> DisplayAdaptationPolicyRevisionTracker::Observe(
    const DisplayAdaptationSettingsValues& values)
{
  std::lock_guard lock{m_mutex};
  if (!m_lastValues || *m_lastValues != values)
  {
    if (m_revision == std::numeric_limits<std::uint64_t>::max())
      return std::nullopt;
    ++m_revision;
    m_lastValues = values;
  }
  return DisplayAdaptationPolicyRevision{m_revision};
}

std::optional<LegacyPhysicalModeValue> ParseLegacyPhysicalModeValue(const std::string& value)
{
  // `GetStringFromResolution` persisted five-digit dimensions, a nine-character fixed-rate
  // field and the standard progressive mode suffix. Interlaced/3D flags are not represented by
  // the qualified physical catalogue, so they cannot authorize a native mode.
  if (value.size() != 23 || value.substr(19) != "pstd" || value[13] != '.')
    return std::nullopt;
  std::uint64_t width{};
  std::uint64_t height{};
  std::uint64_t wholeHz{};
  std::uint64_t fractionalHzUnits{};
  if (!ParseDigits(value, 0, 5, width) || !ParseDigits(value, 5, 5, height) ||
      !ParseDigits(value, 10, 3, wholeHz) || !ParseDigits(value, 14, 5, fractionalHzUnits) ||
      width == 0 || height == 0)
    return std::nullopt;
  const std::uint64_t fractionalMilliHz = (fractionalHzUnits + 50) / 100;
  const std::uint64_t refreshMilliHz = wholeHz * 1000 + fractionalMilliHz;
  if (refreshMilliHz == 0 || refreshMilliHz > std::numeric_limits<std::int32_t>::max())
    return std::nullopt;
  return LegacyPhysicalModeValue{static_cast<std::int32_t>(width),
                                 static_cast<std::int32_t>(height),
                                 static_cast<std::int32_t>(refreshMilliHz)};
}

std::optional<std::string> FormatLegacyPhysicalModeValue(const PhysicalDisplayMode& mode)
{
  const auto width = mode.pixelExtent.Width();
  const auto height = mode.pixelExtent.Height();
  if (width <= 0 || height <= 0 || width > 99999 || height > 99999 || mode.refreshMilliHz <= 0 ||
      mode.refreshMilliHz >= 1000000)
    return std::nullopt;
  const auto wholeHz = static_cast<std::uint64_t>(mode.refreshMilliHz / 1000);
  const auto fractionalHzUnits = static_cast<std::uint64_t>(mode.refreshMilliHz % 1000) * 100;
  std::string value = ZeroPadded(static_cast<std::uint64_t>(width), 5) +
                      ZeroPadded(static_cast<std::uint64_t>(height), 5) + ZeroPadded(wholeHz, 3) +
                      "." + ZeroPadded(fractionalHzUnits, 5) + "pstd";
  if (value.size() != 23)
    return std::nullopt;
  return value;
}

std::vector<LegacyPhysicalModeWhitelistOption> ProjectLegacyPhysicalModeWhitelistOptions(
    const QualifiedPhysicalModeInventory& inventory)
{
  std::vector<LegacyPhysicalModeWhitelistOption> options;
  if (!inventory.IsCurrent())
    return options;

  for (const auto& candidate : inventory.modes)
  {
    const LegacyPhysicalModeValue numericalValue{candidate.mode.pixelExtent.Width(),
                                                  candidate.mode.pixelExtent.Height(),
                                                  candidate.mode.refreshMilliHz};
    auto option = std::find_if(options.begin(), options.end(), [&](const auto& existing)
                               { return existing.numericalValue == numericalValue; });
    if (option == options.end())
    {
      const auto persistedValue = FormatLegacyPhysicalModeValue(
          PhysicalDisplayMode{candidate.mode.pixelExtent, candidate.mode.refreshMilliHz, false,
                              false});
      if (!persistedValue)
        continue;
      options.push_back({numericalValue, *persistedValue, {candidate}});
    }
    else
      option->nativeCandidates.push_back(candidate);
  }

  for (auto& option : options)
  {
    std::ranges::sort(option.nativeCandidates,
                      [](const auto& lhs, const auto& rhs)
                      {
                        return std::tie(lhs.nativeModeIdentity.backend,
                                        lhs.nativeModeIdentity.value) <
                               std::tie(rhs.nativeModeIdentity.backend,
                                        rhs.nativeModeIdentity.value);
                      });
  }
  std::ranges::sort(options, [](const auto& lhs, const auto& rhs)
                    { return lhs.persistedValue > rhs.persistedValue; });
  return options;
}

std::optional<DisplayAdaptationPolicy> BuildDisplayAdaptationPolicy(
    const DisplayAdaptationSettingsValues& values,
    DisplayAdaptationPolicyRevision revision,
    const QualifiedPhysicalDisplaySnapshot* snapshot)
{
  if (!revision.IsValid())
    return std::nullopt;

  DisplayAdaptationPolicy policy;
  policy.revision = revision;
  policy.automaticHdr = values.automaticHdr;
  policy.automaticSdr = values.automaticSdr;
  switch (values.refreshAdjustmentSetting)
  {
    case 0:
      policy.refreshAdjustment = DisplayRefreshAdjustmentMode::OFF;
      break;
    case 1:
      policy.refreshAdjustment = DisplayRefreshAdjustmentMode::ALWAYS;
      break;
    case 2:
      policy.refreshAdjustment = DisplayRefreshAdjustmentMode::ON_START_STOP;
      break;
    case 3:
      policy.refreshAdjustment = DisplayRefreshAdjustmentMode::ON_START;
      break;
    default:
      return std::nullopt;
  }

  const bool explicitWhitelist = !values.resolutionWhitelist.empty();
  policy.whitelistEligibility = explicitWhitelist ? VideoModeWhitelistEligibility::NOT_EVALUATED
                                                  : VideoModeWhitelistEligibility::NOT_CONFIGURED;
  // With no explicit whitelist Kodi disabled the setting control and searched double refresh
  // before its 3:2 fallback. Preserve that default preference without restoring the old
  // low-refresh candidate exclusions.
  policy.doubleRefreshRatePreferred = !explicitWhitelist || values.doubleRefreshRatePreferred;
  // Kodi's legacy selector allowed 3:2 pulldown implicitly when there was no explicit whitelist.
  policy.allowThreeToTwoPulldown = explicitWhitelist ? values.allowThreeToTwoPulldown : true;
  policy.advancedOverrides = values.advancedOverrides;
  if (std::any_of(policy.advancedOverrides.begin(), policy.advancedOverrides.end(),
                  [](const auto& item) { return !item.IsValid(); }))
    return std::nullopt;

  if (!explicitWhitelist)
    return policy;

  std::vector<std::string> uniqueValues;
  for (const auto& value : values.resolutionWhitelist)
  {
    if (std::find(uniqueValues.begin(), uniqueValues.end(), value) == uniqueValues.end())
      uniqueValues.push_back(value);
  }
  policy.unresolvedWhitelistEntryCount = uniqueValues.size();
  if (!snapshot)
    return policy;

  policy.whitelistEligibility = VideoModeWhitelistEligibility::INELIGIBLE;
  if (!snapshot->IsStructurallyValid() || !snapshot->capabilities.CanObserveModes() ||
      !snapshot->inventory.IsCurrent() || snapshot->inventory.modes.empty())
    return policy;

  const auto options = ProjectLegacyPhysicalModeWhitelistOptions(snapshot->inventory);
  policy.unresolvedWhitelistEntryCount = 0;
  for (const auto& value : uniqueValues)
  {
    const auto parsed = ParseLegacyPhysicalModeValue(value);
    if (!parsed)
    {
      ++policy.unresolvedWhitelistEntryCount;
      continue;
    }
    const auto option = std::find_if(options.begin(), options.end(), [&](const auto& candidate)
                                     { return candidate.numericalValue == *parsed; });
    if (option == options.end())
    {
      ++policy.unresolvedWhitelistEntryCount;
      continue;
    }
    PhysicalModeWhitelistGroup group{CSizeInt{parsed->width, parsed->height},
                                     parsed->refreshMilliHz, option->nativeCandidates};
    if (std::none_of(policy.explicitWhitelistModeGroups.begin(),
                     policy.explicitWhitelistModeGroups.end(),
                     [&](const auto& existing) { return existing.HasSameNumericalKey(group); }))
      policy.explicitWhitelistModeGroups.push_back(std::move(group));
  }

  if (!policy.explicitWhitelistModeGroups.empty())
    policy.whitelistEligibility = VideoModeWhitelistEligibility::ELIGIBLE;
  return policy;
}

PhysicalDisplayModeSelectionDecision SelectQualifiedPhysicalDisplayMode(
    const QualifiedPhysicalDisplaySnapshot& snapshot,
    const PlaybackVideoContentEvidence& content,
    const DisplayAdaptationPolicy& policy,
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::duration maximumObservationAge)
{
  static_cast<void>(now);
  if (!policy.IsValid())
    return Decision(DisplayModeSelectionAction::DEFER, DisplayModeSelectionReason::INVALID_POLICY,
                    content, policy, nullptr);
  if (policy.refreshAdjustment == DisplayRefreshAdjustmentMode::OFF)
    return Decision(DisplayModeSelectionAction::NONE,
                    DisplayModeSelectionReason::ADAPTATION_DISABLED, content, policy, nullptr);
  if (!content.IsValid())
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::INVALID_CONTENT_EVIDENCE, content, policy, nullptr);
  if (!content.effectivePresentationCadence.IsQualified())
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::INSUFFICIENT_QUALIFIED_CONTENT_EVIDENCE, content,
                    policy, nullptr);
  static_cast<void>(maximumObservationAge);
  if (!snapshot.capabilities.CanObserveModes() || !snapshot.inventory.IsCurrent() ||
      !snapshot.HasQualifiedCurrentMode())
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY, content,
                    policy, &snapshot);

  const auto& observation = *snapshot.currentObservation;
  const auto currentIt =
      std::find_if(snapshot.inventory.modes.begin(), snapshot.inventory.modes.end(),
                   [&](const auto& mode)
                   {
                     return mode.nativeModeIdentity == *observation.currentNativeModeIdentity &&
                            mode.mode.Equivalent(*observation.currentMode);
                   });
  if (currentIt == snapshot.inventory.modes.end())
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY, content,
                    policy, &snapshot);
  const auto currentMode = *currentIt;

  if (policy.whitelistEligibility == VideoModeWhitelistEligibility::NOT_EVALUATED)
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY, content,
                    policy, &snapshot);

  if (policy.whitelistEligibility == VideoModeWhitelistEligibility::ELIGIBLE)
  {
    if (policy.explicitWhitelistModeGroups.empty() ||
        std::any_of(policy.explicitWhitelistModeGroups.begin(),
                    policy.explicitWhitelistModeGroups.end(),
                    [&](const auto& group)
                    {
                      return std::any_of(
                          group.nativeCandidates.begin(), group.nativeCandidates.end(),
                          [&](const auto& mode) { return !snapshot.inventory.Contains(mode); });
                    }))
      return Decision(DisplayModeSelectionAction::DEFER,
                      DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY, content,
                      policy, &snapshot);
  }

  enum class WhitelistCandidateStatus
  {
    NOT_ALLOWED,
    ALLOWED,
    AMBIGUOUS,
  };
  const auto whitelistCandidateStatus = [&](const QualifiedPhysicalDisplayMode& mode)
  {
    if (policy.whitelistEligibility == VideoModeWhitelistEligibility::NOT_CONFIGURED)
    {
      // Automatic refresh adjustment is refresh-only unless the user explicitly
      // authorises another geometry in the whitelist. Qualify geometry before
      // cadence selection: an exact lower-resolution cadence must not displace
      // a retained desktop mode merely because its cadence is unmatched.
      return IsCurrentGeometry(mode, currentMode) ? WhitelistCandidateStatus::ALLOWED
                                                 : WhitelistCandidateStatus::NOT_ALLOWED;
    }
    if (policy.whitelistEligibility != VideoModeWhitelistEligibility::ELIGIBLE)
      return WhitelistCandidateStatus::NOT_ALLOWED;

    for (const auto& group : policy.explicitWhitelistModeGroups)
    {
      if (!group.MatchesNumericalMode(mode.mode))
        continue;
      if (std::none_of(group.nativeCandidates.begin(), group.nativeCandidates.end(),
                       [&](const auto& candidate) { return candidate.SameMode(mode); }))
        return WhitelistCandidateStatus::NOT_ALLOWED;
      if (!group.HasAmbiguousNativeIdentities() || mode.SameMode(currentMode))
        return WhitelistCandidateStatus::ALLOWED;

      const auto preferredCount = std::count_if(
          group.nativeCandidates.begin(), group.nativeCandidates.end(),
          [](const auto& candidate) { return candidate.mode.preferred; });
      if (preferredCount == 1)
      {
        const auto preferred = std::find_if(
            group.nativeCandidates.begin(), group.nativeCandidates.end(),
            [](const auto& candidate) { return candidate.mode.preferred; });
        return preferred->SameMode(mode) ? WhitelistCandidateStatus::ALLOWED
                                         : WhitelistCandidateStatus::NOT_ALLOWED;
      }
      return WhitelistCandidateStatus::AMBIGUOUS;
    }
    return WhitelistCandidateStatus::NOT_ALLOWED;
  };
  const auto& cadence = *content.effectivePresentationCadence.value;

  bool unavailableOverride = false;
  bool compatibleAmbiguousWhitelistMode = false;
  bool compatibleAmbiguousNativeMode = false;
  if (content.frameRate.IsQualified())
  {
    const double frameRate = static_cast<double>(content.frameRate.value->numerator) /
                             static_cast<double>(content.frameRate.value->denominator);
    for (const auto& overrideValue : policy.advancedOverrides)
    {
      if (overrideValue.fallback ||
          frameRate < static_cast<double>(overrideValue.frameRateMinimum) ||
          frameRate > static_cast<double>(overrideValue.frameRateMaximum))
        continue;
      bool overrideAmbiguous = false;
      const auto selected = FindOverrideMode(snapshot, currentMode, overrideValue,
                                             overrideAmbiguous);
      if (!selected)
      {
        unavailableOverride = true;
        compatibleAmbiguousNativeMode |= overrideAmbiguous;
        continue;
      }
      const auto action = selected->SameMode(currentMode)
                              ? DisplayModeSelectionAction::RETAIN_CURRENT
                              : DisplayModeSelectionAction::SELECT_ALTERNATIVE;
      return Decision(action, DisplayModeSelectionReason::EXPLICIT_OVERRIDE_APPLIED, content,
                      policy, &snapshot, *selected);
    }
  }

  // The legacy resolution selector evaluates configured fallback overrides before consulting
  // the whitelist. Keep that precedence, while resolving the result only through this qualified
  // native inventory.
  for (const auto& overrideValue : policy.advancedOverrides)
  {
    if (!overrideValue.fallback)
      continue;
    bool overrideAmbiguous = false;
    const auto selected = FindOverrideMode(snapshot, currentMode, overrideValue,
                                           overrideAmbiguous);
    if (!selected)
    {
      unavailableOverride = true;
      compatibleAmbiguousNativeMode |= overrideAmbiguous;
      continue;
    }
    const auto action = selected->SameMode(currentMode)
                            ? DisplayModeSelectionAction::RETAIN_CURRENT
                            : DisplayModeSelectionAction::SELECT_ALTERNATIVE;
    return Decision(action, DisplayModeSelectionReason::EXPLICIT_OVERRIDE_APPLIED, content,
                    policy, &snapshot, *selected, std::nullopt);
  }

  std::vector<Candidate> integerCandidates;
  for (const auto& mode : snapshot.inventory.modes)
  {
    const auto match =
        FindIntegerCadenceMatch(cadence, static_cast<std::uint64_t>(mode.mode.refreshMilliHz));
    if (!match)
      continue;
    const auto whitelistStatus = whitelistCandidateStatus(mode);
    if (whitelistStatus == WhitelistCandidateStatus::AMBIGUOUS)
    {
      compatibleAmbiguousWhitelistMode = true;
      continue;
    }
    if (whitelistStatus != WhitelistCandidateStatus::ALLOWED)
      continue;
    bool identityAmbiguous = false;
    if (!ResolveNativeIdentity(snapshot, mode, currentMode, identityAmbiguous))
    {
      compatibleAmbiguousNativeMode |= identityAmbiguous;
      continue;
    }
    integerCandidates.push_back({mode, match->multiple, false, match->error});
  }

  const auto returnCandidate = [&](const Candidate& candidate, DisplayModeSelectionReason reason)
  {
    const bool isCurrent = candidate.mode.SameMode(currentMode);
    return Decision(isCurrent ? DisplayModeSelectionAction::RETAIN_CURRENT
                              : DisplayModeSelectionAction::SELECT_ALTERNATIVE,
                    isCurrent ? DisplayModeSelectionReason::CURRENT_MODE_ALREADY_SUITABLE : reason,
                    content, policy, &snapshot, candidate.mode,
                    candidate.pulldown ? std::nullopt
                                       : std::optional<std::uint64_t>{candidate.multiple},
                    candidate.pulldown);
  };

  if (std::any_of(integerCandidates.begin(), integerCandidates.end(),
                  [&](const auto& candidate) { return candidate.mode.SameMode(currentMode); }))
  {
    const auto currentCandidate =
        std::find_if(integerCandidates.begin(), integerCandidates.end(),
                     [&](const auto& candidate) { return candidate.mode.SameMode(currentMode); });
    return returnCandidate(*currentCandidate,
                           DisplayModeSelectionReason::QUALIFIED_ALTERNATIVE_MODE_SELECTED);
  }
  if (!integerCandidates.empty())
  {
    SortCadenceCandidates(integerCandidates, currentMode, policy.doubleRefreshRatePreferred);
    return returnCandidate(integerCandidates.front(),
                           DisplayModeSelectionReason::QUALIFIED_ALTERNATIVE_MODE_SELECTED);
  }

  std::vector<Candidate> pulldownCandidates;
  if (policy.allowThreeToTwoPulldown)
  {
    const auto expected = ThreeToTwoCadence(cadence);
    if (expected)
    {
      for (const auto& mode : snapshot.inventory.modes)
      {
        if (!WithinTolerance(*expected, static_cast<std::uint64_t>(mode.mode.refreshMilliHz),
                             DISPLAY_CADENCE_TOLERANCE_MILLIHZ))
          continue;
        const auto whitelistStatus = whitelistCandidateStatus(mode);
        if (whitelistStatus == WhitelistCandidateStatus::AMBIGUOUS)
        {
          compatibleAmbiguousWhitelistMode = true;
          continue;
        }
        if (whitelistStatus != WhitelistCandidateStatus::ALLOWED)
          continue;
        bool identityAmbiguous = false;
        if (!ResolveNativeIdentity(snapshot, mode, currentMode, identityAmbiguous))
        {
          compatibleAmbiguousNativeMode |= identityAmbiguous;
          continue;
        }
        pulldownCandidates.push_back(
            {mode, 0, true,
             ErrorMilliHz(*expected, static_cast<std::uint64_t>(mode.mode.refreshMilliHz))});
      }
    }
  }
  if (std::any_of(pulldownCandidates.begin(), pulldownCandidates.end(),
                  [&](const auto& candidate) { return candidate.mode.SameMode(currentMode); }))
  {
    const auto currentCandidate =
        std::find_if(pulldownCandidates.begin(), pulldownCandidates.end(),
                     [&](const auto& candidate) { return candidate.mode.SameMode(currentMode); });
    return returnCandidate(*currentCandidate,
                           DisplayModeSelectionReason::QUALIFIED_ALTERNATIVE_MODE_SELECTED);
  }
  if (!pulldownCandidates.empty())
  {
    SortCadenceCandidates(pulldownCandidates, currentMode, false);
    return returnCandidate(pulldownCandidates.front(),
                           DisplayModeSelectionReason::QUALIFIED_ALTERNATIVE_MODE_SELECTED);
  }

  if (compatibleAmbiguousWhitelistMode)
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::AMBIGUOUS_WHITELIST_NATIVE_MODE_IDENTITY, content,
                    policy, &snapshot);
  if (compatibleAmbiguousNativeMode)
    return Decision(DisplayModeSelectionAction::DEFER,
                    DisplayModeSelectionReason::AMBIGUOUS_NATIVE_MODE_IDENTITY, content, policy,
                    &snapshot);

  return Decision(DisplayModeSelectionAction::RETAIN_CURRENT,
                  unavailableOverride ? DisplayModeSelectionReason::EXPLICIT_OVERRIDE_UNAVAILABLE
                                      : DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE,
                  content, policy, &snapshot, currentMode);
}

} // namespace KODI::WINDOWING
