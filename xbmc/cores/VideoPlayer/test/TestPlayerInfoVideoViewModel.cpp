/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "dialogs/PlayerInfoVideoViewModel.h"

#include <algorithm>
#include <optional>
#include <utility>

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

void SetRendererExecution(VideoPresentationInfo& presentation,
                          std::optional<VideoRenderTargetFormat> processingTarget)
{
  auto imported = ImportedRepresentation();
  imported.identity = presentation.identity;
  imported.handle = presentation.handle;
  imported.rendererExecutionGeneration = 7;
  auto execution = RendererFrameRealizationResult::ImportedRepresentationPublished(imported);
  execution.processingTarget = processingTarget;
  presentation.rendererExecution = std::move(execution);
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

TEST(TestPlayerInfoVideoViewModel, O2NativeVulkanIsExactPicturePipeline)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  SetRendererExecution(presentation, std::nullopt);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* pipeline = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(pipeline, nullptr);
  EXPECT_EQ(pipeline->value, "Vulkan / Vulkan Video");
  const auto* processing = FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING);
  ASSERT_NE(processing, nullptr);
  EXPECT_EQ(processing->value, "libplacebo");
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::DECODE), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::RENDERER), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, O2StandaloneOpenGLVAAPIAndSoftwareAreNotImports)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VAAPI;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "standalone-libplacebo";
  SetRendererExecution(presentation, std::nullopt);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* pipeline = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(pipeline, nullptr);
  EXPECT_EQ(pipeline->value, "OpenGL / VAAPI");

  // Even if the imported texture is VAAPI, a SOFTWARE decoder remains SOFTWARE.
  presentation.decoderRoute = VideoDecoderRoute::SOFTWARE;
  presentation.importedRepresentation = ImportedRepresentation();
  const auto software = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* softwarePipeline = FindRow(software.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(softwarePipeline, nullptr);
  EXPECT_EQ(softwarePipeline->value, "OpenGL / Software");
}

TEST(TestPlayerInfoVideoViewModel, O2MismatchedRendererOrUnknownDecoderIsNotReported)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  SetRendererExecution(presentation, std::nullopt);

  auto stale = presentation;
  stale.rendererCapabilities.rendererExecutionGeneration = 8;
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{stale}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{stale}).normalOutput,
                    PlayerInfoVideoField::PROCESSING), nullptr);

  auto unknownRoute = presentation;
  unknownRoute.decoderRoute = VideoDecoderRoute::UNKNOWN;
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{unknownRoute}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);

  auto missing = presentation;
  missing.rendererCapabilities.selectedRendererId.reset();
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{missing}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);

  auto unknownFactory = presentation;
  unknownFactory.rendererCapabilities.selectedRendererId = "not-a-qualified-renderer";
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{unknownFactory}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);

  auto nonCurrent = presentation;
  nonCurrent.current = false;
  EXPECT_TRUE(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{nonCurrent}).normalOutput.empty());
}

TEST(TestPlayerInfoVideoViewModel, O2D2SdrWithoutFrameWitnessReportsIndependentFacts)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  presentation.workTicket.reset();
  presentation.rendererExecution.reset();

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* pipeline = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* processing = FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING);

  ASSERT_NE(pipeline, nullptr);
  ASSERT_NE(processing, nullptr);
  EXPECT_EQ(pipeline->value, "Vulkan / Vulkan Video · configured");
  EXPECT_EQ(processing->value, "libplacebo · configured");
}

