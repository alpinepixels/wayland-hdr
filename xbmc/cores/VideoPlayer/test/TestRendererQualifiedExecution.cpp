/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/test/RendererExecutionGenerationTestAccess.h"

#include <gtest/gtest.h>

#include <optional>
#include <type_traits>
#include <utility>
namespace
{
static_assert(!std::is_copy_constructible_v<
              KODI::VIDEO::RendererQualifiedExecutionAdmission>);
static_assert(std::is_nothrow_move_constructible_v<
              KODI::VIDEO::RendererQualifiedExecutionAdmission>);

class CTestRenderMsg final : public IRenderMsg
{
protected:
  void VideoParamsChange() override {}
  void GetDebugInfo(std::string&, std::string&, std::string&) override {}
  void UpdateClockSync(bool) override {}
  void UpdateRenderInfo(CRenderInfo&) override {}
  void UpdateRenderBuffers(int, int, int) override {}
  void UpdateGuiRender(bool) override {}
  void UpdateVideoRender(bool) override {}
  CVideoSettings GetVideoSettings() const override { return {}; }
};

class CLegacyTwoArgumentRenderer : public CBaseRenderer
{
public:
  using CBaseRenderer::SubmitVideoPicture;

  bool Configure(const VideoPicture&, float, unsigned int) override { return true; }
  bool IsConfigured() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture&,
                                              const RenderFrameHandle&) override
  {
    ++directSubmissionCalls;
    return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
  }
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override {}
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  void ReleaseBuffer(int) override {}
  bool NeedBuffer(int) override { return false; }
  bool IsGuiLayer() override { return false; }
  bool ConfigChanged(const VideoPicture&) override { return false; }
  CRenderInfo GetRenderInfo() override { return {}; }
  bool Supports(ERENDERFEATURE) const override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }
  bool SupportsMultiPassRendering() override { return false; }

  int directSubmissionCalls{0};
};

class CExplicitLegacyCompatibilityRenderer final : public CLegacyTwoArgumentRenderer
{
public:
  using CLegacyTwoArgumentRenderer::SubmitVideoPicture;

  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return KODI::VIDEO::RendererQualifiedExecutionClass::EXPLICIT_LEGACY_COMPATIBILITY;
  }
};

class CExecutionGenerationRenderer final : public CBaseRenderer
{
public:
  bool Configure(const VideoPicture&, float, unsigned int) override { return true; }
  bool IsConfigured() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture&,
                                              const RenderFrameHandle&) override
  {
    return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
  }
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override {}
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  void ReleaseBuffer(int) override {}
  bool NeedBuffer(int) override { return false; }
  bool IsGuiLayer() override { return false; }
  bool ConfigChanged(const VideoPicture&) override { return false; }
  CRenderInfo GetRenderInfo() override { return {}; }
  bool Supports(ERENDERFEATURE) const override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }
  bool SupportsMultiPassRendering() override { return false; }

  uint64_t ExecutionGeneration() const { return GetRendererExecutionGeneration(); }

  bool RetainQualifiedRequest(const KODI::VIDEO::VideoColorRenderRequest& request)
  {
    if (request.rendererExecutionGeneration == 0 ||
        request.rendererExecutionGeneration != GetRendererExecutionGeneration())
      return false;
    retainedRequest = request;
    return true;
  }

  bool ExecuteRetainedRequest() const
  {
    return retainedRequest.has_value() &&
           retainedRequest->rendererExecutionGeneration != 0 &&
           retainedRequest->rendererExecutionGeneration == GetRendererExecutionGeneration();
  }

private:
  std::optional<KODI::VIDEO::VideoColorRenderRequest> retainedRequest;
};


KODI::VIDEO::VideoColorRenderRequest QualifiedRequest(uint64_t rendererGeneration = 7)
{
  KODI::VIDEO::VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 5};
  request.rendererGeneration = rendererGeneration;
  request.rendererExecutionGeneration = 19;
  request.displayGeneration = 11;
  request.settingsGeneration = 13;
  request.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  request.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  request.reason = KODI::VIDEO::PolicyReason::NONE;
  return request;
}

