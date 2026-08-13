/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"

#include <cstdint>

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

LibplaceboRendererApi RendererApi()
{
  return {CreateRenderer, DestroyRenderer};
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
