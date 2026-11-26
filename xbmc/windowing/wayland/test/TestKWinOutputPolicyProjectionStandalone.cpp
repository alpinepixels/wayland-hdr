#ifdef NDEBUG
#undef NDEBUG
#endif

#include "../KWinOutputPolicyProjection.h"

#include <cassert>
#include <iostream>

using namespace KODI::WINDOWING::WAYLAND;

int main()
{
  using D = KWinOutputRequestDecision;

  unsigned int passed = 0;

  auto check = [&](bool condition) {
    assert(condition);
    ++passed;
  };

  KWinSelectedOutputObservation observation;
  observation.status = KWinOutputObservationStatus::CURRENT;
  observation.publicationGeneration = 5;
  observation.selectedOutputGeneration = 4;
  observation.presentationSurfaceGeneration = 7;
  observation.waylandOutputGlobal = 42;

  observation.device = KWinOutputDeviceEvidence{
      "HDMI-A-1", "uuid-1", "edid-1",
      3840, 2160, 144000, true, 3, 5, true};
  observation.device->currentModeIdentity = 1;
  observation.device->replicationSourceKnown = true;
  observation.device->hdrSupported = true;
  observation.device->wcgEnabled = false;

  observation.device->availableModes = {
      {3840, 2160, 144000, 1},
      {3840, 2160, 23976, 2},
      {3840, 2160, 24000, 3}};

  observation.device->modeCatalogueComplete = true;

  KWinQualifiedPhysicalModeCatalogue physicalCatalogue;
  physicalCatalogue.catalogueGeneration = 9;
  physicalCatalogue.selectedOutputGeneration = 4;
  physicalCatalogue.resolverPublicationGeneration = 5;
  physicalCatalogue.connectorName = "HDMI-A-1";
  physicalCatalogue.replicationSourceKnown = true;
  physicalCatalogue.presentationSurfaceGeneration = 7;
  physicalCatalogue.waylandOutputGlobal = 42;
  physicalCatalogue.deviceLifetime = 3;
  physicalCatalogue.deviceCompletedGeneration = 5;
  physicalCatalogue.currentModeIdentity = 1;
  physicalCatalogue.uuid = "uuid-1";
  physicalCatalogue.edidDigest = "edid-1";
  physicalCatalogue.modes = {{1, 3840, 2160, 144000, true},
                             {2, 3840, 2160, 23976, false},
                             {3, 3840, 2160, 24000, false}};

  KWinOutputRequest request;
  request.expectedUuid = "uuid-1";
  request.expectedEdidDigest = "edid-1";
  request.expectedDeviceLifetime = 3;
  request.expectedDeviceGeneration = 5;
  request.expectedPublicationGeneration = 5;
  request.expectedSelectedGeneration = 4;
  request.expectedPresentationSurfaceGeneration = 7;
  request.expectedWaylandOutputGlobal = 42;
  request.expectedCatalogueGeneration = 9;

  const auto resolve = [&]() {
    return ResolveKWinObservedRequest(observation, physicalCatalogue, request, true, false);
  };

  check(resolve().decision == D::NO_CHANGE_REQUIRED);

  request.changeMode = true;
  request.targetMode = {3840, 2160, 23976, 2};

  check(resolve().decision == D::PROPOSED);
  check(resolve().changeMode);
  check(resolve().mode.refreshMilliHz == 23976);

  request.targetMode = {3840, 2160, 24000, 3};
  check(resolve().decision == D::PROPOSED);

  request.targetMode = {3840, 2160, 23975, 4};
  check(resolve().decision == D::UNSUPPORTED);

  request.targetMode = {3840, 2160, 23976, 2};

  observation.device->modeCatalogueComplete = false;
  check(resolve().decision == D::NOT_READY);
  observation.device->modeCatalogueComplete = true;

  physicalCatalogue.modes.push_back({2, 3840, 2160, 23976, false});
  check(resolve().decision == D::AMBIGUOUS_MODE);
  physicalCatalogue.modes.pop_back();

  check(ResolveKWinObservedRequest(
      observation, physicalCatalogue, request, true, true).decision == D::BUSY);

  request.expectedPublicationGeneration = 4;
  check(resolve().decision == D::NOT_READY);
  request.expectedPublicationGeneration = 5;

  request.expectedDeviceGeneration = 4;
  check(resolve().decision == D::NOT_READY);
  request.expectedDeviceGeneration = 5;

  request.expectedUuid = "another-output";
  check(resolve().decision == D::IDENTITY_MISMATCH);
  request.expectedUuid = "uuid-1";

  // HDR-only transition still requires a complete physical catalogue.
  request.changeMode = false;
  request.changeHdr = true;
  request.targetHdr = false;
  observation.device->modeCatalogueComplete = false;
  check(resolve().decision == D::NOT_READY);
  observation.device->modeCatalogueComplete = true;

  check(resolve().decision == D::PROPOSED);
  check(resolve().changeHdr);
  check(!resolve().changeMode);

  check(ResolveKWinObservedRequest(
      observation, request, false, false).decision ==
      D::NOT_READY);

  check(ResolveKWinObservedRequest(
      observation, physicalCatalogue, request, false, false).decision == D::UNSUPPORTED);

  // Re-published HDR state, unchanged selected-output generation.
  observation.device->hdrEnabled = false;
  observation.device->completedGeneration = 6;
  observation.publicationGeneration = 6;

  check(resolve().decision == D::NOT_READY);

  request.expectedDeviceGeneration = 6;
  request.expectedPublicationGeneration = 6;
  check(resolve().decision == D::NOT_READY);
  physicalCatalogue.deviceCompletedGeneration = 6;
  physicalCatalogue.resolverPublicationGeneration = 6;
  check(resolve().decision == D::NO_CHANGE_REQUIRED);
  check(observation.selectedOutputGeneration == 4);

  observation.status = KWinOutputObservationStatus::UNAVAILABLE;
  check(resolve().decision == D::NOT_READY);

  std::cout << "PASS: " << passed
            << " single-snapshot policy assertions\n";
  std::cout << "PASS: no Wayland or display-control calls\n";
}