KODI::VIDEO::VideoColorRenderRequest LinuxQualifiedRequest()
{
  using namespace KODI::VIDEO;

  auto request = QualifiedRequest();
  request.source.classification = VideoSourceClassification::HDR10;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 1920;
  request.source.layout.decodedHeight = 1088;
  request.source.layout.cropBottom = 8;
  request.source.layout.visibleWidth = 1920;
  request.source.layout.visibleHeight = 1080;
  request.source.layout.codedWidth = 1920;
  request.source.layout.codedHeight = 1088;
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.visibleCrop.bottom = 8;
  request.importedLayout = {
      2, 2, {{{1, 0, 0}, {2, 1, 1}, {}}}, {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 1.25;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  return request;
}

KODI::VIDEO::QualifiedVideoExecution DirectExecution(uint64_t executionGeneration = 19)
{
  using namespace KODI::VIDEO;
  const auto process = LinuxQualifiedRequest();
  DirectVideoExecutionAuthorization direct;
  direct.identity = process.identity;
  direct.handle = process.handle;
  direct.source = process.source;
  direct.source.classification = VideoSourceClassification::SDR;
  direct.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                            VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  direct.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  direct.desiredOutput.mode = VideoOutputMode::SDR;
  direct.disposition = PolicyDisposition::SUPPORTED;
  direct.execution = ColorExecutionDisposition::DIRECT;
  direct.reason = PolicyReason::NONE;
  direct.rendererGeneration = process.rendererGeneration;
  direct.rendererExecutionGeneration = executionGeneration;
  direct.displayGeneration = process.displayGeneration;
  direct.settingsGeneration = process.settingsGeneration;
  direct.visibleCrop = process.visibleCrop;
  return QualifiedVideoExecution::Direct(std::move(direct));
}

} // unnamed namespace

TEST(TestRendererQualifiedExecution, LegacyDirectSubmissionRemainsAvailable)
{
  CLegacyTwoArgumentRenderer renderer;
  EXPECT_EQ(renderer.GetQualifiedExecutionClass(),
            KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY);
  VideoPicture picture;
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, RenderFrameHandle{0, 5}).status,
            RendererSubmissionStatus::ACCEPTED);
  EXPECT_EQ(renderer.directSubmissionCalls, 1);
}

TEST(TestRendererQualifiedExecution, AdmissionTokenOverloadPreservesLegacyDirectDispatch)
{
  CLegacyTwoArgumentRenderer renderer;
  auto execution = DirectExecution();
  ASSERT_TRUE(execution.IsGenerationQualified());
  const auto handle = *execution.Handle();
  VideoPicture picture;
  picture.identity = *execution.Identity();

  KODI::VIDEO::RendererQualifiedExecutionAdmission admission;
  admission.disposition = KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION;
  admission.rejection = KODI::VIDEO::RendererQualifiedExecutionRejection::NONE;
  admission.identity = *execution.Identity();
  admission.handle = handle;
  admission.rendererGeneration = execution.DirectAuthorization()->rendererGeneration;
  admission.rendererExecutionGeneration = execution.RendererExecutionGeneration();

  const auto result = renderer.SubmitVideoPicture(picture, handle, execution, std::move(admission));
  EXPECT_EQ(result.status, RendererSubmissionStatus::ACCEPTED);
  EXPECT_EQ(renderer.directSubmissionCalls, 1);
}

TEST(TestRendererQualifiedExecution, DirectTransportIsExactAndDoesNotFabricateProcessorRequest)
{
  const auto execution = DirectExecution();
  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_NE(execution.DirectAuthorization(), nullptr);
  EXPECT_EQ(execution.ProcessRequest(), nullptr);
  EXPECT_EQ(execution.DirectAuthorization()->identity.sequence, 2U);
  EXPECT_EQ(execution.DirectAuthorization()->handle.generation, 5U);
  EXPECT_EQ(execution.RendererExecutionGeneration(), 19U);
  EXPECT_TRUE(KODI::VIDEO::AdmitDirectVideoExecution(execution).IsAccepted());
}

