#pragma once

#include "KWinOutputRequestPolicy.h"
#include "KWinPhysicalModeCatalogue.h"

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
    catalogue.complete = device.complete && device.modeCatalogueComplete;
    catalogue.presentationSurfaceGeneration = observation.presentationSurfaceGeneration;
    catalogue.waylandOutputGlobal = observation.waylandOutputGlobal;
    catalogue.currentModeIdentity = device.currentModeIdentity;
    catalogue.modes.reserve(device.availableModes.size());
    for (const auto& mode : device.availableModes)
      catalogue.modes.push_back(
          {mode.width, mode.height, mode.refreshMilliHz, mode.nativeModeIdentity});
  }

  return CKWinOutputRequestPolicy::Resolve(
      observation, catalogue, request, hdrControlSupported, transactionPending);
}

// Native mode changes require the separately published, exact physical mode
// catalogue. HDR-only policy retains its existing observation-based contract.
[[nodiscard]] inline KWinOutputRequestResult ResolveKWinObservedRequest(
    const KWinSelectedOutputObservation& observation,
    const KWinQualifiedPhysicalModeCatalogue& physicalCatalogue,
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
    catalogue.completedGeneration = physicalCatalogue.deviceCompletedGeneration;
    catalogue.complete = device.complete && device.modeCatalogueComplete &&
                         physicalCatalogue.deviceLifetime == device.deviceLifetime &&
                         physicalCatalogue.deviceCompletedGeneration ==
                             device.completedGeneration &&
                         physicalCatalogue.uuid == device.uuid &&
                         physicalCatalogue.edidDigest == device.edidDigest &&
                         physicalCatalogue.currentModeIdentity == device.currentModeIdentity &&
                         physicalCatalogue.presentationSurfaceGeneration ==
                             observation.presentationSurfaceGeneration &&
                         physicalCatalogue.waylandOutputGlobal == observation.waylandOutputGlobal;
    catalogue.catalogueGeneration = physicalCatalogue.catalogueGeneration;
    catalogue.presentationSurfaceGeneration = physicalCatalogue.presentationSurfaceGeneration;
    catalogue.waylandOutputGlobal = physicalCatalogue.waylandOutputGlobal;
    catalogue.currentModeIdentity = physicalCatalogue.currentModeIdentity;

    catalogue.modes.reserve(physicalCatalogue.modes.size());
    for (const auto& mode : physicalCatalogue.modes)
    {
      catalogue.modes.push_back({mode.width, mode.height, mode.refreshMilliHz,
                                 mode.nativeModeIdentity});
    }
  }

  return CKWinOutputRequestPolicy::Resolve(
      observation, catalogue, request,
      hdrControlSupported, transactionPending);
}

} // namespace KODI::WINDOWING::WAYLAND
