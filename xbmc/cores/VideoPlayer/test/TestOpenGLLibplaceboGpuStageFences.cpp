/*
 *  Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboGpuStageFences.h"

#include <deque>
#include <optional>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context()
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, 9};
}

LibplaceboBackendSnapshot Backend()
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}), reinterpret_cast<pl_gpu>(uintptr_t{2}), Context(),
          {}, true, {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 9}};
}

RendererWorkIdentity Work(uint64_t slotGeneration, uint64_t workGeneration)
{
  return {{1, slotGeneration}, PresentationResourceLease::Primary({1, slotGeneration}), workGeneration};
}

VideoPictureIdentity Picture(uint64_t sequence)
{
  return {3, sequence, 7};
}

struct Observation
{
  uint64_t nextSync{1};
  unsigned int fences{};
  unsigned int waits{};
  unsigned int deletes{};
  std::deque<GLenum> waitResults;
};

Observation g_observation;

GLsync Fence(GLenum condition, GLbitfield flags)
{
  EXPECT_EQ(condition, GL_SYNC_GPU_COMMANDS_COMPLETE);
  EXPECT_EQ(flags, 0U);
  ++g_observation.fences;
  return reinterpret_cast<GLsync>(g_observation.nextSync++);
}

GLenum Wait(GLsync, GLbitfield flags, GLuint64 timeout)
{
  EXPECT_EQ(flags, 0U);
  EXPECT_EQ(timeout, 0U);
  ++g_observation.waits;
  if (g_observation.waitResults.empty())
    return GL_TIMEOUT_EXPIRED;
  const GLenum result = g_observation.waitResults.front();
  g_observation.waitResults.pop_front();
  return result;
}

void Delete(GLsync) { ++g_observation.deletes; }

GLenum ResetStatus() { return GL_NO_ERROR; }

unsigned int Unwrap(pl_gpu, pl_tex texture, unsigned int*, int*, unsigned int* framebuffer)
{
  if (framebuffer != nullptr)
    *framebuffer = 42;
  return static_cast<unsigned int>(reinterpret_cast<uintptr_t>(texture));
}

OpenGLGpuStageFenceApi Api()
{
  return {Fence, Wait, Delete, ResetStatus, Unwrap};
}

LibplaceboImportedResourceBundle SoftwareBundle()
{
  LibplaceboSoftwareUploadDiagnostics diagnostics;
  diagnostics.planes.push_back({0x1000, 0x1000, 7680, 7680, 3840, 2160, 7680, 16, "r16"});
  diagnostics.planes.push_back({0x2000, 0x2000, 3840, 3840, 1920, 1080, 3840, 16, "r16"});
  diagnostics.planes.push_back({0x3000, 0x3000, 3840, 3840, 1920, 1080, 3840, 16, "r16"});
  LibplaceboImportedResourceBundle bundle{
      PresentationResourceLease::Primary({1, 2}), Context(), LibplaceboFrameImporterKind::SOFTWARE,
      {{0, 3840, 2160}, {1, 1920, 1080}, {2, 1920, 1080}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED, {}, std::nullopt,
      {}, diagnostics};
  for (uintptr_t texture : {11U, 12U, 13U})
  {
    LibplaceboImportedPlane plane;
    plane.texture = reinterpret_cast<pl_tex>(texture);
    plane.plane.texture = plane.texture;
    bundle.planes.push_back(plane);
  }
  return bundle;
}

class GpuStageFencesTest : public testing::Test
{
protected:
  void SetUp() override { g_observation = {}; }
};

TEST_F(GpuStageFencesTest, DefaultDiagnosticIsDisabledWithoutEnvironment)
{
  unsetenv("KODI_STAGE5_DIAGNOSTIC_GPU_STAGE_FENCES");
  EXPECT_FALSE(CLibplaceboGpuStageFenceTrace::IsEnabled());
}

TEST_F(GpuStageFencesTest, TracksUploadRenderAndPresenterInExactWorkOrder)
{
  CLibplaceboGpuStageFenceTrace trace{Api()};
  auto bundle = SoftwareBundle();
  const std::vector<const LibplaceboImportedResourceBundle*> sources{&bundle};
  const auto work = Work(2, 101);
  const auto picture = Picture(8);

  trace.IssueUploadFence(Backend(), work, picture, sources);
  trace.IssueRenderFence(Backend(), work, picture, sources, reinterpret_cast<pl_tex>(21));
  trace.IssuePresenterFence(Backend(), work, picture, 21, 0);

  const auto records = trace.SnapshotsForTest();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().work, work);
  EXPECT_EQ(records.front().upload, GpuStageFenceState::ISSUED);
  EXPECT_EQ(records.front().render, GpuStageFenceState::ISSUED);
  EXPECT_EQ(records.front().presenter, GpuStageFenceState::ISSUED);
  EXPECT_EQ(records.front().sourceTextures, (std::vector<unsigned int>{11, 12, 13}));
  EXPECT_EQ(records.front().targetTexture, 21U);
  EXPECT_EQ(records.front().targetFramebuffer, 42U);
  EXPECT_EQ(records.front().presenterTexture, 21U);
  EXPECT_EQ(g_observation.fences, 3U);
}

TEST_F(GpuStageFencesTest, SignaledAndWaitFailedStatesAreTerminal)
{
  CLibplaceboGpuStageFenceTrace trace{Api()};
  const auto first = Work(2, 101);
  const auto second = Work(3, 102);
  trace.IssueRenderFence(Backend(), first, Picture(8), {}, reinterpret_cast<pl_tex>(21));
  trace.IssueRenderFence(Backend(), second, Picture(9), {}, reinterpret_cast<pl_tex>(22));

  g_observation.waitResults = {GL_ALREADY_SIGNALED, GL_WAIT_FAILED};
  trace.Poll(Backend());
  g_observation.waitResults = {GL_TIMEOUT_EXPIRED, GL_TIMEOUT_EXPIRED};
  trace.Poll(Backend());

  const auto records = trace.SnapshotsForTest();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].render, GpuStageFenceState::SIGNALED);
  EXPECT_EQ(records[1].render, GpuStageFenceState::WAIT_FAILED);
}

TEST_F(GpuStageFencesTest, EvictionUsesExactWorkGenerationAndRetainsOnlyMetadata)
{
  CLibplaceboGpuStageFenceTrace trace{Api(), 1};
  const auto oldWork = Work(2, 101);
  const auto reusedSlotNewGeneration = Work(3, 102);
  trace.IssueRenderFence(Backend(), oldWork, Picture(8), {}, reinterpret_cast<pl_tex>(21));
  trace.IssueRenderFence(Backend(), reusedSlotNewGeneration, Picture(9), {},
                         reinterpret_cast<pl_tex>(22));

  const auto records = trace.SnapshotsForTest();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().work, reusedSlotNewGeneration);
  EXPECT_NE(records.front().work, oldWork);
  EXPECT_EQ(records.front().targetTexture, 22U);
  EXPECT_EQ(g_observation.deletes, 1U);
}

TEST_F(GpuStageFencesTest, PathsWithoutSoftwareUploadMayStartAtRenderStage)
{
  CLibplaceboGpuStageFenceTrace trace{Api()};
  const auto work = Work(2, 101);
  trace.IssueRenderFence(Backend(), work, Picture(8), {}, reinterpret_cast<pl_tex>(21));
  trace.IssuePresenterFence(Backend(), work, Picture(8), 21, 0);

  const auto records = trace.SnapshotsForTest();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().upload, GpuStageFenceState::NONE);
  EXPECT_EQ(records.front().render, GpuStageFenceState::ISSUED);
  EXPECT_EQ(records.front().presenter, GpuStageFenceState::ISSUED);
}

} // unnamed namespace