TEST(TestRendererQualifiedExecution, DirectAuthorizationProjectsExactPolicyIntoRenderRequest)
{
  using namespace KODI::VIDEO;
  auto execution = DirectExecution();
  auto* direct = std::get_if<DirectVideoExecutionAuthorization>(&execution.value);
  ASSERT_NE(direct, nullptr);

  direct->processing = {ProcessingPath::DIRECT, DolbyVisionReshapeMode::OPTIONAL_SKIP,
                        ToneMapMode::NONE, DynamicMetadataMode::RETAIN_ONLY};
  direct->processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  direct->processing.fallback = {VideoColorFallbackMode::COMPATIBLE_DV_BASE,
                                 VideoColorFallbackTrigger::RENDER_FAILURE};

  const auto request = direct->ToRenderRequest();
  EXPECT_EQ(request.identity.epoch, direct->identity.epoch);
  EXPECT_EQ(request.identity.sequence, direct->identity.sequence);
  EXPECT_EQ(request.identity.timelineGeneration, direct->identity.timelineGeneration);
  EXPECT_EQ(request.handle, direct->handle);
  EXPECT_EQ(request.processing.path, ProcessingPath::DIRECT);
  EXPECT_EQ(request.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(request.processing.toneMap, ToneMapMode::NONE);
  EXPECT_EQ(request.processing.dynamicMetadata, DynamicMetadataMode::RETAIN_ONLY);
  EXPECT_EQ(request.processing.fallback.mode, VideoColorFallbackMode::COMPATIBLE_DV_BASE);
  EXPECT_EQ(request.processing.fallback.allowedTriggers,
            VideoColorFallbackTrigger::RENDER_FAILURE);
  EXPECT_EQ(request.desiredOutput.encoding, direct->desiredOutput.encoding);
  EXPECT_EQ(request.rendererGeneration, direct->rendererGeneration);
  EXPECT_EQ(request.rendererExecutionGeneration, direct->rendererExecutionGeneration);
  EXPECT_EQ(request.displayGeneration, direct->displayGeneration);
  EXPECT_EQ(request.settingsGeneration, direct->settingsGeneration);
}

TEST(TestRendererQualifiedExecution, ProcessTransportRetainsToneMapDolbyAndDynamicPolicy)
{
  using namespace KODI::VIDEO;
  auto request = LinuxQualifiedRequest();
  request.processing = {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::REQUIRED,
                        ToneMapMode::HDR_TO_SDR, DynamicMetadataMode::PROCESS};
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 2.25;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::ENABLED;
  request.processing.fallback = {VideoColorFallbackMode::STATIC_HDR10,
                                 VideoColorFallbackTrigger::METADATA_MAPPING_FAILURE};

  const auto execution = QualifiedVideoExecution::Process(request);
  ASSERT_NE(execution.ProcessRequest(), nullptr);
  EXPECT_EQ(execution.ProcessRequest()->processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_EQ(execution.ProcessRequest()->processing.dolbyVisionReshape,
            DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(execution.ProcessRequest()->processing.toneMap, ToneMapMode::HDR_TO_SDR);
  EXPECT_EQ(execution.ProcessRequest()->processing.dynamicMetadata,
            DynamicMetadataMode::PROCESS);
  EXPECT_EQ(execution.ProcessRequest()->processing.colorMap.toneMapMethod,
            VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(execution.ProcessRequest()->processing.colorMap.toneMapParameter, 2.25);
  EXPECT_EQ(execution.ProcessRequest()->processing.colorMap.peakDetection,
            VideoPeakDetectionMode::ENABLED);
  EXPECT_EQ(execution.ProcessRequest()->processing.fallback.mode,
            VideoColorFallbackMode::STATIC_HDR10);
  EXPECT_EQ(execution.ProcessRequest()->settingsGeneration, request.settingsGeneration);
}

TEST(TestRendererQualifiedExecution, FieldRequirementsSurviveDirectAndProcessedTransport)
{
  using namespace KODI::VIDEO;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, false);
  const auto executionScan = MakeVideoExecutionScanStateFromSource(sourceScan);
  const auto temporal = MakeVideoSourceTemporalState(30000, 1001, false, false, 1);
  const auto requirement = MakeVideoFieldProcessingRequirement(
      sourceScan, executionScan, temporal, VideoScanDeinterlaceIntent::RENDER_BOB);

  auto direct = DirectExecution();
  auto* authorization = std::get_if<DirectVideoExecutionAuthorization>(&direct.value);
  ASSERT_NE(authorization, nullptr);
  authorization->scanMode = SourceScanMode::INTERLACED;
  authorization->fieldRequirement = requirement;
  ASSERT_TRUE(direct.IsGenerationQualified());
  const auto projected = authorization->ToRenderRequest();
  EXPECT_EQ(projected.fieldRequirement.sourceScan.fieldOrder,
            VideoSourceFieldOrder::BOTTOM_FIRST);
  EXPECT_EQ(projected.fieldRequirement.outputCadence, VideoFieldOutputCadence::FIELD_RATE);
  EXPECT_TRUE(projected.fieldRequirement.fieldTimestampsRequired);

  auto process = QualifiedRequest();
  process.scanMode = SourceScanMode::INTERLACED;
  process.fieldRequirement = requirement;
  auto execution = QualifiedVideoExecution::Process(process);
  ASSERT_TRUE(execution.IsGenerationQualified());
  EXPECT_EQ(execution.ProcessRequest()->fieldRequirement.sourceTemporal.frameRepeatPict, 1);
  EXPECT_EQ(execution.ProcessRequest()->fieldRequirement.fieldSequenceAvailability,
            VideoFieldFactsAvailability::NOT_PROVIDED);

  auto stale = process;
  stale.fieldRequirement.executionScan.scanOrigin = VideoSourceFactOrigin::UNRESOLVED;
  EXPECT_FALSE(QualifiedVideoExecution::Process(stale).IsGenerationQualified());
}

TEST(TestRendererQualifiedExecution,
     AuthorizedContributorRequirementsFollowOperationAndResidualContract)
{
  using namespace KODI::VIDEO;

  auto fel = QualifiedRequest();
  fel.source.dolbyVision.emplace();
  fel.source.dolbyVision->profile = 7;
  fel.source.dolbyVision->baseLayerPresent = true;
  fel.source.dolbyVision->enhancementLayerPresent = true;
  fel.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  fel.processing = {ProcessingPath::COLOR_PROCESSOR, DolbyVisionReshapeMode::REQUIRED,
                    ToneMapMode::NONE, DynamicMetadataMode::PROCESS};

  QualifiedVideoExecutionContributors felContributors;
  felContributors.primary = {41, fel.identity.timelineGeneration};
  felContributors.enhancement = {{41, fel.identity.timelineGeneration}, 3, 0.0, 0.0,
                                std::nullopt};
  const auto felExecution = QualifiedVideoExecution::Process(fel, felContributors);
  ASSERT_TRUE(felExecution.IsGenerationQualified());
  EXPECT_EQ(felExecution.resources.auxiliary.requirement,
            QualifiedVideoResourceRequirement::REQUIRED);
  EXPECT_FALSE(QualifiedVideoExecution::Process(fel).IsGenerationQualified());

  auto zeroEpochContributors = felContributors;
  zeroEpochContributors.enhancement->decoderEpoch = 0;
  EXPECT_FALSE(QualifiedVideoExecution::Process(fel, zeroEpochContributors)
                   .IsGenerationQualified());

  auto staleEnhancement = felContributors;
  staleEnhancement.enhancement->identity.timelineGeneration++;
  EXPECT_FALSE(QualifiedVideoExecution::Process(fel, staleEnhancement).IsGenerationQualified());

  auto mel = fel;
  mel.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::NONE;
  const auto melExecution = QualifiedVideoExecution::Process(mel);
  ASSERT_TRUE(melExecution.IsGenerationQualified());
  EXPECT_EQ(melExecution.resources.auxiliary.requirement,
            QualifiedVideoResourceRequirement::NONE);

  auto unsafeFallback = fel;
  unsafeFallback.disposition = PolicyDisposition::SAFE_FALLBACK;
  unsafeFallback.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  unsafeFallback.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  const auto fallbackResources = QualifiedVideoResourceSet::ForAuthorizedProcessing(
      unsafeFallback.source, unsafeFallback.processing, unsafeFallback.disposition,
      unsafeFallback.execution, unsafeFallback.safeFallbackExecution);
  EXPECT_EQ(fallbackResources.auxiliary.requirement,
            QualifiedVideoResourceRequirement::NONE);

  auto missingRequiredResource = felExecution.resources;
  missingRequiredResource.auxiliary.requirement = QualifiedVideoResourceRequirement::NONE;
  EXPECT_FALSE(QualifiedVideoExecution::Process(fel, felContributors, missingRequiredResource)
                   .IsGenerationQualified());

  auto inventedOptionalResource = melExecution.resources;
  inventedOptionalResource.auxiliary.requirement = QualifiedVideoResourceRequirement::OPTIONAL;
  EXPECT_FALSE(QualifiedVideoExecution::Process(mel, {}, inventedOptionalResource)
                   .IsGenerationQualified());
}

TEST(TestRendererQualifiedExecution, DirectTransportStaleGenerationRejectsBeforeLegacySubmission)
{
  auto execution = DirectExecution();
  auto* direct = std::get_if<KODI::VIDEO::DirectVideoExecutionAuthorization>(&execution.value);
  ASSERT_NE(direct, nullptr);
  direct->displayGeneration = 0;
  EXPECT_FALSE(execution.IsGenerationQualified());
  EXPECT_EQ(KODI::VIDEO::AdmitDirectVideoExecution(execution).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);
}

TEST(TestRendererQualifiedExecution, ExplicitLegacyClassStillFailsClosedForModernAdmission)
{
  CExplicitLegacyCompatibilityRenderer renderer;
  EXPECT_EQ(renderer.GetQualifiedExecutionClass(),
            KODI::VIDEO::RendererQualifiedExecutionClass::EXPLICIT_LEGACY_COMPATIBILITY);
  const auto admission = renderer.AdmitQualifiedExecution(QualifiedRequest());
  EXPECT_FALSE(admission.IsAccepted());
  EXPECT_EQ(admission.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::REJECTED);

  VideoPicture picture;
  const auto result = renderer.SubmitVideoPicture(picture, RenderFrameHandle{0, 5},
                                                  QualifiedRequest());
  EXPECT_EQ(result.status, RendererSubmissionStatus::UNSUPPORTED_RESOURCE);
  EXPECT_EQ(renderer.directSubmissionCalls, 0);
}

TEST(TestRendererQualifiedExecution, BaseQualifiedSubmissionRejectsWithoutCallingLegacyOverload)
{
  CLegacyTwoArgumentRenderer renderer;
  VideoPicture picture;
  const auto result = renderer.SubmitVideoPicture(picture, RenderFrameHandle{0, 5},
                                                  QualifiedRequest());
  EXPECT_EQ(result.status, RendererSubmissionStatus::UNSUPPORTED_RESOURCE);
  EXPECT_EQ(result.disposition, RendererSubmissionDisposition::CALLER_RETAINED);
  EXPECT_EQ(renderer.directSubmissionCalls, 0);
}

TEST(TestRendererQualifiedExecution, ExactAdmissionBindsTheRequestRendererGeneration)
{
  const auto request = QualifiedRequest();
  const KODI::VIDEO::RendererQualifiedExecutionCapability capability{7, true, false};
  const auto admission = KODI::VIDEO::AdmitRendererQualifiedExecution(request, capability);
  EXPECT_TRUE(admission.IsAccepted());
  EXPECT_EQ(admission.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION);
  EXPECT_EQ(admission.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(admission.rendererExecutionGeneration, request.rendererExecutionGeneration);
  EXPECT_EQ(admission.handle, request.handle);
  EXPECT_EQ(admission.identity.sequence, request.identity.sequence);
}

TEST(TestRendererQualifiedExecution, AuthorizedFallbackRequiresImmutableRequestAuthority)
{
  auto request = QualifiedRequest();
  request.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION;
  const KODI::VIDEO::RendererQualifiedExecutionCapability capability{7, false, true};
  const auto allowed = KODI::VIDEO::AdmitRendererQualifiedExecution(request, capability);
  EXPECT_TRUE(allowed.IsAccepted());
  EXPECT_EQ(allowed.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK);

  request.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::NONE;
  const auto forbidden = KODI::VIDEO::AdmitRendererQualifiedExecution(request, capability);
  EXPECT_FALSE(forbidden.IsAccepted());
  EXPECT_EQ(forbidden.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
}

TEST(TestRendererQualifiedExecution, InvalidAndStaleRequestsRejectExplicitly)
{
  const KODI::VIDEO::RendererQualifiedExecutionCapability capability{7, true, true};
  const auto invalid = KODI::VIDEO::AdmitRendererQualifiedExecution({}, capability);
  EXPECT_EQ(invalid.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);

  const auto stale = KODI::VIDEO::AdmitRendererQualifiedExecution(QualifiedRequest(8), capability);
  EXPECT_EQ(stale.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
}

TEST(TestRendererQualifiedExecution, LifecycleBindingSeparatesRendererInstancesFromCapabilities)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CExecutionGenerationRenderer first;
  CExecutionGenerationRenderer successor;

  EXPECT_EQ(first.ExecutionGeneration(), 0U);
  EXPECT_TRUE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &first));
  const uint64_t firstGeneration = first.ExecutionGeneration();
  EXPECT_NE(firstGeneration, 0U);

  auto request = QualifiedRequest();
  request.rendererExecutionGeneration = firstGeneration;
  EXPECT_TRUE(first.RetainQualifiedRequest(request));
  EXPECT_TRUE(first.ExecuteRetainedRequest());

  EXPECT_TRUE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &successor));
  const uint64_t successorGeneration = successor.ExecutionGeneration();
  EXPECT_GT(successorGeneration, firstGeneration);
  EXPECT_EQ(first.ExecutionGeneration(), firstGeneration);

  request.rendererExecutionGeneration = successorGeneration;
  EXPECT_FALSE(first.RetainQualifiedRequest(request));
  request.rendererExecutionGeneration = firstGeneration;
  EXPECT_FALSE(successor.RetainQualifiedRequest(request));
  // The detached backend retains its own lifetime binding; CRenderManager's
  // lifecycle mutex prevents it from being selected for a successor submit.
  EXPECT_TRUE(first.ExecuteRetainedRequest());

  EXPECT_TRUE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, nullptr));
}

