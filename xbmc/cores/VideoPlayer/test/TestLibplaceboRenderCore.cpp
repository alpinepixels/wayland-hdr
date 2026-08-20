/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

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

LibplaceboRendererApi RendererApi()
{
  return {CreateRenderer, DestroyRenderer, RenderImage};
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
                                                 GraphicsPhysicalDeviceIdentity::UNKNOWN, 41};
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

LibplaceboBackendSnapshot ReadySnapshot()
{
  return {FakeLog(),
          FakeGpu(),
          {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, 41},
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 41}};
}

class LibplaceboRenderCoreTest : public testing::Test
{
protected:
  void SetUp() override { g_observation = {}; }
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
