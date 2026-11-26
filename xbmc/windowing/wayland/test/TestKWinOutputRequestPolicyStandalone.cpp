#ifdef NDEBUG
#undef NDEBUG
#endif

#include "../KWinOutputRequestPolicy.h"

#include <cassert>
#include <iostream>

using namespace KODI::WINDOWING::WAYLAND;

int main()
{
  using D = KWinOutputRequestDecision;

  unsigned int passed = 0;

  const auto check = [&](bool condition) {
    assert(condition);
    ++passed;
  };

  KWinSelectedOutputObservation observation;
  observation.status = KWinOutputObservationStatus::CURRENT;
  observation.selectedOutputGeneration = 4;
  observation.publicationGeneration = 5;
  observation.presentationSurfaceGeneration = 7;
  observation.waylandOutputGlobal = 42;
  observation.device = KWinOutputDeviceEvidence{
      "HDMI-A-1", "uuid-1", "edid-1",
      3840, 2160, 144000, true, 3, 5, true};
  observation.device->currentModeIdentity = 1;
  observation.device->modeCatalogueComplete = true;
  observation.device->replicationSourceKnown = true;
  observation.device->hdrSupported = true;
  observation.device->wcgEnabled = false;

  KWinPolicyModeCatalogue catalogue{
      "uuid-1", "edid-1", 3, 5, true,
      {{3840,2160,144000,1},
       {3840,2160,120000,2},
       {3840,2160,119880,3},
       {3840,2160,24000,4},
       {3840,2160,23976,5}},
      9, 7, 42, 1};

  KWinOutputRequest request;
  request.expectedUuid = "uuid-1";
  request.expectedDeviceLifetime = 3;
  request.expectedSelectedGeneration = 4;
  request.expectedEdidDigest = "edid-1";
  request.expectedDeviceGeneration = 5;
  request.expectedPublicationGeneration = 5;
  request.expectedPresentationSurfaceGeneration = 7;
  request.expectedWaylandOutputGlobal = 42;
  request.expectedCatalogueGeneration = 9;

  const auto resolve = [&]() {
    return CKWinOutputRequestPolicy::Resolve(
        observation, catalogue, request, true, false);
  };

  check(resolve().decision == D::NO_CHANGE_REQUIRED);

  request.changeMode = true;
  request.targetMode = {3840,2160,23976,5};
  check(resolve().decision == D::PROPOSED);
  check(resolve().changeMode);
  check(!resolve().changeHdr);
  check(resolve().mode.refreshMilliHz == 23976);

  request.targetMode = {3840,2160,24000,4};
  check(resolve().decision == D::PROPOSED);
  check(resolve().mode.refreshMilliHz == 24000);

  request.targetMode = {3840,2160,119880,3};
  check(resolve().decision == D::PROPOSED);

  request.targetMode = {3840,2160,120000,2};
  check(resolve().decision == D::PROPOSED);

  request.targetMode = {3840,2160,23975,55};
  check(resolve().decision == D::UNSUPPORTED);

  request.targetMode = {3840,2160,0,5};
  check(resolve().decision == D::UNSUPPORTED);

  request.targetMode = {1920,1080,23976,5};
  check(resolve().decision == D::UNSUPPORTED);

  request.targetMode = {3840,2160,23976,5};
  catalogue.modes.push_back({3840,2160,23976,5});
  check(resolve().decision == D::AMBIGUOUS_MODE);
  catalogue.modes.pop_back();

  catalogue.complete = false;
  check(resolve().decision == D::NOT_READY);
  catalogue.complete = true;

  catalogue.completedGeneration = 4;
  check(resolve().decision == D::NOT_READY);
  catalogue.completedGeneration = 5;

  catalogue.deviceLifetime = 2;
  check(resolve().decision == D::NOT_READY);
  catalogue.deviceLifetime = 3;

  catalogue.uuid = "other-output";
  check(resolve().decision == D::NOT_READY);
  catalogue.uuid = "uuid-1";

  catalogue.edidDigest = "other-edid";
  check(resolve().decision == D::NOT_READY);
  catalogue.edidDigest = "edid-1";

  request.expectedUuid = "other-output";
  check(resolve().decision == D::IDENTITY_MISMATCH);
  request.expectedUuid = "uuid-1";

  request.expectedDeviceLifetime = 2;
  check(resolve().decision == D::IDENTITY_MISMATCH);
  request.expectedDeviceLifetime = 3;

  request.expectedSelectedGeneration = 3;
  check(resolve().decision == D::IDENTITY_MISMATCH);
  request.expectedSelectedGeneration = 4;

  request.expectedEdidDigest = "wrong-edid";
  check(resolve().decision == D::IDENTITY_MISMATCH);
  request.expectedEdidDigest = "edid-1";

  request.expectedDeviceGeneration = 4;
  check(resolve().decision == D::NOT_READY);
  request.expectedDeviceGeneration = 5;

  request.expectedPublicationGeneration = 4;
  check(resolve().decision == D::NOT_READY);
  request.expectedPublicationGeneration = 5;

  check(CKWinOutputRequestPolicy::Resolve(
      observation, catalogue, request, true, true).decision == D::BUSY);

  observation.status = KWinOutputObservationStatus::AMBIGUOUS;
  check(resolve().decision == D::NOT_READY);
  observation.status = KWinOutputObservationStatus::CURRENT;

  observation.publicationGeneration = 0;
  check(resolve().decision == D::NOT_READY);
  observation.publicationGeneration = 5;

  // HDR-only transitions do not require a new selected-output generation.
  request.changeMode = false;
  request.changeHdr = true;
  request.targetHdr = false;
  check(resolve().decision == D::PROPOSED);
  check(resolve().changeHdr);
  check(!resolve().changeMode);

  check(CKWinOutputRequestPolicy::Resolve(
      observation, catalogue, request, false, false).decision ==
      D::UNSUPPORTED);

  // HDR-only policy needs the same exact catalogue authority.
  catalogue.complete = false;
  check(resolve().decision == D::NOT_READY);
  catalogue.complete = true;

  observation.device->hdrEnabled = false;
  observation.device->completedGeneration = 6;
  observation.publicationGeneration = 6;

  // The old request must not survive an HDR-only transition.
  check(resolve().decision == D::NOT_READY);

  request.expectedDeviceGeneration = 6;
  check(resolve().decision == D::NOT_READY);

  request.expectedPublicationGeneration = 6;
  check(resolve().decision == D::NOT_READY);
  catalogue.completedGeneration = 6;
  check(resolve().decision == D::NO_CHANGE_REQUIRED);

  // Existing selected-output generation remains at 4.
  check(observation.selectedOutputGeneration == 4);

  request.changeMode = true;
  request.targetMode = {3840,2160,23976,5};
  catalogue.completedGeneration = 5;
  check(resolve().decision == D::NOT_READY);

  catalogue.completedGeneration = 6;
  check(resolve().decision == D::PROPOSED);

  observation.device->deviceLifetime = 4;
  check(resolve().decision == D::IDENTITY_MISMATCH);

  std::cout << "PASS: " << passed
            << " standalone policy assertions\n";
  std::cout << "PASS: no Wayland dependencies or display requests\n";
}
