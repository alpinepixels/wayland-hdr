/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoSettingsCapabilities.h"

#include <array>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoPresentationInfo Current(VideoSourceClassification classification)
{
  VideoPresentationInfo info;
  info.valid = true;
  info.current = true;
  info.identity = {1, 1, 1};
  info.handle = {0, 1};
  info.selectableVideoStreamCount = 2;
  info.source.identity = info.identity;
  info.source.color.classification = classification;
  info.source.color.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  info.source.color.layout.decodedWidth = 1920;
  info.source.color.layout.visibleWidth = 1920;
  info.source.color.layout.codedWidth = 1920;
  info.source.color.layout.decodedHeight = 1080;
  info.source.color.layout.visibleHeight = 1080;
  info.source.color.layout.codedHeight = 1080;
  info.source.color.layout.pixelFormat = AV_PIX_FMT_NV12;
  info.source.color.layout.planeCount = 2;
  info.source.color.layout.sampleDepth = 8;
  info.source.color.layout.storageDepth = 8;
  info.source.color.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  if (classification == VideoSourceClassification::HDR10)
  {
    info.source.color.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                                  VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
    info.source.color.layout.pixelFormat = AV_PIX_FMT_P010LE;
    info.source.color.layout.sampleDepth = 10;
    info.source.color.layout.storageDepth = 16;
    info.source.color.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  }
  else if (classification == VideoSourceClassification::HDR10_PLUS)
  {
    info.source.color.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                                  VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
    info.source.color.layout.pixelFormat = AV_PIX_FMT_P010LE;
    info.source.color.layout.sampleDepth = 10;
    info.source.color.layout.storageDepth = 16;
    info.source.color.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
    info.source.color.dynamicMetadata.hdr10Plus.status = DynamicMetadataStatus::VALID;
    info.source.color.dynamicMetadata.hdr10Plus.sideDataPresent = true;
    info.source.color.dynamicMetadata.hdr10Plus.payload = {1};
  }
  else if (classification == VideoSourceClassification::HLG)
  {
    info.source.color.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67, AVCOL_SPC_BT2020_NCL,
                                  VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
    info.source.color.layout.pixelFormat = AV_PIX_FMT_P010LE;
    info.source.color.layout.sampleDepth = 10;
    info.source.color.layout.storageDepth = 16;
    info.source.color.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  }
  else if (classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5 ||
           classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
           classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 ||
           classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ||
           classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10 ||
           classification == VideoSourceClassification::DOLBY_VISION_UNSUPPORTED)
  {
    const bool hlg = classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
    info.source.color.encoding = {
        AVCOL_PRI_BT2020, hlg ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
        VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
    info.source.color.layout.pixelFormat = AV_PIX_FMT_P010LE;
    info.source.color.layout.sampleDepth = 10;
    info.source.color.layout.storageDepth = 16;
    info.source.color.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
    const uint8_t profile = classification == VideoSourceClassification::DOLBY_VISION_PROFILE_5 ? 5
                            : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_7
                                ? 7
                                : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10
                                    ? 10
                                    : 8;
    const uint8_t compatibility =
        classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_1   ? 1
        : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_8_4 ? 4
        : classification == VideoSourceClassification::DOLBY_VISION_PROFILE_10   ? 1
                                                                                : 0;
    info.source.color.dolbyVision = DolbyVisionSourceDescription{
        profile,
        9,
        compatibility,
        true,
        false,
        DolbyVisionResidualRequirement::NONE,
        hlg                  ? DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE
        : compatibility == 1 ? DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE
                             : DolbyVisionBaseLayerCompatibility::UNPROVEN};
  }
  info.source.scan = MakeVideoSourceScanStateFromFrame(false, false);
  info.source.temporal = MakeVideoSourceTemporalState(24, 1, false, false, 1);
  info.source.displayGeometry =
      MakeVideoSourceDisplayGeometryState(1, 1, 1, 1, 16.0 / 9.0, false, 0);
  info.executionScanState = MakeProducerProgressiveVideoExecutionScanState();
  info.geometry = VideoPresentationGeometry{CRect(0, 0, 1920, 1080), CRect(0, 0, 3840, 2160),
                                            CRect(0, 0, 3840, 2160), 0};
  info.scale = {VideoScaleRelationship::UPSCALE, 2.0, 2.0};
  info.rendererCapabilities.rendererExecutionGeneration = 1;
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_GLSL;
  info.rendererCapabilities.renderFeatures.emplace();
  info.rendererCapabilities.scalingMethods.emplace();
  info.rendererCapabilities.deinterlaceMethods.emplace();
  info.rendererCapabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_NONE);
  info.qualifiedResources.primary = {VideoSourceLayoutKind::SOFTWARE_PLANES,
                                     QualifiedVideoResourceRequirement::REQUIRED};
  info.colorPolicy.rendererGeneration = 1;
  info.colorPolicy.displayGeneration = 1;
  info.colorPolicy.settingsGeneration = 1;
  RendererColorCapabilities colorCapabilities;
  colorCapabilities.generation = 1;
  info.rendererCapabilities.colorCapabilities = colorCapabilities;
  info.colorPolicy.peakDetectionEligible =
      classification == VideoSourceClassification::HDR10;
  return info;
}

