#pragma once

#include "KWinOutputObservation.h"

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
};

struct KWinModeCatalogueSnapshot
{
  std::vector<KWinOutputModeEvidence> modes;
  bool complete{};
};

// Pure snapshot builder. Any active mode without a complete fixed
// refresh description prevents qualification of the full catalogue.
// Removed modes do not qualify as supported targets.
[[nodiscard]] inline KWinModeCatalogueSnapshot BuildKWinModeCatalogue(
    const std::vector<KWinObservedModeState>& observed)
{
  KWinModeCatalogueSnapshot result;
  result.complete = true;

  for (const auto& mode : observed)
  {
    if (mode.removed)
      continue;

    if (!mode.hasSize || !mode.hasRefresh ||
        mode.width <= 0 || mode.height <= 0 ||
        mode.refreshMilliHz <= 0)
    {
      result.complete = false;
      continue;
    }

    result.modes.push_back(
        {mode.width, mode.height, mode.refreshMilliHz});
  }

  if (result.modes.empty())
    result.complete = false;

  return result;
}

} // namespace KODI::WINDOWING::WAYLAND
