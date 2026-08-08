/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/WindowsColorExecution.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{

VideoSourceColorState MakeSource(VideoSourceClassification classification,
                                 AVColorPrimaries primaries,
                                 AVColorTransferCharacteristic transfer)
{
  VideoSourceColorState source;
  source.classification = classification;
  source.encoding = {primaries, transfer,
                     primaries == AVCOL_PRI_BT2020 ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709,
                     VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};

  source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  source.layout.decodedWidth = 1920;
  source.layout.decodedHeight = 1088;
  source.layout.cropBottom = 8;
  source.layout.visibleWidth = 1920;
  source.layout.visibleHeight = 1080;
  source.layout.codedWidth = 1920;
  source.layout.codedHeight = 1088;
  source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  source.layout.planeCount = 2;
  source.layout.sampleDepth = 10;
  source.layout.storageDepth = 16;
  source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};

  return source;
}

VideoOutputColorState SdrOutput()
{
  VideoOutputColorState output;
  output.encoding = OutputEncoding::SDR_BT709;
  output.mode = VideoOutputMode::SDR;
  return output;
}

VideoOutputColorState PqOutput()
{
  VideoOutputColorState output;
  output.encoding = OutputEncoding::PQ_BT2020;
  output.mode = VideoOutputMode::HDR_PQ;
  output.renderTarget.peakLuminanceNits = 1000.0F;
  output.renderTarget.luminanceSource = HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  return output;
}

VideoColorRenderRequest QualifiedHdrToSdrRequest()
{
  VideoColorRenderRequest request;
  request.identity = {2, 3, 4};
  request.handle = {1, 5};
  request.rendererGeneration = 6;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.safeFallbackExecution = SafeFallbackExecution::NONE;
  request.reason = PolicyReason::NONE;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.source =
      MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084);
  request.visibleCrop.bottom = 8;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 1.25;
  request.desiredOutput = SdrOutput();
  return request;
}

} // namespace

TEST(TestWindowsColorExecution, AcceptsDirectSdrWithoutHdrProcessing)
{
  const auto source = MakeSource(VideoSourceClassification::SDR, AVCOL_PRI_BT709, AVCOL_TRC_BT709);
  const auto output = SdrOutput();

  const auto result = ResolveWindowsDirectColorExecution(source, output);

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(result.plan->mode, WindowsColorExecutionMode::DIRECT_SDR);
  EXPECT_EQ(result.plan->toneMapMethod, VideoToneMapMethod::OFF);
}

TEST(TestWindowsColorExecution, AcceptsDirectHdr10WithEquivalentOwnedMetadata)
{
  auto source = MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084);
  source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};

  auto output = PqOutput();
  output.outputSignal.decision = OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  output.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  output.outputSignal.staticMetadata = source.staticMetadata;

  const auto result = ResolveWindowsDirectColorExecution(source, output);

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(result.plan->mode, WindowsColorExecutionMode::DIRECT_HDR10);
  EXPECT_TRUE(HasSameWindowsColorOutputState(result.plan->output, output));
}

TEST(TestWindowsColorExecution, RejectsDirectHdrToSdrWithoutQualifiedProcessing)
{
  const auto source =
      MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084);

  const auto result = ResolveWindowsDirectColorExecution(source, SdrOutput());

  EXPECT_EQ(result.status, WindowsColorExecutionStatus::UNSUPPORTED_DIRECT_SOURCE);
  EXPECT_FALSE(result.plan);
}

TEST(TestWindowsColorExecution, QualifiedHdrToSdrRetainsExactToneMapContract)
{
  const auto request = QualifiedHdrToSdrRequest();

  ASSERT_TRUE(ValidateVideoColorRenderRequestTransport(request, request.handle, request.identity));

  const auto result = ResolveWindowsQualifiedColorExecution(request, request.desiredOutput,
                                                            request.handle, request.identity);

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(result.plan->mode, WindowsColorExecutionMode::HDR_TO_SDR);
  EXPECT_EQ(result.plan->toneMapMethod, VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(result.plan->toneMapParameter, 1.25);
}

TEST(TestWindowsColorExecution, QualifiedExecutionRejectsSignalRequestMismatch)
{
  const auto request = QualifiedHdrToSdrRequest();

  const auto result =
      ResolveWindowsQualifiedColorExecution(request, PqOutput(), request.handle, request.identity);

  EXPECT_EQ(result.status, WindowsColorExecutionStatus::SIGNAL_REQUEST_MISMATCH);
  EXPECT_FALSE(result.plan);
}

TEST(TestWindowsColorExecution, QualifiedExecutionRejectsStaleHandleAndIdentity)
{
  const auto request = QualifiedHdrToSdrRequest();

  auto staleHandle = request.handle;
  ++staleHandle.generation;
  auto result = ResolveWindowsQualifiedColorExecution(request, request.desiredOutput, staleHandle,
                                                      request.identity);
  EXPECT_EQ(result.status, WindowsColorExecutionStatus::INVALID_REQUEST);

  auto staleIdentity = request.identity;
  ++staleIdentity.sequence;
  result = ResolveWindowsQualifiedColorExecution(request, request.desiredOutput, request.handle,
                                                 staleIdentity);
  EXPECT_EQ(result.status, WindowsColorExecutionStatus::INVALID_REQUEST);
}

TEST(TestWindowsColorExecution, RejectsHlgToPqUntilDerivedMetadataIsExplicit)
{
  auto request = QualifiedHdrToSdrRequest();
  request.source =
      MakeSource(VideoSourceClassification::HLG, AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67);
  request.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  request.processing.colorMap = {VideoColorMapMode::DISPLAY_PEAK_ADAPTATION};
  request.desiredOutput = PqOutput();

  ASSERT_TRUE(ValidateVideoColorRenderRequestTransport(request, request.handle, request.identity));

  const auto result = ResolveWindowsQualifiedColorExecution(request, request.desiredOutput,
                                                            request.handle, request.identity);

  EXPECT_EQ(result.status, WindowsColorExecutionStatus::UNSUPPORTED_PROCESSING);
  EXPECT_FALSE(result.plan);
}

TEST(TestWindowsColorExecution, RejectsContradictoryOutputEncodingAndMode)
{
  auto output = PqOutput();
  output.mode = VideoOutputMode::SDR;

  EXPECT_FALSE(IsWindowsColorOutputSignalSupported(output));

  const auto source =
      MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084);
  const auto result = ResolveWindowsDirectColorExecution(source, output);
  EXPECT_EQ(result.status, WindowsColorExecutionStatus::INVALID_OUTPUT);
}

TEST(TestWindowsColorExecution, OutputComparisonIncludesStaticMetadata)
{
  auto first = PqOutput();
  first.outputSignal.decision = OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  first.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  first.outputSignal.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};

  auto second = first;
  EXPECT_TRUE(HasSameWindowsColorOutputState(first, second));

  second.outputSignal.staticMetadata.contentLight = VideoContentLightMetadata{1200, 400};
  EXPECT_FALSE(HasSameWindowsColorOutputState(first, second));
}