void ExpectExplicit(const VideoSettingsCapabilities& capabilities)
{
  const VideoSettingApplicability* values[] = {&capabilities.videoStreamSelection,
                                               &capabilities.deinterlace,
                                               &capabilities.scalingMethod,
                                               &capabilities.viewMode,
                                               &capabilities.zoom,
                                               &capabilities.verticalShift,
                                               &capabilities.pixelRatio,
                                               &capabilities.orientation,
                                               &capabilities.nonLinearStretch,
                                               &capabilities.brightness,
                                               &capabilities.contrast,
                                               &capabilities.gamma,
                                               &capabilities.postProcessing,
                                               &capabilities.noiseReduction,
                                               &capabilities.sharpness,
                                               &capabilities.toneMapping,
                                               &capabilities.toneMappingParameter,
                                               &capabilities.peakDetection,
                                               &capabilities.stereo,
                                               &capabilities.stereoInvert,
                                               &capabilities.saveDefaults,
                                               &capabilities.calibration};
  for (const auto* value : values)
    EXPECT_NE(value->availability, VideoSettingAvailability::UNKNOWN);
}

VideoPresentationInfo Hdr10SdrToneMapPresentation()
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.rendererCapabilities.colorCapabilities->sourceImport =
      SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  info.rendererCapabilities.colorCapabilities->pqToneMapping = true;
  info.colorPolicy.sdrOutputRouteRequired = true;
  info.colorPolicy.colorProcessorAllowed = true;
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::OFF;
  info.colorPolicy.toneMapPreferenceParameter = 1.0F;
  return info;
}
} // namespace

TEST(TestVideoSettingsCapabilities, EveryControlIsExplicitlyClassified)
{
  const auto result = ResolveVideoSettingsCapabilities(Current(VideoSourceClassification::SDR));
  ExpectExplicit(result);
}

