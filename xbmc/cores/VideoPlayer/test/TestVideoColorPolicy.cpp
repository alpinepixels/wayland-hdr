/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoColorSemanticCandidate.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "utils/HDRCapabilities.h"
#include "VideoColorPolicyTestSources.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::TEST;

namespace
{
RendererColorCapabilities Renderer()
{
  RendererColorCapabilities renderer;
  renderer.generation = 11;
  renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESHAPE_ONLY;
  renderer.hlg = HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  renderer.hdr10Plus = Hdr10PlusCapability::PROCESS;
  renderer.pqToneMapping = true;
  renderer.peakDetection = true;
  return renderer;
}

DisplayColorCapabilities HdrDisplay()
{
  DisplayColorCapabilities display;
  display.generation = 12;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  display.hdrOutputRouteEnabled = true;
  display.pqBt2020 = true;
  display.peakLuminanceNits = 1000.0F;
  display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  return display;
}

DisplayColorCapabilities SdrDisplay()
{
  DisplayColorCapabilities display;
  display.generation = 12;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  return display;
}

DisplayCapabilityQuery AvailableQuery(CHDRCapabilities capabilities)
{
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities = capabilities;
  return query;
}

VideoColorPolicySettings Settings()
{
  VideoColorPolicySettings settings;
  settings.generation = 13;
  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  settings.toneMapParameter = static_cast<float>(VIDEO_REINHARD_CONTRAST_DEFAULT);
  return settings;
}

VideoColorPolicyResult Resolve(VideoSourceColorState source,
                               RendererColorCapabilities renderer = Renderer(),
                               DisplayColorCapabilities display = HdrDisplay(),
                               VideoColorPolicySettings settings = Settings(),
                               SourceScanMode scanMode = SourceScanMode::PROGRESSIVE)
{
  EXPECT_TRUE(source.IsStructurallyValid());
  const auto result = ResolveVideoColorPolicy({source, scanMode}, renderer, display, settings);
  EXPECT_EQ(result.rendererGeneration, renderer.generation);
  EXPECT_EQ(result.displayGeneration, display.generation);
  EXPECT_EQ(result.settingsGeneration, settings.generation);
  if (result.disposition == PolicyDisposition::UNSUPPORTED ||
      result.disposition == PolicyDisposition::INVALID_INPUT)
  {
    EXPECT_EQ(result.processing.path, ProcessingPath::NONE);
    EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);
  }
  const auto transport = ValidateColorPolicyTransport(source, result);
  EXPECT_TRUE(transport == ColorPolicyTransportStatus::VALID_DIRECT ||
              transport == ColorPolicyTransportStatus::VALID_QUALIFIED ||
              transport == ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT ||
              transport == ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED ||
              transport == ColorPolicyTransportStatus::VALID_REJECT);
  return result;
}
} // unnamed namespace

TEST(TestVideoColorPolicy, ProspectiveNativePqDoesNotGrantPresentationAuthority)
{
  using Requirement = ProspectiveNativeColourRequirement;
  for (const auto classification : {VideoSourceClassification::HDR10,
                                    VideoSourceClassification::HDR10_PLUS,
                                    VideoSourceClassification::HLG,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_7,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_8_1})
  {
    const auto source = Source(classification);
    const VideoColorPolicyInput input{source};
    ASSERT_TRUE(source.IsStructurallyValid());
    EXPECT_EQ(ResolveProspectiveNativeColourRequirement(input, Renderer(), Settings(), true),
              Requirement::REQUIRE_HDR);
    EXPECT_EQ(ResolveProspectiveNativeColourRequirement(input, Renderer(), Settings(), false),
              Requirement::UNDETERMINED);
    const auto actual = ResolveVideoColorPolicy(input, Renderer(), SdrDisplay(), Settings());
    EXPECT_NE(actual.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
    EXPECT_FALSE(actual.hdrOutputRouteEnabled);
  }
  const auto source = Source(VideoSourceClassification::HDR10);
  auto display = HdrDisplay();
  display.peakLuminanceNits.reset();
  auto settings = Settings();
  settings.toneMapMethod = VideoToneMapMethod::OFF;
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({source}, Renderer(), settings, true),
            Requirement::REQUIRE_HDR);
  EXPECT_EQ(ResolveVideoColorPolicy({source}, Renderer(), display, settings).execution,
            ColorExecutionDisposition::REJECT);
}

TEST(TestVideoColorPolicy, ProspectiveNativeRouteRequiresPublishedSnapshotGenerations)
{
  using Requirement = ProspectiveNativeColourRequirement;
  VideoColorPolicySnapshots candidate{Renderer(), SdrDisplay(), Settings()};
  candidate.renderer.generation = 0;
  candidate.settings.generation = 0;
  candidate.display.generation = 0;
  VideoColorPolicySnapshotOwner owner;
  const auto published = owner.Publish(candidate);
  ASSERT_TRUE(published.HasValidGenerations());
  for (const auto classification : {VideoSourceClassification::HDR10,
                                    VideoSourceClassification::HDR10_PLUS,
                                    VideoSourceClassification::HLG,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_5,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_7,
                                    VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
                                    VideoSourceClassification::SDR})
  {
    const auto source = Source(classification);
    EXPECT_EQ(ResolveProspectiveNativeColourRequirement({source}, candidate.renderer,
                                                        candidate.settings, true),
              Requirement::UNDETERMINED);
    EXPECT_EQ(ResolveProspectiveNativeColourRequirement({source}, published.renderer,
                                                        published.settings, true),
              classification == VideoSourceClassification::SDR ? Requirement::REQUIRE_SDR
                                                               : Requirement::REQUIRE_HDR);
  }
}

TEST(TestVideoColorPolicy, ProspectiveNativePqPreservesSourceAndRendererQualification)
{
  using Requirement = ProspectiveNativeColourRequirement;
  auto dv = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  auto renderer = Renderer();
  renderer.dolbyVision = DolbyVisionProcessingCapability::NONE;
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({dv}, renderer, Settings(), true),
            Requirement::UNDETERMINED);
  dv.dynamicMetadata.dolbyVisionRpu = Metadata(DynamicMetadataStatus::ABSENT);
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({dv}, Renderer(), Settings(), true),
            Requirement::UNDETERMINED);
  const auto hdr = Source(VideoSourceClassification::HDR10);
  renderer.sourceImport = SourceImportCapability::UNSUPPORTED;
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({hdr}, renderer, Settings(), true),
            Requirement::UNDETERMINED);
  const auto unknown = Source(VideoSourceClassification::UNKNOWN);
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({unknown}, Renderer(), Settings(), true),
            Requirement::UNDETERMINED);
}

TEST(TestVideoColorPolicy, ProspectiveNativeSdrHonoursProcessingAndForceHdrPreference)
{
  using Requirement = ProspectiveNativeColourRequirement;
  const auto sdr = Source(VideoSourceClassification::SDR);
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({sdr}, Renderer(), Settings(), false),
            Requirement::REQUIRE_SDR);
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_HDR;
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({sdr}, Renderer(), settings, true),
            Requirement::PRESERVE);
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  const auto hdr = Source(VideoSourceClassification::HDR10);
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({hdr}, Renderer(), settings, true),
            Requirement::REQUIRE_SDR);
  const auto dv = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({dv}, Renderer(), settings, true),
            Requirement::UNDETERMINED);
  settings.toneMapMethod = VideoToneMapMethod::OFF;
  EXPECT_EQ(ResolveProspectiveNativeColourRequirement({hdr}, Renderer(), settings, true),
            Requirement::UNDETERMINED);
}

TEST(TestVideoColorPolicyTransport, RejectIsFailClosedByDefault)
{
  const VideoColorPolicyResult policy;
  EXPECT_EQ(ValidateColorPolicyTransport(Source(VideoSourceClassification::HDR10), policy),
            ColorPolicyTransportStatus::VALID_REJECT);
}

TEST(TestVideoColorPolicy, NotQueriedDisplayCapabilityAuthorityFailsClosedExplicitly)
{
  auto unknown = HdrDisplay();
  unknown.capabilityQueryStatus = DisplayCapabilityQueryStatus::NOT_QUERIED;
  unknown.hdrOutputRouteEnabled = false;
  unknown.pqBt2020 = false;
  unknown.peakLuminanceNits.reset();
  unknown.luminanceSource = HdrOutputLuminanceSource::NONE;

  const auto result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), unknown);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::DISPLAY_CAPABILITY_UNKNOWN);
}

TEST(TestVideoColorPolicy, ExplicitFailedDisplayAuthoritiesRemainFailClosed)
{
  const auto source = Source(VideoSourceClassification::HDR10);
  const auto renderer = Renderer();
  const auto settings = Settings();
  auto unknown = HdrDisplay();
  unknown.capabilityQueryStatus = DisplayCapabilityQueryStatus::NOT_QUERIED;
  const auto expected = Resolve(source, renderer, unknown, settings);

  for (const auto status : {DisplayCapabilityQueryStatus::DISCOVERY_INCOMPLETE,
                            DisplayCapabilityQueryStatus::QUERY_FAILED,
                            DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE,
                            DisplayCapabilityQueryStatus::AUTHORITY_UNTRUSTWORTHY})
  {
    auto display = HdrDisplay();
    display.capabilityQueryStatus = status;
    const auto result = Resolve(source, renderer, display, settings);
    EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
    EXPECT_EQ(result.reason, PolicyReason::DISPLAY_CAPABILITY_UNKNOWN);
    EXPECT_EQ(result.disposition, expected.disposition);
  }
}

TEST(TestVideoColorPolicy, AvailableFalseAndUnsupportedRemainDistinctFromUnknown)
{
  auto unavailable = SdrDisplay();
  const auto availableResult = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), unavailable);
  EXPECT_NE(availableResult.reason, PolicyReason::DISPLAY_CAPABILITY_UNKNOWN);

  unavailable.capabilityQueryStatus = DisplayCapabilityQueryStatus::UNSUPPORTED;
  const auto unsupportedResult = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), unavailable);
  EXPECT_NE(unsupportedResult.reason, PolicyReason::DISPLAY_CAPABILITY_UNKNOWN);
  EXPECT_EQ(unsupportedResult.reason, availableResult.reason);
}

TEST(TestVideoColorPolicyTransport, NumericDiagnosticsDistinguishRejectFromInvalidSemantics)
{
  EXPECT_EQ(static_cast<int>(ColorPolicyTransportStatus::VALID_REJECT), 4);
  EXPECT_EQ(static_cast<int>(ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION), 5);

  VideoColorPolicyResult omittedExecution;
  omittedExecution.disposition = PolicyDisposition::SUPPORTED;
  omittedExecution.processing.path = ProcessingPath::DIRECT;
  omittedExecution.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  omittedExecution.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  omittedExecution.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  omittedExecution.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;

  EXPECT_EQ(ValidateColorPolicyTransport(
                Source(VideoSourceClassification::HDR10), omittedExecution),
            ColorPolicyTransportStatus::INVALID_SEMANTIC_DISPOSITION);
}

