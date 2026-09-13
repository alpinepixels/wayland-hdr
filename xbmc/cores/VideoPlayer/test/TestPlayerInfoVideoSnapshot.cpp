/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/PlayerInfoVideoSnapshot.h"

#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoPresentationInfo MakeCurrentPresentation()
{
  VideoPresentationInfo presentation;
  presentation.valid = true;
  presentation.current = true;
  presentation.identity = {3, 4, 5};
  presentation.handle = {1, 9};
  presentation.sourcePacketSequence = 11;
  return presentation;
}
} // unnamed namespace

static_assert(std::is_same_v<decltype(std::declval<PlayerInfoVideoSnapshot&>().Presentation()),
                             const VideoPresentationInfo&>);

TEST(TestPlayerInfoVideoSnapshot, DefaultSnapshotIsInvalidAndNotCurrent)
{
  const PlayerInfoVideoSnapshot snapshot;

  EXPECT_FALSE(snapshot.IsValid());
  EXPECT_FALSE(snapshot.IsCurrent());
  EXPECT_FALSE(snapshot.Presentation().IsValid());
}

TEST(TestPlayerInfoVideoSnapshot, CopiesExactCurrentPresentationByValue)
{
  const auto presentation = MakeCurrentPresentation();
  const PlayerInfoVideoSnapshot snapshot{presentation};

  EXPECT_TRUE(snapshot.IsValid());
  EXPECT_TRUE(snapshot.IsCurrent());
  EXPECT_EQ(snapshot.Presentation().identity.epoch, 3U);
  EXPECT_EQ(snapshot.Presentation().identity.sequence, 4U);
  EXPECT_EQ(snapshot.Presentation().identity.timelineGeneration, 5U);
  EXPECT_EQ(snapshot.Presentation().handle.index, 1);
  EXPECT_EQ(snapshot.Presentation().handle.generation, 9U);
  EXPECT_EQ(snapshot.Presentation().sourcePacketSequence, 11U);
}

TEST(TestPlayerInfoVideoSnapshot, InputMutationDoesNotChangeSnapshot)
{
  auto presentation = MakeCurrentPresentation();
  const PlayerInfoVideoSnapshot snapshot{presentation};

  presentation.identity = {13, 14, 15};
  presentation.handle = {2, 19};
  presentation.sourcePacketSequence = 21;
  presentation.current = false;

  EXPECT_TRUE(snapshot.IsCurrent());
  EXPECT_EQ(snapshot.Presentation().identity.epoch, 3U);
  EXPECT_EQ(snapshot.Presentation().handle.generation, 9U);
  EXPECT_EQ(snapshot.Presentation().sourcePacketSequence, 11U);
}

TEST(TestPlayerInfoVideoSnapshot, PreservesCodedFactProvenanceStates)
{
  auto presentation = MakeCurrentPresentation();
  presentation.source.coded.codec = {"hevc", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"", VideoSourceFactAvailability::KNOWN_ABSENT,
                                       VideoSourceFactOrigin::CODEC};
  presentation.source.coded.level = {"", VideoSourceFactAvailability::UNRESOLVED,
                                     VideoSourceFactOrigin::UNRESOLVED};
  const PlayerInfoVideoSnapshot snapshot{presentation};

  const auto& coded = snapshot.Presentation().source.coded;
  const auto& codec = coded.codec;
  EXPECT_EQ(codec.value, "hevc");
  EXPECT_EQ(codec.availability, VideoSourceFactAvailability::KNOWN);
  EXPECT_EQ(codec.origin, VideoSourceFactOrigin::STREAM);
  EXPECT_EQ(coded.profile.availability, VideoSourceFactAvailability::KNOWN_ABSENT);
  EXPECT_EQ(coded.profile.origin, VideoSourceFactOrigin::CODEC);
  EXPECT_EQ(coded.level.availability, VideoSourceFactAvailability::UNRESOLVED);
  EXPECT_EQ(coded.level.origin, VideoSourceFactOrigin::UNRESOLVED);
  EXPECT_EQ(coded.container.availability, VideoSourceFactAvailability::NOT_OBSERVED);
}

TEST(TestPlayerInfoVideoSnapshot, DoesNotInferIndependentObservationDomains)
{
  auto presentation = MakeCurrentPresentation();
  presentation.qualifiedOutput.emplace();
  presentation.presentedOutput.emplace();
  presentation.targetUse.emplace();
  const PlayerInfoVideoSnapshot snapshot{presentation};

  EXPECT_TRUE(snapshot.Presentation().qualifiedOutput.has_value());
  EXPECT_TRUE(snapshot.Presentation().presentedOutput.has_value());
  EXPECT_TRUE(snapshot.Presentation().targetUse.has_value());
  EXPECT_FALSE(snapshot.Presentation().rendererExecution.has_value());
  EXPECT_FALSE(snapshot.Presentation().geometry.has_value());
  EXPECT_FALSE(snapshot.Presentation().realizedOutput.has_value());
  EXPECT_FALSE(snapshot.Presentation().presentationTarget.has_value());
}

TEST(TestPlayerInfoVideoSnapshot, PreservesUnobservedFacts)
{
  const auto presentation = MakeCurrentPresentation();
  const PlayerInfoVideoSnapshot snapshot{presentation};

  const auto& profile = snapshot.Presentation().source.coded.profile;
  EXPECT_TRUE(profile.value.empty());
  EXPECT_EQ(profile.availability, VideoSourceFactAvailability::NOT_OBSERVED);
  EXPECT_EQ(profile.origin, VideoSourceFactOrigin::UNRESOLVED);
}