TEST(TestPlayerInfoVideoViewModel, VulkanGraphSubmissionIsExactWithoutColourOutputTicket)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  presentation.rendererGraphExecution = RendererGraphExecutionObservation{
      presentation.identity, presentation.handle, 7, 11, 12, 13};

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* pipeline = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* processing = FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING);
  ASSERT_NE(pipeline, nullptr);
  ASSERT_NE(processing, nullptr);
  EXPECT_EQ(pipeline->value, "Vulkan / Vulkan Video");
  EXPECT_EQ(processing->value, "libplacebo");

  auto stale = presentation;
  stale.rendererGraphExecution->identity.sequence++;
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{stale}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);

  auto wrongOwner = presentation;
  wrongOwner.rendererCapabilities.selectedRendererId = "standalone-libplacebo";
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{wrongOwner}).normalOutput,
                    PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, VulkanGraphEvidenceDoesNotDependOnHdrOutputActivation)
{
  auto makePresentation = [](VideoSourceClassification classification)
  {
    auto presentation = CurrentPresentation();
    presentation.source.color.classification = classification;
    presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
    presentation.rendererCapabilities.rendererExecutionGeneration = 7;
    presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
    presentation.rendererGraphExecution = RendererGraphExecutionObservation{
        presentation.identity, presentation.handle, 7, 11, 12, 13};
    presentation.workTicket.reset();
    return presentation;
  };

  const auto hdr = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{
      makePresentation(VideoSourceClassification::HDR10)});
  const auto sdr = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{
      makePresentation(VideoSourceClassification::SDR)});

  const auto* hdrPipeline = FindRow(hdr.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* sdrPipeline = FindRow(sdr.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* hdrProcessing = FindRow(hdr.normalOutput, PlayerInfoVideoField::PROCESSING);
  const auto* sdrProcessing = FindRow(sdr.normalOutput, PlayerInfoVideoField::PROCESSING);
  ASSERT_NE(hdrPipeline, nullptr);
  ASSERT_NE(sdrPipeline, nullptr);
  ASSERT_NE(hdrProcessing, nullptr);
  ASSERT_NE(sdrProcessing, nullptr);
  EXPECT_EQ(hdrPipeline->value, "Vulkan / Vulkan Video");
  EXPECT_EQ(sdrPipeline->value, hdrPipeline->value);
  EXPECT_EQ(hdrProcessing->value, "libplacebo");
  EXPECT_EQ(sdrProcessing->value, hdrProcessing->value);
}

TEST(TestPlayerInfoVideoViewModel, RendererDecoderRouteFormattingIsColourIndependent)
{
  auto makePresentation = [](VideoSourceClassification classification,
                             bool exactRendererWitness)
  {
    auto presentation = CurrentPresentation();
    presentation.source.color.classification = classification;
    presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
    presentation.rendererCapabilities.rendererExecutionGeneration = 7;
    presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
    if (exactRendererWitness)
      SetRendererExecution(presentation, std::nullopt);
    return presentation;
  };

  for (const bool exactRendererWitness : {false, true})
  {
    const auto hdr = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{
        makePresentation(VideoSourceClassification::HDR10, exactRendererWitness)});
    const auto sdr = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{
        makePresentation(VideoSourceClassification::SDR, exactRendererWitness)});

    const auto* hdrPipeline = FindRow(hdr.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
    const auto* sdrPipeline = FindRow(sdr.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
    const auto* hdrProcessing = FindRow(hdr.normalOutput, PlayerInfoVideoField::PROCESSING);
    const auto* sdrProcessing = FindRow(sdr.normalOutput, PlayerInfoVideoField::PROCESSING);
    ASSERT_NE(hdrPipeline, nullptr);
    ASSERT_NE(sdrPipeline, nullptr);
    ASSERT_NE(hdrProcessing, nullptr);
    ASSERT_NE(sdrProcessing, nullptr);
    EXPECT_EQ(hdrPipeline->value, sdrPipeline->value);
    EXPECT_EQ(hdrProcessing->value, sdrProcessing->value);
    EXPECT_EQ(hdrPipeline->value,
              exactRendererWitness ? "Vulkan / Vulkan Video"
                                   : "Vulkan / Vulkan Video · configured");
    EXPECT_EQ(hdrProcessing->value,
              exactRendererWitness ? "libplacebo" : "libplacebo · configured");
  }
}

TEST(TestPlayerInfoVideoViewModel, IntegratedRendererAndDecoderRoutesUseRuntimeEvidence)
{
  struct RouteCase
  {
    const char* rendererId;
    VideoDecoderRoute decoder;
    const char* expected;
  };
  const RouteCase routes[] = {
      {"vulkan-native", VideoDecoderRoute::VULKAN_VIDEO, "Vulkan / Vulkan Video"},
      {"vulkan-native", VideoDecoderRoute::VAAPI, "Vulkan / VAAPI"},
      {"vulkan-native", VideoDecoderRoute::SOFTWARE, "Vulkan / Software"},
      {"standalone-libplacebo", VideoDecoderRoute::VAAPI, "OpenGL / VAAPI"},
      {"standalone-libplacebo", VideoDecoderRoute::SOFTWARE, "OpenGL / Software"},
  };

  for (const auto& route : routes)
  {
    auto presentation = CurrentPresentation();
    presentation.decoderRoute = route.decoder;
    presentation.rendererCapabilities.rendererExecutionGeneration = 7;
    presentation.rendererCapabilities.selectedRendererId = route.rendererId;
    SetRendererExecution(presentation, std::nullopt);

    const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
    const auto* pipeline = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
    ASSERT_NE(pipeline, nullptr);
    EXPECT_EQ(pipeline->value, route.expected);
  }
}

TEST(TestPlayerInfoVideoViewModel, ColourOutputToneMappingAndScalingRemainIndependent)
{
  auto makePresentation = [](VideoSourceClassification classification,
                             OutputSurfaceEncoding output,
                             VideoScaleRelationship scale)
  {
    auto presentation = CurrentPresentation();
    presentation.source.color.classification = classification;
    presentation.decoderRoute = VideoDecoderRoute::VAAPI;
    presentation.rendererCapabilities.rendererExecutionGeneration = 7;
    presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
    SetRendererExecution(presentation, std::nullopt);
    presentation.realizedOutput = RealizedOutput(output);
    presentation.scale.relationship = scale;
    return presentation;
  };

  auto sdr = makePresentation(VideoSourceClassification::SDR, OutputSurfaceEncoding::SDR,
                              VideoScaleRelationship::UPSCALE);
  sdr.colorPolicy.disposition = PolicyDisposition::SUPPORTED;
  sdr.colorPolicy.execution = ColorExecutionDisposition::DIRECT;
  sdr.colorPolicy.desiredOutput.mode = VideoOutputMode::SDR;
  const auto sdrView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{sdr});

  const auto hdrView = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{makePresentation(
      VideoSourceClassification::HDR10, OutputSurfaceEncoding::PQ,
      VideoScaleRelationship::ONE_TO_ONE)});

  const auto* sdrPipeline = FindRow(sdrView.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* hdrPipeline = FindRow(hdrView.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  const auto* sdrProcessing = FindRow(sdrView.normalOutput, PlayerInfoVideoField::PROCESSING);
  const auto* hdrProcessing = FindRow(hdrView.normalOutput, PlayerInfoVideoField::PROCESSING);
  ASSERT_NE(sdrPipeline, nullptr);
  ASSERT_NE(hdrPipeline, nullptr);
  ASSERT_NE(sdrProcessing, nullptr);
  ASSERT_NE(hdrProcessing, nullptr);
  EXPECT_EQ(sdrPipeline->value, hdrPipeline->value);
  EXPECT_EQ(sdrProcessing->value, hdrProcessing->value);

  const auto* sdrTone = FindRow(sdrView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  const auto* hdrTone = FindRow(hdrView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  const auto* sdrOutput = FindRow(sdrView.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  const auto* hdrOutput = FindRow(hdrView.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  const auto* sdrScaling = FindRow(sdrView.normalOutput, PlayerInfoVideoField::SCALING);
  const auto* hdrScaling = FindRow(hdrView.normalOutput, PlayerInfoVideoField::SCALING);
  ASSERT_NE(sdrTone, nullptr);
  ASSERT_NE(sdrOutput, nullptr);
  ASSERT_NE(hdrOutput, nullptr);
  ASSERT_NE(sdrScaling, nullptr);
  ASSERT_NE(hdrScaling, nullptr);
  EXPECT_EQ(sdrTone->state, PlayerInfoVideoValueState::NOT_REQUIRED);
  EXPECT_EQ(hdrTone, nullptr);
  EXPECT_EQ(sdrOutput->value, "SDR • BT.709");
  EXPECT_EQ(hdrOutput->value, "PQ • BT.2020");
  EXPECT_EQ(sdrScaling->value, "Upscale");
  EXPECT_EQ(hdrScaling->value, "1:1");
}

TEST(TestPlayerInfoVideoViewModel, O2D2IncompleteConfigurationFailsClosed)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  presentation.workTicket.reset();
  presentation.rendererExecution.reset();

  auto missingId = presentation;
  missingId.rendererCapabilities.selectedRendererId.reset();
  auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{missingId});
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);

  auto missingGeneration = presentation;
  missingGeneration.rendererCapabilities.rendererExecutionGeneration = 0;
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{missingGeneration});
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);

  auto unknownDecoder = presentation;
  unknownDecoder.decoderRoute = VideoDecoderRoute::UNKNOWN;
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{unknownDecoder});
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_NE(FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);

  auto unknownFactory = presentation;
  unknownFactory.rendererCapabilities.selectedRendererId = "unqualified";
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{unknownFactory});
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, O2D2MismatchedExecutionCannotUseConfigurationFallback)
{
  auto presentation = CurrentPresentation();
  presentation.decoderRoute = VideoDecoderRoute::VULKAN_VIDEO;
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  SetRendererExecution(presentation, std::nullopt);

  const auto exact = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* pipeline = FindRow(exact.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE);
  ASSERT_NE(pipeline, nullptr);
  EXPECT_EQ(pipeline->value, "Vulkan / Vulkan Video");

  // An existing but mismatched frame result must not be relabelled as
  // configuration-only evidence.
  presentation.rendererCapabilities.rendererExecutionGeneration = 8;
  const auto stale = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  EXPECT_EQ(FindRow(stale.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE), nullptr);
  EXPECT_EQ(FindRow(stale.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);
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

TEST(TestPlayerInfoVideoViewModel, CurrentHdr10PlusProjectsFormatAndMetadata)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::HDR10_PLUS;
  presentation.source.color.encoding.transfer = AVCOL_TRC_SMPTE2084;
  presentation.source.color.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  presentation.source.color.staticMetadata.contentLight = {1000, 400};

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  ASSERT_NE(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT), nullptr);
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT)->value, "HDR10+");
  ASSERT_NE(FindRow(view.normalSource, PlayerInfoVideoField::METADATA), nullptr);
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::METADATA)->value,
            "HDR static metadata • HDR10+");
}

