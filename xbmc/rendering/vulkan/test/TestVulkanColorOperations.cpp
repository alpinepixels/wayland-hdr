/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboQualifiedColorOperation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "rendering/vulkan/VulkanColorOperations.h"

#include <optional>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;
using namespace KODI::RENDERING::VULKAN;
using Kind = QualifiedColorOperationKind;

namespace
{
// Frozen copy of the AdmitQualifiedExecution() operation arms this catalogue replaced (base
// 45287ac13d), with the libplacebo HDR10+ capability passed in as a fact. Reference only.
bool LegacyVulkanArmsAdmit(const VideoColorRenderRequest& request,
                           const VulkanColorOperationFacts& facts)
{
  const bool exactQualified = request.disposition == PolicyDisposition::SUPPORTED &&
                              request.execution == ColorExecutionDisposition::QUALIFIED &&
                              request.safeFallbackExecution == SafeFallbackExecution::NONE;
  const bool qualifiedFallback =
      request.disposition == PolicyDisposition::SAFE_FALLBACK &&
      request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING;
  if ((!exactQualified && !qualifiedFallback) ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR)
    return false;
  const bool hdr10ToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.source.classification == VideoSourceClassification::HDR10 &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      facts.hdr10SignalContainment;
  const bool hdr10PlusToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.source.classification == VideoSourceClassification::HDR10_PLUS &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      facts.hdr10Plus == Hdr10PlusCapability::PROCESS &&
      IsS082Hdr10PlusOrHlgProcessingAdmitted(request);
  const bool hlgToPq = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                       request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
                       request.processing.toneMap == ToneMapMode::HLG_TO_PQ &&
                       IsS082Hdr10PlusOrHlgProcessingAdmitted(request);
  const bool sdrToPqReferenceWhite = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
                                     IsSdrToPqReferenceWhiteProcessingQualified(request);
  const bool dolbyVisionReshapeToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS &&
      (request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED ||
       request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_APPLY) &&
      request.source.IsStructurallyValid() && request.source.dolbyVision.has_value() &&
      facts.dolbyVision != DolbyVisionProcessingCapability::NONE &&
      IsS083DolbyVisionProcessingAdmitted(request);
  const bool dolbyVisionFelToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      facts.dolbyVision == DolbyVisionProcessingCapability::RESIDUAL_FEL &&
      IsS084DolbyVisionFelProcessingAdmitted(request);
  if (qualifiedFallback && !hlgToPq)
    return false;
  return hdr10ToPq || hdr10PlusToPq || hlgToPq || sdrToPqReferenceWhite ||
         dolbyVisionReshapeToPq || dolbyVisionFelToPq;
}

VideoColorRenderRequest BaseRequest()
{
  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 4};
  request.rendererGeneration = 5;
  request.rendererExecutionGeneration = 6;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  return request;
}

void SetOutput(VideoColorRenderRequest& request, bool pq)
{
  request.desiredOutput.encoding = pq ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = pq ? VideoOutputMode::HDR_PQ : VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.peakLuminanceNits =
      pq ? std::optional<float>{1000.0F} : std::nullopt;
  request.desiredOutput.renderTarget.luminanceSource =
      pq ? HdrOutputLuminanceSource::ACTIVE_DISPLAY : HdrOutputLuminanceSource::NONE;
}
} // namespace

