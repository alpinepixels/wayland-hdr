/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboPeakDetectionCapability.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;
using KODI::VIDEO::VideoColorRenderRequest;

namespace
{

struct FakeBorrowedObject
{
  uint64_t marker{0x4c504c4946455449ULL};
};

struct RendererLifetimeObservation
{
  unsigned int createCalls{};
  unsigned int destroyCalls{};
  pl_log createdLog{};
  pl_gpu createdGpu{};
  pl_renderer destroyedRenderer{};
  bool createSucceeds{true};
  unsigned int renderCalls{};
  bool renderSucceeds{true};
  const pl_render_params* renderParams{};
  unsigned int flushCalls{};
  unsigned int prepareCalls{};
  unsigned int finalizeCalls{};
  bool prepareSucceeds{true};
  bool finalizeSucceeds{true};
  bool finalizeSawSubmitted{};
};

RendererLifetimeObservation g_observation;
FakeBorrowedObject g_logObject;
FakeBorrowedObject g_gpuObject;
FakeBorrowedObject g_rendererObject;

pl_log FakeLog()
{
  return reinterpret_cast<pl_log>(&g_logObject);
}

pl_gpu FakeGpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpuObject);
}

pl_renderer FakeRenderer()
{
  return reinterpret_cast<pl_renderer>(&g_rendererObject);
}

pl_renderer CreateRenderer(pl_log log, pl_gpu gpu)
{
  ++g_observation.createCalls;
  g_observation.createdLog = log;
  g_observation.createdGpu = gpu;
  return g_observation.createSucceeds ? FakeRenderer() : nullptr;
}

void DestroyRenderer(pl_renderer* renderer)
{
  ++g_observation.destroyCalls;
  g_observation.destroyedRenderer = *renderer;
  *renderer = nullptr;
}

bool RenderImage(pl_renderer renderer,
                 const pl_frame*,
                 const pl_frame*,
                 const pl_render_params* params)
{
  EXPECT_EQ(renderer, FakeRenderer());
  ++g_observation.renderCalls;
  g_observation.renderParams = params;
  return g_observation.renderSucceeds;
}

void FlushCache(pl_renderer renderer)
{
  EXPECT_EQ(renderer, FakeRenderer());
  ++g_observation.flushCalls;
}

LibplaceboRendererApi RendererApi()
{
  return {CreateRenderer, DestroyRenderer, RenderImage, FlushCache};
}

bool PrepareExecution(void*, void** transaction)
{
  ++g_observation.prepareCalls;
  if (!g_observation.prepareSucceeds)
    return false;
  *transaction = &g_observation;
  return true;
}

bool FinalizeExecution(void*,
                       void* transaction,
                       bool submitted,
                       const LibplaceboRenderExecutionRequest&)
{
  EXPECT_EQ(transaction, &g_observation);
  ++g_observation.finalizeCalls;
  g_observation.finalizeSawSubmitted = submitted;
  return g_observation.finalizeSucceeds;
}

LibplaceboRenderExecutionApi ExecutionApi()
{
  return {PrepareExecution, FinalizeExecution, nullptr};
}

struct PeakCapabilityObservation
{
  bool hasSuitableFormat{false};
  unsigned int findCalls{};
  pl_fmt_caps requestedCaps{};
};

PeakCapabilityObservation g_peakCapabilityObservation;

pl_fmt FindPeakDetectionFormat(pl_gpu,
                               enum pl_fmt_type,
                               int,
                               int,
                               int,
                               enum pl_fmt_caps caps)
{
  ++g_peakCapabilityObservation.findCalls;
  g_peakCapabilityObservation.requestedCaps = caps;
  return g_peakCapabilityObservation.hasSuitableFormat
             ? reinterpret_cast<pl_fmt>(uintptr_t{1})
             : nullptr;
}

VideoPictureIdentity Presentation()
{
  return {1, 2, 3};
}