TEST(TestVideoSettingsCapabilities, StreamSelectionUsesPublishedCount)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.selectableVideoStreamCount.reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).videoStreamSelection.availability,
            VideoSettingAvailability::UNAVAILABLE);
  info.selectableVideoStreamCount = 0;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).videoStreamSelection.availability,
            VideoSettingAvailability::HIDDEN);
  info.selectableVideoStreamCount = 1;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).videoStreamSelection.availability,
            VideoSettingAvailability::HIDDEN);
  info.selectableVideoStreamCount = 2;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).videoStreamSelection.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, InvalidPresentationFailsClosedButKeepsAdministration)
{
  const auto result = ResolveVideoSettingsCapabilities({});
  ExpectExplicit(result);
  EXPECT_EQ(result.viewMode.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(result.nonLinearStretch.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(result.scalingMethod.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(result.saveDefaults.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.calibration.availability, VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PeakDetectionAvailableForQualifiedHdr10)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  info.rendererCapabilities.colorCapabilities->peakDetection = true;
  info.rendererCapabilities.colorCapabilities->pqToneMapping = true;
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, Hdr10SdrToneMapCanBeSelectedBeforePolicyAdmission)
{
  auto info = Hdr10SdrToneMapPresentation();

  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.toneMapping.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.toneMappingParameter.availability, VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, Hdr10ToneMapShowsUnknownPolicyAsIncomplete)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.displayGeneration = 0;
  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.toneMapping.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(result.toneMapping.reason,
            VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
}

TEST(TestVideoSettingsCapabilities, Hdr10SdrToneMapRequiresExactRendererAndPolicyEligibility)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.rendererCapabilities.colorCapabilities->pqToneMapping = false;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.colorProcessorAllowed = false;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.sdrOutputRouteRequired = false;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, ToneMapApplicabilityUsesExactProcessorMethodSet)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.rendererCapabilities.colorCapabilities->toneMapMethods =
      VideoToneMapMethodCapability::REINHARD | VideoToneMapMethodCapability::HABLE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::AVAILABLE);
  EXPECT_TRUE(IsVideoToneMapMethodSupported(
      *info.rendererCapabilities.colorCapabilities, VideoToneMapMethod::REINHARD));
  EXPECT_TRUE(IsVideoToneMapMethodSupported(
      *info.rendererCapabilities.colorCapabilities, VideoToneMapMethod::HABLE));
  EXPECT_FALSE(IsVideoToneMapMethodSupported(
      *info.rendererCapabilities.colorCapabilities, VideoToneMapMethod::ACES));
  EXPECT_FALSE(IsVideoToneMapSelectionSupported(
      *info.rendererCapabilities.colorCapabilities, VideoToneMapMethod::HABLE, 2.0F));
  EXPECT_TRUE(IsVideoToneMapSelectionSupported(
      *info.rendererCapabilities.colorCapabilities, VideoToneMapMethod::HABLE, 1.0F));

  info.rendererCapabilities.colorCapabilities->toneMapMethods =
      VideoToneMapMethodCapability::NONE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ReinhardAndInvalidHableParameterRemainEditable)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreferenceParameter = 0.45F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::AVAILABLE);

  info.colorPolicy.toneMapPreference = VideoToneMapMethod::HABLE;
  info.colorPolicy.toneMapPreferenceParameter = 2.0F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::AVAILABLE);
  info.colorPolicy.toneMapPreferenceParameter = 1.0F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, Hdr10PlusHlgAndDolbyVisionToneMapControlsStayHidden)
{
  for (const auto source : {VideoSourceClassification::HDR10_PLUS,
                            VideoSourceClassification::HLG,
                            VideoSourceClassification::DOLBY_VISION_PROFILE_8_1})
  {
    auto info = Current(source);
    info.colorPolicy.sdrOutputRouteRequired = true;
    info.colorPolicy.colorProcessorAllowed = true;
    info.rendererCapabilities.colorCapabilities->pqToneMapping = true;
    EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
              VideoSettingAvailability::HIDDEN);
  }
}

TEST(TestVideoSettingsCapabilities, PeakDetectionApplicabilityIgnoresCurrentProcessingPath)
{
  for (const auto peakDetection : {VideoPeakDetectionMode::DISABLED,
                                   VideoPeakDetectionMode::ENABLED})
  {
    for (const auto path : {ProcessingPath::DIRECT, ProcessingPath::COLOR_PROCESSOR,
                            ProcessingPath::NATIVE_PLATFORM, ProcessingPath::NONE})
    {
      auto info = Current(VideoSourceClassification::HDR10);
      info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
      info.colorPolicy.execution = ColorExecutionDisposition::DIRECT;
      info.colorPolicy.processing.path = path;
      info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
      info.colorPolicy.processing.colorMap.peakDetection = peakDetection;
      info.rendererCapabilities.colorCapabilities->peakDetection = true;

      EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
                VideoSettingAvailability::AVAILABLE);
    }
  }
}