TEST(TestPlayerInfoVideoViewModel, MalformedHdr10PlusDoesNotUpgradeFormat)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::HDR10_PLUS;
  presentation.source.color.encoding.transfer = AVCOL_TRC_SMPTE2084;
  presentation.source.color.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::MALFORMED, DynamicMetadataRole::PRIMARY, true, {1}};

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  ASSERT_NE(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT), nullptr);
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT)->value, "HDR10");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::METADATA), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, NonCurrentHdr10PlusCannotReachPlayerInfo)
{
  auto presentation = CurrentPresentation();
  presentation.current = false;
  presentation.source.color.classification = VideoSourceClassification::HDR10_PLUS;
  presentation.source.color.dynamicMetadata.hdr10Plus = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_TRUE(view.normalSource.empty());
  EXPECT_TRUE(view.normalOutput.empty());
}

TEST(TestPlayerInfoVideoViewModel, Hdr10PlusSurvivesVaapiAndSoftwareRoutes)
{
  for (const auto kind : {VideoImportedRepresentationKind::VAAPI,
                          VideoImportedRepresentationKind::SOFTWARE})
  {
    auto presentation = CurrentPresentation();
    presentation.source.color.classification = VideoSourceClassification::HDR10_PLUS;
    presentation.source.color.dynamicMetadata.hdr10Plus = {
        DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
    auto imported = ImportedRepresentation();
    imported.representation.kind = kind;
    presentation.importedRepresentation = imported;

    const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

    ASSERT_NE(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT), nullptr);
    EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::FORMAT)->value, "HDR10+");
  }
}