TEST(TestVideoColorPolicyTransport, DirectRequiresEquivalentSignalAndNoProcessing)
{
  VideoColorPolicyResult policy;
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.execution = ColorExecutionDisposition::DIRECT;
  policy.processing.path = ProcessingPath::DIRECT;
  policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;

  const auto source = Source(VideoSourceClassification::HDR10);
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::VALID_DIRECT);

  policy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::MANDATORY_PROCESSING_UNSATISFIED);

  policy.processing.toneMap = ToneMapMode::NONE;
  policy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::MANDATORY_PROCESSING_UNSATISFIED);

  policy.processing.colorMap = {};
  policy.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::MANDATORY_PROCESSING_UNSATISFIED);

  policy.processing.toneMap = ToneMapMode::NONE;
  policy.desiredOutput.renderTarget.peakLuminanceNits.reset();
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE);

  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = VideoOutputMode::SDR;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE);
}

TEST(TestVideoColorPolicyTransport, UnknownSourceUsesOnlyExplicitNonEquivalentSafeFallback)
{
  auto source = Source(VideoSourceClassification::UNKNOWN);
  VideoColorPolicyResult policy;
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.execution = ColorExecutionDisposition::DIRECT;
  policy.processing.path = ProcessingPath::DIRECT;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE);

  policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = VideoOutputMode::SDR;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE);

  policy.disposition = PolicyDisposition::SAFE_FALLBACK;
  policy.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  policy.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  policy.reason = PolicyReason::UNKNOWN_SOURCE;
  EXPECT_EQ(policy.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
  EXPECT_EQ(policy.desiredOutput.outputSignal.equivalence,
            OutputMetadataEquivalence::NOT_PROVEN);
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  policy.desiredOutput.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_OUTPUT_EQUIVALENCE);
}

TEST(TestVideoColorPolicy, IntegratedLibplaceboIgnoresLegacyRenderMethodPreference)
{
  for (const auto legacyPreference : {RendererPreference::AUTO, RendererPreference::DIRECT,
                                      RendererPreference::NATIVE_PLATFORM,
                                      RendererPreference::COLOR_PROCESSOR})
  {
    EXPECT_EQ(ResolveRendererPreferenceForIntegratedLibplaceboSession(true, legacyPreference),
              RendererPreference::COLOR_PROCESSOR);
    EXPECT_EQ(ResolveRendererPreferenceForIntegratedLibplaceboSession(false, legacyPreference),
              legacyPreference);
  }
}

TEST(TestVideoColorPolicyTransport, QualifiedAndFallbackRoutesAreExplicit)
{
  const auto source = Source(VideoSourceClassification::HDR10_PLUS);
  VideoColorPolicyResult policy;
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.execution = ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  policy.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::VALID_QUALIFIED);

  policy.disposition = PolicyDisposition::SAFE_FALLBACK;
  policy.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_FALLBACK_ROUTE);

  policy.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED);

  policy.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  EXPECT_EQ(ValidateColorPolicyTransport(source, policy),
            ColorPolicyTransportStatus::INVALID_PROCESSING_PATH);
}

TEST(TestVideoColorPolicy, RepeatedResolutionIsDeterministicAndGenerationQualified)
{
  const auto source = Source(VideoSourceClassification::HDR10);
  const auto first = Resolve(source);
  const auto second = Resolve(source);
  EXPECT_EQ(first.disposition, second.disposition);
  EXPECT_EQ(first.reason, second.reason);
  EXPECT_EQ(first.processing.path, second.processing.path);
  EXPECT_EQ(first.desiredOutput.encoding, second.desiredOutput.encoding);
  EXPECT_EQ(first.rendererGeneration, 11U);
  EXPECT_EQ(first.displayGeneration, 12U);
  EXPECT_EQ(first.settingsGeneration, 13U);
  EXPECT_TRUE(HasSameSemanticSourceState(source, Source(VideoSourceClassification::HDR10)));
}

TEST(TestVideoColorPolicy, InvalidInputsAreTyped)
{
  auto source = Source(VideoSourceClassification::HDR10);
  source.layout.decodedWidth = 0;
  const auto invalidSource = ResolveVideoColorPolicy({source, SourceScanMode::PROGRESSIVE},
                                                     Renderer(), HdrDisplay(), Settings());
  EXPECT_EQ(invalidSource.reason, PolicyReason::INVALID_SOURCE);
  EXPECT_EQ(invalidSource.processing.path, ProcessingPath::NONE);
  EXPECT_EQ(invalidSource.desiredOutput.encoding, OutputEncoding::INVALID);
  EXPECT_EQ(invalidSource.rendererGeneration, Renderer().generation);
  EXPECT_EQ(invalidSource.displayGeneration, HdrDisplay().generation);
  EXPECT_EQ(invalidSource.settingsGeneration, Settings().generation);

  auto renderer = Renderer();
  renderer.generation = 0;
  EXPECT_EQ(Resolve(Source(VideoSourceClassification::HDR10), renderer).reason,
            PolicyReason::INVALID_CAPABILITY_GENERATION);

  auto display = HdrDisplay();
  display.generation = 0;
  EXPECT_EQ(Resolve(Source(VideoSourceClassification::HDR10), Renderer(), display).reason,
            PolicyReason::INVALID_CAPABILITY_GENERATION);

  auto settings = Settings();
  settings.generation = 0;
  EXPECT_EQ(
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings).reason,
      PolicyReason::INVALID_SETTINGS_GENERATION);
}

