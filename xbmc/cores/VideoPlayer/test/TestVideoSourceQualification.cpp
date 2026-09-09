/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoSourceQualification.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoSourceCodedFormat KnownCodedFormat()
{
  return {
      {"h264", VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::CODEC},
      {"high", VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::CODEC},
      {"4.1", VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::CODEC},
      {"matroska", VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::DEMUXER},
  };
}
} // unnamed namespace

TEST(TestVideoSourceQualification, DefaultCodedFormatIsValidAndNotObserved)
{
  const VideoSourceCodedFormat coded;

  EXPECT_TRUE(coded.IsStructurallyValid());
  EXPECT_EQ(coded.codec.availability, VideoSourceFactAvailability::NOT_OBSERVED);
  EXPECT_EQ(coded.profile.availability, VideoSourceFactAvailability::NOT_OBSERVED);
  EXPECT_EQ(coded.level.availability, VideoSourceFactAvailability::NOT_OBSERVED);
  EXPECT_EQ(coded.container.availability, VideoSourceFactAvailability::NOT_OBSERVED);
}

TEST(TestVideoSourceQualification, KnownCodedFactsRemainQualified)
{
  const auto coded = KnownCodedFormat();

  ASSERT_TRUE(coded.IsStructurallyValid());
  EXPECT_EQ(coded.codec.value, "h264");
  EXPECT_EQ(coded.container.origin, VideoSourceFactOrigin::DEMUXER);

  const auto source = MakeQualifiedVideoSource(
      {1, 2, 3}, {}, coded, {}, {}, {});
  EXPECT_EQ(source.coded.profile.value, "high");
}

TEST(TestVideoSourceQualification, CodedFactAvailabilityAndValueMustAgree)
{
  VideoSourceCodedFact malformed{"h264", VideoSourceFactAvailability::NOT_OBSERVED,
                                 VideoSourceFactOrigin::CODEC};
  EXPECT_FALSE(malformed.IsStructurallyValid());

  malformed = {"", VideoSourceFactAvailability::KNOWN, VideoSourceFactOrigin::CODEC};
  EXPECT_FALSE(malformed.IsStructurallyValid());

  malformed = {"", VideoSourceFactAvailability::KNOWN_ABSENT,
               VideoSourceFactOrigin::UNRESOLVED};
  EXPECT_FALSE(malformed.IsStructurallyValid());
}

TEST(TestVideoSourceQualification, KnownAbsentAndUnresolvedAreDistinct)
{
  const VideoSourceCodedFact absent{"", VideoSourceFactAvailability::KNOWN_ABSENT,
                                    VideoSourceFactOrigin::DEMUXER};
  const VideoSourceCodedFact unresolved{"", VideoSourceFactAvailability::UNRESOLVED,
                                         VideoSourceFactOrigin::CODEC};

  EXPECT_TRUE(absent.IsStructurallyValid());
  EXPECT_TRUE(unresolved.IsStructurallyValid());
  EXPECT_NE(absent.availability, unresolved.availability);
}

TEST(TestVideoSourceQualification, UnobservedCodedFactsDoNotBlockTransport)
{
  VideoSourceColorState color;
  color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  color.layout.decodedWidth = 1920;
  color.layout.decodedHeight = 1080;
  color.layout.visibleWidth = 1920;
  color.layout.visibleHeight = 1080;
  color.layout.codedWidth = 1920;
  color.layout.codedHeight = 1080;

  const auto source = MakeQualifiedVideoSource(
      {1, 2, 3}, color, {}, MakeVideoSourceScanStateFromFrame(false, false),
      MakeVideoSourceTemporalState(24, 1, false, false, 0),
      MakeVideoSourceDisplayGeometryState(1, 1, 0, 0, 0.0, false, 0));

  EXPECT_TRUE(source.IsStructurallyValid());
  EXPECT_TRUE(source.IsQualifiedForTransport());
}