TEST(TestVulkanColorOperations, CatalogueLookupMatchesTheReplacedArms)
{
  const VideoSourceClassification sources[] = {
      VideoSourceClassification::SDR, VideoSourceClassification::HDR10,
      VideoSourceClassification::HLG, VideoSourceClassification::HDR10_PLUS,
      VideoSourceClassification::DOLBY_VISION_PROFILE_8_1};
  const ToneMapMode toneMaps[] = {ToneMapMode::NONE, ToneMapMode::HDR_TO_SDR,
                                  ToneMapMode::HLG_TO_SDR, ToneMapMode::HLG_TO_PQ};
  const VideoColorMapMode colorMaps[] = {VideoColorMapMode::LIBPLACEBO_DEFAULTS,
                                         VideoColorMapMode::DISPLAY_PEAK_ADAPTATION,
                                         VideoColorMapMode::EXPLICIT_TONE_MAP};
  const DynamicMetadataMode dynamics[] = {DynamicMetadataMode::NONE, DynamicMetadataMode::PROCESS};
  const DolbyVisionProcessingCapability dvCapabilities[] = {
      DolbyVisionProcessingCapability::NONE, DolbyVisionProcessingCapability::RESHAPE_ONLY,
      DolbyVisionProcessingCapability::RESIDUAL_FEL};
  int legacyAdmitted = 0;
  for (const bool containment : {false, true})
    for (const auto dv : dvCapabilities)
      for (const auto hdr10Plus : {Hdr10PlusCapability::NONE, Hdr10PlusCapability::PROCESS})
        for (const auto source : sources)
          for (const bool pq : {false, true})
            for (const auto toneMap : toneMaps)
              for (const auto colorMap : colorMaps)
                for (const auto dynamic : dynamics)
                  for (const bool peak : {false, true})
                    for (const bool fallback : {false, true})
                    {
                      const VulkanColorOperationFacts facts{containment, dv, hdr10Plus};
                      auto request = BaseRequest();
                      request.source.classification = source;
                      SetOutput(request, pq);
                      request.processing.toneMap = toneMap;
                      request.processing.dynamicMetadata = dynamic;
                      request.processing.colorMap.mode = colorMap;
                      if (colorMap == VideoColorMapMode::EXPLICIT_TONE_MAP)
                      {
                        request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
                        request.processing.colorMap.toneMapParameter = 1.0;
                      }
                      request.processing.colorMap.peakDetection =
                          peak ? VideoPeakDetectionMode::ENABLED
                               : VideoPeakDetectionMode::DISABLED;
                      if (fallback)
                      {
                        request.disposition = PolicyDisposition::SAFE_FALLBACK;
                        request.execution = ColorExecutionDisposition::SAFE_FALLBACK;
                        request.safeFallbackExecution =
                            SafeFallbackExecution::QUALIFIED_PROCESSING;
                      }
                      const bool legacy = LegacyVulkanArmsAdmit(request, facts);
                      const bool catalogue = AdmitVulkanColorOperation(request, facts) ==
                                             VulkanColorOperationAdmission::ADMITTED;
                      legacyAdmitted += legacy ? 1 : 0;
                      const auto describe = [&] {
                        return ::testing::Message()
                               << "source=" << static_cast<int>(source) << " pq=" << pq
                               << " toneMap=" << static_cast<int>(toneMap)
                               << " colorMap=" << static_cast<int>(colorMap)
                               << " dynamic=" << static_cast<int>(dynamic) << " peak=" << peak
                               << " fallback=" << fallback << " containment=" << containment
                               << " dv=" << static_cast<int>(dv)
                               << " hdr10Plus=" << static_cast<int>(hdr10Plus);
                      };
                      // HDR10 and HLG SDR conversion were added after the arms were replaced.
                      // Their admission is checked against the current operation contracts.
                      const auto operation = ClassifyQualifiedColorOperation(request);
                      if (operation && (operation->kind == Kind::HDR10_TO_SDR ||
                                        operation->kind == Kind::HLG_TO_SDR))
                        continue;
                      // The catalogue never admits what the arms refused.
                      if (catalogue)
                      {
                        ASSERT_TRUE(legacy) << describe();
                      }
                      // Without peak detection the two are identical. With it, the catalogue is
                      // deliberately stricter: the HLG, HDR10+ reference-white and Dolby Vision
                      // arms ignored the modifier, while the declared set admits no PQ operation
                      // with peak detection (policy never produces one for this executor).
                      if (!peak)
                      {
                        ASSERT_EQ(catalogue, legacy) << describe();
                      }
                    }
  EXPECT_GT(legacyAdmitted, 0) << "the matrix must exercise admitted shapes";
}