PresentationResourceLease Primary()
{
  return PresentationResourceLease::Primary({0, 7});
}

LibplaceboRenderExecutionRequest ExecutionRequest()
{
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::OPENGL,
                                                 GraphicsPhysicalDeviceIdentity{7}, 41};
  const LibplaceboExecutionDomain domain{LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 41};
  static LibplaceboImportedResourceBundle imported{
      Primary(),
      context,
      LibplaceboFrameImporterKind::SOFTWARE,
      {{0, 16, 16}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED};
  static pl_frame source{};
  static pl_frame target{};
  static pl_render_params params = pl_render_default_params;
  const RendererWorkIdentity work{{0, 5}, Primary(), 17};
  const RenderTargetContentIdentity content{{context, 8}, work, 19};
  LibplaceboRenderRequest authority{Presentation(), work,   {&imported}, {context, 8},
                                    content,        domain, nullptr};
  // The core only needs generation-qualified colour authority for this
  // lifetime test. Keep the fixture minimal, but satisfy the current
  // VideoColorRenderRequest::IsGenerationQualified() contract.
  static const KODI::VIDEO::VideoColorRenderRequest color = [] {
    KODI::VIDEO::VideoColorRenderRequest request;
    request.identity = Presentation();
    request.handle = {0, 7};
    request.rendererGeneration = 1;
    request.rendererExecutionGeneration = 1;
    request.displayGeneration = 1;
    request.settingsGeneration = 1;
    return request;
  }();
  authority.qualifiedColor = &color;
  return {authority, &source, &target, &params,
          {context, domain, LibplaceboExecutionLeaseStatus::ACCEPTED}};
}

LibplaceboRenderExecutionRequest PeakExecutionRequest(VideoColorRenderRequest& color,
                                                       const pl_render_params& params,
                                                       uint64_t timelineGeneration,
                                                       uint64_t settingsGeneration)
{
  auto request = ExecutionRequest();
  color = *request.authority.qualifiedColor;
  color.identity.timelineGeneration = timelineGeneration;
  color.settingsGeneration = settingsGeneration;
  request.authority.presentationIdentity = color.identity;
  request.authority.qualifiedColor = &color;
  request.renderParams = &params;
  return request;
}

LibplaceboBackendSnapshot ReadySnapshot()
{
  return {FakeLog(),
          FakeGpu(),
          {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, 41},
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 41}};
}

class LibplaceboRenderCoreTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_observation = {};
    g_peakCapabilityObservation = {};
  }
};
} // namespace

TEST_F(LibplaceboRenderCoreTest, ReadySnapshotCreatesExactlyOneOwnedRenderer)
{
  CLibplaceboRenderCore core{RendererApi()};
  const auto snapshot = ReadySnapshot();

  ASSERT_TRUE(core.Initialize(snapshot));
  EXPECT_TRUE(core.IsInitialized());
  EXPECT_EQ(core.Renderer(), FakeRenderer());
  EXPECT_EQ(g_observation.createCalls, 1U);
  EXPECT_EQ(g_observation.createdLog, snapshot.log);
  EXPECT_EQ(g_observation.createdGpu, snapshot.gpu);

  EXPECT_TRUE(core.Initialize(snapshot));
  EXPECT_EQ(g_observation.createCalls, 1U);
}

TEST_F(LibplaceboRenderCoreTest, ShutdownAndDestructionDestroyOnlyOwnedRenderer)
{
  const auto logMarker = g_logObject.marker;
  const auto gpuMarker = g_gpuObject.marker;
  {
    CLibplaceboRenderCore core{RendererApi()};
    ASSERT_TRUE(core.Initialize(ReadySnapshot()));
    core.Shutdown();

    EXPECT_FALSE(core.IsInitialized());
    EXPECT_EQ(g_observation.destroyCalls, 1U);
    EXPECT_EQ(g_observation.destroyedRenderer, FakeRenderer());
    EXPECT_EQ(g_logObject.marker, logMarker);
    EXPECT_EQ(g_gpuObject.marker, gpuMarker);
  }

  EXPECT_EQ(g_observation.destroyCalls, 1U);
  EXPECT_EQ(g_logObject.marker, logMarker);
  EXPECT_EQ(g_gpuObject.marker, gpuMarker);
}