TEST(TestVideoSettingsCapabilities, PeakDetectionRequiresStableEligibility)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.rendererCapabilities.colorCapabilities->peakDetection = true;
  info.colorPolicy.peakDetectionEligible = false;

  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PeakDetectionIgnoresMalformedCodedProvenance)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  info.rendererCapabilities.colorCapabilities->peakDetection = true;
  info.source.coded.codec = {"hevc", VideoSourceFactAvailability::NOT_OBSERVED,
                             VideoSourceFactOrigin::CODEC};

  EXPECT_FALSE(info.source.coded.IsStructurallyValid());
  EXPECT_FALSE(info.source.IsStructurallyValid());
  EXPECT_TRUE(info.source.color.IsStructurallyValid());
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PeakDetectionUnavailableForHdr10WithoutGpuCapability)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PeakDetectionRemainsAvailableWhenExecutionIsDirect)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  info.rendererCapabilities.colorCapabilities->peakDetection = true;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).peakDetection.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PeakDetectionHiddenForSdrHdr10PlusHlgAndDolbyVision)
{
  for (const auto classification :
       {VideoSourceClassification::SDR, VideoSourceClassification::HDR10_PLUS,
        VideoSourceClassification::HLG, VideoSourceClassification::DOLBY_VISION_PROFILE_5,
        VideoSourceClassification::DOLBY_VISION_PROFILE_7,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
        VideoSourceClassification::DOLBY_VISION_PROFILE_10,
        VideoSourceClassification::DOLBY_VISION_UNSUPPORTED})
  {
    const auto result = ResolveVideoSettingsCapabilities(Current(classification));
    ExpectExplicit(result);
    EXPECT_EQ(result.peakDetection.availability, VideoSettingAvailability::HIDDEN);
  }
}

TEST(TestVideoSettingsCapabilities, PeakDetectionFailsClosedForUnknownSources)
{
  for (const auto classification :
       {VideoSourceClassification::UNKNOWN, VideoSourceClassification::CONTRADICTORY})
  {
    const auto result = ResolveVideoSettingsCapabilities(Current(classification));
    ExpectExplicit(result);
    EXPECT_EQ(result.peakDetection.availability, VideoSettingAvailability::UNAVAILABLE);
  }
}

TEST(TestVideoSettingsCapabilities, EverySourceClassificationRemainsExplicit)
{
  for (const auto classification :
       {VideoSourceClassification::UNKNOWN, VideoSourceClassification::CONTRADICTORY,
        VideoSourceClassification::SDR, VideoSourceClassification::HDR10,
        VideoSourceClassification::HLG, VideoSourceClassification::HDR10_PLUS,
        VideoSourceClassification::DOLBY_VISION_PROFILE_5,
        VideoSourceClassification::DOLBY_VISION_PROFILE_7,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_1,
        VideoSourceClassification::DOLBY_VISION_PROFILE_8_4,
        VideoSourceClassification::DOLBY_VISION_UNSUPPORTED})
  {
    ExpectExplicit(ResolveVideoSettingsCapabilities(Current(classification)));
  }
}

TEST(TestVideoSettingsCapabilities, Profile10DoesNotInheritHdr10ToneMapSettings)
{
  auto info = Current(VideoSourceClassification::DOLBY_VISION_PROFILE_10);
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.toneMapping.availability, VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, GeometryIsIndependentOfColourSourceValidity)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.source.color.layout.decodedWidth = 0;
  info.source.color.layout.visibleWidth = 0;
  info.source.color.layout.codedWidth = 0;
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_STRETCH);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_ZOOM);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_VERTICAL_SHIFT);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_PIXEL_RATIO);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_ROTATION);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_NONLINSTRETCH);
  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.viewMode.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.zoom.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.verticalShift.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.pixelRatio.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.orientation.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.nonLinearStretch.availability, VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ViewModeRequiresEitherGeometryFeature)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.renderFeatures->reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_STRETCH);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::AVAILABLE);

  info.rendererCapabilities.renderFeatures->reset();
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_PIXEL_RATIO);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::AVAILABLE);

  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_STRETCH);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::AVAILABLE);

  info.rendererCapabilities.renderFeatures->reset();
  info.geometry.reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info.geometry = VideoPresentationGeometry{CRect(), CRect(0, 0, 3840, 2160),
                                            CRect(0, 0, 3840, 2160), 0};
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_STRETCH);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info.geometry = VideoPresentationGeometry{CRect(0, 0, 1920, 1080),
                                            CRect(0, 0, 3840, 2160),
                                            CRect(0, 0, 3840, 2160), 0};
  info.rendererCapabilities.activeRenderMethod.reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).viewMode.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ViewModeFiltersNonLinearOnlyWithoutCapability)
{
  auto info = Current(VideoSourceClassification::SDR);
  EXPECT_FALSE(IsVideoViewModeOptionApplicable(ViewModeWideZoom, info));
  EXPECT_FALSE(IsVideoViewModeOptionApplicable(ViewModeStretch16x9Nonlin, info));
  EXPECT_TRUE(IsVideoViewModeOptionApplicable(ViewModeNormal, info));

  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_NONLINSTRETCH);
  EXPECT_TRUE(IsVideoViewModeOptionApplicable(ViewModeWideZoom, info));
  EXPECT_TRUE(IsVideoViewModeOptionApplicable(ViewModeStretch16x9Nonlin, info));
}

