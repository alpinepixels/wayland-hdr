#pragma once

#include "KWinOutputRequestPolicy.h"

namespace KODI::WINDOWING::WAYLAND
{

// Pure projection from one completed selected-output observation.
// The catalogue cannot originate from a different device snapshot.
[[nodiscard]] inline KWinOutputRequestResult ResolveKWinObservedRequest(
    const KWinSelectedOutputObservation& observation,
    const KWinOutputRequest& request,
    bool hdrControlSupported,
    bool transactionPending)
{
  KWinPolicyModeCatalogue catalogue;

  if (observation.device)
  {
    const auto& device = *observation.device;

    catalogue.uuid = device.uuid;
    catalogue.edidDigest = device.edidDigest;
    catalogue.deviceLifetime = device.deviceLifetime;
    catalogue.completedGeneration = device.completedGeneration;
    catalogue.complete =
        device.complete && device.modeCatalogueComplete;

    catalogue.modes.reserve(device.availableModes.size());

    for (const auto& mode : device.availableModes)
    {
      catalogue.modes.push_back(
          {mode.width, mode.height, mode.refreshMilliHz});
    }
  }

  return CKWinOutputRequestPolicy::Resolve(
      observation, catalogue, request,
      hdrControlSupported, transactionPending);
}

} // namespace KODI::WINDOWING::WAYLAND