TEST(TestVideoColorPolicy, UnknownUsesLegacyCompatibleFallbackWithoutSemanticEquivalence)
{
  const auto unknown = Resolve(Source(VideoSourceClassification::UNKNOWN));
  EXPECT_EQ(unknown.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(unknown.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(unknown.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(unknown.reason, PolicyReason::UNKNOWN_SOURCE);
  EXPECT_EQ(unknown.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(unknown.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(unknown.desiredOutput.mode, VideoOutputMode::SDR);
  EXPECT_EQ(unknown.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
  EXPECT_EQ(unknown.desiredOutput.outputSignal.equivalence,
            OutputMetadataEquivalence::NOT_PROVEN);
}

TEST(TestVideoColorPolicy, UnknownRejectsWhenProgressiveImportIsUnavailable)
{
  auto renderer = Renderer();
  renderer.sourceImport = SourceImportCapability::UNSUPPORTED;
  const auto unknown = Resolve(Source(VideoSourceClassification::UNKNOWN), renderer);
  EXPECT_EQ(unknown.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(unknown.execution, ColorExecutionDisposition::REJECT);
  EXPECT_EQ(unknown.reason, PolicyReason::SOURCE_IMPORT_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, ContradictorySourceRemainsUnsupported)
{
  EXPECT_EQ(Resolve(Source(VideoSourceClassification::CONTRADICTORY)).reason,
            PolicyReason::CONTRADICTORY_SOURCE);
}

TEST(TestVideoColorPolicy, SdrIsDirectAndNeverPromotedToHdr)
{
  const auto result = Resolve(Source(VideoSourceClassification::SDR));
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::LIBPLACEBO_DEFAULTS);
  EXPECT_EQ(result.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(result.desiredOutput.renderTarget.mode,
            VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT);
}

TEST(TestVideoColorPolicy, ScalerPresetIsGrantedOnlyToAPresetRendererOnAnyExecutedRoute)
{
  auto settings = Settings();
  settings.scalerPreset = VideoScalerPreset::SPLINE36;

  // A renderer without the capability never receives the preference.
  auto plain = Resolve(Source(VideoSourceClassification::SDR), Renderer(), SdrDisplay(), settings);
  ASSERT_EQ(plain.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(plain.processing.reconstruction.scaler, VideoScalerPreset::DEFAULT);

  auto renderer = Renderer();
  renderer.scalerPresets = true;
  // Sample reconstruction is not a colour transform: DIRECT carries it.
  auto direct = Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay(), settings);
  ASSERT_EQ(direct.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(direct.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(direct.processing.reconstruction.scaler, VideoScalerPreset::SPLINE36);

  // A qualified processing route carries it too.
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;
  auto processed =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  ASSERT_EQ(processed.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(processed.processing.reconstruction.scaler, VideoScalerPreset::SPLINE36);

  // An out-of-range preference is never forwarded.
  settings = Settings();
  settings.scalerPreset = static_cast<VideoScalerPreset>(99);
  auto invalid = Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay(), settings);
  EXPECT_EQ(invalid.processing.reconstruction.scaler, VideoScalerPreset::DEFAULT);
}

TEST(TestVideoColorPolicy, DebandPresetIsGrantedOnlyToADebandingRendererOnAnyExecutedRoute)
{
  auto settings = Settings();
  settings.debandPreset = VideoDebandPreset::MEDIUM;

  auto plain = Resolve(Source(VideoSourceClassification::SDR), Renderer(), SdrDisplay(), settings);
  ASSERT_EQ(plain.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(plain.processing.reconstruction.deband, VideoDebandPreset::OFF);

  auto renderer = Renderer();
  renderer.debanding = true;
  // Grain-free debanding is reconstruction, not a colour transform: DIRECT carries it.
  auto direct = Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay(), settings);
  ASSERT_EQ(direct.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(direct.processing.reconstruction.deband, VideoDebandPreset::MEDIUM);

  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;
  auto processed =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  ASSERT_EQ(processed.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(processed.processing.reconstruction.deband, VideoDebandPreset::MEDIUM);

  settings = Settings();
  settings.debandPreset = static_cast<VideoDebandPreset>(99);
  auto invalid = Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay(), settings);
  EXPECT_EQ(invalid.processing.reconstruction.deband, VideoDebandPreset::OFF);
}

TEST(TestVideoColorPolicy, SplineAndBt2390RequireTheRendererToAdvertiseThem)
{
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapParameter = 1.0F;

  auto renderer = Renderer();
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                            VideoToneMapMethodCapability::HABLE |
                            VideoToneMapMethodCapability::SPLINE |
                            VideoToneMapMethodCapability::BT2390;
  for (const auto method : {VideoToneMapMethod::SPLINE, VideoToneMapMethod::BT2390})
  {
    settings.toneMapMethod = method;
    EXPECT_TRUE(IsVideoToneMapSelectionSupported(renderer, method, 1.0F));
    EXPECT_FALSE(IsVideoToneMapSelectionSupported(renderer, method, 0.5F))
        << "both execute with libplacebo's default curve constants only";
    const auto result =
        Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
    ASSERT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
    EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
    EXPECT_EQ(result.processing.colorMap.toneMapMethod, method);
  }

  // The established default capability set (no refinement) still means Reinhard and Hable only,
  // so the GL and Windows renderers are never granted a curve they cannot execute.
  EXPECT_FALSE(IsVideoToneMapMethodSupported(Renderer(), VideoToneMapMethod::SPLINE));
  EXPECT_FALSE(IsVideoToneMapMethodSupported(Renderer(), VideoToneMapMethod::BT2390));
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD;
  EXPECT_FALSE(IsVideoToneMapMethodSupported(renderer, VideoToneMapMethod::SPLINE));
}

TEST(TestVideoColorPolicy, PictureAdjustmentIsGrantedOnlyWhereTheRouteProcessesColour)
{
  auto settings = Settings();
  settings.pictureAdjustment = {60.0F, 40.0F};
  auto renderer = Renderer();
  renderer.pictureAdjustments = true;

  // DIRECT SDR presentation keeps its no-transform contract.
  const auto direct =
      Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay(), settings);
  ASSERT_EQ(direct.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_FALSE(direct.pictureAdjustmentEligible);
  EXPECT_TRUE(direct.processing.pictureAdjustment.IsNeutral());
  EXPECT_TRUE(IsVideoColorProcessingStateValid(direct.processing));

  // A tone-mapped HDR10 route processes colour. Its source is PQ-encoded, so the slider travel
  // is the narrow HDR mapping.
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;
  const auto processed =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  ASSERT_EQ(processed.execution, ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(processed.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_TRUE(processed.pictureAdjustmentEligible);
  EXPECT_FLOAT_EQ(processed.processing.pictureAdjustment.brightness, 0.02F);
  EXPECT_FLOAT_EQ(processed.processing.pictureAdjustment.contrast, 0.96F);
  EXPECT_TRUE(IsVideoColorProcessingStateValid(processed.processing));

  // A renderer without the capability is never granted it.
  const auto plain =
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(plain.pictureAdjustmentEligible);
  EXPECT_TRUE(plain.processing.pictureAdjustment.IsNeutral());

  // Neutral sliders on an eligible route grant nothing, and an out-of-range preference is
  // never forwarded.
  settings.pictureAdjustment = {};
  EXPECT_TRUE(Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings)
                  .processing.pictureAdjustment.IsNeutral());
  settings.pictureAdjustment = {150.0F, 50.0F};
  EXPECT_TRUE(Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings)
                  .processing.pictureAdjustment.IsNeutral());
}

TEST(TestVideoColorPolicy, PictureAdjustmentMappingAndValidation)
{
  static_assert(ResolveVideoPictureAdjustment({}, false).IsNeutral());
  static_assert(ResolveVideoPictureAdjustment({}, true).IsNeutral());

  // SDR-encoded sources use the legacy renderers' mapping.
  const auto sdrMaximum = ResolveVideoPictureAdjustment({100.0F, 100.0F}, false);
  EXPECT_FLOAT_EQ(sdrMaximum.brightness, 0.5F);
  EXPECT_FLOAT_EQ(sdrMaximum.contrast, 2.0F);
  const auto sdrMinimum = ResolveVideoPictureAdjustment({0.0F, 0.0F}, false);
  EXPECT_FLOAT_EQ(sdrMinimum.brightness, -0.5F);
  EXPECT_FLOAT_EQ(sdrMinimum.contrast, 0.0F);
  EXPECT_TRUE(IsVideoPictureAdjustmentStateValid(sdrMaximum));
  EXPECT_TRUE(IsVideoPictureAdjustmentStateValid(sdrMinimum));

  // PQ/HLG-encoded sources span a fifth of the travel.
  const auto hdrMaximum = ResolveVideoPictureAdjustment({100.0F, 100.0F}, true);
  EXPECT_FLOAT_EQ(hdrMaximum.brightness, 0.1F);
  EXPECT_FLOAT_EQ(hdrMaximum.contrast, 1.2F);
  const auto hdrMinimum = ResolveVideoPictureAdjustment({0.0F, 0.0F}, true);
  EXPECT_FLOAT_EQ(hdrMinimum.brightness, -0.1F);
  EXPECT_FLOAT_EQ(hdrMinimum.contrast, 0.8F);

  // A non-neutral adjustment is a colour transform: invalid on a DIRECT route, and invalid out
  // of range anywhere.
  VideoProcessingColorState direct{ProcessingPath::DIRECT};
  direct.pictureAdjustment = {0.1F, 1.0F};
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(direct),
            VideoColorProcessingInvalidReason::INVALID_PICTURE_ADJUSTMENT);
  VideoProcessingColorState processor{ProcessingPath::COLOR_PROCESSOR};
  processor.pictureAdjustment = {0.1F, 1.0F};
  EXPECT_TRUE(IsVideoColorProcessingStateValid(processor));
  processor.pictureAdjustment = {0.6F, 1.0F};
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(processor),
            VideoColorProcessingInvalidReason::INVALID_PICTURE_ADJUSTMENT);
  VideoProcessingColorState reshaped{ProcessingPath::COLOR_PROCESSOR,
                                     DolbyVisionReshapeMode::REQUIRED};
  reshaped.pictureAdjustment = {0.0F, 1.1F};
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(reshaped),
            VideoColorProcessingInvalidReason::INVALID_PICTURE_ADJUSTMENT);
}

TEST(TestVideoColorPolicy, PictureAdjustmentIsAProcessingPreferenceNotAnOutputPolicy)
{
  auto left = Settings();
  auto right = left;
  right.pictureAdjustment.brightness = 51.0F;
  // A slider step changes how pictures are processed, not the output contract.
  EXPECT_TRUE(HasSameVideoColorPolicySettings(left, right));
  EXPECT_FALSE(HasSameVideoProcessingPreferences(left, right));
  right = left;
  right.scalerPreset = VideoScalerPreset::SPLINE36;
  EXPECT_TRUE(HasSameVideoColorPolicySettings(left, right));
  EXPECT_FALSE(HasSameVideoProcessingPreferences(left, right));
  right = left;
  EXPECT_TRUE(HasSameVideoProcessingPreferences(left, right));

  auto plain = Renderer();
  auto adjusting = plain;
  adjusting.pictureAdjustments = true;
  EXPECT_FALSE(HasSameRendererColorCapabilities(plain, adjusting));
}

TEST(TestVideoColorPolicy, RendererTargetContractFlowsIntoDesiredOutput)
{
  auto renderer = Renderer();
  renderer.renderTargetMode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;

  const auto result =
      Resolve(Source(VideoSourceClassification::SDR), renderer, SdrDisplay());

  ASSERT_EQ(result.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(result.desiredOutput.renderTarget.mode, renderer.renderTargetMode);
}

TEST(TestVideoColorPolicy, Hdr10DirectToneMappedAndUnsupportedPathsAreDistinct)
{
  auto directSettings = Settings();
  directSettings.peakDetectionPreference = VideoPeakDetectionPreference::OFF;
  auto result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(),
                        directSettings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::LIBPLACEBO_DEFAULTS);
  EXPECT_EQ(result.hdrOutputPreference, HdrOutputPreference::AUTO);
  EXPECT_TRUE(result.hdrOutputRouteEnabled);
  EXPECT_FALSE(result.sdrOutputRouteRequired);
  EXPECT_EQ(result.toneMapPreference, VideoToneMapMethod::REINHARD);
  EXPECT_TRUE(result.canToneMapEvaluated);
  EXPECT_TRUE(result.canToneMap);

  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;
  result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HDR_TO_SDR);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
  EXPECT_EQ(result.processing.colorMap.toneMapMethod, VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(result.processing.colorMap.toneMapParameter, 1.0);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(result.hdrOutputPreference, HdrOutputPreference::FORCE_SDR);
  EXPECT_TRUE(result.hdrOutputRouteEnabled);
  EXPECT_TRUE(result.sdrOutputRouteRequired);
  EXPECT_EQ(result.toneMapPreference, VideoToneMapMethod::HABLE);
  EXPECT_TRUE(result.canToneMapEvaluated);
  EXPECT_TRUE(result.canToneMap);

  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  settings.toneMapParameter = 0.5F;
  settings.hdrOutputPreference = HdrOutputPreference::AUTO;
  result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), SdrDisplay(), settings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HDR_TO_SDR);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(result.hdrOutputPreference, HdrOutputPreference::AUTO);
  EXPECT_FALSE(result.hdrOutputRouteEnabled);
  EXPECT_TRUE(result.sdrOutputRouteRequired);
  EXPECT_TRUE(result.canToneMapEvaluated);
  EXPECT_TRUE(result.canToneMap);

  auto renderer = Renderer();
  renderer.pqToneMapping = false;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, SdrDisplay());
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, CompositorWitnessedSdrPrefersKodiToneMappingAndFallsBackToPq)
{
  // A compositor-managed output: PQ surfaces are accepted, but the output itself is SDR.
  auto display = HdrDisplay();
  display.compositorOutputHdrState = false;
  display.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;

  // Kodi's own HDR-to-SDR route wins whenever it is admitted.
  auto result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), display);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HDR_TO_SDR);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(result.reason, PolicyReason::NONE);
  EXPECT_TRUE(result.sdrOutputRouteRequired);
  EXPECT_TRUE(result.canToneMap);

  // Tone mapping Off: the compositor maps PQ itself instead of playback being refused.
  auto off = Settings();
  off.toneMapMethod = VideoToneMapMethod::OFF;
  off.toneMapParameter = 1.0F;
  result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), display, off);
  EXPECT_NE(result.execution, ColorExecutionDisposition::REJECT);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::NONE);
  EXPECT_EQ(result.reason, PolicyReason::COMPOSITOR_TONE_MAPPING);
  // Still reported as an SDR output, so the tone mapping control stays offered.
  EXPECT_TRUE(result.sdrOutputRouteRequired);
  EXPECT_TRUE(result.hdrOutputRouteEnabled);
  EXPECT_FALSE(result.canToneMap);

  // FORCE_SDR asks for Kodi's SDR output; it never becomes a compositor PQ hand-off.
  off.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), display, off);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);

  // A physical HDR output (no SDR witness) keeps the native PQ route with no compositor reason.
  off.hdrOutputPreference = HdrOutputPreference::AUTO;
  result = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), off);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.reason, PolicyReason::NONE);
  EXPECT_FALSE(result.sdrOutputRouteRequired);
}