TEST(TestVideoSettingsCapabilities, StandaloneGeometryAndLegacyApplicabilityIsExact)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_STRETCH);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_ZOOM);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_VERTICAL_SHIFT);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_PIXEL_RATIO);
  info.rendererCapabilities.renderFeatures->set(RENDERFEATURE_ROTATION);
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);

  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.viewMode.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.zoom.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.verticalShift.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.pixelRatio.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.orientation.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.nonLinearStretch.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.scalingMethod.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.brightness.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.contrast.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.gamma.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.postProcessing.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.noiseReduction.availability, VideoSettingAvailability::HIDDEN);
  EXPECT_EQ(result.sharpness.availability, VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, StandaloneDeinterlaceFollowsQualifiedMethods)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
  info.executionScanState.scan = VideoSourceScanType::INTERLACED;
  info.executionScanState.fieldOrder = VideoSourceFieldOrder::TOP_FIRST;
  info.executionScanState.scanOrigin = VideoSourceFactOrigin::FRAME;
  info.executionScanState.fieldOrderOrigin = VideoSourceFactOrigin::FRAME;
  info.rendererCapabilities.deinterlaceMethods->reset();

  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::HIDDEN);
  info.rendererCapabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_AUTO);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, MissingGeometryFeaturesAndInvalidPathFailClosed)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.renderFeatures.reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).zoom.availability,
            VideoSettingAvailability::UNAVAILABLE);
  info.rendererCapabilities.renderFeatures.emplace();
  info.rendererCapabilities.activeRenderMethod = 999;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).zoom.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, PictureAdjustmentsApplyWhereTheRouteProcessesColour)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.colorCapabilities->pictureAdjustments = true;

  // DIRECT presentation: the sliders show, but nothing executes them.
  info.colorPolicy.pictureAdjustmentEligible = false;
  auto capabilities = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(capabilities.brightness.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(capabilities.brightness.reason,
            VideoSettingApplicabilityReason::NOT_MEANINGFUL_FOR_CURRENT_EXECUTION);
  EXPECT_EQ(capabilities.contrast.availability, VideoSettingAvailability::UNAVAILABLE);

  info.colorPolicy.pictureAdjustmentEligible = true;
  capabilities = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(capabilities.brightness.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(capabilities.contrast.availability, VideoSettingAvailability::AVAILABLE);

  // Without the current frame's policy the route is not known.
  info.colorPolicy.settingsGeneration = 0;
  capabilities = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(capabilities.brightness.availability, VideoSettingAvailability::UNAVAILABLE);
  EXPECT_EQ(capabilities.brightness.reason,
            VideoSettingApplicabilityReason::PRESENTATION_INFORMATION_INCOMPLETE);
}

TEST(TestVideoSettingsCapabilities, ScalerPresetRendererShowsScalingWhereTheFilterExecutes)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
  info.rendererCapabilities.colorCapabilities->scalerPresets = true;
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_AUTO);
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_SPLINE36);
  auto& chroma = info.source.color.layout.pixelStructure.chromaSubsampling;

  // Upscaling always executes the chosen filter.
  chroma = {true, 1, 1};
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);

  // 4K 4:2:0 on a 4K output still reconstructs chroma with the chosen filter.
  info.scale.relationship = VideoScaleRelationship::ONE_TO_ONE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);

  // 4:4:4 at 1:1 and when downscaling: no filter of the preset executes.
  chroma = {false, 0, 0};
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::HIDDEN);
  info.scale.relationship = VideoScaleRelationship::DOWNSCALE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::HIDDEN);

  // The Vulkan renderer publishes no explicit render method; its exact-current
  // colour capabilities are the evidence that the presets execute.
  info.rendererCapabilities.activeRenderMethod.reset();
  info.scale.relationship = VideoScaleRelationship::UPSCALE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);
  chroma = {true, 1, 1};
  info.scale.relationship = VideoScaleRelationship::ONE_TO_ONE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ScalingUsesScaleWithoutSourceValidity)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.source.color.layout.decodedWidth = 0;
  info.source.color.layout.visibleWidth = 0;
  info.source.color.layout.codedWidth = 0;
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);

  info.scale.relationship = VideoScaleRelationship::DOWNSCALE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::AVAILABLE);

  info.scale.relationship = VideoScaleRelationship::UNKNOWN;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ScalingUnavailableWhenDomainAbsent)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.scalingMethods.reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::UNAVAILABLE);

  info.scale.relationship = VideoScaleRelationship::ONE_TO_ONE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, ScalingUnavailableForStandaloneLibplacebo)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
  info.rendererCapabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).scalingMethod.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, DeinterlaceHiddenForProgressive)
{
  const auto result = ResolveVideoSettingsCapabilities(Current(VideoSourceClassification::SDR));
  EXPECT_EQ(result.deinterlace.availability, VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, DeinterlaceAvailableForInterlaced)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.executionScanState.scan = VideoSourceScanType::INTERLACED;
  info.executionScanState.fieldOrder = VideoSourceFieldOrder::TOP_FIRST;
  info.executionScanState.scanOrigin = VideoSourceFactOrigin::FRAME;
  info.executionScanState.fieldOrderOrigin = VideoSourceFactOrigin::FRAME;
  info.rendererCapabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_AUTO);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, DeinterlaceUnavailableWithoutQualifiedMethod)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.executionScanState.scan = VideoSourceScanType::INTERLACED;
  info.executionScanState.fieldOrder = VideoSourceFieldOrder::TOP_FIRST;
  info.executionScanState.scanOrigin = VideoSourceFactOrigin::FRAME;
  info.executionScanState.fieldOrderOrigin = VideoSourceFactOrigin::FRAME;
  info.rendererCapabilities.deinterlaceMethods->reset();
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, DeinterlaceUnavailableWithNoneOnly)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.executionScanState.scan = VideoSourceScanType::INTERLACED;
  info.executionScanState.fieldOrder = VideoSourceFieldOrder::TOP_FIRST;
  info.executionScanState.scanOrigin = VideoSourceFactOrigin::FRAME;
  info.executionScanState.fieldOrderOrigin = VideoSourceFactOrigin::FRAME;
  info.rendererCapabilities.deinterlaceMethods->reset();
  info.rendererCapabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_NONE);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::UNAVAILABLE);
  info.rendererCapabilities.deinterlaceMethods->set(VS_INTERLACEMETHOD_AUTO);
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, DeinterlaceFailsClosedForUnknownScan)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.executionScanState.scan = VideoSourceScanType::UNKNOWN;
  info.executionScanState.fieldOrder = VideoSourceFieldOrder::UNKNOWN;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).deinterlace.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, StereoKeepsManualOverrideAndOnlySwapsKnownLayouts)
{
  auto info = Current(VideoSourceClassification::SDR);
  info.rendererCapabilities.activeRenderMethod.reset();
  info.stereoMode.clear();
  auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.stereo.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.stereoInvert.availability, VideoSettingAvailability::HIDDEN);
  info.stereoMode = "left_right";
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).stereoInvert.availability,
            VideoSettingAvailability::AVAILABLE);
  info.stereoMode = "mono";
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).stereoInvert.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, ToneMappingHiddenWhenHdrOutputRetained)
{
  auto info = Current(VideoSourceClassification::HDR10);
  info.colorPolicy.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  info.colorPolicy.processing.toneMap = ToneMapMode::NONE;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, ToneMappingAvailableForHdrToSdr)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  info.rendererCapabilities.colorCapabilities->pqToneMapping = true;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ToneMappingIgnoresMalformedCodedProvenance)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreferenceParameter = 0.5F;
  info.source.coded.codec = {"hevc", VideoSourceFactAvailability::NOT_OBSERVED,
                             VideoSourceFactOrigin::CODEC};

  EXPECT_FALSE(info.source.coded.IsStructurallyValid());
  EXPECT_FALSE(info.source.IsStructurallyValid());
  EXPECT_TRUE(info.source.color.IsStructurallyValid());
  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.toneMapping.availability, VideoSettingAvailability::AVAILABLE);
  EXPECT_EQ(result.toneMappingParameter.availability, VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ToneMappingUnavailableWithoutExecutablePath)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  info.rendererCapabilities.colorCapabilities->sourceImport = SourceImportCapability::UNSUPPORTED;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ToneMappingRejectsStalePolicyAuthority)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  info.rendererCapabilities.colorCapabilities->pqToneMapping = true;
  info.colorPolicy.settingsGeneration = 0;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMapping.availability,
            VideoSettingAvailability::UNAVAILABLE);
}