TEST(TestPlayerInfoVideoViewModel, CurrentRealizedOutputPublishesPresentationOutput)
{
  auto presentation = CurrentPresentation();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* output = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  ASSERT_NE(output, nullptr);
  EXPECT_EQ(output->value, "PQ • BT.2020");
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
  EXPECT_EQ(output->value, "SDR • BT.709");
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

TEST(TestPlayerInfoVideoViewModel, DolbyVisionProfileTenProjectsExactFacts)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_10;
  presentation.source.color.dolbyVision = {10,
                                           8,
                                           1,
                                           true,
                                           false,
                                           DolbyVisionResidualRequirement::NONE,
                                           DolbyVisionBaseLayerCompatibility::UNPROVEN,
                                           1,
                                           1};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* format = FindRow(view.normalSource, PlayerInfoVideoField::FORMAT);
  ASSERT_NE(format, nullptr);
  EXPECT_EQ(format->value, "Dolby Vision P10");

  const auto* profile =
      FindTechnicalRow(view, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::HDR_PROFILE);
  const auto* version =
      FindTechnicalRow(view, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::DV_VERSION);
  const auto* compatibility = FindTechnicalRow(
      view, PlayerInfoVideoSection::HDR, PlayerInfoVideoField::BL_COMPATIBILITY_ID);
  ASSERT_NE(profile, nullptr);
  ASSERT_NE(version, nullptr);
  ASSERT_NE(compatibility, nullptr);
  EXPECT_EQ(profile->value, "P10");
  EXPECT_EQ(version->value, "1.1");
  EXPECT_EQ(compatibility->value, "1");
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
  const auto* activeTone = FindRow(activeView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  EXPECT_EQ(activeTone, nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::TONE_MAPPING),
            nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::PEAK_DETECTION),
            nullptr);
  EXPECT_EQ(FindRow(activeView.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::PROCESSING),
            nullptr);
  EXPECT_EQ(FindTechnicalRow(activeView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::RENDER_TARGET),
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
  const auto* unknownTone = FindRow(unknownView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  EXPECT_EQ(unknownTone, nullptr);
}

TEST(TestPlayerInfoVideoViewModel, ToneMappingAcrossHdrFormats)
{
  auto presentation = CurrentPresentation();
  presentation.rendererCapabilities.rendererExecutionGeneration = 7;
  presentation.rendererCapabilities.selectedRendererId = "vulkan-native";
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);

  auto& policy = presentation.colorPolicy;
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.execution = ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  policy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;

  const auto expectTone = [](const VideoPresentationInfo& info,
                             const char* expected)
  {
    const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{info});
    const auto* row = FindRow(view.normalOutput, PlayerInfoVideoField::TONE_MAPPING);

    if (!expected)
    {
      EXPECT_EQ(row, nullptr);
      return;
    }

    ASSERT_NE(row, nullptr);
    EXPECT_EQ(row->state, PlayerInfoVideoValueState::ACTIVE);
    EXPECT_TRUE(row->value.empty());

    const auto* detail =
        FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                         PlayerInfoVideoField::TONE_MAPPING);
    ASSERT_NE(detail, nullptr);
    EXPECT_EQ(detail->value, expected);

    EXPECT_NE(FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                               PlayerInfoVideoField::TONE_MAPPING_ROUTE),
              nullptr);
  };

  for (const auto classification :
       {VideoSourceClassification::HDR10,
        VideoSourceClassification::HDR10_PLUS,
        VideoSourceClassification::DOLBY_VISION_PROFILE_5,
        VideoSourceClassification::DOLBY_VISION_PROFILE_7,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
        VideoSourceClassification::DOLBY_VISION_PROFILE_10})
  {
    presentation.source.color.classification = classification;

    expectTone(presentation, "Spline · configured");

    SetRendererExecution(presentation, std::nullopt);
    expectTone(presentation, "Spline · configured");
  }

  auto hlg = presentation;
  hlg.source.color.classification = VideoSourceClassification::HLG;
  hlg.colorPolicy.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  expectTone(hlg, "Spline · configured");

  auto sdr = presentation;
  sdr.realizedOutput = RealizedOutput(OutputSurfaceEncoding::SDR);
  sdr.colorPolicy.desiredOutput.mode = VideoOutputMode::SDR;
  sdr.colorPolicy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  sdr.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  sdr.colorPolicy.processing.colorMap.mode =
      VideoColorMapMode::EXPLICIT_TONE_MAP;

  auto& map = sdr.colorPolicy.processing.colorMap;

  map.toneMapMethod = VideoToneMapMethod::BT2390;
  expectTone(sdr, "BT.2390 · configured");

  map.toneMapMethod = VideoToneMapMethod::SPLINE;
  expectTone(sdr, "Spline · configured");

  map.toneMapMethod = VideoToneMapMethod::HABLE;
  expectTone(sdr, "Hable · configured");

  map.toneMapMethod = VideoToneMapMethod::REINHARD;
  map.toneMapParameter = 0.5;
  expectTone(sdr, "Reinhard · configured");

  map.toneMapMethod = VideoToneMapMethod::OFF;
  map.toneMapParameter = 1.0;
  expectTone(sdr, nullptr);

  auto system = presentation;
  system.source.color.classification = VideoSourceClassification::HDR10;
  system.colorPolicy.execution = ColorExecutionDisposition::DIRECT;
  system.colorPolicy.processing.path = ProcessingPath::DIRECT;
  system.colorPolicy.reason = PolicyReason::COMPOSITOR_TONE_MAPPING;

  const auto systemView =
      BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{system});
  const auto* systemTone =
      FindRow(systemView.normalOutput, PlayerInfoVideoField::TONE_MAPPING);
  ASSERT_NE(systemTone, nullptr);
  EXPECT_EQ(systemTone->state, PlayerInfoVideoValueState::SYSTEM_MANAGED);

  const auto* systemDetail =
      FindTechnicalRow(systemView, PlayerInfoVideoSection::VIDEO_PROCESSING,
                       PlayerInfoVideoField::TONE_MAPPING);
  ASSERT_NE(systemDetail, nullptr);
  EXPECT_EQ(systemDetail->value, "Compositor · requested");

  auto invalid = presentation;
  invalid.realizedOutput.reset();
  expectTone(invalid, nullptr);

  invalid = presentation;
  invalid.realizedOutput = RealizedOutput(OutputSurfaceEncoding::SDR);
  expectTone(invalid, nullptr);

  invalid = presentation;
  invalid.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  expectTone(invalid, nullptr);

  invalid = presentation;
  invalid.colorPolicy.disposition = PolicyDisposition::INVALID_INPUT;
  expectTone(invalid, nullptr);

  invalid = presentation;
  invalid.rendererExecution->rendererExecutionGeneration = 6;
  expectTone(invalid, nullptr);
}


