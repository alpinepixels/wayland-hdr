#pragma once

#include "KWinOutputRequestPolicy.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

// Value projection of proxy state, captured while the device observer
// owns its state mutex. No Wayland proxy escapes this boundary.
struct KWinNativeModeView
{
  KWinPolicyMode mode;
  bool proxyValid{};
  bool removed{};
  bool hasSize{};
  bool hasRefresh{};
  std::uint64_t nativeModeIdentity{};
};

struct KWinNativeDeviceView
{
  KWinOutputDeviceEvidence published;
  std::vector<KWinNativeModeView> modes;
  bool proxyValid{};
  bool removed{};
  bool publishedComplete{};
};

enum class KWinNativeValidation
{
  ACCEPT,
  NOT_READY,
  STALE,
  IDENTITY_MISMATCH,
  MODE_UNAVAILABLE,
  AMBIGUOUS_MODE,
  POLICY_MISMATCH
};

[[nodiscard]] inline KWinNativeValidation ValidateKWinNativeView(
    const KWinSelectedOutputObservation& observation,
    const KWinOutputRequest& request,
    const KWinOutputRequestResult& proposal,
    const KWinNativeDeviceView& native)
{
  using R = KWinNativeValidation;

  if (proposal.decision != KWinOutputRequestDecision::PROPOSED ||
      (!proposal.changeMode && !proposal.changeHdr && !proposal.targetWcg))
    return R::POLICY_MISMATCH;

  if (proposal.changeMode &&
      (request.targetMode.nativeModeIdentity == 0 ||
       proposal.mode.nativeModeIdentity != request.targetMode.nativeModeIdentity ||
       proposal.mode.width != request.targetMode.width ||
       proposal.mode.height != request.targetMode.height ||
       proposal.mode.refreshMilliHz != request.targetMode.refreshMilliHz))
    return R::IDENTITY_MISMATCH;

  if (observation.status != KWinOutputObservationStatus::CURRENT ||
      !observation.device || observation.publicationGeneration == 0 ||
      observation.selectedOutputGeneration == 0 ||
      observation.presentationSurfaceGeneration == 0 || observation.waylandOutputGlobal == 0 ||
      request.expectedPresentationSurfaceGeneration != observation.presentationSurfaceGeneration ||
      request.expectedWaylandOutputGlobal != observation.waylandOutputGlobal ||
      request.expectedCatalogueGeneration == 0)
    return R::NOT_READY;

  const auto& expected = *observation.device;
  const auto& actual = native.published;

  if (!native.proxyValid || native.removed ||
      !native.publishedComplete || !actual.complete ||
      actual.deviceLifetime == 0 || actual.completedGeneration == 0)
    return R::NOT_READY;

  if (request.expectedPublicationGeneration !=
          observation.publicationGeneration ||
      request.expectedSelectedGeneration !=
          observation.selectedOutputGeneration ||
      request.expectedDeviceGeneration != expected.completedGeneration)
    return R::STALE;

  if (actual.completedGeneration != expected.completedGeneration ||
      actual.deviceLifetime != expected.deviceLifetime ||
      actual.currentModeIdentity != expected.currentModeIdentity)
    return R::STALE;

  if (request.expectedUuid.empty() ||
      request.expectedEdidDigest.empty() ||
      request.expectedDeviceLifetime == 0 ||
      expected.uuid.empty() || expected.edidDigest.empty() ||
      request.expectedUuid != expected.uuid ||
      request.expectedEdidDigest != expected.edidDigest ||
      request.expectedDeviceLifetime != expected.deviceLifetime ||
      actual.uuid != expected.uuid ||
      actual.edidDigest != expected.edidDigest ||
      actual.connectorName != expected.connectorName)
    return R::IDENTITY_MISMATCH;

  const auto same = [](const KWinPolicyMode& a,
                       const KWinPolicyMode& b) {
    return a.width == b.width && a.height == b.height &&
           a.refreshMilliHz == b.refreshMilliHz;
  };

  const KWinPolicyMode observedMode{expected.width, expected.height, expected.refreshMilliHz,
                                    expected.currentModeIdentity};
  const KWinPolicyMode actualMode{
      actual.width, actual.height, actual.refreshMilliHz};

  if (!same(observedMode, actualMode) ||
      expected.hdrEnabled != actual.hdrEnabled)
    return R::STALE;

  const auto sameExact = [&](const KWinPolicyMode& a, const KWinPolicyMode& b) {
    return same(a, b) && a.nativeModeIdentity == b.nativeModeIdentity;
  };
  const bool modeChange = request.changeMode && !sameExact(request.targetMode, observedMode);
  const bool hdrChange = request.changeHdr && request.targetHdr != expected.hdrEnabled;
  const bool wcgChange = request.targetWcg && request.targetWcg != expected.wcgEnabled;
  const auto targetWcg = wcgChange ? request.targetWcg : std::nullopt;
  const bool colourAware = request.RequiresColourWitness();

  if (proposal.changeMode != modeChange || proposal.changeHdr != hdrChange ||
      proposal.targetWcg != targetWcg || proposal.requireColourWitness != colourAware ||
      !sameExact(proposal.mode, modeChange ? request.targetMode : observedMode) ||
      proposal.hdrEnabled != (hdrChange ? request.targetHdr : expected.hdrEnabled))
    return R::POLICY_MISMATCH;

  if (colourAware &&
      (!expected.wcgEnabled || !expected.replicationSourceKnown ||
       !expected.replicationSourceUuid.empty() || expected.currentModeIdentity == 0 ||
       (hdrChange && expected.hdrSupported != std::optional{true}) ||
       (wcgChange && expected.wcgSupported != std::optional{true})))
    return R::NOT_READY;

  // Every proposal, including HDR-only, depends on the exact
  // completed physical-output evidence used by the policy.
  if (actual.connectorName != expected.connectorName ||
      actual.uuid != expected.uuid ||
      actual.edidDigest != expected.edidDigest ||
      actual.width != expected.width ||
      actual.height != expected.height ||
      actual.refreshMilliHz != expected.refreshMilliHz ||
      actual.hdrEnabled != expected.hdrEnabled ||
      actual.hdrSupported != expected.hdrSupported ||
      actual.wcgSupported != expected.wcgSupported ||
      actual.wcgEnabled != expected.wcgEnabled ||
      actual.replicationSourceKnown != expected.replicationSourceKnown ||
      actual.replicationSourceUuid != expected.replicationSourceUuid ||
      actual.deviceLifetime != expected.deviceLifetime ||
      actual.completedGeneration != expected.completedGeneration ||
      actual.modeCatalogueComplete != expected.modeCatalogueComplete ||
      actual.availableModes.size() != expected.availableModes.size())
    return R::STALE;

  for (std::size_t i = 0; i < actual.availableModes.size(); ++i)
  {
    const auto& a = actual.availableModes[i];
    const auto& b = expected.availableModes[i];

    if (a.width != b.width || a.height != b.height ||
        a.refreshMilliHz != b.refreshMilliHz ||
        a.nativeModeIdentity != b.nativeModeIdentity)
      return R::STALE;
  }

  // Compare the complete published catalogue to the exact live
  // native mode set. Mode order is not an identity.
  {
    if (!expected.modeCatalogueComplete ||
        !actual.modeCatalogueComplete)
      return R::NOT_READY;

    std::vector<KWinPolicyMode> live;
    std::vector<std::pair<KWinPolicyMode, std::uint64_t>> liveWithIdentity;
    std::vector<std::pair<KWinPolicyMode, std::uint64_t>> expectedWithIdentity;
    std::vector<std::uint64_t> nativeModeIdentities;
    for (const auto& mode : native.modes)
    {
      if (mode.removed)
        continue;

      if (!mode.proxyValid || !mode.hasSize || !mode.hasRefresh ||
          mode.nativeModeIdentity == 0 ||
          mode.mode.width <= 0 || mode.mode.height <= 0 ||
          mode.mode.refreshMilliHz <= 0)
        return R::NOT_READY;

      live.push_back(mode.mode);
      if (std::find(nativeModeIdentities.begin(), nativeModeIdentities.end(),
                    mode.nativeModeIdentity) != nativeModeIdentities.end())
        return R::NOT_READY;
      nativeModeIdentities.push_back(mode.nativeModeIdentity);
      liveWithIdentity.emplace_back(mode.mode, mode.nativeModeIdentity);
    }

    if (live.size() != expected.availableModes.size() ||
        live.size() != actual.availableModes.size())
      return R::STALE;

    const auto less = [](const KWinPolicyMode& a,
                         const KWinPolicyMode& b) {
      if (a.width != b.width)
        return a.width < b.width;
      if (a.height != b.height)
        return a.height < b.height;
      return a.refreshMilliHz < b.refreshMilliHz;
    };

    const auto sortModes = [&](std::vector<KWinPolicyMode>& modes) {
      std::sort(modes.begin(), modes.end(), less);
    };
    const auto lessWithIdentity = [](const auto& a, const auto& b) {
      if (a.first.width != b.first.width)
        return a.first.width < b.first.width;
      if (a.first.height != b.first.height)
        return a.first.height < b.first.height;
      if (a.first.refreshMilliHz != b.first.refreshMilliHz)
        return a.first.refreshMilliHz < b.first.refreshMilliHz;
      return a.second < b.second;
    };

    std::vector<KWinPolicyMode> expectedModes;
    std::vector<KWinPolicyMode> actualModes;
    expectedModes.reserve(expected.availableModes.size());
    actualModes.reserve(actual.availableModes.size());

    for (const auto& mode : expected.availableModes)
    {
      expectedModes.push_back(
          {mode.width, mode.height, mode.refreshMilliHz});
      expectedWithIdentity.emplace_back(
          KWinPolicyMode{mode.width, mode.height, mode.refreshMilliHz},
          mode.nativeModeIdentity);
    }

    for (const auto& mode : actual.availableModes)
      actualModes.push_back(
          {mode.width, mode.height, mode.refreshMilliHz});

    sortModes(live);
    sortModes(expectedModes);
    sortModes(actualModes);

    std::sort(liveWithIdentity.begin(), liveWithIdentity.end(), lessWithIdentity);
    std::sort(expectedWithIdentity.begin(), expectedWithIdentity.end(), lessWithIdentity);

    for (std::size_t i = 0; i < live.size(); ++i)
    {
      if (!same(live[i], expectedModes[i]) ||
          !same(live[i], actualModes[i]) ||
          !same(liveWithIdentity[i].first, expectedWithIdentity[i].first) ||
          liveWithIdentity[i].second != expectedWithIdentity[i].second)
        return R::STALE;
    }

    unsigned matches = 0;
    unsigned currentMatches = 0;

    for (const auto& mode : native.modes)
    {
      if (mode.removed || !mode.proxyValid)
        continue;
      if (mode.nativeModeIdentity == proposal.mode.nativeModeIdentity &&
          same(mode.mode, proposal.mode))
        ++matches;
      if (mode.nativeModeIdentity == observedMode.nativeModeIdentity &&
          same(mode.mode, observedMode))
        ++currentMatches;
    }

    if (colourAware && currentMatches != 1)
      return R::MODE_UNAVAILABLE;
    if (matches == 0)
      return R::MODE_UNAVAILABLE;
    if (matches != 1)
      return R::AMBIGUOUS_MODE;
  }

  return R::ACCEPT;
}

} // namespace KODI::WINDOWING::WAYLAND
