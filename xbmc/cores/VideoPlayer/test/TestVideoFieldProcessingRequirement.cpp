/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"
#include "cores/VideoPlayer/Process/wayland/ProcessInfoWayland.h"
#include "cores/VideoPlayer/VideoScanPresentationPolicyAdapter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererWork.h"

#include <gtest/gtest.h>

#include <limits>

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
      VideoScanDeinterlaceIntent::RENDER_BOB, VideoPictureIdentity{4, 9, 12}, 0.0);

  EXPECT_TRUE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
  EXPECT_TRUE(requirement.HasCompleteRequiredFieldFacts());

  requirement.fieldSequence->fields[1].picture.timelineGeneration++;
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  requirement.fieldSequence->fields[1].picture = {4, 10, 12};
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));

  requirement.fieldSequence->fields[1].picture = {4, 9, 12};
  requirement.fieldSequence->fields[1].ordinal = 0;
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
  requirement.fieldSequence->fields[1].ordinal = 1;
  requirement.fieldTimestamps->fields[1].ticks = 0;
  EXPECT_FALSE(requirement.fieldTimestamps->IsStructurallyValid());

  requirement.fieldTimestamps->fields[1] = {1, 2, 50};
  EXPECT_FALSE(requirement.fieldTimestamps->IsStructurallyValid());
}

TEST(TestVideoFieldProcessingRequirement, BobTffAndBffHaveExactPictureIdentityAndFieldOrder)
{
  for (const auto order : {VideoSourceFieldOrder::TOP_FIRST,
                           VideoSourceFieldOrder::BOTTOM_FIRST})
  {
    const auto source = MakeVideoSourceScanStateFromFrame(
        true, order == VideoSourceFieldOrder::TOP_FIRST);
    const auto identity = VideoPictureIdentity{7, 31, 4};
    const auto requirement = MakeVideoFieldProcessingRequirement(
        source, MakeVideoExecutionScanStateFromSource(source),
        MakeVideoSourceTemporalState(25, 1, false, false, 0),
        VideoScanDeinterlaceIntent::RENDER_BOB, identity, 10'000'000);

    ASSERT_TRUE(requirement.IsStructurallyValidFor(identity, SourceScanMode::INTERLACED));
    ASSERT_TRUE(requirement.HasCompleteRequiredFieldFacts());
    const auto first = ResolveVideoFieldExecutionSample(requirement, identity, 0);
    const auto second = ResolveVideoFieldExecutionSample(requirement, identity, 1);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_EQ(first->identity.ordinal, 0);
    EXPECT_EQ(second->identity.ordinal, 1);
    EXPECT_EQ(first->sourceOrder, order);
    EXPECT_EQ(second->sourceOrder, order);
    EXPECT_EQ(first->IsTopField(), order == VideoSourceFieldOrder::TOP_FIRST);
    EXPECT_EQ(second->IsTopField(), order == VideoSourceFieldOrder::BOTTOM_FIRST);
    EXPECT_EQ(first->timestamp.ticks, 10'000'000);
    EXPECT_EQ(second->timestamp.ticks, 10'020'000);
    EXPECT_EQ(first->timestamp.timeBaseDenominator, 1'000'000);
  }
}