TEST(TestPlayerInfoVideoViewModel, ResolvedChromaLocationIsPublishedInTechnicalSource)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.encoding.chromaLocation = AVCHROMA_LOC_CENTER;
  presentation.source.color.encodingProvenance.chromaLocation = VideoColorFactOrigin::FRAME;

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* row = FindTechnicalRow(view, PlayerInfoVideoSection::SOURCE,
                                     PlayerInfoVideoField::CHROMA_LOCATION);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value, "Center");
}

TEST(TestPlayerInfoVideoViewModel, UnresolvedChromaLocationIsOmitted)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.encoding.chromaLocation = AVCHROMA_LOC_CENTER;
  presentation.source.color.encodingProvenance.chromaLocation = VideoColorFactOrigin::UNRESOLVED;

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::SOURCE,
                             PlayerInfoVideoField::CHROMA_LOCATION),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, ExactChromaSubsamplingIsPublished)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.layout.pixelStructure.chromaSubsampling = {true, 1, 1};

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  const auto* row = FindTechnicalRow(view, PlayerInfoVideoSection::SOURCE,
                                     PlayerInfoVideoField::CHROMA_SUBSAMPLING);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value, "4:2:0");
}

TEST(TestPlayerInfoVideoViewModel, ExactRendererTargetIsPublished)
{
  auto rgba8 = CurrentPresentation();
  SetRendererExecution(rgba8, VideoRenderTargetFormat::RGBA8);
  auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{rgba8});
  const auto* target = FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                                        PlayerInfoVideoField::RENDER_TARGET);
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(target->value, "RGBA8");

  auto rgba16 = CurrentPresentation();
  SetRendererExecution(rgba16, VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER);
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{rgba16});
  target = FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                            PlayerInfoVideoField::RENDER_TARGET);
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(target->value, "RGBA16F+");
}