TEST(TestVideoColorPolicy, CompositorHdrWitnessIsDistinctFromUnknownAndSdr)
{
  const auto source = Source(VideoSourceClassification::HDR10);
  const auto renderer = Renderer();
  const auto settings = Settings();

  auto unknown = HdrDisplay();
  auto witnessedHdr = HdrDisplay();
  witnessedHdr.compositorOutputHdrState = true;
  auto witnessedSdr = HdrDisplay();
  witnessedSdr.compositorOutputHdrState = false;

  const auto unknownPolicy = ResolveVideoColorPolicy({source}, renderer, unknown, settings);
  const auto witnessedHdrPolicy =
      ResolveVideoColorPolicy({source}, renderer, witnessedHdr, settings);
  const auto witnessedSdrPolicy =
      ResolveVideoColorPolicy({source}, renderer, witnessedSdr, settings);
  EXPECT_FALSE(unknownPolicy.sdrOutputRouteRequired);
  EXPECT_FALSE(witnessedHdrPolicy.sdrOutputRouteRequired);
  EXPECT_TRUE(witnessedSdrPolicy.sdrOutputRouteRequired);
  EXPECT_EQ(unknownPolicy.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(witnessedHdrPolicy.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(witnessedSdrPolicy.desiredOutput.encoding, OutputEncoding::SDR_BT709);
}

TEST(TestVideoColorPolicy, UnsupportedToneMapSelectionsFailClosedWithSpecificReason)
{
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  auto renderer = Renderer();
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                            VideoToneMapMethodCapability::HABLE;
  settings.toneMapMethod = VideoToneMapMethod::ACES;
  auto result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);

  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 2.25F;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED);

  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  settings.toneMapParameter = 0.45F;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
}

TEST(TestVideoColorPolicy, Hdr10ToneMapCapabilityDoesNotAuthorizeOtherHdrClasses)
{
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  auto renderer = Renderer();
  renderer.pqToneMapping = true;
  renderer.hlg = HlgProcessingCapability::NONE;

  const auto hdr10Plus = Resolve(Source(VideoSourceClassification::HDR10_PLUS), renderer,
                                 HdrDisplay(), settings);
  EXPECT_NE(hdr10Plus.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_NE(hdr10Plus.processing.toneMap, ToneMapMode::HDR_TO_SDR);

  const auto hlg = Resolve(Source(VideoSourceClassification::HLG), renderer, HdrDisplay(), settings);
  EXPECT_NE(hlg.desiredOutput.encoding, OutputEncoding::SDR_BT709);

  const auto p81 = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1), renderer,
                           HdrDisplay(), settings);
  EXPECT_NE(p81.desiredOutput.encoding, OutputEncoding::SDR_BT709);
}

TEST(TestVideoColorPolicy, ExactRendererToneMapMethodsConstrainHdr10SdrAdmission)
{
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  auto renderer = Renderer();
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                            VideoToneMapMethodCapability::HABLE;

  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  settings.toneMapParameter = 0.7F;
  auto result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(),
                        settings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);

  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);

  settings.toneMapParameter = 1.25F;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED);

  settings.toneMapMethod = VideoToneMapMethod::ACES;
  settings.toneMapParameter = 1.0F;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED);

  renderer.toneMapMethods = VideoToneMapMethodCapability::NONE;
  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, ReinhardUsesLibplaceboContractAndRejectsLegacyOne)
{
  const auto renderer = Renderer();
  EXPECT_DOUBLE_EQ(GetDefaultVideoToneMapParameter(VideoToneMapMethod::REINHARD), 0.5);
  EXPECT_DOUBLE_EQ(GetDefaultVideoToneMapParameter(VideoToneMapMethod::OFF), 1.0);
  EXPECT_DOUBLE_EQ(GetDefaultVideoToneMapParameter(VideoToneMapMethod::HABLE), 1.0);
  EXPECT_TRUE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD,
                                           VIDEO_REINHARD_CONTRAST_MIN));
  EXPECT_TRUE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD,
                                           VIDEO_REINHARD_CONTRAST_DEFAULT));
  EXPECT_TRUE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD,
                                           VIDEO_REINHARD_CONTRAST_MAX));
  EXPECT_FALSE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD, 0.0));
  EXPECT_FALSE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD, 0.0009));
  EXPECT_FALSE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD, 0.991));
  EXPECT_FALSE(IsVideoToneMapParameterValid(VideoToneMapMethod::REINHARD, 1.0));
  EXPECT_TRUE(IsVideoToneMapParameterValid(VideoToneMapMethod::HABLE, 1.0));
  EXPECT_FALSE(IsVideoToneMapParameterValid(VideoToneMapMethod::HABLE, 0.5));

  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  for (const float parameter : {0.001F, 0.5F, 0.99F})
  {
    settings.toneMapParameter = parameter;
    const auto result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(),
                                settings);
    ASSERT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
    EXPECT_DOUBLE_EQ(result.processing.colorMap.toneMapParameter, parameter);
  }

  // A raw saved per-video/global value is retained, but it cannot authorize
  // HDR-to-SDR processing until the user selects a valid contrast.
  for (const float legacyOrInvalid : {0.0009F, 0.991F, 1.0F})
  {
    settings.toneMapParameter = legacyOrInvalid;
    const auto result = Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(),
                                settings);
    EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
    EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_METHOD_UNSUPPORTED);
    EXPECT_FLOAT_EQ(result.toneMapPreferenceParameter, legacyOrInvalid);
  }
}