TEST(TestVideoSourceQualification, MalformedCodedFactsInvalidateQualifiedSource)
{
  VideoSourceColorState color;
  color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  color.layout.decodedWidth = 1920;
  color.layout.decodedHeight = 1080;
  color.layout.visibleWidth = 1920;
  color.layout.visibleHeight = 1080;
  color.layout.codedWidth = 1920;
  color.layout.codedHeight = 1080;

  auto source = MakeQualifiedVideoSource(
      {1, 2, 3}, color, {}, MakeVideoSourceScanStateFromFrame(false, false),
      MakeVideoSourceTemporalState(24, 1, false, false, 0),
      MakeVideoSourceDisplayGeometryState(1, 1, 0, 0, 0.0, false, 0));
  source.coded.codec = {
      "hevc", VideoSourceFactAvailability::NOT_OBSERVED, VideoSourceFactOrigin::CODEC};

  EXPECT_FALSE(source.coded.IsStructurallyValid());
  EXPECT_FALSE(source.IsStructurallyValid());
  EXPECT_FALSE(source.IsQualifiedForTransport());
}

TEST(TestVideoSourceQualification, DefaultScanStateIsValidAndUnresolved)
{
  constexpr VideoSourceScanState state;

  static_assert(state.IsStructurallyValid());
  static_assert(!state.IsScanQualified());
  static_assert(!state.HasQualifiedFieldOrder());

  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_FALSE(state.IsScanQualified());
  EXPECT_FALSE(state.HasQualifiedFieldOrder());
}

