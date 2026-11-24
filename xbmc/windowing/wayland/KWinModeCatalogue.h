#pragma once

#include "KWinOutputObservation.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

struct KWinObservedModeState
{
  std::int32_t width{};
  std::int32_t height{};
  std::int32_t refreshMilliHz{};
  bool hasSize{};
  bool hasRefresh{};
  bool removed{};
  std::uint64_t nativeModeIdentity{};
  bool current{};
};

struct KWinModeCatalogueSnapshot
{
  std::vector<KWinOutputModeEvidence> modes;
  bool complete{};
  std::uint64_t currentModeIdentity{};
};

// Pure snapshot builder. Any active mode without a complete fixed
// refresh description prevents qualification of the full catalogue.
// Removed modes do not qualify as supported targets.
[[nodiscard]] inline KWinModeCatalogueSnapshot BuildKWinModeCatalogue(
    const std::vector<KWinObservedModeState>& observed)
{
  KWinModeCatalogueSnapshot result;
  result.complete = true;
  std::size_t currentModes = 0;
  std::vector<std::uint64_t> nativeModeIdentities;

  for (const auto& mode : observed)
  {
    if (mode.removed)
      continue;

    if (!mode.hasSize || !mode.hasRefresh ||
        mode.width <= 0 || mode.height <= 0 ||
        mode.refreshMilliHz <= 0 || mode.nativeModeIdentity == 0)
    {
      result.complete = false;
      continue;
    }

    if (std::find(nativeModeIdentities.begin(), nativeModeIdentities.end(),
                  mode.nativeModeIdentity) != nativeModeIdentities.end())
    {
      result.complete = false;
      continue;
    }
    nativeModeIdentities.push_back(mode.nativeModeIdentity);

    if (mode.current)
    {
      ++currentModes;
      result.currentModeIdentity = mode.nativeModeIdentity;
    }

    result.modes.push_back(
        {mode.width, mode.height, mode.refreshMilliHz, mode.nativeModeIdentity});
  }

  if (result.modes.empty() || currentModes != 1)
    result.complete = false;

  if (currentModes != 1)
    result.currentModeIdentity = 0;

  return result;
}

} // namespace KODI::WINDOWING::WAYLAND