TEST(TestVideoColorPolicy, PeakDetectionDrivesTheHdr10ToSdrToneMap)
{
  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  settings.toneMapMethod = VideoToneMapMethod::HABLE;
  settings.toneMapParameter = 1.0F;

  settings.peakDetectionPreference = VideoPeakDetectionPreference::AUTO;
  const auto enabled =
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings);
  ASSERT_EQ(enabled.execution, ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(enabled.processing.toneMap, ToneMapMode::HDR_TO_SDR);
  ASSERT_EQ(enabled.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
  EXPECT_TRUE(enabled.peakDetectionEligible);
  EXPECT_EQ(enabled.processing.colorMap.peakDetection, VideoPeakDetectionMode::ENABLED);
  EXPECT_EQ(enabled.desiredOutput.encoding, OutputEncoding::SDR_BT709);

  settings.peakDetectionPreference = VideoPeakDetectionPreference::OFF;
  const auto disabled =
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings);
  EXPECT_TRUE(disabled.peakDetectionEligible) << "eligible, but the user turned it off";
  EXPECT_EQ(disabled.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  // A renderer that cannot measure peaks is never asked to.
  settings.peakDetectionPreference = VideoPeakDetectionPreference::ON;
  auto renderer = Renderer();
  renderer.peakDetection = false;
  const auto incapable =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_FALSE(incapable.peakDetectionEligible);
  EXPECT_EQ(incapable.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  // Dynamic metadata keeps its own authority on the SDR route too.
  const auto hdr10Plus = Resolve(Source(VideoSourceClassification::HDR10_PLUS), Renderer(),
                                 HdrDisplay(), settings);
  EXPECT_FALSE(hdr10Plus.peakDetectionEligible);
  EXPECT_EQ(hdr10Plus.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
}

TEST(TestVideoColorPolicy, PeakDetectionIsQualifiedOnlyForPlainHdr10PqProcessing)
{
  EXPECT_EQ(VideoColorPolicySettings{}.peakDetectionPreference,
            VideoPeakDetectionPreference::AUTO);

  auto settings = Settings();
  settings.peakDetectionPreference = VideoPeakDetectionPreference::OFF;
  const auto disabled = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(),
                                settings);
  EXPECT_TRUE(disabled.peakDetectionEligible);
  EXPECT_EQ(disabled.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
  EXPECT_EQ(disabled.execution, ColorExecutionDisposition::DIRECT);

  settings.peakDetectionPreference = VideoPeakDetectionPreference::AUTO;
  const auto enabled = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(),
                               settings);
  EXPECT_TRUE(enabled.peakDetectionEligible);
  EXPECT_EQ(enabled.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(enabled.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(enabled.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(enabled.processing.colorMap.mode, VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(enabled.processing.colorMap.peakDetection, VideoPeakDetectionMode::ENABLED);
  EXPECT_EQ(enabled.desiredOutput.encoding, OutputEncoding::PQ_BT2020);

  const auto hdr10Plus =
      Resolve(Source(VideoSourceClassification::HDR10_PLUS), Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(hdr10Plus.peakDetectionEligible);
  EXPECT_EQ(hdr10Plus.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(hdr10Plus.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  const auto dolbyVision = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5),
                                   Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(dolbyVision.peakDetectionEligible);
  EXPECT_EQ(dolbyVision.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(dolbyVision.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  auto hlgSettings = settings;
  hlgSettings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  const auto hlg = Resolve(Source(VideoSourceClassification::HLG), Renderer(), HdrDisplay(),
                           hlgSettings);
  EXPECT_FALSE(hlg.peakDetectionEligible);
  EXPECT_EQ(hlg.processing.toneMap, ToneMapMode::HLG_TO_SDR);
  EXPECT_EQ(hlg.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  const auto profile84 = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_4),
                                 Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(profile84.peakDetectionEligible);
  EXPECT_EQ(profile84.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(profile84.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
}

TEST(TestVideoColorPolicy, PeakDetectionOnCannotBypassSourceSafety)
{
  auto settings = Settings();
  settings.peakDetectionPreference = VideoPeakDetectionPreference::ON;

  const auto hdr10 =
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(), settings);
  EXPECT_TRUE(hdr10.peakDetectionEligible);
  EXPECT_EQ(hdr10.processing.colorMap.peakDetection, VideoPeakDetectionMode::ENABLED);

  const auto hdr10Plus =
      Resolve(Source(VideoSourceClassification::HDR10_PLUS), Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(hdr10Plus.peakDetectionEligible);
  EXPECT_EQ(hdr10Plus.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  const auto dolbyVision = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5),
                                   Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(dolbyVision.peakDetectionEligible);
  EXPECT_EQ(dolbyVision.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  const auto profile84 = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_4),
                                 Renderer(), HdrDisplay(), settings);
  EXPECT_FALSE(profile84.peakDetectionEligible);
  EXPECT_EQ(profile84.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
}

TEST(TestVideoColorPolicy, PeakDetectionRequiresItsOwnRendererCapability)
{
  auto settings = Settings();
  settings.peakDetectionPreference = VideoPeakDetectionPreference::AUTO;

  auto renderer = Renderer();
  renderer.peakDetection = false;
  const auto unavailable =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_FALSE(unavailable.peakDetectionEligible);
  EXPECT_EQ(unavailable.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(unavailable.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(unavailable.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(unavailable.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);

  renderer.peakDetection = true;
  const auto available =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);
  EXPECT_TRUE(available.peakDetectionEligible);
  EXPECT_EQ(available.processing.colorMap.peakDetection, VideoPeakDetectionMode::ENABLED);
}

TEST(TestVideoColorPolicy, VulkanHdr10ContainmentAdmitsPqProcessingWithoutPeakDetection)
{
  auto settings = Settings();
  settings.peakDetectionPreference = VideoPeakDetectionPreference::AUTO;

  auto renderer = Renderer();
  renderer.pqToneMapping = false;
  renderer.peakDetection = false;
  renderer.hdr10SignalContainment = true;
  const auto result =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, HdrDisplay(), settings);

  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(result.processing.colorMap.peakDetection, VideoPeakDetectionMode::DISABLED);
}

TEST(TestVideoColorPolicy, StaticOutputMetadataRequiresProvenUnchangedSignal)
{
  auto source = Source(VideoSourceClassification::HDR10);
  source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};

  auto directSettings = Settings();
  directSettings.peakDetectionPreference = VideoPeakDetectionPreference::OFF;
  auto result = Resolve(source, Renderer(), HdrDisplay(), directSettings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(result.desiredOutput.outputSignal.decision,
            OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE);
  EXPECT_EQ(result.desiredOutput.outputSignal.equivalence,
            OutputMetadataEquivalence::PROVEN_SOURCE);
  EXPECT_TRUE(HasSameStaticHdrMetadata(result.desiredOutput.outputSignal.staticMetadata,
                                       source.staticMetadata));

  auto settings = Settings();
  settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  result = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
  EXPECT_FALSE(result.desiredOutput.outputSignal.staticMetadata.contentLight);

  result.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::DERIVE;
  EXPECT_NE(ValidateColorPolicyTransport(source, result), ColorPolicyTransportStatus::VALID_QUALIFIED);
}

TEST(TestVideoColorPolicy, CompatibleBaseMetadataIsConservativeAndCurrentPictureScoped)
{
  auto hdr10Plus = Source(VideoSourceClassification::HDR10_PLUS);
  hdr10Plus.staticMetadata.contentLight = VideoContentLightMetadata{1200, 500};

  auto result = Resolve(hdr10Plus);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);

  auto renderer = Renderer();
  renderer.hdr10Plus = Hdr10PlusCapability::RETAIN_ONLY;
  result = Resolve(hdr10Plus, renderer);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.desiredOutput.outputSignal.decision,
            OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE);
  EXPECT_EQ(result.desiredOutput.outputSignal.equivalence,
            OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE);

  auto followingHdr10 = Source(VideoSourceClassification::HDR10);
  const auto following = Resolve(followingHdr10);
  EXPECT_EQ(following.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
  EXPECT_FALSE(following.desiredOutput.outputSignal.staticMetadata.contentLight);

  auto profile81 = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  profile81.staticMetadata.contentLight = VideoContentLightMetadata{900, 300};
  auto settings = Settings();
  settings.p81ReshapePreference = DolbyVisionReshapePreference::SKIP;
  result = Resolve(profile81, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
}

TEST(TestVideoColorPolicy, ProcessedNativeAndNonHdrSourcesOmitStaticOutputMetadata)
{
  for (const auto classification :
       {VideoSourceClassification::DOLBY_VISION_PROFILE_5,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
        VideoSourceClassification::HLG, VideoSourceClassification::SDR,
        VideoSourceClassification::UNKNOWN, VideoSourceClassification::CONTRADICTORY})
  {
    auto source = Source(classification);
    source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
    if (classification == VideoSourceClassification::SDR ||
        classification == VideoSourceClassification::UNKNOWN ||
        classification == VideoSourceClassification::CONTRADICTORY)
      source.staticMetadata = {};
    const auto result = Resolve(source);
    EXPECT_EQ(result.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
    EXPECT_FALSE(result.desiredOutput.outputSignal.staticMetadata.masteringDisplay);
    EXPECT_FALSE(result.desiredOutput.outputSignal.staticMetadata.contentLight);
  }

  auto source = Source(VideoSourceClassification::HDR10_PLUS);
  source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  auto renderer = Renderer();
  renderer.hdr10Plus = Hdr10PlusCapability::NATIVE_OUTPUT;
  renderer.nativePlatformPresentation = true;
  auto display = HdrDisplay();
  display.hdr10Plus = true;
  const auto native = Resolve(source, renderer, display);
  EXPECT_EQ(native.processing.dynamicMetadata, DynamicMetadataMode::NATIVE_OUTPUT);
  EXPECT_EQ(native.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);
}

TEST(TestVideoColorPolicy, QualifiedPqOutputsOwnDisplayLuminanceContract)
{
  auto display = HdrDisplay();
  display.minimumLuminanceNits = 0.001F;

  for (const auto classification :
       {VideoSourceClassification::HDR10, VideoSourceClassification::DOLBY_VISION_PROFILE_5})
  {
    const auto result = Resolve(Source(classification), Renderer(), display);
    EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
    EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
    EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);
    EXPECT_EQ(result.desiredOutput.renderTarget.luminanceSource,
              HdrOutputLuminanceSource::ACTIVE_DISPLAY);
    ASSERT_TRUE(result.desiredOutput.renderTarget.minimumLuminanceNits);
    EXPECT_FLOAT_EQ(*result.desiredOutput.renderTarget.minimumLuminanceNits, 0.001F);
    ASSERT_TRUE(result.desiredOutput.renderTarget.peakLuminanceNits);
    EXPECT_FLOAT_EQ(*result.desiredOutput.renderTarget.peakLuminanceNits, 1000.0F);
  }
}

TEST(TestVideoColorPolicy, MissingPqTargetLuminanceIsExplicitlyUnsupported)
{
  auto display = HdrDisplay();
  display.peakLuminanceNits.reset();
  display.luminanceSource = HdrOutputLuminanceSource::NONE;
  auto settings = Settings();
  settings.toneMapMethod = VideoToneMapMethod::OFF;

  const auto result =
      Resolve(Source(VideoSourceClassification::HDR10), Renderer(), display, settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::HDR_TARGET_LUMINANCE_UNAVAILABLE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::INVALID);
}

TEST(TestVideoColorPolicy, SdrOutputNeverInheritsHdrDisplayLuminance)
{
  const auto result = Resolve(Source(VideoSourceClassification::SDR));
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::SDR);
  EXPECT_FALSE(result.desiredOutput.renderTarget.minimumLuminanceNits);
  EXPECT_FALSE(result.desiredOutput.renderTarget.peakLuminanceNits);
  EXPECT_EQ(result.desiredOutput.renderTarget.luminanceSource, HdrOutputLuminanceSource::NONE);
}

TEST(TestVideoColorPolicy, Hdr10PlusProcessingNativeAndStaticFallbackAreExplicit)
{
  auto source = Source(VideoSourceClassification::HDR10_PLUS);
  auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::STATIC_HDR10);
  EXPECT_TRUE(HasFallbackTrigger(result.processing.fallback.allowedTriggers,
                                 VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE));
  EXPECT_TRUE(HasFallbackTrigger(result.processing.fallback.allowedTriggers,
                                 VideoColorFallbackTrigger::RENDER_FAILURE));

  auto renderer = Renderer();
  renderer.hdr10Plus = Hdr10PlusCapability::NATIVE_OUTPUT;
  renderer.nativePlatformPresentation = true;
  auto display = HdrDisplay();
  display.hdr10Plus = true;
  result = Resolve(source, renderer, display);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::NATIVE_OUTPUT);

  renderer.hdr10Plus = Hdr10PlusCapability::RETAIN_ONLY;
  renderer.nativePlatformPresentation = false;
  result = Resolve(source, renderer, HdrDisplay());
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::RETAIN_ONLY);
  EXPECT_NE(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_NE(result.processing.dynamicMetadata, DynamicMetadataMode::NATIVE_OUTPUT);
}

TEST(TestVideoColorPolicy, HlgRequiresAProvenNativeOrConversionPath)
{
  auto source = Source(VideoSourceClassification::HLG);
  auto display = HdrDisplay();
  display.hlg = HlgOutputCapability::NATIVE_END_TO_END;
  auto result = Resolve(source, Renderer(), display);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::HLG_BT2020);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);

  result = Resolve(source);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HLG_TO_PQ);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);

  auto noToneMap = Settings();
  noToneMap.toneMapMethod = VideoToneMapMethod::OFF;
  result = Resolve(source, Renderer(), SdrDisplay(), noToneMap);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HLG_TO_SDR);

  auto renderer = Renderer();
  renderer.hlg = HlgProcessingCapability::NONE;
  result = Resolve(source, renderer);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, HlgToSdrRunsBt2390WhateverTheHdr10ToneMapSetting)
{
  const auto source = Source(VideoSourceClassification::HLG);
  auto renderer = Renderer();
  renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                            VideoToneMapMethodCapability::BT2390;
  for (const auto method : {VideoToneMapMethod::OFF, VideoToneMapMethod::REINHARD,
                            VideoToneMapMethod::ACES, VideoToneMapMethod::HABLE})
  {
    auto settings = Settings();
    settings.toneMapMethod = method;
    settings.toneMapParameter = static_cast<float>(GetDefaultVideoToneMapParameter(method));
    const auto result = Resolve(source, renderer, SdrDisplay(), settings);
    EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
    EXPECT_EQ(result.processing.toneMap, ToneMapMode::HLG_TO_SDR);
    EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
    EXPECT_EQ(result.processing.colorMap.toneMapMethod, VideoToneMapMethod::BT2390);
    EXPECT_DOUBLE_EQ(result.processing.colorMap.toneMapParameter, 1.0);
    EXPECT_TRUE(IsVideoColorProcessingStateValid(result.processing));
  }

  // HDR10 still follows the setting.
  auto settings = Settings();
  settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  const auto hdr10 =
      Resolve(Source(VideoSourceClassification::HDR10), renderer, SdrDisplay(), settings);
  EXPECT_EQ(hdr10.processing.colorMap.toneMapMethod, VideoToneMapMethod::REINHARD);
}

TEST(TestVideoColorPolicy, Profile5RequiresUsableRpuAndDoesNotInheritHdr10SdrToneMapping)
{
  constexpr uint64_t kRendererExecutionGeneration{5};
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_TRUE(IsVideoColorProcessingStateValid(result.processing));
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);
  EXPECT_EQ(result.processing.fallback.allowedTriggers, VideoColorFallbackTrigger::NONE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_NE(result.desiredOutput.encoding, OutputEncoding::NATIVE_DOLBY_VISION);

  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {1, 4};
  request.source = source;
  request.processing = result.processing;
  request.desiredOutput = result.desiredOutput;
  request.disposition = result.disposition;
  request.execution = result.execution;
  request.safeFallbackExecution = result.safeFallbackExecution;
  request.reason = result.reason;
  request.rendererGeneration = result.rendererGeneration;
  request.rendererExecutionGeneration = kRendererExecutionGeneration;
  request.displayGeneration = result.displayGeneration;
  request.settingsGeneration = result.settingsGeneration;
  request.importedLayout = {
      2, 2, {{{1, 0, 0}, {2, 1, 1}, {}}}, {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};
  EXPECT_TRUE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));

  request.processing = {};
  EXPECT_EQ(GetVideoColorProcessingInvalidReason(request.processing),
            VideoColorProcessingInvalidReason::PROCESSING_PATH_UNSPECIFIED);
  EXPECT_FALSE(ValidateVideoColorRenderRequest(request, request.handle, request.identity));

  for (const auto [status, reason] :
       {std::pair{DynamicMetadataStatus::ABSENT, PolicyReason::DV_RPU_ABSENT},
        std::pair{DynamicMetadataStatus::UNVALIDATED, PolicyReason::DV_RPU_UNVALIDATED},
        std::pair{DynamicMetadataStatus::MALFORMED, PolicyReason::DV_RPU_MALFORMED},
        std::pair{DynamicMetadataStatus::UNSUPPORTED, PolicyReason::DV_RPU_UNSUPPORTED}})
  {
    source.dynamicMetadata.dolbyVisionRpu = Metadata(status);
    source.dolbyVisionReshape = {};
    if (status != DynamicMetadataStatus::ABSENT)
      source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
    result = Resolve(source);
    EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
    EXPECT_EQ(result.reason, reason);
    EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);
  }

  source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  auto renderer = Renderer();
  renderer.dolbyVision = DolbyVisionProcessingCapability::NONE;
  result = Resolve(source, renderer);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);

  auto noP5ToneMap = Settings();
  noP5ToneMap.toneMapMethod = VideoToneMapMethod::OFF;
  result = Resolve(source, Renderer(), SdrDisplay(), noP5ToneMap);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);

  result = Resolve(source, Renderer(), SdrDisplay(), Settings());
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);
}