TEST_F(LibplaceboRenderCoreTest, CreationFailureLeavesCoreUninitialized)
{
  g_observation.createSucceeds = false;
  CLibplaceboRenderCore core{RendererApi()};

  EXPECT_FALSE(core.Initialize(ReadySnapshot()));
  EXPECT_FALSE(core.IsInitialized());
  EXPECT_EQ(core.Renderer(), nullptr);
  EXPECT_EQ(g_observation.createCalls, 1U);
  EXPECT_EQ(g_observation.destroyCalls, 0U);
}

TEST_F(LibplaceboRenderCoreTest, InvalidSnapshotsFailClosedWithoutCreation)
{
  CLibplaceboRenderCore core{RendererApi()};
  auto snapshot = ReadySnapshot();

  snapshot.ready = false;
  EXPECT_FALSE(core.Initialize(snapshot));
  snapshot = ReadySnapshot();
  snapshot.log = nullptr;
  EXPECT_FALSE(core.Initialize(snapshot));
  snapshot = ReadySnapshot();
  snapshot.gpu = nullptr;
  EXPECT_FALSE(core.Initialize(snapshot));
  snapshot = ReadySnapshot();
  snapshot.executionContext.contextGeneration = 0;
  EXPECT_FALSE(core.Initialize(snapshot));

  EXPECT_FALSE(core.IsInitialized());
  EXPECT_EQ(g_observation.createCalls, 0U);
  EXPECT_EQ(g_observation.destroyCalls, 0U);
}

TEST_F(LibplaceboRenderCoreTest, ExactLifetimeMatchingRequiresCurrentBorrowedFacts)
{
  CLibplaceboRenderCore core{RendererApi()};
  const auto snapshot = ReadySnapshot();
  ASSERT_TRUE(core.Initialize(snapshot));

  EXPECT_TRUE(core.IsExactFor(snapshot));

  auto changedGpu = snapshot;
  FakeBorrowedObject otherGpu;
  changedGpu.gpu = reinterpret_cast<pl_gpu>(&otherGpu);
  EXPECT_FALSE(core.IsExactFor(changedGpu));

  auto changedGeneration = snapshot;
  ++changedGeneration.executionContext.contextGeneration;
  EXPECT_FALSE(core.IsExactFor(changedGeneration));

  auto changedLog = snapshot;
  FakeBorrowedObject otherLog;
  changedLog.log = reinterpret_cast<pl_log>(&otherLog);
  EXPECT_FALSE(core.IsExactFor(changedLog));

  auto notReady = snapshot;
  notReady.ready = false;
  EXPECT_FALSE(core.IsExactFor(notReady));
  auto nullGpu = snapshot;
  nullGpu.gpu = nullptr;
  EXPECT_FALSE(core.IsExactFor(nullGpu));
}

TEST_F(LibplaceboRenderCoreTest, RepeatedShutdownDoesNotDoubleDestroy)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  core.Shutdown();
  core.Shutdown();

  EXPECT_EQ(g_observation.destroyCalls, 1U);
  EXPECT_FALSE(core.IsInitialized());
  EXPECT_EQ(core.Renderer(), nullptr);
}

TEST_F(LibplaceboRenderCoreTest, SuccessfulRenderIsSubmittedButRemainsPhysicallyPending)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(g_observation.renderParams, ExecutionRequest().renderParams);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(result.completion->state, RendererCompletionState::PENDING);
}

