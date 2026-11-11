/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

TEST(TestVideoFieldProcessingRequirement, ProgressiveContractHasNoFieldPayload)
{
  const auto source = MakeVideoSourceScanStateFromFrame(false, false);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  const auto cadence = MakeVideoSourceTemporalState(24000, 1001, false, false, 0);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      source, execution, cadence, VideoScanDeinterlaceIntent::NONE);

  EXPECT_TRUE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::PROGRESSIVE));
  EXPECT_TRUE(requirement.HasCompleteRequiredFieldFacts());
  EXPECT_EQ(requirement.outputCadence, VideoFieldOutputCadence::SOURCE_PICTURE_RATE);
  EXPECT_EQ(requirement.fieldSequenceAvailability, VideoFieldFactsAvailability::NOT_APPLICABLE);
  EXPECT_EQ(requirement.fieldTimestampAvailability,
            VideoFieldFactsAvailability::NOT_APPLICABLE);
}

TEST(TestVideoFieldProcessingRequirement,
     InterlacedBobTransportsOrderCadenceAndExplicitlyMissingFieldTiming)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, true);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  const auto cadence = MakeVideoSourceTemporalState(30000, 1001, false, false, 1);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      source, execution, cadence, VideoScanDeinterlaceIntent::RENDER_BOB);

  EXPECT_TRUE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
  EXPECT_FALSE(requirement.HasCompleteRequiredFieldFacts());
  EXPECT_EQ(requirement.sourceScan.fieldOrder, VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(requirement.executionScan.fieldOrder, VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(requirement.sourceTemporal.nominalRate.rate, 30000);
  EXPECT_EQ(requirement.sourceTemporal.nominalRate.scale, 1001);
  EXPECT_EQ(requirement.sourceTemporal.frameRepeatPict, 1);
  EXPECT_EQ(requirement.outputCadence, VideoFieldOutputCadence::FIELD_RATE);
  EXPECT_TRUE(requirement.fieldPairRequired);
  EXPECT_TRUE(requirement.fieldTimestampsRequired);
  EXPECT_EQ(requirement.fieldSequenceAvailability, VideoFieldFactsAvailability::NOT_PROVIDED);
  EXPECT_EQ(requirement.fieldTimestampAvailability,
            VideoFieldFactsAvailability::NOT_PROVIDED);
}

TEST(TestVideoFieldProcessingRequirement, ExplicitPairAndFieldTimestampsAreRepresentable)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, false);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  auto requirement = MakeVideoFieldProcessingRequirement(
      source, execution, MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB);
  requirement.fieldSequenceAvailability = VideoFieldFactsAvailability::PROVIDED;
  requirement.fieldSequence = VideoFieldSequencePair{{
      VideoFieldSampleIdentity{{4, 9, 12}, 0, VideoSourceFieldOrder::BOTTOM_FIRST},
      VideoFieldSampleIdentity{{4, 9, 12}, 1, VideoSourceFieldOrder::TOP_FIRST}}};
  requirement.fieldTimestampAvailability = VideoFieldFactsAvailability::PROVIDED;
  requirement.fieldTimestamps = VideoFieldTimestampPair{{
      VideoFieldTimestamp{0, 1, 25}, VideoFieldTimestamp{1, 1, 25}}};

  EXPECT_TRUE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
  EXPECT_TRUE(requirement.HasCompleteRequiredFieldFacts());

  requirement.fieldSequence->fields[1].picture.timelineGeneration++;
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  requirement.fieldSequence->fields[1].picture = {4, 10, 12};
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  requirement.fieldSequence->fields[1].picture = {4, 9, 12};
  requirement.fieldTimestamps->fields[1].ticks = 0;
  EXPECT_FALSE(requirement.fieldTimestamps->IsStructurallyValid());

  requirement.fieldTimestamps->fields[1] = {1, 1, 50};
  EXPECT_FALSE(requirement.fieldTimestamps->IsStructurallyValid());
}

TEST(TestVideoFieldProcessingRequirement, RejectsMalformedAndMismatchedFieldContract)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, true);
  auto execution = MakeVideoExecutionScanStateFromSource(source);
  auto requirement = MakeVideoFieldProcessingRequirement(
      source, execution, MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BLEND);

  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::PROGRESSIVE));

  requirement.fieldSequenceAvailability = VideoFieldFactsAvailability::PROVIDED;
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  execution.fieldOrder = VideoSourceFieldOrder::UNKNOWN;
  execution.fieldOrderOrigin = VideoSourceFactOrigin::UNRESOLVED;
  requirement = MakeVideoFieldProcessingRequirement(
      source, execution, MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BLEND);
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  auto progressive = MakeVideoSourceScanStateFromFrame(false, false);
  requirement = MakeVideoFieldProcessingRequirement(
      progressive, MakeVideoExecutionScanStateFromSource(progressive),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB);
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::PROGRESSIVE));

  requirement = MakeVideoFieldProcessingRequirement(
      source, MakeVideoExecutionScanStateFromSource(source),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BLEND);
  requirement.fieldSequenceAvailability = static_cast<VideoFieldFactsAvailability>(99);
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
}