TEST(TestVideoColorPolicy, Profile5QualifiedReshapeDoesNotRequireContainerColourTriplet)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  source.encoding = {AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED, AVCOL_SPC_UNSPECIFIED,
                     VideoColorRange::UNKNOWN, AVCHROMA_LOC_UNSPECIFIED};
  ASSERT_TRUE(source.IsStructurallyValid());

  const auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
}

TEST(TestVideoColorPolicy, Profile5NativePathIsExplicit)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  source.layout = Layout(VideoSourceLayoutKind::PLATFORM_OPAQUE);
  auto renderer = Renderer();
  renderer.sourceImport = SourceImportCapability::OPAQUE_NATIVE_ONLY;
  renderer.dolbyVision = DolbyVisionProcessingCapability::NATIVE_PLATFORM;
  renderer.nativePlatformPresentation = true;
  auto display = HdrDisplay();
  display.nativeDolbyVision = true;
  const auto result = Resolve(source, renderer, display);
  EXPECT_EQ(result.processing.path, ProcessingPath::NATIVE_PLATFORM);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::NATIVE_DOLBY_VISION);
}

TEST(TestVideoColorPolicy, Profile10UsesParsedDolbyVisionWithoutEnhancement)
{
  const auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_10);
  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_TRUE(source.dolbyVision);
  EXPECT_FALSE(source.dolbyVision->enhancementLayerPresent);

  const auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
}

TEST(TestVideoColorPolicy, Profile10UsesExactCompatibleBaseFallbacks)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_10);
  source.dynamicMetadata.dolbyVisionRpu = {};
  source.dolbyVisionReshape = {};
  source.dolbyVisionLuminance = {};
  ASSERT_TRUE(source.IsStructurallyValid());

  auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);

  source.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  source.dolbyVision->compatibilityId = 4;
  source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE;
  auto hlgDisplay = HdrDisplay();
  hlgDisplay.hlg = HlgOutputCapability::NATIVE_END_TO_END;
  result = Resolve(source, Renderer(), hlgDisplay);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::HLG_BT2020);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);

  source.dolbyVision->compatibilityId = 9;
  source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::UNPROVEN;
  const auto rejected = Resolve(source, Renderer(), hlgDisplay);
  EXPECT_EQ(rejected.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(rejected.execution, ColorExecutionDisposition::REJECT);
}

TEST(TestVideoColorPolicy, DolbyVisionNlqRequiresExactExecutorCapability)
{
  const auto noNlqSource = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  ASSERT_FALSE(noNlqSource.dolbyVisionReshape.hasNlq);
  EXPECT_EQ(Resolve(noNlqSource).processing.dolbyVisionReshape,
            DolbyVisionReshapeMode::REQUIRED);

  const auto nlqSource = WithNlq(noNlqSource);
  ASSERT_TRUE(nlqSource.IsStructurallyValid());
  ASSERT_TRUE(nlqSource.dolbyVisionReshape.IsComplete());
  ASSERT_TRUE(nlqSource.dolbyVisionReshape.hasNlq);

  auto result = Resolve(nlqSource);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);
  EXPECT_TRUE(nlqSource.dolbyVisionReshape.hasNlq);
  EXPECT_EQ(nlqSource.dolbyVisionReshape.nlqPivots, (std::array<uint16_t, 2>{64, 940}));
  EXPECT_EQ(nlqSource.dolbyVisionReshape.nlq[1].linearDeadzoneThreshold, 6U);

  auto nlqCapableRenderer = Renderer();
  nlqCapableRenderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  result = Resolve(nlqSource, nlqCapableRenderer);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);

  auto nativeSource = nlqSource;
  nativeSource.layout = Layout(VideoSourceLayoutKind::PLATFORM_OPAQUE);
  auto nativeRenderer = Renderer();
  nativeRenderer.sourceImport = SourceImportCapability::OPAQUE_NATIVE_ONLY;
  nativeRenderer.dolbyVision = DolbyVisionProcessingCapability::NATIVE_PLATFORM;
  nativeRenderer.nativePlatformPresentation = true;
  auto nativeDisplay = HdrDisplay();
  nativeDisplay.nativeDolbyVision = true;
  result = Resolve(nativeSource, nativeRenderer, nativeDisplay);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.processing.path, ProcessingPath::NATIVE_PLATFORM);
}

TEST(TestVideoColorPolicy, Profile7NeverMergesResidualAndNeedsProvenBase)
{
  auto source = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
  source.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  EXPECT_EQ(Resolve(source).reason, PolicyReason::DV_RESIDUAL_REQUIRED);

  source = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
  source.dolbyVision->enhancementLayerPresent = true;

  auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::NONE);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);

  source.encoding.transfer = AVCOL_TRC_UNSPECIFIED;
  source.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  EXPECT_EQ(Resolve(source).reason, PolicyReason::DV_RESIDUAL_REQUIRED);
}