TEST_F(LibplaceboRenderCoreTest, ExactRpuInputWitnessRequiresSuccessfulFinalization)
{
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  auto request = ExecutionRequest();
  pl_frame frame = *request.sourceFrame;
  pl_dovi_metadata dovi{};
  frame.repr.dovi = &dovi;
  request.sourceFrame = &frame;

  const auto success = core.ExecuteRenderRequest(request);
  EXPECT_EQ(success.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(success.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::ATTACHED);
  EXPECT_EQ(success.work, request.authority.work);

  g_observation.finalizeSucceeds = false;
  const auto finalizeFailure = core.ExecuteRenderRequest(request);
  EXPECT_EQ(finalizeFailure.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(finalizeFailure.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::UNOBSERVED);

  g_observation.finalizeSucceeds = true;
  g_observation.renderSucceeds = false;
  const auto renderFailure = core.ExecuteRenderRequest(request);
  EXPECT_EQ(renderFailure.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(renderFailure.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::UNOBSERVED);
}

TEST_F(LibplaceboRenderCoreTest, DownstreamRejectionClearsRpuEvidence)
{
  LibplaceboRenderResult result{};
  result.status = LibplaceboOperationStatus::SUCCESS;
  result.dolbyVisionInput = LibplaceboDolbyVisionInputEvidence::ATTACHED;
  result.ClearDolbyVisionEvidenceOnFailure();
  EXPECT_EQ(result.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::ATTACHED);

  result.status = LibplaceboOperationStatus::BACKEND_ERROR;
  result.ClearDolbyVisionEvidenceOnFailure();
  EXPECT_EQ(result.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::UNOBSERVED);

  result.status = LibplaceboOperationStatus::SUCCESS;
  result.dolbyVisionInput = LibplaceboDolbyVisionInputEvidence::ABSENT;
  result.ClearDolbyVisionEvidenceOnFailure();
  EXPECT_EQ(result.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::ABSENT);
}

TEST_F(LibplaceboRenderCoreTest, DirectFrameWithoutRpuRecordsAbsentInput)
{
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  auto request = ExecutionRequest();
  pl_frame frame = *request.sourceFrame;
  frame.repr.dovi = nullptr;
  request.sourceFrame = &frame;
  const auto result = core.ExecuteRenderRequest(request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(result.dolbyVisionInput, LibplaceboDolbyVisionInputEvidence::ABSENT);
}

TEST_F(LibplaceboRenderCoreTest, NeutralExecutionDoesNotRequireNativeApi)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(g_observation.prepareCalls, 0U);
  EXPECT_EQ(g_observation.finalizeCalls, 0U);
}

TEST_F(LibplaceboRenderCoreTest, BackendExecutionSurroundsExactlyOneRender)
{
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.prepareCalls, 1U);
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(g_observation.finalizeCalls, 1U);
  EXPECT_TRUE(g_observation.finalizeSawSubmitted);
}

TEST_F(LibplaceboRenderCoreTest, BackendPreparationFailurePreventsRender)
{
  g_observation.prepareSucceeds = false;
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(g_observation.prepareCalls, 1U);
  EXPECT_EQ(g_observation.renderCalls, 0U);
  EXPECT_EQ(g_observation.finalizeCalls, 0U);
}

TEST_F(LibplaceboRenderCoreTest, BackendFinalizationFailureRetainsPostIssueContainment)
{
  g_observation.finalizeSucceeds = false;
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(g_observation.finalizeCalls, 1U);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(result.completion->state, RendererCompletionState::PENDING);
}

TEST_F(LibplaceboRenderCoreTest, RenderFailureStillFinalizesAsPostIssue)
{
  g_observation.renderSucceeds = false;
  CLibplaceboRenderCore core{RendererApi(), ExecutionApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(g_observation.finalizeCalls, 1U);
  EXPECT_FALSE(g_observation.finalizeSawSubmitted);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(result.completion->state, RendererCompletionState::PENDING);
}

TEST_F(LibplaceboRenderCoreTest, FailedRenderRetainsExactPendingContainment)
{
  g_observation.renderSucceeds = false;
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  const auto result = core.ExecuteRenderRequest(ExecutionRequest());
  EXPECT_EQ(g_observation.renderCalls, 1U);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(result.completion->state, RendererCompletionState::PENDING);
}

TEST_F(LibplaceboRenderCoreTest, TemporalResetFlushesOnlyTheCoreOwnedRenderer)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  core.ResetTemporalState();
  EXPECT_EQ(g_observation.flushCalls, 1U);
  EXPECT_EQ(g_observation.destroyCalls, 0U);
  EXPECT_TRUE(core.IsInitialized());

  core.Shutdown();
  EXPECT_EQ(g_observation.destroyCalls, 1U);
}

TEST_F(LibplaceboRenderCoreTest,
       PeakDetectionTemporalHistoryResetsAtSourceSettingsAndModeDiscontinuities)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));

  pl_peak_detect_params peak = pl_peak_detect_default_params;
  pl_render_params enabled = pl_render_default_params;
  enabled.peak_detect_params = &peak;
  pl_render_params disabled = pl_render_default_params;
  disabled.peak_detect_params = nullptr;

  VideoColorRenderRequest firstColor;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(firstColor, enabled, 3, 7)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 0U);

  VideoColorRenderRequest sameTimeline;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(sameTimeline, enabled, 3, 7)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 0U);

  VideoColorRenderRequest afterSeek;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(afterSeek, enabled, 4, 7)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 1U);

  VideoColorRenderRequest afterSettingsChange;
  EXPECT_EQ(core.ExecuteRenderRequest(
                PeakExecutionRequest(afterSettingsChange, enabled, 4, 8)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 2U);

  VideoColorRenderRequest turnedOff;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(turnedOff, disabled, 4, 8)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 3U);

  VideoColorRenderRequest reenabled;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(reenabled, enabled, 4, 9)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 4U);
}