TEST(TestVideoSettingsCapabilities, ToneMappingParameterHiddenWhenMethodDoesNotUseIt)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::OFF;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::HIDDEN);
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreferenceParameter = 0.45F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::AVAILABLE);
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::HABLE;
  info.colorPolicy.toneMapPreferenceParameter = 2.0F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::AVAILABLE);
  info.colorPolicy.toneMapPreferenceParameter = 1.0F;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::HIDDEN);
  info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::ACES;
  EXPECT_EQ(ResolveVideoSettingsCapabilities(info).toneMappingParameter.availability,
            VideoSettingAvailability::HIDDEN);
}

TEST(TestVideoSettingsCapabilities, LegacyInvalidReinhardParameterRemainsEditable)
{
  auto info = Hdr10SdrToneMapPresentation();
  info.colorPolicy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  info.colorPolicy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  info.colorPolicy.execution = ColorExecutionDisposition::QUALIFIED;
  info.colorPolicy.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  info.colorPolicy.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreference = VideoToneMapMethod::REINHARD;
  info.colorPolicy.toneMapPreferenceParameter = 1.0F;

  // The bad persisted value cannot be used for processing, while the existing
  // parameter control remains available to correct it.
  const auto result = ResolveVideoSettingsCapabilities(info);
  EXPECT_EQ(result.toneMappingParameter.availability, VideoSettingAvailability::AVAILABLE);
}