TEST(TestRendererQualifiedExecution, UnboundExecutionGenerationFailsClosedForRetainedRequest)
{
  CExecutionGenerationRenderer renderer;
  auto request = QualifiedRequest();
  request.rendererExecutionGeneration = 0;
  EXPECT_FALSE(renderer.RetainQualifiedRequest(request));

  request.rendererExecutionGeneration = 1;
  EXPECT_FALSE(renderer.RetainQualifiedRequest(request));
}

TEST(TestRendererQualifiedExecution, ExactPackedEnhancementFactsAreImmutableExecutionInput)
{
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = {91, 17};
  contributors.enhancement = {{91, 17}, 3, 10.0, 9.5, std::nullopt};
  contributors.association = {{4, 51},
                              17,
                              LayeredContributionFormat::DOLBY_VISION,
                              LayeredContributionAuthority::PACKED_ACCESS_UNIT,
                              contributors.primary,
                              contributors.primary};

  const auto execution =
      KODI::VIDEO::QualifiedVideoExecution::Process(QualifiedRequest(), contributors);
  EXPECT_TRUE(execution.IsGenerationQualified());
  ASSERT_TRUE(execution.contributors.enhancement);
  ASSERT_TRUE(execution.contributors.association);
  EXPECT_EQ(execution.contributors.enhancement->identity, contributors.primary);
  EXPECT_EQ(execution.contributors.enhancement->decoderEpoch, 3U);
  EXPECT_EQ(execution.contributors.association, contributors.association);
}