TEST_F(LibplaceboRenderCoreTest,
       PersistentRendererFlushesFrameHistoryAcrossTimelineEvenWithoutPeakDetection)
{
  CLibplaceboRenderCore core{RendererApi()};
  ASSERT_TRUE(core.Initialize(ReadySnapshot()));
  pl_render_params disabled = pl_render_default_params;
  disabled.peak_detect_params = nullptr;

  VideoColorRenderRequest first;
  EXPECT_EQ(core.ExecuteRenderRequest(PeakExecutionRequest(first, disabled, 3, 7)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 0U);

  VideoColorRenderRequest afterTimelineChange;
  EXPECT_EQ(core.ExecuteRenderRequest(
                PeakExecutionRequest(afterTimelineChange, disabled, 4, 7)).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.flushCalls, 1U);
  EXPECT_EQ(g_observation.createCalls, 1U);
  EXPECT_EQ(g_observation.destroyCalls, 0U);
}

TEST_F(LibplaceboRenderCoreTest, PeakDetectionCapabilityRequiresActualGpuPrerequisites)
{
  pl_gpu_t gpu{};
  LibplaceboPeakDetectionApi api{FindPeakDetectionFormat};

  EXPECT_FALSE(CanExecuteLibplaceboPeakDetection(&gpu, api));
  EXPECT_EQ(g_peakCapabilityObservation.findCalls, 0U);

  gpu.limits.max_ssbo_size = 4096;
  EXPECT_FALSE(CanExecuteLibplaceboPeakDetection(&gpu, api));
  EXPECT_GT(g_peakCapabilityObservation.findCalls, 0U);
  EXPECT_EQ(g_peakCapabilityObservation.requestedCaps & PL_FMT_CAP_RENDERABLE,
            PL_FMT_CAP_RENDERABLE);
  EXPECT_EQ(g_peakCapabilityObservation.requestedCaps & PL_FMT_CAP_STORABLE,
            PL_FMT_CAP_STORABLE);

  g_peakCapabilityObservation.hasSuitableFormat = true;
  EXPECT_TRUE(CanExecuteLibplaceboPeakDetection(&gpu, api));
}