TEST(TestVideoSettingsCapabilities, LegacyControlsFollowPathAndFeatureSnapshot)
{
  struct Case
  {
    ERENDERFEATURE feature;
    VideoSettingApplicability VideoSettingsCapabilities::* member;
  };
  const std::array cases{
      Case{RENDERFEATURE_BRIGHTNESS, &VideoSettingsCapabilities::brightness},
      Case{RENDERFEATURE_CONTRAST, &VideoSettingsCapabilities::contrast},
      Case{RENDERFEATURE_GAMMA, &VideoSettingsCapabilities::gamma},
      Case{RENDERFEATURE_POSTPROCESS, &VideoSettingsCapabilities::postProcessing},
      Case{RENDERFEATURE_NOISE, &VideoSettingsCapabilities::noiseReduction},
      Case{RENDERFEATURE_SHARPNESS, &VideoSettingsCapabilities::sharpness}};
  for (const auto& test : cases)
  {
    auto info = Current(VideoSourceClassification::SDR);
    info.rendererCapabilities.renderFeatures->set(test.feature);
    auto result = ResolveVideoSettingsCapabilities(info);
    ExpectExplicit(result);
    EXPECT_EQ((result.*(test.member)).availability, VideoSettingAvailability::AVAILABLE);

    info.rendererCapabilities.renderFeatures->reset(test.feature);
    result = ResolveVideoSettingsCapabilities(info);
    ExpectExplicit(result);
    EXPECT_EQ((result.*(test.member)).availability, VideoSettingAvailability::UNAVAILABLE);

    auto hdrInfo = Current(VideoSourceClassification::HDR10);
    hdrInfo.rendererCapabilities.renderFeatures->set(test.feature);
    result = ResolveVideoSettingsCapabilities(hdrInfo);
    ExpectExplicit(result);
    EXPECT_EQ((result.*(test.member)).availability, VideoSettingAvailability::HIDDEN);

    info.source.color.classification = VideoSourceClassification::SDR;
    info.rendererCapabilities.activeRenderMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;
    result = ResolveVideoSettingsCapabilities(info);
    ExpectExplicit(result);
    EXPECT_NE((result.*(test.member)).availability, VideoSettingAvailability::AVAILABLE);
  }
}
