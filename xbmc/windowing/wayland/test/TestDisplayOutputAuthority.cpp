/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/DisplayOutput.h"
#include "windowing/wayland/DisplayOutputAuthority.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::WAYLAND;

TEST(TestDisplayOutputAuthority, NoEnteredOutputsAreUnavailable)
{
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(0), DisplayOutputAuthorityState::UNAVAILABLE);
}

TEST(TestDisplayOutputAuthority, OneEnteredOutputIsAuthoritative)
{
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(1), DisplayOutputAuthorityState::AUTHORITATIVE);
}

TEST(TestDisplayOutputAuthority, MultipleEnteredOutputsAreAmbiguous)
{
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(2), DisplayOutputAuthorityState::AMBIGUOUS);
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(3), DisplayOutputAuthorityState::AMBIGUOUS);
}

TEST(TestDisplayOutputAuthority, SelectionUsesOnlyEnteredOutputCount)
{
  std::set<std::shared_ptr<COutput>> enteredOutputs;
  enteredOutputs.emplace();

  const auto selection = SelectObservedDisplayOutput(enteredOutputs);
  EXPECT_EQ(selection.state, DisplayOutputAuthorityState::AUTHORITATIVE);
  EXPECT_FALSE(selection.output);
}

TEST(TestDisplayOutputAuthority, PayloadEquivalenceIgnoresGeneration)
{
  DisplayOutputSnapshot first;
  first.identity.backendId = "42";
  first.currentMode = PhysicalDisplayMode{{3840, 2161}, 144000, true, false};
  first.advertisedModes = {*first.currentMode};
  first.generation = DisplayOutputGeneration{1};

  auto same = first;
  same.generation = DisplayOutputGeneration{2};
  EXPECT_TRUE(SameDisplayOutputSnapshotPayload(first, same));

  same.currentMode->refreshMilliHz = 120000;
  EXPECT_FALSE(SameDisplayOutputSnapshotPayload(first, same));
}

TEST(TestDisplayOutputAuthority, ExactPhysicalExtentIsPreserved)
{
  DisplayOutputSnapshot snapshot;
  snapshot.currentMode = PhysicalDisplayMode{{3840, 2161}, 144000, true, false};

  EXPECT_EQ(snapshot.currentMode->pixelExtent, CSizeInt(3840, 2161));
}

TEST(TestDisplayOutputAuthority, PresentationGeometryCannotAffectAuthorityCount)
{
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(0), DisplayOutputAuthorityState::UNAVAILABLE);
  EXPECT_EQ(ClassifyDisplayOutputAuthorityCount(1), DisplayOutputAuthorityState::AUTHORITATIVE);
}
