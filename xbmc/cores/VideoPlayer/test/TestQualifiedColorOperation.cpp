/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/QualifiedColorOperation.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboQualifiedColorOperation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"

#include <optional>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;
using Kind = QualifiedColorOperationKind;

namespace
{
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
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  return request;
}

void SetOutput(VideoColorRenderRequest& request, bool pq)
{
  request.desiredOutput.encoding = pq ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = pq ? VideoOutputMode::HDR_PQ : VideoOutputMode::SDR;
  // A PQ output is valid only with the display luminance it is adapted to.
  request.desiredOutput.renderTarget.peakLuminanceNits =
      pq ? std::optional<float>{1000.0F} : std::nullopt;
  request.desiredOutput.renderTarget.luminanceSource =
      pq ? HdrOutputLuminanceSource::ACTIVE_DISPLAY : HdrOutputLuminanceSource::NONE;
}

bool AnyContractAdmits(const VideoColorRenderRequest& request)
{
  return IsS06SdrProcessingAdmitted(request) || IsS081StaticProcessingAdmitted(request) ||
         IsS082Hdr10PlusOrHlgProcessingAdmitted(request) ||
         IsS083DolbyVisionProcessingAdmitted(request) ||
         IsS084DolbyVisionFelProcessingAdmitted(request);
}
} // namespace

TEST(TestQualifiedColorOperation, ClassifiesExactlyWhatTheSharedContractsAdmit)
{
  const VideoSourceClassification sources[] = {
      VideoSourceClassification::UNKNOWN,       VideoSourceClassification::SDR,
      VideoSourceClassification::HDR10,         VideoSourceClassification::HLG,
      VideoSourceClassification::HDR10_PLUS,    VideoSourceClassification::DOLBY_VISION_PROFILE_5,
      VideoSourceClassification::DOLBY_VISION_PROFILE_7,
      VideoSourceClassification::DOLBY_VISION_PROFILE_8_1};
  const ToneMapMode toneMaps[] = {ToneMapMode::NONE, ToneMapMode::HDR_TO_SDR,
                                  ToneMapMode::HLG_TO_SDR, ToneMapMode::HLG_TO_PQ};
  const VideoColorMapMode colorMaps[] = {VideoColorMapMode::LIBPLACEBO_DEFAULTS,
                                         VideoColorMapMode::DISPLAY_PEAK_ADAPTATION,
                                         VideoColorMapMode::EXPLICIT_TONE_MAP};
  const DynamicMetadataMode dynamics[] = {DynamicMetadataMode::NONE, DynamicMetadataMode::PROCESS,
                                          DynamicMetadataMode::RETAIN_ONLY};
  int admitted = 0;
  int admittedPq = 0;
  int checked = 0;
  for (const auto source : sources)
    for (const bool pq : {false, true})
      for (const auto toneMap : toneMaps)
        for (const auto colorMap : colorMaps)
          for (const auto dynamic : dynamics)
            for (const bool peak : {false, true})
            {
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
                  peak ? VideoPeakDetectionMode::ENABLED : VideoPeakDetectionMode::DISABLED;

              const auto classified = ClassifyQualifiedColorOperation(request);
              ++checked;
              ASSERT_EQ(classified.has_value(), AnyContractAdmits(request))
                  << "source=" << static_cast<int>(source) << " pq=" << pq
                  << " toneMap=" << static_cast<int>(toneMap)
                  << " colorMap=" << static_cast<int>(colorMap)
                  << " dynamic=" << static_cast<int>(dynamic) << " peak=" << peak;
              if (!classified)
                continue;
              ++admitted;
              if (pq)
                ++admittedPq;
              EXPECT_TRUE(classified->IsValid());
              EXPECT_EQ(classified->peakDetection, peak && classified->kind != Kind::SDR_PROCESSED &&
                                                       classified->kind !=
                                                           Kind::SDR_TO_PQ_REFERENCE_WHITE);
            }
  EXPECT_GT(admitted, 0) << "the matrix must exercise admitted shapes, not only rejections";
  EXPECT_GT(admittedPq, 0) << "and admitted PQ shapes, not only SDR ones";
  EXPECT_GT(checked, admitted);
}

TEST(TestQualifiedColorOperation, Hdr10ShapesLandOnTheirCatalogueEntries)
{
  auto toneMap = BaseRequest();
  toneMap.source.classification = VideoSourceClassification::HDR10;
  toneMap.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  toneMap.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  toneMap.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  toneMap.processing.colorMap.toneMapParameter = 1.0;
  EXPECT_EQ(ClassifyQualifiedColorOperation(toneMap),
            std::optional(QualifiedColorOperation{Kind::HDR10_TO_SDR, false}));
  toneMap.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  EXPECT_EQ(ClassifyQualifiedColorOperation(toneMap),
            std::optional(QualifiedColorOperation{Kind::HDR10_TO_SDR, true}));

  auto pq = BaseRequest();
  pq.source.classification = VideoSourceClassification::HDR10;
  SetOutput(pq, true);
  pq.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  // S081 admits the PQ display adaptation with and without peak detection; whether an executor
  // runs either variant (Vulkan requires its own HDR10 signal containment) is its declared set.
  EXPECT_TRUE(IsS081StaticProcessingAdmitted(pq));
  EXPECT_EQ(ClassifyQualifiedColorOperation(pq),
            std::optional(QualifiedColorOperation{Kind::HDR10_TO_PQ, false}));
  pq.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  EXPECT_TRUE(IsS081StaticProcessingAdmitted(pq));
  EXPECT_EQ(ClassifyQualifiedColorOperation(pq),
            std::optional(QualifiedColorOperation{Kind::HDR10_TO_PQ, true}));
}

TEST(TestQualifiedColorOperation, SetRecordsKindsAndModifiersIndependently)
{
  QualifiedColorOperationSet set;
  EXPECT_TRUE(set.IsEmpty());
  set.Add(Kind::HDR10_TO_PQ, false);
  EXPECT_TRUE(set.Contains({Kind::HDR10_TO_PQ, false}));
  EXPECT_FALSE(set.Contains({Kind::HDR10_TO_PQ, true}))
      << "admitting an operation does not admit it with peak detection";
  EXPECT_TRUE(set.ContainsKind(Kind::HDR10_TO_PQ));
  EXPECT_FALSE(set.ContainsKind(Kind::HDR10_TO_SDR));
  EXPECT_FALSE(set.AdmitsPeakDetection());
  set.Add(Kind::HDR10_TO_SDR, true);
  EXPECT_TRUE(set.AdmitsPeakDetection());
  EXPECT_FALSE(set.Contains({Kind::COUNT, false})) << "an invalid operation is never admitted";
}