TEST(TestPlayerInfoVideoViewModel, MissingRendererTargetIsOmitted)
{
  auto absent = CurrentPresentation();
  auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{absent});
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::RENDER_TARGET),
            nullptr);

  auto missingTarget = CurrentPresentation();
  SetRendererExecution(missingTarget, std::nullopt);
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{missingTarget});
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::RENDER_TARGET),
            nullptr);
}

TEST(TestPlayerInfoVideoViewModel, PolicyProcessingPathDoesNotClaimExecution)
{
  auto presentation = CurrentPresentation();
  presentation.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  presentation.source.color.classification = VideoSourceClassification::HDR10;

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalOutput, PlayerInfoVideoField::PROCESSING), nullptr);
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::PROCESSING),
            nullptr);
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                             PlayerInfoVideoField::RENDER_TARGET),
            nullptr);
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
  EXPECT_EQ(picture->value, "23.976 fps");
  EXPECT_EQ(FindTechnicalRow(interlacedView, PlayerInfoVideoSection::SOURCE,
                             PlayerInfoVideoField::FRAME_RATE)
                ->value,
            "23.976 fps");
  EXPECT_EQ(FindTechnicalRow(interlacedView, PlayerInfoVideoSection::SOURCE,
                             PlayerInfoVideoField::SCAN)
                ->value,
            "Interlaced");
}

TEST(TestPlayerInfoVideoViewModel, NormalCodecAndColourUseFriendlyExactFacts)
{
  auto presentation = CurrentPresentation();
  presentation.source.coded.codec = {"h265", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"main-10", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  presentation.source.color.encoding.primaries = AVCOL_PRI_BT2020;
  presentation.source.color.encoding.transfer = AVCOL_TRC_SMPTE2084;
  presentation.source.color.encoding.range = VideoColorRange::LIMITED;
  presentation.source.color.layout.sampleDepth = 10;

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::CODEC)->value,
            "H.265 (HEVC) Main 10");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::COLOUR)->value,
            "BT.2020 • PQ");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::BIT_DEPTH)->value, "10-bit");
  EXPECT_EQ(FindTechnicalRow(view, PlayerInfoVideoSection::SOURCE, PlayerInfoVideoField::RANGE)
                ->value,
            "Limited");
}

TEST(TestPlayerInfoVideoViewModel, NormalColourDoesNotInventSampleDepth)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.encoding.primaries = AVCOL_PRI_BT2020;
  presentation.source.color.encoding.transfer = AVCOL_TRC_SMPTE2084;
  presentation.source.color.encoding.range = VideoColorRange::LIMITED;
  presentation.source.color.layout.sampleDepth = 0;

  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::COLOUR)->value,
            "BT.2020 • PQ");
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::BIT_DEPTH), nullptr);
}