TEST(TestVideoSourceQualification, ProgressiveFrameFactIsQualified)
{
  constexpr auto state =
      MakeVideoSourceScanStateFromFrame(false, false);

  static_assert(state.IsStructurallyValid());
  static_assert(state.IsScanQualified());
  static_assert(!state.HasQualifiedFieldOrder());

  EXPECT_EQ(state.scan, VideoSourceScanType::PROGRESSIVE);
  EXPECT_EQ(state.scanOrigin, VideoSourceFactOrigin::FRAME);
  EXPECT_EQ(state.fieldOrder, VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(state.fieldOrderOrigin,
            VideoSourceFactOrigin::UNRESOLVED);
}

TEST(TestVideoSourceQualification, ProgressiveFrameIgnoresFieldOrderFlag)
{
  constexpr auto state =
      MakeVideoSourceScanStateFromFrame(false, true);

  static_assert(state.IsStructurallyValid());

  EXPECT_EQ(state.scan, VideoSourceScanType::PROGRESSIVE);
  EXPECT_EQ(state.fieldOrder, VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(state.fieldOrderOrigin,
            VideoSourceFactOrigin::UNRESOLVED);
}

TEST(TestVideoSourceQualification, InterlacedTopFirstFrameIsQualified)
{
  constexpr auto state =
      MakeVideoSourceScanStateFromFrame(true, true);

  static_assert(state.IsStructurallyValid());
  static_assert(state.IsScanQualified());
  static_assert(state.HasQualifiedFieldOrder());

  EXPECT_EQ(state.scan, VideoSourceScanType::INTERLACED);
  EXPECT_EQ(state.fieldOrder, VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(state.scanOrigin, VideoSourceFactOrigin::FRAME);
  EXPECT_EQ(state.fieldOrderOrigin, VideoSourceFactOrigin::FRAME);
}

TEST(TestVideoSourceQualification, InterlacedBottomFirstFrameIsQualified)
{
  constexpr auto state =
      MakeVideoSourceScanStateFromFrame(true, false);

  static_assert(state.IsStructurallyValid());
  static_assert(state.IsScanQualified());
  static_assert(state.HasQualifiedFieldOrder());

  EXPECT_EQ(state.scan, VideoSourceScanType::INTERLACED);
  EXPECT_EQ(state.fieldOrder, VideoSourceFieldOrder::BOTTOM_FIRST);
}

TEST(TestVideoSourceQualification,
     InterlacedUnknownFieldOrderRemainsRepresentable)
{
  constexpr VideoSourceScanState state{
      VideoSourceScanType::INTERLACED,
      VideoSourceFieldOrder::UNKNOWN,
      VideoSourceFactOrigin::STREAM,
      VideoSourceFactOrigin::UNRESOLVED};

  static_assert(state.IsStructurallyValid());
  static_assert(state.IsScanQualified());
  static_assert(!state.HasQualifiedFieldOrder());

  EXPECT_TRUE(state.IsStructurallyValid());
  EXPECT_TRUE(state.IsScanQualified());
  EXPECT_FALSE(state.HasQualifiedFieldOrder());
}

TEST(TestVideoSourceQualification, ProgressiveSourceRejectsFieldOrder)
{
  constexpr VideoSourceScanState state{
      VideoSourceScanType::PROGRESSIVE,
      VideoSourceFieldOrder::TOP_FIRST,
      VideoSourceFactOrigin::FRAME,
      VideoSourceFactOrigin::FRAME};

  static_assert(!state.IsStructurallyValid());

  EXPECT_FALSE(state.IsStructurallyValid());
  EXPECT_FALSE(state.IsScanQualified());
  EXPECT_FALSE(state.HasQualifiedFieldOrder());
}

TEST(TestVideoSourceQualification, ResolvedScanRequiresProvenance)
{
  constexpr VideoSourceScanState state{
      VideoSourceScanType::INTERLACED,
      VideoSourceFieldOrder::UNKNOWN,
      VideoSourceFactOrigin::UNRESOLVED,
      VideoSourceFactOrigin::UNRESOLVED};

  static_assert(!state.IsStructurallyValid());

  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoSourceQualification, ResolvedFieldOrderRequiresProvenance)
{
  constexpr VideoSourceScanState state{
      VideoSourceScanType::INTERLACED,
      VideoSourceFieldOrder::BOTTOM_FIRST,
      VideoSourceFactOrigin::FRAME,
      VideoSourceFactOrigin::UNRESOLVED};

  static_assert(!state.IsStructurallyValid());

  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoSourceQualification, CadenceInferenceRemainsRepresentable)
{
  constexpr VideoSourceScanState state{
      VideoSourceScanType::INTERLACED,
      VideoSourceFieldOrder::BOTTOM_FIRST,
      VideoSourceFactOrigin::INFERRED_CADENCE,
      VideoSourceFactOrigin::INFERRED_CADENCE};

  static_assert(state.IsStructurallyValid());
  static_assert(state.IsScanQualified());
  static_assert(state.HasQualifiedFieldOrder());

  EXPECT_TRUE(state.IsStructurallyValid());
}


TEST(TestVideoSourceQualification,
     FixedRateTemporalStatePreservesExactRational)
{
  constexpr auto state =
      MakeVideoSourceTemporalState(24000, 1001, false, false, 0);

  static_assert(state.IsStructurallyValid());
  static_assert(state.HasStableCadence());
  static_assert(state.nominalRate.Matches(24000, 1001));
  static_assert(state.nominalRate.Matches(48000, 2002));

  EXPECT_EQ(state.mode, VideoSourceTemporalMode::FIXED_RATE);
  EXPECT_EQ(state.modeOrigin, VideoSourceFactOrigin::STREAM);
  EXPECT_EQ(state.nominalRate.rate, 24000);
  EXPECT_EQ(state.nominalRate.scale, 1001);
  EXPECT_EQ(state.nominalRate.origin, VideoSourceFactOrigin::STREAM);
  EXPECT_EQ(state.frameRepeatPictOrigin, VideoSourceFactOrigin::FRAME);
}

TEST(TestVideoSourceQualification,
     VariableRateRetainsNominalRateWithoutClaimingStableCadence)
{
  constexpr auto state =
      MakeVideoSourceTemporalState(30000, 1001, true, false, 0);

  static_assert(state.IsStructurallyValid());
  static_assert(!state.HasStableCadence());

  EXPECT_EQ(state.mode, VideoSourceTemporalMode::VARIABLE_RATE);
  EXPECT_TRUE(state.nominalRate.IsQualified());
  EXPECT_FALSE(state.HasStableCadence());
}

TEST(TestVideoSourceQualification, StillOverridesVariableRateClassification)
{
  constexpr auto state =
      MakeVideoSourceTemporalState(25, 1, true, true, 0);

  static_assert(state.IsStructurallyValid());
  static_assert(!state.HasStableCadence());

  EXPECT_EQ(state.mode, VideoSourceTemporalMode::STILL);
  EXPECT_TRUE(state.nominalRate.IsQualified());
}

TEST(TestVideoSourceQualification, MissingRateRemainsUnknown)
{
  constexpr auto state =
      MakeVideoSourceTemporalState(0, 0, false, false, 0);

  static_assert(state.IsStructurallyValid());
  static_assert(!state.HasStableCadence());

  EXPECT_EQ(state.mode, VideoSourceTemporalMode::UNKNOWN);
  EXPECT_EQ(state.modeOrigin, VideoSourceFactOrigin::UNRESOLVED);
  EXPECT_FALSE(state.nominalRate.IsQualified());
}

TEST(TestVideoSourceQualification, DecoderRepeatPictIsPreservedExactly)
{
  constexpr auto state =
      MakeVideoSourceTemporalState(25, 1, false, false, 2);

  static_assert(state.IsStructurallyValid());

  EXPECT_EQ(state.frameRepeatPict, 2);
  EXPECT_EQ(state.frameRepeatPictOrigin, VideoSourceFactOrigin::FRAME);
}

TEST(TestVideoSourceQualification, FixedRateWithoutRateIsInvalid)
{
  constexpr VideoSourceTemporalState state{
      VideoSourceTemporalMode::FIXED_RATE,
      VideoSourceFactOrigin::STREAM,
      {},
      0,
      VideoSourceFactOrigin::UNRESOLVED};

  static_assert(!state.IsStructurallyValid());

  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoSourceQualification, PartialRationalRateIsInvalid)
{
  constexpr VideoSourceRationalRate rate{
      24000,
      0,
      VideoSourceFactOrigin::STREAM};

  static_assert(!rate.IsStructurallyValid());

  EXPECT_FALSE(rate.IsStructurallyValid());
}


TEST(TestVideoSourceQualification,
     FrameSampleAspectWinsOverCodecSampleAspect)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          4, 3,
          1, 1,
          0.0, false,
          0);

  ASSERT_TRUE(state.IsStructurallyValid());
  ASSERT_TRUE(state.HasQualifiedSampleAspectRatio());

  EXPECT_EQ(state.sampleAspectRatio.numerator, 4);
  EXPECT_EQ(state.sampleAspectRatio.denominator, 3);
  EXPECT_EQ(state.sampleAspectRatio.origin,
            VideoSourceFactOrigin::FRAME);
}

TEST(TestVideoSourceQualification,
     CodecSampleAspectIsFallbackWhenFrameIsUnresolved)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          0, 0,
          16, 15,
          0.0, false,
          0);

  ASSERT_TRUE(state.IsStructurallyValid());
  ASSERT_TRUE(state.HasQualifiedSampleAspectRatio());

  EXPECT_EQ(state.sampleAspectRatio.numerator, 16);
  EXPECT_EQ(state.sampleAspectRatio.denominator, 15);
  EXPECT_EQ(state.sampleAspectRatio.origin,
            VideoSourceFactOrigin::CODEC);
}