TEST(TestVideoColorPolicy, Profile7ResidualUsesQualifiedFelOnlyWhenRendererAdvertisesIt)
{
  auto source = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
  source.dolbyVision->enhancementLayerPresent = true;
  ASSERT_TRUE(source.IsStructurallyValid());

  auto renderer = Renderer();
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  const auto qualified = Resolve(source, renderer);
  EXPECT_EQ(qualified.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(qualified.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(qualified.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(qualified.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(qualified.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(qualified.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(qualified.desiredOutput.encoding, OutputEncoding::PQ_BT2020);

  renderer.dolbyVision = DolbyVisionProcessingCapability::RESHAPE_ONLY;
  const auto fallback = Resolve(source, renderer);
  EXPECT_EQ(fallback.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(fallback.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(fallback.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);
  EXPECT_EQ(fallback.processing.dynamicMetadata, DynamicMetadataMode::NONE);
}

TEST(TestVideoColorPolicy, Profile7UndecodableEnhancementLayerFallsBackToBaseLayer)
{
  auto source = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
  source.dolbyVision->enhancementLayerPresent = true;
  ASSERT_TRUE(source.IsStructurallyValid());
  auto renderer = Renderer();
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;

  // The source still declares its residual; only the decoder fact differs.
  const auto result = ResolveVideoColorPolicy({source, SourceScanMode::PROGRESSIVE, false},
                                              renderer, HdrDisplay(), Settings());
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);

  // Without a proven base layer there is nothing safe to present.
  source.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  const auto rejected = ResolveVideoColorPolicy({source, SourceScanMode::PROGRESSIVE, false},
                                                renderer, HdrDisplay(), Settings());
  EXPECT_EQ(rejected.reason, PolicyReason::DV_RESIDUAL_REQUIRED);
}

TEST(TestVideoColorPolicy, Profile7MelUsesQualifiedSingleLayerReshape)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7);
  source.dolbyVision->enhancementLayerPresent = true;
  source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::NONE;
  source.dolbyVisionReshape.residualDisabled = true;
  ASSERT_TRUE(source.IsStructurallyValid());

  const auto result = Resolve(source);

  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);

  auto neutralNlq = source;
  neutralNlq.dolbyVisionReshape.residualDisabled = false;
  neutralNlq.dolbyVisionReshape.hasNlq = true;
  neutralNlq.dolbyVisionReshape.coefficientLog2Denominator = 23;
  neutralNlq.dolbyVisionReshape.horizontalPartitions = 1;
  neutralNlq.dolbyVisionReshape.verticalPartitions = 1;
  neutralNlq.dolbyVisionReshape.nlqPivots = {64, 940};
  for (auto& component : neutralNlq.dolbyVisionReshape.nlq)
    component = {0, UINT64_C(1) << 23, 0, 0};

  ASSERT_TRUE(neutralNlq.IsStructurallyValid());
  EXPECT_FALSE(RequiresDolbyVisionResidualReconstruction(neutralNlq.dolbyVisionReshape));

  const auto neutralResult = Resolve(neutralNlq);
  EXPECT_EQ(neutralResult.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(neutralResult.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(neutralResult.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(neutralResult.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(neutralResult.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
}

TEST(TestVideoColorPolicy, Profile81RecordsApplyAndSkip)
{
  const auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  auto result = Resolve(source);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_APPLY);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::COMPATIBLE_DV_BASE);

  auto settings = Settings();
  settings.p81ReshapePreference = DolbyVisionReshapePreference::APPLY;
  result = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_APPLY);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::DISPLAY_PEAK_ADAPTATION);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);

  settings.p81ReshapePreference = DolbyVisionReshapePreference::SKIP;
  result = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.processing.colorMap.mode, VideoColorMapMode::LIBPLACEBO_DEFAULTS);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);
  EXPECT_EQ(ValidateColorPolicyTransport(source, result),
            ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  auto renderer = Renderer();
  renderer.dolbyVision = DolbyVisionProcessingCapability::NONE;
  result = Resolve(source, renderer);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(ValidateColorPolicyTransport(source, result),
            ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  settings = Settings();
  settings.p81ReshapePreference = DolbyVisionReshapePreference::APPLY;
  result = Resolve(source, renderer, HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);

  for (const auto status : {DynamicMetadataStatus::ABSENT, DynamicMetadataStatus::MALFORMED})
  {
    auto missingSource = source;
    missingSource.dynamicMetadata.dolbyVisionRpu = Metadata(status);
    missingSource.dolbyVisionReshape = {};
    if (status != DynamicMetadataStatus::ABSENT)
      missingSource.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
    result = Resolve(missingSource);
    EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
    EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);

    result = Resolve(missingSource, Renderer(), HdrDisplay(), settings);
    EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  }
}

TEST(TestVideoColorPolicy, P81RouteOverrideParserAndInvalidValueFailClosed)
{
  EXPECT_EQ(ParseP81RouteOverride("auto"), DolbyVisionReshapePreference::AUTO);
  EXPECT_EQ(ParseP81RouteOverride("base"), DolbyVisionReshapePreference::SKIP);
  EXPECT_EQ(ParseP81RouteOverride("rpu"), DolbyVisionReshapePreference::APPLY);
  EXPECT_EQ(ParseP81RouteOverride("BASE"), DolbyVisionReshapePreference::INVALID);
  EXPECT_EQ(ParseP81RouteOverride("unknown"), DolbyVisionReshapePreference::INVALID);

  const auto p81 = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  auto settings = Settings();
  settings.p81ReshapePreference = ParseP81RouteOverride("unknown");
  const auto rejected = Resolve(p81, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(rejected.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(rejected.reason, PolicyReason::INVALID_DV81_ROUTE_OVERRIDE);

  const auto hdr10 = Resolve(Source(VideoSourceClassification::HDR10), Renderer(), HdrDisplay(),
                             settings);
  EXPECT_EQ(hdr10.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(hdr10.reason, PolicyReason::NONE);
}

TEST(TestVideoColorPolicy, P81BaseOverrideRequiresProvenBaseAndSelectsDirectPq)
{
  auto settings = Settings();
  settings.p81ReshapePreference = ParseP81RouteOverride("base");
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);

  const auto result = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::NONE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);
  EXPECT_EQ(ValidateColorPolicyTransport(source, result),
            ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  source.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  const auto unproven = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(unproven.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(unproven.reason, PolicyReason::DV_BASE_LAYER_NOT_PROVEN);
}

TEST(TestVideoColorPolicy, P81RpuOverrideRequiresRpuAndNeverSelectsDirectFallback)
{
  auto settings = Settings();
  settings.p81ReshapePreference = ParseP81RouteOverride("rpu");
  const auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);

  const auto result = Resolve(source, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_APPLY);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.processing.fallback.mode, VideoColorFallbackMode::NONE);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::NONE);

  auto missingRpu = source;
  missingRpu.dynamicMetadata.dolbyVisionRpu = Metadata(DynamicMetadataStatus::ABSENT);
  missingRpu.dolbyVisionReshape = {};
  const auto rejected = Resolve(missingRpu, Renderer(), HdrDisplay(), settings);
  EXPECT_EQ(rejected.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(rejected.processing.path, ProcessingPath::NONE);
  EXPECT_EQ(rejected.reason, PolicyReason::DV_RPU_ABSENT);

  auto incapableRenderer = Renderer();
  incapableRenderer.dolbyVision = DolbyVisionProcessingCapability::NONE;
  const auto incapable = Resolve(source, incapableRenderer, HdrDisplay(), settings);
  EXPECT_EQ(incapable.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(incapable.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);

  auto nativeRenderer = Renderer();
  nativeRenderer.dolbyVision = DolbyVisionProcessingCapability::NATIVE_PLATFORM;
  nativeRenderer.nativePlatformPresentation = true;
  auto nativeDisplay = HdrDisplay();
  nativeDisplay.nativeDolbyVision = true;
  const auto noNativeFallback = Resolve(source, nativeRenderer, nativeDisplay, settings);
  EXPECT_EQ(noNativeFallback.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(noNativeFallback.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, P81AutoOverridePreservesDefaultPolicy)
{
  const auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  auto explicitAuto = Settings();
  explicitAuto.p81ReshapePreference = ParseP81RouteOverride("auto");

  const auto defaultResult = Resolve(source);
  const auto autoResult = Resolve(source, Renderer(), HdrDisplay(), explicitAuto);
  EXPECT_EQ(autoResult.disposition, defaultResult.disposition);
  EXPECT_EQ(autoResult.execution, defaultResult.execution);
  EXPECT_EQ(autoResult.processing.path, defaultResult.processing.path);
  EXPECT_EQ(autoResult.processing.dolbyVisionReshape,
            defaultResult.processing.dolbyVisionReshape);
  EXPECT_EQ(autoResult.desiredOutput.encoding, defaultResult.desiredOutput.encoding);
  EXPECT_EQ(autoResult.reason, defaultResult.reason);
}

TEST(TestVideoColorPolicy, DolbyVisionNlqUsesOnlyExistingCompatibleBaseFallbacks)
{
  auto p81 = WithNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1));
  ASSERT_TRUE(p81.IsStructurallyValid());
  auto result = Resolve(p81);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.reason, PolicyReason::DV_OPTIONAL_RESHAPE_SKIPPED);

  auto applySettings = Settings();
  applySettings.p81ReshapePreference = DolbyVisionReshapePreference::APPLY;
  result = Resolve(p81, Renderer(), HdrDisplay(), applySettings);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::MANDATORY_DV_RESHAPE_UNAVAILABLE);

  p81.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  result = Resolve(p81);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

  const auto p84 = WithNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_4));
  ASSERT_TRUE(p84.IsStructurallyValid());
  result = Resolve(p84);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);

  auto unsupported = WithNlq(Source(VideoSourceClassification::DOLBY_VISION_UNSUPPORTED));
  unsupported.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  unsupported.dynamicMetadata.dolbyVisionRpu = {};
  ASSERT_TRUE(unsupported.IsStructurallyValid());
  result = Resolve(unsupported);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);

  auto residual = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
  residual.dolbyVision->baseLayerCompatibility = DolbyVisionBaseLayerCompatibility::UNPROVEN;
  ASSERT_TRUE(residual.dolbyVisionReshape.hasNlq);
  EXPECT_EQ(Resolve(residual).reason, PolicyReason::DV_RESIDUAL_REQUIRED);
}

TEST(TestVideoColorPolicy, Profile84PrefersReshapeAndUsesProvenHlgBaseFallback)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_4);

  auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(result.reason, PolicyReason::NONE);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::NONE);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);

  auto fallbackSource = source;
  fallbackSource.dynamicMetadata.dolbyVisionRpu = {};
  fallbackSource.dolbyVisionReshape = {};
  ASSERT_TRUE(fallbackSource.IsStructurallyValid());

  auto display = HdrDisplay();
  display.hlg = HlgOutputCapability::NATIVE_END_TO_END;

  result = Resolve(fallbackSource, Renderer(), display);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::DIRECT_PRESENTATION);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);
  EXPECT_EQ(result.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::NONE);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::RETAIN_ONLY);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::HLG_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_HLG);

  auto unprovenSource = fallbackSource;
  unprovenSource.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::UNPROVEN;
  result = Resolve(unprovenSource, Renderer(), display);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

  result = Resolve(fallbackSource);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::QUALIFIED_PROCESSING);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HLG_TO_PQ);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::RETAIN_ONLY);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);

  result = Resolve(fallbackSource, Renderer(), SdrDisplay(), Settings());
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::QUALIFIED_PROCESSING);
  EXPECT_EQ(result.reason, PolicyReason::DV_BASE_LAYER_FALLBACK);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(result.processing.toneMap, ToneMapMode::HLG_TO_SDR);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::RETAIN_ONLY);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::SDR);

  auto renderer = Renderer();
  renderer.hlg = HlgProcessingCapability::NONE;
  result = Resolve(fallbackSource, renderer);
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::HLG_NATIVE_OUTPUT_UNAVAILABLE);

  renderer = Renderer();
  renderer.hlg = HlgProcessingCapability::CONVERT_TO_PQ;
  result = Resolve(fallbackSource, renderer, SdrDisplay(), Settings());
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);
}

TEST(TestVideoColorPolicy, Profile81SdrDoesNotInheritHdr10ToneMapping)
{
  const auto result = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1),
                              Renderer(), SdrDisplay(), Settings());
  EXPECT_EQ(result.disposition, PolicyDisposition::UNSUPPORTED);
  EXPECT_EQ(result.reason, PolicyReason::TONE_MAPPING_UNAVAILABLE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::INVALID);
}

TEST(TestVideoColorPolicy, UnsupportedDolbyVisionUsesOwnedParsedMappingWithoutRawRpu)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_UNSUPPORTED);
  source.dolbyVision->profile = 10;
  source.dolbyVision->compatibilityId = 1;
  source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;
  source.dynamicMetadata.dolbyVisionRpu = {};

  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_FALSE(source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());
  ASSERT_TRUE(source.dolbyVisionReshape.IsComplete());
  ASSERT_TRUE(source.dolbyVisionLuminance.present);

  const auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SUPPORTED);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(result.safeFallbackExecution, SafeFallbackExecution::NONE);
  EXPECT_EQ(result.reason, PolicyReason::NONE);
  EXPECT_EQ(result.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(result.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  EXPECT_EQ(result.desiredOutput.mode, VideoOutputMode::HDR_PQ);
}

TEST(TestVideoColorPolicy, UnsupportedDolbyVisionNeedsExplicitCompatibleBaseWithoutMapping)
{
  auto source = Source(VideoSourceClassification::DOLBY_VISION_UNSUPPORTED);
  source.dynamicMetadata.dolbyVisionRpu = {};
  source.dolbyVisionReshape = {};
  source.dolbyVisionLuminance = {};

  ASSERT_TRUE(source.IsStructurallyValid());
  EXPECT_EQ(Resolve(source).reason, PolicyReason::DV_BASE_LAYER_NOT_PROVEN);

  source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE;

  const auto result = Resolve(source);
  EXPECT_EQ(result.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.execution, ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::NONE);
  EXPECT_EQ(result.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
}

TEST(TestVideoColorPolicy, OpaqueSourcesRequireExplicitNativePresentation)
{
  auto source = Source(VideoSourceClassification::SDR);
  source.layout = Layout(VideoSourceLayoutKind::PLATFORM_OPAQUE);
  EXPECT_EQ(Resolve(source).reason, PolicyReason::NATIVE_PLATFORM_REQUIRED);

  auto renderer = Renderer();
  renderer.sourceImport = SourceImportCapability::OPAQUE_NATIVE_ONLY;
  renderer.nativePlatformPresentation = true;
  const auto result = Resolve(source, renderer);
  EXPECT_EQ(result.processing.path, ProcessingPath::NATIVE_PLATFORM);
}

TEST(TestVideoColorPolicy, InterlacedRejectsProgressiveOnlyProcessing)
{
  auto renderer = Renderer();
  auto result = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5), renderer,
                        HdrDisplay(), Settings(), SourceScanMode::INTERLACED);
  EXPECT_EQ(result.reason, PolicyReason::INTERLACED_PROCESSING_UNAVAILABLE);

  renderer.sourceImport = SourceImportCapability::FIELD_AWARE_IMPORTABLE;
  result = Resolve(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5), renderer,
                   HdrDisplay(), Settings(), SourceScanMode::INTERLACED);
  EXPECT_EQ(result.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
}