TEST(TestPlayerInfoVideoViewModel, NormalCodecUsesStandardDesignationMappings)
{
  auto presentation = CurrentPresentation();
  presentation.source.coded.codec = {"h264", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"high", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::CODEC)->value, "H.264 (AVC) High");

  presentation.source.coded.codec = {"av1", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"main", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::CODEC)->value, "AV1 Main");

  presentation.source.coded.codec = {"future-codec", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"future-profile", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  EXPECT_EQ(FindRow(view.normalSource, PlayerInfoVideoField::CODEC)->value,
            "future-codec future-profile");
}

TEST(TestPlayerInfoVideoViewModel, NormalSourceOrdersMetadataAfterFormat)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  presentation.source.color.dolbyVision = {7,
                                           9,
                                           0,
                                           true,
                                           true,
                                           DolbyVisionResidualRequirement::REQUIRED,
                                           DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  presentation.source.coded.codec = {"hevc", VideoSourceFactAvailability::KNOWN,
                                     VideoSourceFactOrigin::STREAM};
  presentation.source.coded.profile = {"main-10", VideoSourceFactAvailability::KNOWN,
                                       VideoSourceFactOrigin::STREAM};
  presentation.source.color.dynamicMetadata.dolbyVisionRpu.status = DynamicMetadataStatus::VALID;
  presentation.source.color.dynamicMetadata.dolbyVisionRpu.sideDataPresent = true;
  presentation.source.color.dynamicMetadata.dolbyVisionRpu.payload = {1, 2, 3};
  presentation.source.color.staticMetadata.contentLight = {1000, 400};
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});

  ASSERT_GE(view.normalSource.size(), 3U);
  EXPECT_EQ(view.normalSource[0].field, PlayerInfoVideoField::FORMAT);
  EXPECT_EQ(view.normalSource[1].field, PlayerInfoVideoField::METADATA);
  EXPECT_EQ(view.normalSource[1].value, "RPU • HDR static metadata");
  EXPECT_EQ(view.normalSource[2].field, PlayerInfoVideoField::CODEC);
  const auto* structure = FindTechnicalRow(view, PlayerInfoVideoSection::HDR,
                                           PlayerInfoVideoField::STRUCTURE);
  ASSERT_NE(structure, nullptr);
  EXPECT_EQ(structure->value, "BL + EL (FEL) + RPU");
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

TEST(TestPlayerInfoVideoViewModel, E3RpuExecutionIsUnknownWithoutExactPresentedTicket)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.dolbyVision.emplace();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* row = FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                                     PlayerInfoVideoField::RPU_PROCESSING);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value, "Unknown");
}

TEST(TestPlayerInfoVideoViewModel, E3UncorrelatedRpuDoesNotClaimAttachment)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.dolbyVision.emplace();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  VideoPresentedRpuExecutionObservation witness;
  witness.source = {8, 9, 10};
  presentation.realizedOutput->presentedRpuExecution = witness;
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* row = FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                                     PlayerInfoVideoField::RPU_PROCESSING);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->value, "Unknown");
}