TEST(TestVulkanColorOperations, DeclaredSetAdmitsSdrToneMapAndPeakDetectionOnlyThere)
{
  const VulkanColorOperationFacts all{true, DolbyVisionProcessingCapability::RESIDUAL_FEL,
                                      Hdr10PlusCapability::PROCESS, true};
  const auto operations = VulkanAdmittedColorOperations(all);
  EXPECT_TRUE(operations.Contains({Kind::HDR10_TO_PQ, false}));
  EXPECT_TRUE(operations.Contains({Kind::HDR10_PLUS_TO_PQ, false}));
  EXPECT_TRUE(operations.Contains({Kind::HLG_TO_PQ, false}));
  EXPECT_TRUE(operations.Contains({Kind::HLG_TO_SDR, false}));
  EXPECT_FALSE(operations.Contains({Kind::HLG_TO_SDR, true}))
      << "HLG SDR conversion does not authorize temporal peak detection";
  EXPECT_TRUE(operations.Contains({Kind::SDR_TO_PQ_REFERENCE_WHITE, false}));
  EXPECT_TRUE(operations.Contains({Kind::DOLBY_VISION_RESHAPE_TO_PQ, false}));
  EXPECT_TRUE(operations.Contains({Kind::DOLBY_VISION_FEL_TO_PQ, false}));
  EXPECT_TRUE(operations.Contains({Kind::HDR10_TO_SDR, false}));
  EXPECT_TRUE(operations.Contains({Kind::HDR10_TO_SDR, true}))
      << "the SDR output-domain containment holds with peak detection";
  EXPECT_FALSE(operations.Contains({Kind::HDR10_TO_PQ, true}))
      << "HDR10 display adaptation runs under pre-PQ containment, without peak detection";
  for (const auto kind : {Kind::HDR10_COMPATIBLE_BASE_TO_SDR, Kind::HDR10_PLUS_TO_SDR,
                          Kind::DOLBY_VISION_RESHAPE_TO_SDR,
                          Kind::DOLBY_VISION_FEL_TO_SDR, Kind::SDR_PROCESSED})
    EXPECT_FALSE(operations.ContainsKind(kind)) << static_cast<int>(kind);

  auto withoutPeakDetection = all;
  withoutPeakDetection.peakDetection = false;
  EXPECT_FALSE(VulkanAdmittedColorOperations(withoutPeakDetection).AdmitsPeakDetection())
      << "peak detection is admitted only when the GPU runs it";

  const auto minimal = VulkanAdmittedColorOperations({});
  EXPECT_FALSE(minimal.ContainsKind(Kind::HDR10_TO_PQ)) << "requires signal containment";
  EXPECT_FALSE(minimal.ContainsKind(Kind::DOLBY_VISION_RESHAPE_TO_PQ));
  EXPECT_FALSE(minimal.ContainsKind(Kind::HDR10_PLUS_TO_PQ));
  EXPECT_TRUE(minimal.Contains({Kind::HDR10_TO_SDR, false}));
}

TEST(TestVulkanColorOperations, CapabilitiesDeriveFromTheDeclaredSet)
{
  RendererColorCapabilities capabilities;
  ApplyVulkanColorOperationCapabilities(capabilities, {true, DolbyVisionProcessingCapability::NONE,
                                                       Hdr10PlusCapability::NONE, true});
  ASSERT_TRUE(capabilities.qualifiedOperations);
  EXPECT_EQ(capabilities.toneMapMethods,
            std::optional{VideoToneMapMethodCapability::REINHARD |
                          VideoToneMapMethodCapability::HABLE |
                          VideoToneMapMethodCapability::SPLINE |
                          VideoToneMapMethodCapability::BT2390});
  EXPECT_TRUE(capabilities.peakDetection);
  ApplyVulkanColorOperationCapabilities(capabilities, {true, DolbyVisionProcessingCapability::NONE,
                                                       Hdr10PlusCapability::NONE, false});
  EXPECT_FALSE(capabilities.peakDetection);
}


TEST(TestVulkanColorOperations, HlgToSdrAdmissionUsesSharedContract)
{
  auto request = BaseRequest();
  request.source.classification = VideoSourceClassification::HLG;
  SetOutput(request, false);
  request.processing.toneMap = ToneMapMode::HLG_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::BT2390;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;

  const VulkanColorOperationFacts facts{
      true, DolbyVisionProcessingCapability::RESIDUAL_FEL,
      Hdr10PlusCapability::PROCESS, true};

  const auto operation = ClassifyQualifiedColorOperation(request);
  ASSERT_TRUE(operation.has_value());
  EXPECT_EQ(operation->kind, Kind::HLG_TO_SDR);
  EXPECT_EQ(AdmitVulkanColorOperation(request, facts),
            VulkanColorOperationAdmission::ADMITTED);

  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  EXPECT_NE(AdmitVulkanColorOperation(request, facts),
            VulkanColorOperationAdmission::ADMITTED);

  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  SetOutput(request, true);
  EXPECT_NE(AdmitVulkanColorOperation(request, facts),
            VulkanColorOperationAdmission::ADMITTED);
}