TEST(TestVideoSourceQualification,
     MissingSampleAspectRemainsUnresolved)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          0, 0,
          0, 0,
          0.0, false,
          0);

  ASSERT_TRUE(state.IsStructurallyValid());

  EXPECT_FALSE(state.HasQualifiedSampleAspectRatio());
  EXPECT_EQ(state.sampleAspectRatio.origin,
            VideoSourceFactOrigin::UNRESOLVED);
}

TEST(TestVideoSourceQualification,
     StreamDisplayAspectAndForcedFlagRemainExplicit)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          1, 1,
          1, 1,
          16.0 / 9.0, true,
          0);

  ASSERT_TRUE(state.IsStructurallyValid());
  ASSERT_TRUE(state.HasQualifiedStreamDisplayAspect());

  EXPECT_TRUE(state.forcedDisplayAspect);
  EXPECT_DOUBLE_EQ(state.streamDisplayAspect, 16.0 / 9.0);
  EXPECT_EQ(state.streamDisplayAspectOrigin,
            VideoSourceFactOrigin::STREAM);
}

TEST(TestVideoSourceQualification,
     ForcedDisplayAspectWithoutAspectIsInvalid)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          1, 1,
          1, 1,
          0.0, true,
          0);

  EXPECT_FALSE(state.IsStructurallyValid());
}

TEST(TestVideoSourceQualification,
     OrientationIsNormalizedWithoutLosingSourceProvenance)
{
  const auto clockwise =
      MakeVideoSourceDisplayGeometryState(
          1, 1, 0, 0, 0.0, false, 450);

  ASSERT_TRUE(clockwise.IsStructurallyValid());
  EXPECT_EQ(clockwise.orientationDegrees, 90);
  EXPECT_EQ(clockwise.orientationOrigin,
            VideoSourceFactOrigin::STREAM);

  const auto negative =
      MakeVideoSourceDisplayGeometryState(
          1, 1, 0, 0, 0.0, false, -90);

  ASSERT_TRUE(negative.IsStructurallyValid());
  EXPECT_EQ(negative.orientationDegrees, 270);
}

