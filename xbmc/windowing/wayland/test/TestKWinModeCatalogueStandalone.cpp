#ifdef NDEBUG
#undef NDEBUG
#endif

#include "../KWinModeCatalogue.h"

#include <cassert>
#include <iostream>
#include <vector>

using namespace KODI::WINDOWING::WAYLAND;

int main()
{
  unsigned int passed = 0;
  auto check = [&](bool condition) {
    assert(condition);
    ++passed;
  };

  const std::vector<KWinObservedModeState> modes{
      {3840, 2160, 144000, true, true, false, 1, true},
      {3840, 2160, 23976, true, true, false, 2, false},
      {3840, 2160, 24000, true, true, false, 3, false}};

  auto result = BuildKWinModeCatalogue(modes);
  check(result.complete);
  check(result.modes.size() == 3);
  check(result.modes[1].refreshMilliHz == 23976);
  check(result.modes[2].refreshMilliHz == 24000);

  auto incomplete = modes;
  incomplete[1].hasRefresh = false;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);
  check(result.modes.size() == 2);

  incomplete = modes;
  incomplete[1].hasSize = false;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);

  incomplete = modes;
  incomplete[1].removed = true;
  result = BuildKWinModeCatalogue(incomplete);
  check(result.complete);
  check(result.modes.size() == 2);

  result = BuildKWinModeCatalogue({});
  check(!result.complete);
  check(result.modes.empty());

  incomplete = modes;
  incomplete[0].refreshMilliHz = 0;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);

  incomplete = modes;
  incomplete[0].width = -1;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);

  // Preserve duplicate mode descriptions so the request policy
  // can explicitly reject ambiguous numeric matches. Each still has an exact
  // native mode identity within this device lifetime.
  incomplete = modes;
  incomplete.push_back(modes[1]);
  incomplete.back().nativeModeIdentity = 4;
  result = BuildKWinModeCatalogue(incomplete);
  check(result.complete);
  check(result.modes.size() == 4);

  incomplete.back().nativeModeIdentity = modes[1].nativeModeIdentity;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);

  incomplete = modes;
  incomplete[0].current = false;
  result = BuildKWinModeCatalogue(incomplete);
  check(!result.complete);

  // Older aggregate initializers remain valid.
  KWinOutputDeviceEvidence evidence{
      "HDMI-A-1", "uuid", "edid",
      3840, 2160, 144000, true, 3, 5, true};
  check(evidence.complete);
  check(!evidence.modeCatalogueComplete);
  check(evidence.availableModes.empty());

  std::cout << "PASS: " << passed
            << " mode-catalogue assertions\n";
}
