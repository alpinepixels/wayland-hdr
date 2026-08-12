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
  request.rendererExecutionGeneration = 9;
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

WindowsColorExecutionBinding DirectSdrBinding()
{
  return {{1, 5}, {2, 3, 4}, {WindowsColorExecutionMode::DIRECT_SDR, SdrOutput(),
                               VideoToneMapMethod::OFF, 1.0}};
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

TEST(TestWindowsColorExecution, CommonQualifiedAdmissionBindsExactRequestLifetime)
{
  const auto request = QualifiedHdrToSdrRequest();
  const auto admission =
      AdmitWindowsQualifiedExecution(request, request.desiredOutput,
                                     request.rendererExecutionGeneration);

  ASSERT_TRUE(admission.IsAccepted());
  EXPECT_EQ(admission.disposition, RendererQualifiedExecutionDisposition::EXACT_EXECUTION);
  EXPECT_EQ(admission.handle, request.handle);
  EXPECT_EQ(admission.identity.sequence, request.identity.sequence);
  EXPECT_EQ(admission.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(admission.rendererExecutionGeneration, request.rendererExecutionGeneration);
}

TEST(TestWindowsColorExecution, CommonQualifiedAdmissionRejectsStaleLifetimeAndDirectTransport)
{
  auto request = QualifiedHdrToSdrRequest();
  EXPECT_EQ(AdmitWindowsQualifiedExecution(request, request.desiredOutput, 0).rejection,
            RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_EQ(AdmitWindowsQualifiedExecution(request, request.desiredOutput,
                                           request.rendererExecutionGeneration + 1)
                .rejection,
            RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);

  request.execution = ColorExecutionDisposition::DIRECT;
  EXPECT_EQ(AdmitWindowsQualifiedExecution(request, request.desiredOutput,
                                           request.rendererExecutionGeneration)
                .rejection,
            RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

TEST(TestWindowsColorExecution, CommonQualifiedAdmissionRejectsUnsupportedRetainedPlan)
{
  auto request = QualifiedHdrToSdrRequest();
  request.source =
      MakeSource(VideoSourceClassification::HLG, AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67);
  request.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  request.processing.colorMap = {VideoColorMapMode::DISPLAY_PEAK_ADAPTATION};
  request.desiredOutput = PqOutput();

  EXPECT_EQ(AdmitWindowsQualifiedExecution(request, request.desiredOutput,
                                           request.rendererExecutionGeneration)
                .rejection,
            RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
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

TEST(TestWindowsColorExecution, QualifiedHlgToPqRetainsExactExecutionContract)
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

  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(result.plan->mode, WindowsColorExecutionMode::HLG_TO_PQ);
  EXPECT_EQ(result.plan->output.encoding, OutputEncoding::PQ_BT2020);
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

TEST(TestWindowsColorExecution, ExactBindingBindsAndResolves)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();

  EXPECT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);
  const auto plan = bindings.Lookup(binding.handle, binding.identity);
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->mode, WindowsColorExecutionMode::DIRECT_SDR);
}

TEST(TestWindowsColorExecution, OccupiedBindingCannotBeReplaced)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  auto replacement = binding;
  replacement.plan.mode = WindowsColorExecutionMode::HDR_TO_SDR;
  EXPECT_EQ(bindings.Bind(replacement), WindowsColorExecutionBindingStatus::OCCUPIED);

  const auto plan = bindings.Lookup(binding.handle, binding.identity);
  ASSERT_TRUE(plan);
  EXPECT_EQ(plan->mode, WindowsColorExecutionMode::DIRECT_SDR);
}

TEST(TestWindowsColorExecution, StaleHandleAndIdentityCannotResolveCurrentBinding)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  auto staleHandle = binding.handle;
  ++staleHandle.generation;
  EXPECT_FALSE(bindings.Lookup(staleHandle, binding.identity));

  auto staleIdentity = binding.identity;
  ++staleIdentity.sequence;
  EXPECT_FALSE(bindings.Lookup(binding.handle, staleIdentity));
}

TEST(TestWindowsColorExecution, QualifiedBindingCannotResolveAcrossRendererLifetime)
{
  WindowsColorExecutionBindings bindings{4};
  auto binding = DirectSdrBinding();
  binding.rendererGeneration = 6;
  binding.rendererExecutionGeneration = 9;
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  EXPECT_TRUE(bindings.Lookup(binding.handle, binding.identity, 9));
  EXPECT_FALSE(bindings.Lookup(binding.handle, binding.identity, 10));
  EXPECT_FALSE(bindings.Lookup(binding.handle, binding.identity));
}

TEST(TestWindowsColorExecution, StaleBindingClearCannotClearCurrentBinding)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  auto staleHandle = binding.handle;
  ++staleHandle.generation;
  EXPECT_EQ(bindings.Clear(staleHandle, binding.identity),
            WindowsColorExecutionBindingStatus::STALE_BINDING);

  auto staleIdentity = binding.identity;
  ++staleIdentity.sequence;
  EXPECT_EQ(bindings.Clear(binding.handle, staleIdentity),
            WindowsColorExecutionBindingStatus::STALE_BINDING);
  EXPECT_TRUE(bindings.Lookup(binding.handle, binding.identity));
}

TEST(TestWindowsColorExecution, ExactBindingClearTerminatesLifetime)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  EXPECT_EQ(bindings.Clear(binding.handle, binding.identity),
            WindowsColorExecutionBindingStatus::CLEARED);
  EXPECT_FALSE(bindings.Lookup(binding.handle, binding.identity));
}

