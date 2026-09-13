/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/PlayerInfoVideoViewModel.h"

#include <algorithm>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoPresentationInfo CurrentPresentation()
{
  VideoPresentationInfo presentation;
  presentation.valid = true;
  presentation.current = true;
  presentation.identity = {1, 2, 3};
  presentation.handle = {1, 4};
  return presentation;
}

const PlayerInfoVideoSectionModel* FindSection(const PlayerInfoVideoViewModel& view,
                                               PlayerInfoVideoSection section)
{
  const auto it =
      std::find_if(view.technical.begin(), view.technical.end(),
                   [section](const auto& candidate) { return candidate.section == section; });
  return it == view.technical.end() ? nullptr : &*it;
}

const PlayerInfoVideoRow* FindRow(const std::vector<PlayerInfoVideoRow>& rows,
                                  PlayerInfoVideoField field)
{
  const auto it = std::find_if(rows.begin(), rows.end(),
                               [field](const auto& candidate) { return candidate.field == field; });
  return it == rows.end() ? nullptr : &*it;
}

const PlayerInfoVideoRow* FindTechnicalRow(const PlayerInfoVideoViewModel& view,
                                           PlayerInfoVideoSection section,
                                           PlayerInfoVideoField field)
{
  const auto* sectionModel = FindSection(view, section);
  return sectionModel ? FindRow(sectionModel->rows, field) : nullptr;
}

VideoImportedRepresentationObservation ImportedRepresentation()
{
  VideoImportedRepresentationObservation observation;
  observation.representation.kind = VideoImportedRepresentationKind::VAAPI;
  observation.representation.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  observation.representation.decodedWidth = 3840;
  observation.representation.decodedHeight = 2160;
  observation.representation.sampleDepth = 10;
  observation.representation.storageDepth = 16;
  observation.representation.planes.push_back({0, 3840, 2160, 1, {}});
  return observation;
}

VideoRealizedOutputObservation RealizedOutput(OutputSurfaceEncoding encoding)
{
  VideoRealizedOutputObservation observation;
  observation.status = VideoRealizedOutputStatus::ACTIVE;
  observation.encoding = encoding;
  return observation;
}
} // unnamed namespace

TEST(TestPlayerInfoVideoViewModel, InvalidSnapshotIsEmpty)
{
  const PlayerInfoVideoSnapshot snapshot;
  const auto view = BuildPlayerInfoVideoViewModel(snapshot);

  EXPECT_TRUE(view.normalSource.empty());
  EXPECT_TRUE(view.normalOutput.empty());
  EXPECT_TRUE(view.technical.empty());
}

TEST(TestPlayerInfoVideoViewModel, SdrSourceHasNoHdrSections)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::SDR;
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* format = FindRow(view.normalSource, PlayerInfoVideoField::FORMAT);
  ASSERT_NE(format, nullptr);
  EXPECT_EQ(format->value, "SDR");
  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::HDR), nullptr);
  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::STATIC_HDR_METADATA), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, DesiredOutputAloneDoesNotClaimPresentationOutput)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::HDR10;
  presentation.colorPolicy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_NE(FindSection(view, PlayerInfoVideoSection::HDR), nullptr);
  const auto* source = FindRow(view.normalSource, PlayerInfoVideoField::FORMAT);
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(source->value, "HDR10");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT), nullptr);
  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::PRESENTATION), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, CurrentRealizedOutputPublishesPresentationOutput)
{
  auto presentation = CurrentPresentation();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* output = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  ASSERT_NE(output, nullptr);
  EXPECT_EQ(output->value, "PQ");
  EXPECT_NE(FindTechnicalRow(view, PlayerInfoVideoSection::PRESENTATION,
                             PlayerInfoVideoField::TARGET_TRANSFER),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, RealizedSdrDoesNotClaimTransfer)
{
  auto presentation = CurrentPresentation();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::SDR);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* output = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  ASSERT_NE(output, nullptr);
  EXPECT_EQ(output->value, "SDR");
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::PRESENTATION,
                             PlayerInfoVideoField::TARGET_TRANSFER),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, DolbyVisionFelAndProfileFivePreserveStructure)
{
  auto fel = CurrentPresentation();
  fel.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  fel.source.color.dolbyVision = {7,
                                  9,
                                  0,
                                  true,
                                  true,
                                  DolbyVisionResidualRequirement::REQUIRED,
                                  DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  const auto felView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{fel});
  const auto* enhancement = FindTechnicalRow(felView, PlayerInfoVideoSection::HDR,
                                             PlayerInfoVideoField::ENHANCEMENT_LAYER);
  ASSERT_NE(enhancement, nullptr);
  EXPECT_EQ(enhancement->value, "FEL");
  const auto* format = FindRow(felView.normalSource, PlayerInfoVideoField::FORMAT);
  ASSERT_NE(format, nullptr);
  EXPECT_EQ(format->value, "Dolby Vision P7 FEL");

  auto profileFive = CurrentPresentation();
  profileFive.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  profileFive.source.color.dolbyVision = {5,
                                          7,
                                          0,
                                          true,
                                          false,
                                          DolbyVisionResidualRequirement::NONE,
                                          DolbyVisionBaseLayerCompatibility::UNPROVEN};
  const auto profileFiveView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{profileFive});
  EXPECT_EQ(FindTechnicalRow(profileFiveView, PlayerInfoVideoSection::HDR,
                             PlayerInfoVideoField::ENHANCEMENT_LAYER),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, DolbyVisionMelRequiresExactSourceFacts)
{
  auto mel = CurrentPresentation();
  mel.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  mel.source.color.dolbyVision = {7,
                                  6,
                                  0,
                                  true,
                                  true,
                                  DolbyVisionResidualRequirement::NONE,
                                  DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{mel});

  const auto* format = FindRow(view.normalSource, PlayerInfoVideoField::FORMAT);
  const auto* enhancement =
      FindTechnicalRow(view, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::ENHANCEMENT_LAYER);
  ASSERT_NE(format, nullptr);
  ASSERT_NE(enhancement, nullptr);
  EXPECT_EQ(format->value, "Dolby Vision P7 MEL");
  EXPECT_EQ(enhancement->value, "MEL");
}