TEST(TestVideoColorPolicy, CapabilityAdapterDoesNotInferNativeHlg)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  capabilities.SetHLG();
  capabilities.SetHDR10Plus();
  capabilities.SetDolbyVision();

  auto snapshot = MakeDisplayColorCapabilities(AvailableQuery(capabilities), 42, true);
  EXPECT_TRUE(snapshot.pqBt2020);
  EXPECT_EQ(snapshot.hlg, HlgOutputCapability::NONE);
  EXPECT_TRUE(snapshot.hdr10Plus);
  EXPECT_TRUE(snapshot.nativeDolbyVision);

  snapshot =
      MakeDisplayColorCapabilities(AvailableQuery(capabilities), 43, true,
                                   HlgOutputCapability::NATIVE_END_TO_END,
                                   750.0F, 0.005F, HdrOutputLuminanceSource::ACTIVE_DISPLAY);
  EXPECT_EQ(snapshot.hlg, HlgOutputCapability::NATIVE_END_TO_END);
  EXPECT_EQ(snapshot.generation, 43U);
  ASSERT_TRUE(snapshot.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*snapshot.peakLuminanceNits, 750.0F);
  ASSERT_TRUE(snapshot.minimumLuminanceNits);
  EXPECT_FLOAT_EQ(*snapshot.minimumLuminanceNits, 0.005F);
  EXPECT_EQ(snapshot.luminanceSource, HdrOutputLuminanceSource::ACTIVE_DISPLAY);
}

TEST(TestVideoColorPolicy, GenerationChangesAreReflectedWithoutChangingPolicy)
{
  const auto source = Source(VideoSourceClassification::HDR10);
  auto renderer = Renderer();
  auto display = HdrDisplay();
  auto settings = Settings();
  const auto baseline = Resolve(source, renderer, display, settings);

  ++renderer.generation;
  ++display.generation;
  ++settings.generation;
  const auto changed = Resolve(source, renderer, display, settings);
  EXPECT_EQ(changed.disposition, baseline.disposition);
  EXPECT_EQ(changed.desiredOutput.encoding, baseline.desiredOutput.encoding);
  EXPECT_EQ(changed.rendererGeneration, baseline.rendererGeneration + 1);
  EXPECT_EQ(changed.displayGeneration, baseline.displayGeneration + 1);
  EXPECT_EQ(changed.settingsGeneration, baseline.settingsGeneration + 1);
}

TEST(TestVideoColorSemanticCandidate, DirectAndProcessedHdrKeepSemanticOwnersSeparate)
{
  auto source = Source(VideoSourceClassification::HDR10);
  source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  auto directSettings = Settings();
  directSettings.peakDetectionPreference = VideoPeakDetectionPreference::OFF;
  auto snapshots =
      VideoColorPolicySnapshots{Renderer(), HdrDisplay(), directSettings};
  auto policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
  auto candidate = BuildVideoColorSemanticCandidate({1, 2, 3}, {1, 4}, source, snapshots, policy, 3);
  ASSERT_EQ(candidate.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);
  EXPECT_EQ(candidate.source.classification, VideoSourceClassification::HDR10);
  ASSERT_TRUE(candidate.source.staticMetadata.contentLight);
  EXPECT_EQ(candidate.source.staticMetadata.contentLight->maxCll, 1000U);
  EXPECT_EQ(candidate.policy.execution, ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.decision,
            OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE);
  EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.equivalence,
            OutputMetadataEquivalence::PROVEN_SOURCE);

  snapshots.settings.hdrOutputPreference = HdrOutputPreference::FORCE_SDR;
  policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
  candidate = BuildVideoColorSemanticCandidate({1, 3, 3}, {1, 5}, source, snapshots, policy, 3);
  ASSERT_EQ(candidate.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);
  EXPECT_TRUE(candidate.source.staticMetadata.contentLight);
  EXPECT_EQ(candidate.policy.processing.toneMap, ToneMapMode::HDR_TO_SDR);
  EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.decision,
            OutputStaticMetadataDecision::OMIT);
  EXPECT_FALSE(candidate.policy.desiredOutput.outputSignal.staticMetadata.contentLight);
}

TEST(TestVideoColorSemanticCandidate, DynamicAndDolbyVisionFactsRemainSourceSide)
{
  auto snapshots = VideoColorPolicySnapshots{Renderer(), HdrDisplay(), Settings()};
  auto source = Source(VideoSourceClassification::HDR10_PLUS);
  auto policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
  auto candidate = BuildVideoColorSemanticCandidate({1, 2, 3}, {1, 4}, source, snapshots, policy, 3);
  ASSERT_EQ(candidate.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);
  EXPECT_EQ(candidate.source.hdr10Plus, DynamicMetadataStatus::VALID);
  EXPECT_EQ(candidate.policy.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.decision, OutputStaticMetadataDecision::OMIT);

  source = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
  policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
  candidate = BuildVideoColorSemanticCandidate({1, 3, 3}, {1, 5}, source, snapshots, policy, 3);
  ASSERT_TRUE(candidate.source.dolbyVisionProfile);
  EXPECT_EQ(*candidate.source.dolbyVisionProfile, 5U);
  EXPECT_EQ(candidate.source.dolbyVisionReshape, DolbyVisionReshapeStatus::COMPLETE);
  EXPECT_EQ(candidate.policy.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_NE(candidate.policy.desiredOutput.mode, VideoOutputMode::NATIVE_DOLBY_VISION);
}

TEST(TestVideoColorSemanticCandidate, SdrAndUnknownDoNotFabricateHdrSignal)
{
  auto snapshots = VideoColorPolicySnapshots{Renderer(), HdrDisplay(), Settings()};
  for (const auto classification :
       {VideoSourceClassification::SDR, VideoSourceClassification::UNKNOWN})
  {
    const auto source = Source(classification);
    const auto policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
    const auto candidate =
        BuildVideoColorSemanticCandidate({1, 2, 3}, {1, 4}, source, snapshots, policy, 3);
    ASSERT_EQ(candidate.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);
    EXPECT_FALSE(candidate.source.staticMetadata.masteringDisplay);
    EXPECT_FALSE(candidate.source.staticMetadata.contentLight);
    EXPECT_EQ(candidate.policy.desiredOutput.outputSignal.decision,
              OutputStaticMetadataDecision::OMIT);
    EXPECT_FALSE(candidate.policy.desiredOutput.outputSignal.staticMetadata.masteringDisplay);
    EXPECT_FALSE(candidate.policy.desiredOutput.outputSignal.staticMetadata.contentLight);
  }
}

TEST(TestVideoColorSemanticCandidate, IndependentStaleQualificationsFailClosed)
{
  const auto source = Source(VideoSourceClassification::HDR10);
  auto snapshots = VideoColorPolicySnapshots{Renderer(), HdrDisplay(), Settings()};
  const auto policy = Resolve(source, snapshots.renderer, snapshots.display, snapshots.settings);
  const auto current =
      BuildVideoColorSemanticCandidate({1, 2, 3}, {1, 4}, source, snapshots, policy, 3);
  ASSERT_EQ(current.status, VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE);

  for (int generation = 0; generation < 3; ++generation)
  {
    auto stale = snapshots;
    if (generation == 0)
      ++stale.renderer.generation;
    else if (generation == 1)
      ++stale.display.generation;
    else
      ++stale.settings.generation;
    const auto rejected =
        BuildVideoColorSemanticCandidate({1, 2, 3}, {1, 4}, source, stale, policy, 3);
    EXPECT_EQ(rejected.status,
              VideoColorSemanticCandidateStatus::REJECTED_STALE_CANDIDATE);
    EXPECT_TRUE(HasSameStaticHdrMetadata(current.policy.desiredOutput.outputSignal.staticMetadata,
                                         policy.desiredOutput.outputSignal.staticMetadata));
  }

  EXPECT_EQ(BuildVideoColorSemanticCandidate({1, 2, 2}, {1, 4}, source, snapshots, policy, 3).status,
            VideoColorSemanticCandidateStatus::REJECTED_STALE_CANDIDATE);
}

// Q2C6D_ExecutionScanAdapter
TEST(TestVideoExecutionScanAdapter, ProgressiveExecutionRemainsProgressive)
{
  constexpr auto source =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  constexpr auto execution =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(source);
  constexpr auto mode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(execution);

  static_assert(mode.has_value());
  static_assert(*mode == KODI::VIDEO::SourceScanMode::PROGRESSIVE);

  ASSERT_TRUE(mode.has_value());
  EXPECT_EQ(*mode, KODI::VIDEO::SourceScanMode::PROGRESSIVE);
}

TEST(TestVideoExecutionScanAdapter, InterlacedExecutionRemainsInterlaced)
{
  constexpr auto source =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  constexpr auto execution =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(source);
  constexpr auto mode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(execution);

  static_assert(mode.has_value());
  static_assert(*mode == KODI::VIDEO::SourceScanMode::INTERLACED);

  ASSERT_TRUE(mode.has_value());
  EXPECT_EQ(*mode, KODI::VIDEO::SourceScanMode::INTERLACED);
}

TEST(TestVideoExecutionScanAdapter, UnknownExecutionDoesNotBecomeProgressive)
{
  constexpr KODI::VIDEO::VideoExecutionScanState execution{};
  constexpr auto mode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(execution);

  static_assert(!mode.has_value());
  EXPECT_FALSE(mode.has_value());
}

TEST(TestVideoExecutionScanAdapter, StructurallyInvalidExecutionFailsClosed)
{
  constexpr KODI::VIDEO::VideoExecutionScanState execution{
      KODI::VIDEO::VideoSourceScanType::INTERLACED,
      KODI::VIDEO::VideoSourceFieldOrder::UNKNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED,
      KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED};

  static_assert(!execution.IsStructurallyValid());

  constexpr auto mode =
      KODI::VIDEO::ResolveExecutionSourceScanMode(execution);

  static_assert(!mode.has_value());
  EXPECT_FALSE(mode.has_value());
}