TEST(TestVideoFieldProcessingRequirement, Bob5994UsesExactRationalFieldInterval)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, true);
  const auto identity = VideoPictureIdentity{7, 32, 4};
  const auto requirement = MakeVideoFieldProcessingRequirement(
      source, MakeVideoExecutionScanStateFromSource(source),
      MakeVideoSourceTemporalState(30000, 1001, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, identity, 0);

  ASSERT_TRUE(requirement.HasCompleteRequiredFieldFacts());
  ASSERT_TRUE(requirement.fieldTimestamps);
  EXPECT_EQ(requirement.fieldTimestamps->fields[0].ticks, 0);
  EXPECT_EQ(requirement.fieldTimestamps->fields[1].ticks, 50'050);
  EXPECT_EQ(requirement.fieldTimestamps->fields[0].timeBaseDenominator, 3'000'000);
  EXPECT_TRUE(requirement.fieldTimestamps->MatchesFixedCadence(requirement.sourceTemporal));

  const auto fractionalPts = MakeExactBobFieldTimestamps(
      requirement.sourceTemporal, 33'366.666666666664);
  ASSERT_TRUE(fractionalPts);
  EXPECT_EQ(fractionalPts->fields[0].ticks, 100'100);
  EXPECT_EQ(fractionalPts->fields[1].ticks, 150'150);
}

TEST(TestVideoFieldProcessingRequirement, FieldOutputOperationsKeepSourceAndFieldIdentityExact)
{
  const VideoPictureIdentity source{7, 44, 9};
  const auto scan = MakeVideoSourceScanStateFromFrame(true, false);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      scan, MakeVideoExecutionScanStateFromSource(scan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, source, 2'000'000);

  const auto first = MakeVideoFieldOutputOperationIdentity(requirement, source, 13, 27, 0);
  const auto second = MakeVideoFieldOutputOperationIdentity(requirement, source, 13, 27, 1);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_TRUE(first->IsValid());
  EXPECT_TRUE(second->IsValid());
  EXPECT_EQ(first->source, source);
  EXPECT_EQ(second->source, source);
  EXPECT_EQ(first->sample.identity.ordinal, 0);
  EXPECT_EQ(second->sample.identity.ordinal, 1);
  EXPECT_FALSE(first->sample.IsTopField());
  EXPECT_TRUE(second->sample.IsTopField());
  EXPECT_NE(first->sample.timestamp, second->sample.timestamp);
  EXPECT_EQ(first->qualification, requirement);
  EXPECT_NE(*first, *second);

  auto staleSource = *first;
  staleSource.source.sequence++;
  EXPECT_FALSE(staleSource.IsValid());
  auto staleRenderer = *first;
  staleRenderer.rendererExecutionGeneration++;
  EXPECT_TRUE(staleRenderer.IsValid());
  EXPECT_NE(staleRenderer, *first);
  auto alteredTimestamp = *first;
  alteredTimestamp.sample.timestamp.ticks++;
  EXPECT_FALSE(alteredTimestamp.IsValid());
  auto alteredQualification = *first;
  alteredQualification.qualification.sourceTemporal.nominalRate.rate = 50;
  EXPECT_FALSE(alteredQualification.IsValid());
  EXPECT_FALSE(MakeVideoFieldOutputOperationIdentity(requirement, source, 13, 27, 2));
}

TEST(TestVideoFieldProcessingRequirement, RendererDoublePassResolvesOtherIntentToBob)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, false);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  const auto temporal = MakeVideoSourceTemporalState(30000, 1001, false, false, 0);
  const auto identity = VideoPictureIdentity{7, 34, 4};

  const auto bob = MakeResolvedVideoFieldProcessingRequirement(
      source, execution, temporal, VideoScanDeinterlaceIntent::OTHER, true, identity,
      33'366.666666666664);
  ASSERT_TRUE(bob);
  EXPECT_EQ(bob->deinterlace, VideoScanDeinterlaceIntent::RENDER_BOB);
  EXPECT_EQ(bob->outputCadence, VideoFieldOutputCadence::FIELD_RATE);
  EXPECT_TRUE(bob->HasCompleteRequiredFieldFacts());
  EXPECT_TRUE(bob->IsStructurallyValidFor(identity, SourceScanMode::INTERLACED));
  const auto firstBobField = ResolveVideoFieldExecutionSample(*bob, identity, 0);
  const auto secondBobField = ResolveVideoFieldExecutionSample(*bob, identity, 1);
  ASSERT_TRUE(firstBobField);
  ASSERT_TRUE(secondBobField);
  EXPECT_FALSE(firstBobField->IsTopField());
  EXPECT_TRUE(secondBobField->IsTopField());

  const auto single = MakeResolvedVideoFieldProcessingRequirement(
      source, execution, temporal, VideoScanDeinterlaceIntent::OTHER, false, identity,
      33'366.666666666664);
  ASSERT_TRUE(single);
  EXPECT_EQ(single->deinterlace, VideoScanDeinterlaceIntent::NONE);
  EXPECT_EQ(single->outputCadence, VideoFieldOutputCadence::SOURCE_PICTURE_RATE);
  EXPECT_FALSE(single->fieldPairRequired);

  auto unknownOrder = source;
  unknownOrder.fieldOrder = VideoSourceFieldOrder::UNKNOWN;
  unknownOrder.fieldOrderOrigin = VideoSourceFactOrigin::UNRESOLVED;
  const auto unknownExecution = MakeVideoExecutionScanStateFromSource(unknownOrder);
  EXPECT_FALSE(MakeResolvedVideoFieldProcessingRequirement(
      unknownOrder, unknownExecution, temporal, VideoScanDeinterlaceIntent::OTHER, true,
      identity, 33'366.666666666664));
}

TEST(TestVideoFieldProcessingRequirement,
     VideoPlayerMethodResolutionUsesSupportedDefaultAndPreservesExplicitNone)
{
  VIDEOPLAYER::CProcessInfoWayland processInfo;
  processInfo.ResetVideoCodecInfo();
  processInfo.SetSwDeinterlacingMethods();

  const CVideoSettings defaults;
  ASSERT_EQ(defaults.m_InterlaceMethod, VS_INTERLACEMETHOD_AUTO);
  EXPECT_FALSE(processInfo.Supports(VS_INTERLACEMETHOD_AUTO));
  EXPECT_EQ(processInfo.GetDeinterlacingMethodDefault(), VS_INTERLACEMETHOD_DEINTERLACE);
  EXPECT_TRUE(processInfo.Supports(VS_INTERLACEMETHOD_RENDER_BOB));
  EXPECT_TRUE(processInfo.Supports(VS_INTERLACEMETHOD_RENDER_BLEND));

  // This is the same resolver used by VideoPlayerVideo before AddVideoPicture.
  EXPECT_EQ(processInfo.ResolveVideoDeinterlacingMethod(defaults.m_InterlaceMethod),
            VS_INTERLACEMETHOD_DEINTERLACE);
  EXPECT_EQ(processInfo.ResolveVideoDeinterlacingMethod(VS_INTERLACEMETHOD_NONE),
            VS_INTERLACEMETHOD_NONE);
  EXPECT_EQ(processInfo.ResolveVideoDeinterlacingMethod(VS_INTERLACEMETHOD_RENDER_BOB),
            VS_INTERLACEMETHOD_RENDER_BOB);
  EXPECT_EQ(processInfo.ResolveVideoDeinterlacingMethod(VS_INTERLACEMETHOD_MAX),
            VS_INTERLACEMETHOD_DEINTERLACE);

  EXPECT_EQ(ResolveVideoScanDeinterlaceIntent(VS_INTERLACEMETHOD_NONE),
            VideoScanDeinterlaceIntent::NONE);
  EXPECT_EQ(ResolveVideoScanDeinterlaceIntent(VS_INTERLACEMETHOD_RENDER_BOB),
            VideoScanDeinterlaceIntent::RENDER_BOB);
  EXPECT_EQ(ResolveVideoScanDeinterlaceIntent(VS_INTERLACEMETHOD_DEINTERLACE),
            VideoScanDeinterlaceIntent::OTHER);
}

TEST(TestVideoFieldProcessingRequirement,
     VideoPlayerDefaultMethodReachesExactVulkanBobOperations)
{
  VIDEOPLAYER::CProcessInfoWayland processInfo;
  processInfo.ResetVideoCodecInfo();
  processInfo.SetSwDeinterlacingMethods();
  const CVideoSettings playerDefaults;
  ASSERT_EQ(playerDefaults.m_InterlaceMethod, VS_INTERLACEMETHOD_AUTO);
  const auto selectedMethod =
      processInfo.ResolveVideoDeinterlacingMethod(playerDefaults.m_InterlaceMethod);
  ASSERT_EQ(selectedMethod, VS_INTERLACEMETHOD_DEINTERLACE);
  const auto intent = ResolveVideoScanDeinterlaceIntent(selectedMethod);
  ASSERT_EQ(intent, VideoScanDeinterlaceIntent::OTHER);

  const VideoPictureIdentity source{19, 42, 6};
  const auto temporal = MakeVideoSourceTemporalState(25, 1, false, false, 0);
  for (const bool topFieldFirst : {true, false})
  {
    const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, topFieldFirst);
    const auto requirement = MakeResolvedVideoFieldProcessingRequirement(
        sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan), temporal, intent,
        true /* Vulkan advertises the existing double-pass capability */, source, 2'000'000);
    ASSERT_TRUE(requirement);
    ASSERT_EQ(requirement->deinterlace, VideoScanDeinterlaceIntent::RENDER_BOB);
    ASSERT_TRUE(requirement->HasCompleteRequiredFieldFacts());

    const auto sequence = KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
        *requirement, source, 11, 23);
    ASSERT_TRUE(sequence);
    ASSERT_TRUE(sequence->successor);
    ASSERT_TRUE(sequence->first.outputOperation);
    ASSERT_TRUE(sequence->successor->outputOperation);
    EXPECT_EQ(sequence->first.pass, KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FIELD0);
    EXPECT_EQ(sequence->successor->pass, KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FIELD1);
    EXPECT_EQ(sequence->first.outputOperation->source, source);
    EXPECT_EQ(sequence->successor->outputOperation->source, source);
    EXPECT_EQ(sequence->first.outputOperation->sample.identity.ordinal, 0);
    EXPECT_EQ(sequence->successor->outputOperation->sample.identity.ordinal, 1);
    EXPECT_EQ(sequence->first.outputOperation->sample.IsTopField(), topFieldFirst);
    EXPECT_EQ(sequence->successor->outputOperation->sample.IsTopField(), !topFieldFirst);
  }

  // Explicit NONE remains single-output even though the backend supports Bob.
  const auto explicitNone = processInfo.ResolveVideoDeinterlacingMethod(
      EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE);
  const auto noneRequirement = MakeResolvedVideoFieldProcessingRequirement(
      MakeVideoSourceScanStateFromFrame(true, true),
      MakeVideoExecutionScanStateFromSource(MakeVideoSourceScanStateFromFrame(true, true)),
      temporal, ResolveVideoScanDeinterlaceIntent(explicitNone), true, source, 2'000'000);
  ASSERT_TRUE(noneRequirement);
  EXPECT_EQ(noneRequirement->deinterlace, VideoScanDeinterlaceIntent::NONE);
  const auto noneSequence = KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
      *noneRequirement, source, 11, 23);
  ASSERT_TRUE(noneSequence);
  EXPECT_FALSE(noneSequence->successor);
  EXPECT_EQ(noneSequence->first.field, KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL);

  // An unsupported configured method still uses ProcessInfo's default, while a progressive
  // decoded picture is resolved to one frame by the central scan policy.
  const auto progressive = MakeVideoSourceScanStateFromFrame(false, false);
  const auto progressiveRequirement = MakeResolvedVideoFieldProcessingRequirement(
      progressive, MakeVideoExecutionScanStateFromSource(progressive), temporal, intent, true,
      source, 2'000'000);
  ASSERT_TRUE(progressiveRequirement);
  EXPECT_EQ(progressiveRequirement->deinterlace, VideoScanDeinterlaceIntent::NONE);
  const auto progressiveSequence = KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
      *progressiveRequirement, source, 11, 23);
  ASSERT_TRUE(progressiveSequence);
  EXPECT_FALSE(progressiveSequence->successor);
  EXPECT_EQ(progressiveSequence->first.field,
            KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL);
}

TEST(TestVideoFieldProcessingRequirement, ProgressiveSubmissionPublishesResolvedFieldContract)
{
  const auto source = MakeVideoSourceScanStateFromFrame(false, false);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  const auto temporal = MakeVideoSourceTemporalState(24000, 1001, false, false, 0);
  const VideoPictureIdentity identity{1, 2, 3};
  for (const auto intent : {VideoScanDeinterlaceIntent::NONE,
                            VideoScanDeinterlaceIntent::OTHER,
                            VideoScanDeinterlaceIntent::RENDER_BLEND,
                            VideoScanDeinterlaceIntent::RENDER_BOB})
  {
    const auto initial = MakeProgressiveVideoFieldProcessingRequirement(
        source, execution, temporal, intent, identity, 2'000'000.0);
    ASSERT_TRUE(initial);
    EXPECT_EQ(initial->deinterlace, VideoScanDeinterlaceIntent::NONE);
    EXPECT_TRUE(initial->IsStructurallyValidFor(identity, SourceScanMode::PROGRESSIVE));
    for (bool doublePass : {false, true})
      EXPECT_EQ(initial, MakeResolvedVideoFieldProcessingRequirement(
                             source, execution, temporal, intent, doublePass, identity, 2'000'000.0));
  }
  const auto interlaced = MakeVideoSourceScanStateFromFrame(true, true);
  EXPECT_FALSE(MakeProgressiveVideoFieldProcessingRequirement(
      interlaced, MakeVideoExecutionScanStateFromSource(interlaced), temporal,
      VideoScanDeinterlaceIntent::OTHER, identity, 2'000'000.0));
}

TEST(TestVideoFieldProcessingRequirement, BobTimestampMustRemainBoundToExactSourcePts)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, true);
  const auto identity = VideoPictureIdentity{7, 35, 4};
  auto requirement = MakeVideoFieldProcessingRequirement(
      source, MakeVideoExecutionScanStateFromSource(source),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, identity, 10'000'000.0);
  ASSERT_TRUE(requirement.IsStructurallyValidFor(identity, SourceScanMode::INTERLACED));

  requirement.fieldTimestamps->fields[0].ticks += 1;
  requirement.fieldTimestamps->fields[1].ticks += 1;
  EXPECT_TRUE(requirement.fieldTimestamps->MatchesFixedCadence(requirement.sourceTemporal));
  EXPECT_FALSE(requirement.IsStructurallyValidFor(identity, SourceScanMode::INTERLACED));
}