TEST(TestPlayerInfoVideoViewModel, DolbyVisionP7ResidualWithoutEnhancementIsGeneric)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  presentation.source.color.dolbyVision = {7,
                                           6,
                                           0,
                                           true,
                                           false,
                                           DolbyVisionResidualRequirement::REQUIRED,
                                           DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* format = FindRow(view.normalSource, PlayerInfoVideoField::FORMAT);
  ASSERT_NE(format, nullptr);
  EXPECT_EQ(format->value, "Dolby Vision P7");
}

TEST(TestPlayerInfoVideoViewModel, ObservedStaticHdrMetadataCreatesItsOwnSection)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::HDR10;
  presentation.source.color.staticMetadata.contentLight = {1000, 400};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* section = FindSection(view, PlayerInfoVideoSection::STATIC_HDR_METADATA);
  ASSERT_NE(section, nullptr);
  const auto* maxCll = FindRow(section->rows, PlayerInfoVideoField::MAX_CLL);
  ASSERT_NE(maxCll, nullptr);
  EXPECT_EQ(maxCll->value, "1000");
}

TEST(TestPlayerInfoVideoViewModel, MasteringDisplayPresenceDoesNotRequirePrimaries)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.staticMetadata.masteringDisplay = VideoMasteringDisplayMetadata{};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* mastering = FindTechnicalRow(view, PlayerInfoVideoSection::STATIC_HDR_METADATA,
                                           PlayerInfoVideoField::MASTERING_DISPLAY);
  ASSERT_NE(mastering, nullptr);
  EXPECT_EQ(mastering->state, PlayerInfoVideoValueState::PRESENT);
  EXPECT_TRUE(mastering->value.empty());
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::STATIC_HDR_METADATA,
                             PlayerInfoVideoField::WHITE_POINT),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, CodedProvenanceControlsRowVisibility)
{
  auto presentation = CurrentPresentation();
  presentation.source.coded.codec = {"hevc", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"", VideoSourceFactAvailability::KNOWN_ABSENT,
                                       VideoSourceFactOrigin::CODEC};
  presentation.source.coded.level = {"", VideoSourceFactAvailability::UNRESOLVED,
                                     VideoSourceFactOrigin::UNRESOLVED};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* source = FindSection(view, PlayerInfoVideoSection::SOURCE);
  ASSERT_NE(source, nullptr);
  EXPECT_NE(FindRow(source->rows, PlayerInfoVideoField::CODEC), nullptr);
  EXPECT_EQ(FindRow(source->rows, PlayerInfoVideoField::PROFILE), nullptr);
  EXPECT_EQ(FindRow(source->rows, PlayerInfoVideoField::LEVEL), nullptr);
  EXPECT_EQ(FindRow(source->rows, PlayerInfoVideoField::CONTAINER), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, IndependentOutputDomainsAreNotSynthesized)
{
  auto presentation = CurrentPresentation();
  presentation.qualifiedOutput.emplace();
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::PRESENTATION), nullptr);
  EXPECT_FALSE(presentation.realizedOutput.has_value());
  EXPECT_FALSE(presentation.presentedOutput.has_value());
}

