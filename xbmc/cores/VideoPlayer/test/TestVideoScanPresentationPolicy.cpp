/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoScanPresentationPolicy.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

TEST(TestVideoScanPresentationPolicy,
     NoDeinterlaceNeedsNoScanGuess)
{
  constexpr VideoSourceScanState scan;

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::NONE, false);

  static_assert(decision.IsResolved());

  EXPECT_EQ(decision.field,
            VideoScanPresentationField::NONE);
  EXPECT_EQ(decision.method,
            VideoScanPresentationMethod::SINGLE);
}

TEST(TestVideoScanPresentationPolicy,
     ProgressiveSourceAlwaysPresentsSingle)
{
  constexpr auto scan =
      MakeVideoSourceScanStateFromFrame(false, false);

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BOB, true);

  static_assert(decision.IsResolved());

  EXPECT_EQ(decision.field,
            VideoScanPresentationField::NONE);
  EXPECT_EQ(decision.method,
            VideoScanPresentationMethod::SINGLE);
}

TEST(TestVideoScanPresentationPolicy,
     TopFirstBlendMatchesLegacyDecision)
{
  constexpr auto scan =
      MakeVideoSourceScanStateFromFrame(true, true);

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BLEND, false);

  static_assert(decision.IsResolved());

  EXPECT_EQ(decision.field,
            VideoScanPresentationField::TOP);
  EXPECT_EQ(decision.method,
            VideoScanPresentationMethod::BLEND);
}

TEST(TestVideoScanPresentationPolicy,
     BottomFirstBobMatchesLegacyDecision)
{
  constexpr auto scan =
      MakeVideoSourceScanStateFromFrame(true, false);

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BOB, false);

  static_assert(decision.IsResolved());

  EXPECT_EQ(decision.field,
            VideoScanPresentationField::BOTTOM);
  EXPECT_EQ(decision.method,
            VideoScanPresentationMethod::BOB);
}

TEST(TestVideoScanPresentationPolicy,
     GenericMethodUsesRendererDoublePassCapability)
{
  constexpr auto scan =
      MakeVideoSourceScanStateFromFrame(true, true);

  constexpr auto doublePass =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::OTHER, true);

  constexpr auto singlePass =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::OTHER, false);

  static_assert(doublePass.IsResolved());
  static_assert(singlePass.IsResolved());

  EXPECT_EQ(doublePass.method,
            VideoScanPresentationMethod::BOB);
  EXPECT_EQ(singlePass.method,
            VideoScanPresentationMethod::SINGLE);
}

TEST(TestVideoScanPresentationPolicy,
     UnknownScanDoesNotBecomeProgressive)
{
  constexpr VideoSourceScanState scan;

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BOB, true);

  static_assert(!decision.IsResolved());

  EXPECT_EQ(decision.status,
            VideoScanPresentationStatus::SCAN_UNRESOLVED);
}

TEST(TestVideoScanPresentationPolicy,
     UnknownInterlacedFieldOrderDoesNotBecomeBottomFirst)
{
  constexpr VideoSourceScanState scan{
      VideoSourceScanType::INTERLACED,
      VideoSourceFieldOrder::UNKNOWN,
      VideoSourceFactOrigin::STREAM,
      VideoSourceFactOrigin::UNRESOLVED};

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BOB, true);

  static_assert(!decision.IsResolved());

  EXPECT_EQ(
      decision.status,
      VideoScanPresentationStatus::FIELD_ORDER_UNRESOLVED);
  EXPECT_EQ(decision.field,
            VideoScanPresentationField::NONE);
}

TEST(TestVideoScanPresentationPolicy,
     InvalidScanStateFailsClosed)
{
  constexpr VideoSourceScanState scan{
      VideoSourceScanType::PROGRESSIVE,
      VideoSourceFieldOrder::TOP_FIRST,
      VideoSourceFactOrigin::FRAME,
      VideoSourceFactOrigin::FRAME};

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::RENDER_BOB, true);

  static_assert(!decision.IsResolved());

  EXPECT_EQ(decision.status,
            VideoScanPresentationStatus::INVALID_SCAN_STATE);
}

TEST(TestVideoScanPresentationPolicy,
     DoublePassDoesNotInventFieldForProgressiveSource)
{
  constexpr auto scan =
      MakeVideoSourceScanStateFromFrame(false, false);

  constexpr auto decision =
      ResolveVideoScanPresentationPolicy(
          scan, VideoScanDeinterlaceIntent::OTHER, true);

  static_assert(decision.IsResolved());

  EXPECT_EQ(decision.field,
            VideoScanPresentationField::NONE);
  EXPECT_EQ(decision.method,
            VideoScanPresentationMethod::SINGLE);
}