TEST(TestVideoFieldProcessingRequirement, BobRequiresExactIdentityPtsAndStableCadence)
{
  const auto source = MakeVideoSourceScanStateFromFrame(true, true);
  const auto execution = MakeVideoExecutionScanStateFromSource(source);
  const auto stable = MakeVideoSourceTemporalState(25, 1, false, false, 0);
  const auto identity = VideoPictureIdentity{7, 33, 4};

  auto requirement = MakeVideoFieldProcessingRequirement(
      source, execution, stable, VideoScanDeinterlaceIntent::RENDER_BOB,
      VideoPictureIdentity{}, 0);
  EXPECT_FALSE(requirement.HasCompleteRequiredFieldFacts());

  requirement = MakeVideoFieldProcessingRequirement(
      source, execution, stable, VideoScanDeinterlaceIntent::RENDER_BOB, identity,
      std::nullopt);
  EXPECT_FALSE(requirement.HasCompleteRequiredFieldFacts());

  requirement = MakeVideoFieldProcessingRequirement(
      source, execution, MakeVideoSourceTemporalState(25, 1, true, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, identity, 0);
  EXPECT_FALSE(requirement.HasCompleteRequiredFieldFacts());

  requirement = MakeVideoFieldProcessingRequirement(
      source, execution, MakeVideoSourceTemporalState(25, 1, false, false, 1),
      VideoScanDeinterlaceIntent::RENDER_BOB, identity, 0);
  EXPECT_FALSE(requirement.HasCompleteRequiredFieldFacts());
}

TEST(TestVideoFieldProcessingRequirement, BobTimestampArithmeticRejectsOverflowAndWrongCadence)
{
  const auto temporal = MakeVideoSourceTemporalState(25, 1, false, false, 0);
  EXPECT_FALSE(MakeExactBobFieldTimestamps(
      temporal, std::numeric_limits<int64_t>::max()));

  VideoFieldTimestampPair overflowing{{
      VideoFieldTimestamp{std::numeric_limits<int64_t>::min(), 1, 1},
      VideoFieldTimestamp{std::numeric_limits<int64_t>::max(), 1, 1}}};
  EXPECT_FALSE(overflowing.MatchesFixedCadence(temporal));

  VideoFieldTimestampPair wrongCadence{{VideoFieldTimestamp{0, 1, 1},
                                         VideoFieldTimestamp{19'999, 1, 1}}};
  EXPECT_FALSE(wrongCadence.MatchesFixedCadence(temporal));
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

  auto mismatchedExecution = MakeVideoExecutionScanStateFromSource(source);
  mismatchedExecution.fieldOrder = VideoSourceFieldOrder::BOTTOM_FIRST;
  requirement = MakeVideoFieldProcessingRequirement(
      source, mismatchedExecution, MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB);
  EXPECT_FALSE(requirement.IsStructurallyValidFor({4, 9, 12}, SourceScanMode::INTERLACED));
}