TEST(TestRendererQualifiedExecution, MismatchedEnhancementFactsFailClosed)
{
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = {91, 17};
  contributors.enhancement = {{92, 17}, 3, 10.0, 9.5, std::nullopt};

  EXPECT_FALSE(KODI::VIDEO::QualifiedVideoExecution::Process(QualifiedRequest(), contributors)
                   .IsGenerationQualified());
}

TEST(TestRendererQualifiedExecution, InvalidEnhancementIdentityFailsClosed)
{
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = {91, 17};
  contributors.enhancement = {{0, 17}, 3, 10.0, 9.5, std::nullopt};

  EXPECT_FALSE(KODI::VIDEO::QualifiedVideoExecution::Process(QualifiedRequest(), contributors)
                   .IsGenerationQualified());
}

TEST(TestRendererQualifiedExecution, ExternalAssociationWithoutDecodedEnhancementIsPrimaryOnly)
{
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = {91, 17};
  contributors.association = {{4, 52},
                              17,
                              LayeredContributionFormat::LCEVC,
                              LayeredContributionAuthority::CONTAINER_DEMUX,
                              contributors.primary,
                              {92, 17}};

  const auto execution =
      KODI::VIDEO::QualifiedVideoExecution::Process(QualifiedRequest(), contributors);
  EXPECT_TRUE(execution.IsGenerationQualified());
  EXPECT_FALSE(execution.contributors.enhancement);
  EXPECT_EQ(execution.contributors.association, contributors.association);
}

TEST(TestRendererQualifiedExecution, PrimaryOnlyExecutionRemainsCompatible)
{
  EXPECT_TRUE(
      KODI::VIDEO::QualifiedVideoExecution::Process(QualifiedRequest()).IsGenerationQualified());
}