// E5: a physically presented witness is latched to its playback timeline, not
// invalidated whenever the video scheduler moves to the next picture.
TEST(TestPlayerInfoVideoViewModel, E5PresentedRpuSurvivesSchedulerAdvance)
{
  auto presentation = CurrentPresentation();
  presentation.source.color.dolbyVision.emplace();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  VideoPresentedRpuExecutionObservation witnessed;
  witnessed.source = presentation.identity;
  witnessed.workTicket.identity = {1, 1};
  witnessed.workTicket.source = witnessed.source;
  witnessed.workTicket.handle = presentation.handle;
  witnessed.workTicket.timelineGeneration = witnessed.source.timelineGeneration;
  witnessed.workTicket.schedulerLifecycleGeneration = 1;
  witnessed.workTicket.rendererLifecycleGeneration = 1;
  witnessed.workTicket.rendererExecutionGeneration = 1;
  witnessed.workTicket.runtimeOwnerIdentity = 1;
  witnessed.workTicket.runtimeGeneration = 1;
  witnessed.workTicket.executionContextGeneration = 1;
  witnessed.workTicket.presentationTargetGeneration = 1;
  witnessed.workTicket.presentationTargetIdentity = {
      {1}, {1},
      {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
       OutputColorTransfer::PQ, OutputColorRange::FULL, OutputEncoding::PQ_BT2020},
      {PresentationTargetComponentModel::RGB,
       PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  witnessed.workTicket.outputPolicyAuthorityIdentity = 1;
  witnessed.workTicket.outputPolicyGeneration = 1;
  witnessed.workTicket.rendererPolicyGeneration = 1;
  witnessed.workTicket.displayPolicyGeneration = 1;
  witnessed.workTicket.settingsPolicyGeneration = 1;
  ASSERT_TRUE(witnessed.IsValid());
  witnessed.qualifiedRpuRenderInputAttached = true;
  presentation.realizedOutput->presentedRpuExecution = witnessed;

  auto value = [](const VideoPresentationInfo& info) {
    const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{info});
    const auto* row = FindTechnicalRow(view, PlayerInfoVideoSection::VIDEO_PROCESSING,
                                       PlayerInfoVideoField::RPU_PROCESSING);
    return row ? row->value : std::string{};
  };
  EXPECT_EQ(value(presentation), "Verified");
  ++presentation.identity.sequence;
  EXPECT_EQ(value(presentation), "Verified");
  presentation.realizedOutput->presentedRpuExecution->qualifiedRpuRenderInputAttached = false;
  EXPECT_EQ(value(presentation), "Not applied");
  presentation.realizedOutput->presentedRpuExecution->qualifiedRpuRenderInputAttached.reset();
  EXPECT_EQ(value(presentation), "Unknown");
}

TEST(TestPlayerInfoVideoViewModel, E5PresentedRpuInvalidatesOnSessionAndOutputChange)
{
  auto output = RealizedOutput(OutputSurfaceEncoding::PQ);
  VideoPresentedRpuExecutionObservation witnessed;
  witnessed.source = {8, 9, 10};
  // Invalid witness never becomes a reportable positive, even within a timeline.
  witnessed.qualifiedRpuRenderInputAttached = true;
  output.presentedRpuExecution = witnessed;
  EXPECT_FALSE(ExactPresentedRpuInputForMediaInfo(output, {8, 9, 11}, std::nullopt));
  output.encoding = OutputSurfaceEncoding::SDR;
  EXPECT_FALSE(ExactPresentedRpuInputForMediaInfo(output, {8, 9, 11}, std::nullopt));
  output.status = VideoRealizedOutputStatus::UNKNOWN;
  EXPECT_FALSE(ExactPresentedRpuInputForMediaInfo(output, {8, 9, 11}, std::nullopt));
}

TEST(TestPlayerInfoVideoViewModel, NativeLinearHdrReportsLogicalPqAndLinearStorage)
{
  auto presentation = CurrentPresentation();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::PQ);
  presentation.realizedOutput->nativeStorage = VideoNativeOutputStorage::RGBA16_FLOAT;
  const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* output = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
  const auto* storage = FindRow(view.normalOutput, PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE);
  ASSERT_NE(output, nullptr);
  ASSERT_NE(storage, nullptr);
  EXPECT_EQ(output->value, "PQ • BT.2020");
  EXPECT_EQ(storage->value, "RGBA16 FP16 • linear");
  presentation.realizedOutput->nativeStorage = VideoNativeOutputStorage::A2B10G10R10_UNORM;
  const auto packed = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
  const auto* packedStorage =
      FindRow(packed.normalOutput, PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE);
  ASSERT_NE(packedStorage, nullptr);
  EXPECT_EQ(packedStorage->value, "A2B10G10R10 UNORM");
}

TEST(TestPlayerInfoVideoViewModel, NativeStorageIsIndependentOfTransferAndWorkingPrecision)
{
  auto presentation = CurrentPresentation();
  presentation.realizedOutput = RealizedOutput(OutputSurfaceEncoding::SDR);
  for (const auto& [format, label] :
       {std::pair{VideoNativeOutputStorage::BGRA8_UNORM, "BGRA8 UNORM"},
        std::pair{VideoNativeOutputStorage::RGBA16_FLOAT, "RGBA16 FP16"},
        std::pair{VideoNativeOutputStorage::RGBA16_UNORM, "RGBA16 UNORM"}})
  {
    presentation.realizedOutput->nativeStorage = format;
    const auto view = BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation});
    const auto* output = FindRow(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT);
    const auto* storage = FindRow(view.normalOutput, PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE);
    const auto* technical = FindTechnicalRow(view, PlayerInfoVideoSection::PRESENTATION,
                                             PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE);
    ASSERT_NE(output, nullptr);
    ASSERT_NE(storage, nullptr);
    ASSERT_NE(technical, nullptr);
    EXPECT_EQ(output->value, "SDR • BT.709");
    EXPECT_EQ(storage->value, label);
    EXPECT_EQ(technical->value, label);
  }
  presentation.realizedOutput->status = VideoRealizedOutputStatus::UNCORRELATED;
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation}).normalOutput,
                    PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE), nullptr);
  presentation.realizedOutput->status = VideoRealizedOutputStatus::ACTIVE;
  presentation.realizedOutput->nativeStorage.reset();
  EXPECT_EQ(FindRow(BuildPlayerInfoVideoViewModel(PlayerInfoVideoSnapshot{presentation}).normalOutput,
                    PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE), nullptr);
}