TEST(TestWindowsColorExecution, InvalidBindingHandleAndIdentityAreRejected)
{
  WindowsColorExecutionBindings bindings{4};
  auto invalidHandle = DirectSdrBinding();
  invalidHandle.handle = {-1, 5};
  EXPECT_EQ(bindings.Bind(invalidHandle), WindowsColorExecutionBindingStatus::INVALID_HANDLE);

  auto invalidIdentity = DirectSdrBinding();
  invalidIdentity.identity.Reset();
  EXPECT_EQ(bindings.Bind(invalidIdentity), WindowsColorExecutionBindingStatus::INVALID_IDENTITY);
}

TEST(TestWindowsColorExecution, FailedBackendSubmissionCanClearProvisionalBinding)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  ASSERT_EQ(bindings.Bind(binding), WindowsColorExecutionBindingStatus::BOUND);

  // This is the platform-neutral half of CWinRenderer's backend-rejection
  // path: no retained execution authority survives a rejected submission.
  ASSERT_EQ(bindings.Clear(binding.handle, binding.identity),
            WindowsColorExecutionBindingStatus::CLEARED);
  EXPECT_FALSE(bindings.Lookup(binding.handle, binding.identity));
}

TEST(TestWindowsColorExecution, DirectSdrIntentDisablesHdrToneMapAndMetadata)
{
  const WindowsColorExecutionPlan plan{WindowsColorExecutionMode::DIRECT_SDR, SdrOutput(),
                                       VideoToneMapMethod::OFF, 1.0};

  const auto result = ResolveWindowsColorExecutionIntent(plan);
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_FALSE(result.intent->hdrOutput);
  EXPECT_FALSE(result.intent->toneMapping);
  EXPECT_FALSE(result.intent->hlgToPq);
  EXPECT_EQ(result.intent->metadataAuthority, WindowsColorExecutionMetadataAuthority::NONE);
}

TEST(TestWindowsColorExecution, DirectHdr10IntentAllowsOnlyEquivalentSourceMetadata)
{
  auto output = PqOutput();
  output.outputSignal.decision = OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE;
  output.outputSignal.equivalence = OutputMetadataEquivalence::PROVEN_SOURCE;
  output.outputSignal.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  const WindowsColorExecutionPlan plan{WindowsColorExecutionMode::DIRECT_HDR10, output,
                                       VideoToneMapMethod::OFF, 1.0};

  const auto result = ResolveWindowsColorExecutionIntent(plan);
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_TRUE(result.intent->hdrOutput);
  EXPECT_FALSE(result.intent->toneMapping);
  EXPECT_EQ(result.intent->metadataAuthority,
            WindowsColorExecutionMetadataAuthority::DIRECT_SOURCE_EQUIVALENT);
  ASSERT_TRUE(result.intent->outputStaticMetadata);
  EXPECT_TRUE(HasSameStaticHdrMetadata(*result.intent->outputStaticMetadata,
                                       output.outputSignal.staticMetadata));
}

TEST(TestWindowsColorExecution, DirectHdr10IntentOmitsMetadataWithoutExplicitAuthority)
{
  const WindowsColorExecutionPlan plan{WindowsColorExecutionMode::DIRECT_HDR10, PqOutput(),
                                       VideoToneMapMethod::OFF, 1.0};

  const auto result = ResolveWindowsColorExecutionIntent(plan);
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_TRUE(result.intent->hdrOutput);
  EXPECT_EQ(result.intent->metadataAuthority, WindowsColorExecutionMetadataAuthority::NONE);
  EXPECT_FALSE(result.intent->outputStaticMetadata);
}

