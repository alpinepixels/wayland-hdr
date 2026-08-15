/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoPlayer/DVDClock.h"

#include <gtest/gtest.h>

#include <optional>

class CTestRendererExecutionGenerationAccess
{
public:
  static bool SetRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, true);
  }
};

namespace
{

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

class CTestLinuxRendererGLQualifiedExecutionAccess final : public CLinuxRendererGL
{
public:
  static KODI::VIDEO::RendererQualifiedExecutionAdmission Admit(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      uint64_t rendererExecutionGeneration)
  {
    return EvaluateQualifiedExecutionAdmission(request, rendererExecutionGeneration);
  }

  static bool HasExactBinding(const KODI::VIDEO::VideoColorRenderRequest& request,
                              const RenderFrameHandle& handle,
                              const VideoPictureIdentity& identity,
                              uint64_t rendererExecutionGeneration)
  {
    return HasExactQualifiedExecutionBinding(request, handle, identity,
                                             rendererExecutionGeneration);
  }

  static bool CanExecuteRetained(const KODI::VIDEO::VideoColorRenderRequest& request,
                                 const RenderFrameHandle& handle,
                                 const VideoPictureIdentity& identity,
                                 uint64_t rendererExecutionGeneration)
  {
    return CanExecuteRetainedQualifiedRequest(request, handle, identity,
                                              rendererExecutionGeneration);
  }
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

TEST(TestRendererQualifiedExecution, LinuxAdmissionAcceptsOnlyExactBoundQualifiedRequest)
{
  auto request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;

  const auto admission = CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31);
#ifdef HAVE_LIBPLACEBO
  EXPECT_EQ(admission.rejection, KODI::VIDEO::RendererQualifiedExecutionRejection::NONE);
  ASSERT_TRUE(admission.IsAccepted());
  EXPECT_EQ(admission.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION);
  EXPECT_EQ(admission.identity.sequence, request.identity.sequence);
  EXPECT_EQ(admission.handle, request.handle);
  EXPECT_EQ(admission.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(admission.rendererExecutionGeneration, request.rendererExecutionGeneration);
#else
  EXPECT_EQ(admission.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
#endif
}

TEST(TestRendererQualifiedExecution, LinuxAdmissionRejectsUnboundAndWrongExecutionLifetimes)
{
  auto request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;

  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 0).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 30).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 32).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);

  request.rendererExecutionGeneration = 0;
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);
}

TEST(TestRendererQualifiedExecution, LinuxAdmissionRejectsMalformedAndNonProgressiveRequests)
{
  auto request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;
  request.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);

  request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;
  request.scanMode = KODI::VIDEO::SourceScanMode::INTERLACED;
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

TEST(TestRendererQualifiedExecution, LinuxAdmissionRequiresQualifiedProcessingFallbackAuthority)
{
  auto request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;
  request.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  request.disposition = KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING;

  const auto authorized = CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31);
#ifdef HAVE_LIBPLACEBO
  EXPECT_TRUE(authorized.IsAccepted());
  EXPECT_EQ(authorized.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK);
#else
  EXPECT_EQ(authorized.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
#endif

  request.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION;
  EXPECT_EQ(CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
}

TEST(TestRendererQualifiedExecution, LinuxBindingRejectsStaleHandleIdentityAndReplacementLifetime)
{
  auto request = LinuxQualifiedRequest();
  request.rendererExecutionGeneration = 31;
  EXPECT_TRUE(CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
      request, request.handle, request.identity, 31));
  EXPECT_TRUE(CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
      request, request.handle, request.identity, 31));

  auto staleHandle = request.handle;
  ++staleHandle.generation;
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
      request, staleHandle, request.identity, 31));
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
      request, staleHandle, request.identity, 31));

  auto staleIdentity = request.identity;
  ++staleIdentity.sequence;
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
      request, request.handle, staleIdentity, 31));
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
      request, request.handle, staleIdentity, 31));

  // A successor with equivalent policy capabilities still has a distinct
  // renderer execution lifetime.
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
      request, request.handle, request.identity, 32));
  EXPECT_FALSE(CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
      request, request.handle, request.identity, 32));
}