TEST(TestVideoSourceQualification,
     ZeroOrientationIsExplicitDefaultNotInventedRotation)
{
  const auto state =
      MakeVideoSourceDisplayGeometryState(
          1, 1, 0, 0, 0.0, false, 0);

  ASSERT_TRUE(state.IsStructurallyValid());
  EXPECT_EQ(state.orientationDegrees, 0);
  EXPECT_EQ(state.orientationOrigin,
            VideoSourceFactOrigin::DEFAULTED);
  EXPECT_TRUE(state.HasQualifiedOrientation());
}


TEST(TestVideoSourceQualification,
     UnifiedSourceRequiresQualifiedIdentity)
{
  VideoSourceColorState color;

  // Build a minimal structurally valid opaque source. Pixel/resource details
  // are intentionally irrelevant to this identity invariant.
  color.classification = VideoSourceClassification::UNKNOWN;
  color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  color.layout.decodedWidth = 1920;
  color.layout.decodedHeight = 1080;
  color.layout.visibleWidth = 1920;
  color.layout.visibleHeight = 1080;
  color.layout.codedWidth = 1920;
  color.layout.codedHeight = 1080;

  const auto scan =
      MakeVideoSourceScanStateFromFrame(false, false);
  const auto temporal =
      MakeVideoSourceTemporalState(24000, 1001, false, false, 0);
  const auto geometry =
      MakeVideoSourceDisplayGeometryState(
          1, 1, 0, 0, 16.0 / 9.0, false, 0);

  const auto source =
      MakeQualifiedVideoSource(
          {}, color, scan, temporal, geometry);

  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_FALSE(source.IsIdentityQualified());
  EXPECT_FALSE(source.IsQualifiedForTransport());
}

TEST(TestVideoSourceQualification,
     UnifiedSourceTransportsPartiallyKnownDomains)
{
  VideoSourceColorState color;
  color.classification = VideoSourceClassification::UNKNOWN;
  color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  color.layout.decodedWidth = 720;
  color.layout.decodedHeight = 576;
  color.layout.visibleWidth = 720;
  color.layout.visibleHeight = 576;
  color.layout.codedWidth = 720;
  color.layout.codedHeight = 576;

  // Explicitly unresolved scan and display SAR are legitimate source facts.
  VideoSourceScanState scan;

  const auto temporal =
      MakeVideoSourceTemporalState(25, 1, false, false, 0);

  const auto geometry =
      MakeVideoSourceDisplayGeometryState(
          0, 0, 0, 0, 4.0 / 3.0, true, 0);

  const VideoPictureIdentity identity{1, 2, 3};

  const auto source =
      MakeQualifiedVideoSource(
          identity, color, scan, temporal, geometry);

  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_TRUE(source.IsIdentityQualified());
  ASSERT_TRUE(source.IsQualifiedForTransport());

  EXPECT_FALSE(source.HasQualifiedScan());
  EXPECT_TRUE(source.HasStableCadence());
  EXPECT_FALSE(source.HasQualifiedSampleAspectRatio());
  EXPECT_EQ(source.Layout().visibleWidth, 720U);
  EXPECT_EQ(source.Layout().visibleHeight, 576U);
}

TEST(TestVideoSourceQualification,
     UnifiedSourceRejectsInvalidNestedDomain)
{
  VideoSourceColorState color;
  color.classification = VideoSourceClassification::UNKNOWN;
  color.layout.kind = VideoSourceLayoutKind::PLATFORM_OPAQUE;
  color.layout.decodedWidth = 1920;
  color.layout.decodedHeight = 1080;
  color.layout.visibleWidth = 1920;
  color.layout.visibleHeight = 1080;
  color.layout.codedWidth = 1920;
  color.layout.codedHeight = 1080;

  VideoSourceScanState invalidScan{
      VideoSourceScanType::PROGRESSIVE,
      VideoSourceFieldOrder::TOP_FIRST,
      VideoSourceFactOrigin::FRAME,
      VideoSourceFactOrigin::FRAME};

  const auto temporal =
      MakeVideoSourceTemporalState(24, 1, false, false, 0);

  const auto geometry =
      MakeVideoSourceDisplayGeometryState(
          1, 1, 0, 0, 0.0, false, 0);

  const auto source =
      MakeQualifiedVideoSource(
          {1, 2, 3},
          color,
          invalidScan,
          temporal,
          geometry);

  EXPECT_FALSE(source.IsStructurallyValid());
  EXPECT_FALSE(source.IsQualifiedForTransport());
}