TEST(TestPlayerInfoVideoViewModel, ToneAndPeakPolicyDoNotClaimExecution)
{
  auto active = CurrentPresentation();
  active.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  active.colorPolicy.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  active.colorPolicy.peakDetectionEligible = true;
  const auto activeView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{active});
  EXPECT_EQ(FindRow(activeView.normalOutput, PlayerInfoVideoField::TONE_MAPPING), nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::TONE_MAPPING),
            nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::PEAK_DETECTION),
            nullptr);

  auto notRequired = CurrentPresentation();
  notRequired.source.color.classification = VideoSourceClassification::SDR;
  notRequired.colorPolicy.disposition = PolicyDisposition::SUPPORTED;
  notRequired.colorPolicy.execution = ColorExecutionDisposition::DIRECT;
  notRequired.colorPolicy.desiredOutput.mode = VideoOutputMode::SDR;
  const auto notRequiredView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{notRequired});
  const auto* notRequiredRow =
      FindRow(notRequiredView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  ASSERT_NE(notRequiredRow, nullptr);
  EXPECT_EQ(notRequiredRow->state, PlayerInfoVideoValueState::NOT_REQUIRED);

  const auto unknownView =
      BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{CurrentPresentation()});
  EXPECT_EQ(FindRow(unknownView.normalOutput, PlayerInfoVideoField::TONE_MAPPING), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, SourcePresenceUsesPresenceState)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  presentation.source.color.dolbyVision = {7,
                                           6,
                                           0,
                                           true,
                                           false,
                                           DolbyVisionResidualRequirement::NONE,
                                           DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* row =
      FindTechnicalRow(view, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::BASE_LAYER);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->state, PlayerInfoVideoValueState::PRESENT);
  EXPECT_TRUE(row->value.empty());
}

TEST(TestPlayerInfoVideoViewModel, ImportedRepresentationDoesNotInventDecoderIdentity)
{
  auto presentation = CurrentPresentation();
  presentation.importedRepresentation = ImportedRepresentation();
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* decode = FindSection(view, PlayerInfoVideoSection::DECODE);
  ASSERT_NE(decode, nullptr);
  EXPECT_NE(FindRow(decode->rows, PlayerInfoVideoField::IMPORT), nullptr);
  EXPECT_EQ(FindRow(decode->rows, PlayerInfoVideoField::DECODED_FORMAT), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::RENDERER), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, FrameRateDoesNotInventScanOrAspect)
{
  auto unknownScan = CurrentPresentation();
  unknownScan.source.temporal.mode = VideoSourceTemporalMode::FIXED_RATE;
  unknownScan.source.temporal.modeOrigin = VideoSourceFactOrigin::STREAM;
  unknownScan.source.temporal.nominalRate = {24000, 1001, VideoSourceFactOrigin::STREAM};
  unknownScan.source.displayGeometry.sampleAspectRatio = {16, 15, VideoSourceFactOrigin::FRAME};
  const auto unknownView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{unknownScan});
  const auto* unknownRate = FindTechnicalRow(unknownView, PlayerInfoVideoSection::SOURCE,
                                             PlayerInfoVideoField::FRAME_RATE);
  ASSERT_NE(unknownRate, nullptr);
  EXPECT_EQ(unknownRate->value, "23.976 fps");
  EXPECT_EQ(FindTechnicalRow(unknownView, PlayerInfoVideoSection::SOURCE,
                             PlayerInfoVideoField::ASPECT_RATIO),
            nullptr);

  auto interlaced = unknownScan;
  interlaced.source.scan.scan = VideoSourceScanType::INTERLACED;
  interlaced.source.scan.scanOrigin = VideoSourceFactOrigin::STREAM;
  const auto interlacedView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{interlaced});
  const auto* picture = FindRow(interlacedView.normalSource, PlayerInfoVideoField::PICTURE);
  ASSERT_NE(picture, nullptr);
  EXPECT_EQ(picture->value, "23.976i");
}

TEST(TestPlayerInfoVideoViewModel, DisplayAndPlaybackRemainAbsentWithoutAuthority)
{
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{CurrentPresentation()});

  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::DISPLAY), nullptr);
  EXPECT_EQ(FindSection(view, PlayerInfoVideoSection::PLAYBACK), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, OrderingAndResolutionAreStable)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::HDR10;
  presentation.source.coded.codec = {"hevc", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"main-10", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  presentation.source.coded.container = {"matroska-webm", VideoSourceFactAvailability::KNOWN,
                                         VideoSourceFactOrigin::DEMUXER};
  const PlayerInfoVideoSnapshot snapshot{presentation};
  const auto first = BuildPlayerInfoVideoViewModel(snapshot);
  const auto second = BuildPlayerInfoVideoViewModel(snapshot);

  ASSERT_EQ(first.normalSource.size(), second.normalSource.size());
  ASSERT_EQ(first.technical.size(), second.technical.size());
  ASSERT_GE(first.normalSource.size(), 2U);
  EXPECT_EQ(first.normalSource[0].field, PlayerInfoVideoField::FORMAT);
  EXPECT_EQ(first.normalSource[1].field, PlayerInfoVideoField::CODEC);
  for (std::size_t index = 0; index < first.technical.size(); ++index)
    EXPECT_EQ(first.technical[index].section, second.technical[index].section);
}
