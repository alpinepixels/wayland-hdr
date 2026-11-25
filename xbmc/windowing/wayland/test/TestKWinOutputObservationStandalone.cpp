#include "../KWinOutputObservation.h"

#include <cassert>
#include <vector>

using namespace KODI::WINDOWING::WAYLAND;

int main()
{
  CKWinOutputObservationResolver resolver;
  KWinSelectedOutputEvidence selected{"HDMI-A-1", 3840, 2160, 144000, 12, true, 4, 42};
  KWinOutputDeviceEvidence device{"HDMI-A-1", "uuid-1", "edid-1", 3840, 2160,
                                  144000, true, 5, 1, true};
  auto current = resolver.Resolve(selected, {device});
  assert(current.status == KWinOutputObservationStatus::CURRENT);
  assert(current.publicationGeneration == 1);
  assert(current.device->hdrEnabled);

  current = resolver.Resolve(selected, {device});
  assert(current.publicationGeneration == 1); // stable observation

  auto alternate = device;
  alternate.refreshMilliHz = 119880;
  alternate.completedGeneration = 2;
  current = resolver.Resolve(selected, {alternate});
  assert(current.status == KWinOutputObservationStatus::MODE_MISMATCH);
  assert(current.device);
  assert(current.device->completedGeneration == 2);
  assert(current.device->refreshMilliHz == 119880);

  selected.refreshMilliHz = 119880;
  selected.selectedOutputGeneration = 13;
  current = resolver.Resolve(selected, {alternate});
  assert(current.status == KWinOutputObservationStatus::CURRENT);
  assert(current.device->completedGeneration == 2);

  auto duplicate = alternate;
  duplicate.uuid = "uuid-2";
  current = resolver.Resolve(selected, {alternate, duplicate});
  assert(current.status == KWinOutputObservationStatus::AMBIGUOUS);
  assert(!current.device);

  current = resolver.Resolve(selected, {});
  assert(current.status == KWinOutputObservationStatus::UNAVAILABLE);

  alternate.complete = false;
  current = resolver.Resolve(selected, {alternate});
  assert(current.status == KWinOutputObservationStatus::INCOMPLETE);

  alternate.complete = true;
  alternate.deviceLifetime = 6;
  current = resolver.Resolve(selected, {alternate});
  assert(current.status == KWinOutputObservationStatus::CURRENT);
  assert(current.device->deviceLifetime == 6);

  selected.authoritative = false;
  current = resolver.Resolve(selected, {alternate});
  assert(current.status == KWinOutputObservationStatus::UNAVAILABLE);
  assert(!current.device);
}