TEST(TestWindowsColorExecution, DirectHdr10SourceMetadataCannotBypassOutputOmission)
{
  auto source = MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020,
                           AVCOL_TRC_SMPTE2084);
  source.staticMetadata.contentLight = VideoContentLightMetadata{4000, 1000};

  const auto execution = ResolveWindowsDirectColorExecution(source, PqOutput());
  ASSERT_TRUE(execution.IsAccepted());

  const auto intent = ResolveWindowsColorExecutionIntent(*execution.plan);
  ASSERT_TRUE(intent.IsAccepted());
  EXPECT_EQ(intent.intent->metadataAuthority, WindowsColorExecutionMetadataAuthority::NONE);
  EXPECT_FALSE(intent.intent->outputStaticMetadata);
}

TEST(TestWindowsColorExecution, HdrToSdrIntentRetainsExactToneMapWithoutMetadata)
{
  const auto request = QualifiedHdrToSdrRequest();
  const auto execution = ResolveWindowsQualifiedColorExecution(
      request, request.desiredOutput, request.handle, request.identity);
  ASSERT_TRUE(execution.IsAccepted());

  const auto result = ResolveWindowsColorExecutionIntent(*execution.plan);
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_FALSE(result.intent->hdrOutput);
  EXPECT_TRUE(result.intent->toneMapping);
  EXPECT_EQ(result.intent->toneMapMethod, VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(result.intent->toneMapParameter, 1.25);
  EXPECT_EQ(result.intent->metadataAuthority, WindowsColorExecutionMetadataAuthority::NONE);
  EXPECT_FALSE(result.intent->outputStaticMetadata);
}

TEST(TestWindowsColorExecution, HlgToPqRejectsUntilExactOutputTargetProcessingIsImplemented)
{
  auto request = QualifiedHdrToSdrRequest();
  request.source =
      MakeSource(VideoSourceClassification::HLG, AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67);
  request.processing.toneMap = ToneMapMode::HLG_TO_PQ;
  request.processing.colorMap = {VideoColorMapMode::DISPLAY_PEAK_ADAPTATION};
  request.desiredOutput = PqOutput();
  const auto execution = ResolveWindowsQualifiedColorExecution(
      request, request.desiredOutput, request.handle, request.identity);
  ASSERT_TRUE(execution.IsAccepted());

  const auto result = ResolveWindowsColorExecutionIntent(*execution.plan);
  EXPECT_EQ(result.status, WindowsColorExecutionIntentStatus::UNSUPPORTED_EXECUTION);
  EXPECT_FALSE(result.intent);
}

TEST(TestWindowsColorExecution, ContradictoryAndUnknownPlansAreRejected)
{
  WindowsColorExecutionPlan contradictory{WindowsColorExecutionMode::DIRECT_SDR, PqOutput(),
                                          VideoToneMapMethod::OFF, 1.0};
  EXPECT_EQ(ResolveWindowsColorExecutionIntent(contradictory).status,
            WindowsColorExecutionIntentStatus::INVALID_PLAN);

  auto unsupported = contradictory;
  unsupported.mode = static_cast<WindowsColorExecutionMode>(99);
  EXPECT_EQ(ResolveWindowsColorExecutionIntent(unsupported).status,
            WindowsColorExecutionIntentStatus::UNSUPPORTED_EXECUTION);
}

TEST(TestWindowsColorExecution, OutputTargetLuminanceCannotInventHdr10Metadata)
{
  auto source = MakeSource(VideoSourceClassification::HDR10, AVCOL_PRI_BT2020,
                           AVCOL_TRC_SMPTE2084);
  const auto execution = ResolveWindowsDirectColorExecution(source, PqOutput());
  ASSERT_TRUE(execution.IsAccepted());
  ASSERT_TRUE(execution.plan->output.renderTarget.peakLuminanceNits);

  const auto intent = ResolveWindowsColorExecutionIntent(*execution.plan);
  ASSERT_TRUE(intent.IsAccepted());
  EXPECT_FALSE(intent.intent->outputStaticMetadata);
  EXPECT_EQ(intent.intent->metadataAuthority, WindowsColorExecutionMetadataAuthority::NONE);
}

TEST(TestWindowsColorExecution, MissingBindingCannotProduceExecutionIntent)
{
  WindowsColorExecutionBindings bindings{4};
  const auto binding = DirectSdrBinding();
  EXPECT_FALSE(bindings.Lookup(binding.handle, binding.identity));
}
