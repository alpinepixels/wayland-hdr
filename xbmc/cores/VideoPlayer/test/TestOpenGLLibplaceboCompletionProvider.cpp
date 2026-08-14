/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboCompletionProvider.h"

#include <cstdint>
#include <deque>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t generation = 61)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
}

LibplaceboExecutionDomain Domain(uint64_t generation = 61)
{
  return {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation};
}

RendererWorkIdentity Work(uint64_t generation = 17)
{
  return {{0, 5}, PresentationResourceLease::Primary({0, 31}), generation};
}

RendererPresentationUseIdentity PresentationUse(uint64_t generation = 19)
{
  const auto work = Work();
  const LibplaceboRenderTargetIdentity target{Context(), 7};
  const RenderTargetContentIdentity content{target, work, 11};
  return {{4, 9, 15}, work, content, target, Context(), generation};
}

class Backend final : public ILibplaceboBackend
{
public:
  Backend()
  {
    snapshot.log = reinterpret_cast<pl_log>(uintptr_t{1});
    snapshot.gpu = reinterpret_cast<pl_gpu>(uintptr_t{2});
    snapshot.executionContext = Context();
    snapshot.capabilities.explicitCompletionEvidence = true;
    snapshot.ready = true;
    snapshot.executionDomain = Domain();
  }

  LibplaceboBackendSnapshot Snapshot() const override { return snapshot; }
  LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) const override
  {
    if (!snapshot.IsReady())
      return {{}, {}, LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST};
    if (snapshot.executionContext != context || snapshot.executionDomain != domain)
      return {snapshot.executionContext, snapshot.executionDomain,
              LibplaceboExecutionLeaseStatus::STALE_CONTEXT};
    return current ? LibplaceboBackendExecutionLease{context, domain,
                                                     LibplaceboExecutionLeaseStatus::ACCEPTED}
                   : LibplaceboBackendExecutionLease{context, domain,
                                                     LibplaceboExecutionLeaseStatus::RETRY_LATER};
  }
  void Shutdown() override {}

  LibplaceboBackendSnapshot snapshot;
  bool current{true};
};

struct OpenGLObservation
{
  uint32_t fences{};
  uint32_t waits{};
  uint32_t deletes{};
  GLenum lastCondition{};
  GLbitfield lastFenceFlags{};
  std::vector<GLbitfield> waitFlags;
  bool fenceSucceeds{true};
  std::deque<GLenum> waitResults;
};

OpenGLObservation g_observation;
int g_syncObject;

GLsync Fence(GLenum condition, GLbitfield flags)
{
  ++g_observation.fences;
  g_observation.lastCondition = condition;
  g_observation.lastFenceFlags = flags;
  return g_observation.fenceSucceeds ? reinterpret_cast<GLsync>(&g_syncObject) : nullptr;
}

GLenum Wait(GLsync, GLbitfield flags, GLuint64 timeout)
{
  ++g_observation.waits;
  g_observation.waitFlags.push_back(flags);
  EXPECT_EQ(timeout, 0U);
  if (g_observation.waitResults.empty())
    return GL_TIMEOUT_EXPIRED;
  const GLenum result = g_observation.waitResults.front();
  g_observation.waitResults.pop_front();
  return result;
}

void Delete(GLsync)
{
  ++g_observation.deletes;
}

OpenGLLibplaceboCompletionApi Api()
{
  return {Fence, Wait, Delete};
}
} // namespace

TEST(OpenGLLibplaceboCompletionProviderTest, CapabilityAndExactAdmissionFailClosedBeforeReserve)
{
  Backend backend;
  backend.snapshot.capabilities.explicitCompletionEvidence = false;
  COpenGLLibplaceboCompletionProvider provider{backend, 2, Api()};
  const auto key = RendererCompletionKey::Render(Work());
  EXPECT_EQ(provider.Reserve(key, Context(), Domain()).status,
            RendererCompletionProviderStatus::EXPLICIT_EVIDENCE_UNAVAILABLE);
  EXPECT_EQ(g_observation.fences, 0U);

  backend.snapshot.capabilities.explicitCompletionEvidence = true;
  EXPECT_EQ(provider.Reserve(key, Context(62), Domain()).status,
            RendererCompletionProviderStatus::STALE_CONTEXT);
  EXPECT_EQ(provider.Reserve(key, Context(), Domain(62)).status,
            RendererCompletionProviderStatus::STALE_DOMAIN);
  EXPECT_EQ(g_observation.fences, 0U);

  auto unavailableApi = Api();
  unavailableApi.clientWaitSync = nullptr;
  COpenGLLibplaceboCompletionProvider unavailableProvider{backend, 1, unavailableApi};
  EXPECT_EQ(unavailableProvider.Reserve(key, Context(), Domain()).status,
            RendererCompletionProviderStatus::EXPLICIT_EVIDENCE_UNAVAILABLE);
}

TEST(OpenGLLibplaceboCompletionProviderTest,
     ReserveCancelAttachAndFirstPollFlushFollowExactLifecycle)
{
  g_observation = {};
  Backend backend;
  COpenGLLibplaceboCompletionProvider provider{backend, 1, Api()};
  const auto key = RendererCompletionKey::Render(Work());

  const auto first = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(first.IsAccepted());
  EXPECT_EQ(g_observation.fences, 0U);
  EXPECT_EQ(
      provider.Reserve(RendererCompletionKey::Presentation(PresentationUse()), Context(), Domain())
          .status,
      RendererCompletionProviderStatus::RETRY_LATER);
  ASSERT_EQ(provider.CancelPreIssue(first.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(g_observation.fences, 0U);
  const auto second = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_NE(first.reservation.reservationGeneration, second.reservation.reservationGeneration);
  EXPECT_EQ(provider.AttachAfterIssue(first.reservation),
            RendererCompletionProviderStatus::INVALID_RESERVATION);
  ASSERT_EQ(provider.AttachAfterIssue(second.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(g_observation.fences, 1U);
  EXPECT_EQ(g_observation.lastCondition, GL_SYNC_GPU_COMMANDS_COMPLETE);
  EXPECT_EQ(g_observation.lastFenceFlags, 0U);
  EXPECT_EQ(provider.AttachAfterIssue(second.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(provider.RemoveTerminal(second.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(g_observation.deletes, 0U);

  g_observation.waitResults = {GL_TIMEOUT_EXPIRED, GL_TIMEOUT_EXPIRED, GL_ALREADY_SIGNALED};
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::PENDING);
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::PENDING);
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  ASSERT_EQ(g_observation.waitFlags.size(), 3U);
  EXPECT_EQ(g_observation.waitFlags[0], GL_SYNC_FLUSH_COMMANDS_BIT);
  EXPECT_EQ(g_observation.waitFlags[1], 0U);
  EXPECT_EQ(g_observation.waitFlags[2], 0U);
  EXPECT_EQ(provider.RemoveTerminal(second.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(g_observation.deletes, 1U);
  EXPECT_EQ(provider.RemoveTerminal(second.reservation),
            RendererCompletionProviderStatus::INVALID_RESERVATION);
}

TEST(OpenGLLibplaceboCompletionProviderTest,
     PostIssueContextOrDomainFailureContainsTheExactReservation)
{
  g_observation = {};
  Backend backend;
  COpenGLLibplaceboCompletionProvider provider{backend, 2, Api()};
  const auto contextStale =
      provider.Reserve(RendererCompletionKey::Render(Work()), Context(), Domain());
  const auto domainStale =
      provider.Reserve(RendererCompletionKey::Presentation(PresentationUse()), Context(), Domain());
  ASSERT_TRUE(contextStale.IsAccepted());
  ASSERT_TRUE(domainStale.IsAccepted());

  backend.snapshot.executionContext = Context(62);
  EXPECT_EQ(provider.AttachAfterIssue(contextStale.reservation),
            RendererCompletionProviderStatus::STALE_CONTEXT);
  EXPECT_EQ(g_observation.fences, 0U);
  EXPECT_EQ(provider.Snapshot().contained, 1U);
  backend.snapshot.executionContext = Context();
  EXPECT_EQ(provider.AttachAfterIssue(contextStale.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);

  backend.snapshot.executionDomain = Domain(62);
  EXPECT_EQ(provider.AttachAfterIssue(domainStale.reservation),
            RendererCompletionProviderStatus::STALE_DOMAIN);
  EXPECT_EQ(g_observation.fences, 0U);
  EXPECT_EQ(provider.Snapshot().contained, 2U);
  backend.snapshot.executionDomain = Domain();
  EXPECT_EQ(provider.AttachAfterIssue(domainStale.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
}

TEST(OpenGLLibplaceboCompletionProviderTest,
     FenceAndWaitFailuresRemainContainedAndNeverBecomeComplete)
{
  g_observation = {};
  Backend backend;
  COpenGLLibplaceboCompletionProvider provider{backend, 1, Api()};
  const auto key = RendererCompletionKey::Render(Work());
  const auto reservation = provider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(reservation.IsAccepted());
  g_observation.fenceSucceeds = false;
  EXPECT_EQ(provider.AttachAfterIssue(reservation.reservation),
            RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE);
  EXPECT_EQ(provider.Snapshot().contained, 1U);
  const auto fenceFailure = provider.Poll(Context(), Domain());
  ASSERT_EQ(fenceFailure.results.size(), 1U);
  EXPECT_EQ(fenceFailure.results.front().disposition,
            RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE);
  EXPECT_EQ(provider.RemoveTerminal(reservation.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(g_observation.deletes, 0U);

  g_observation = {};
  COpenGLLibplaceboCompletionProvider waitFailureProvider{backend, 1, Api()};
  const auto waitReservation = waitFailureProvider.Reserve(key, Context(), Domain());
  ASSERT_TRUE(waitReservation.IsAccepted());
  ASSERT_EQ(waitFailureProvider.AttachAfterIssue(waitReservation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  g_observation.waitResults = {GL_WAIT_FAILED};
  const auto waitFailure = waitFailureProvider.Poll(Context(), Domain());
  ASSERT_EQ(waitFailure.results.size(), 1U);
  EXPECT_EQ(waitFailure.results.front().disposition,
            RendererCompletionPollDisposition::POLL_FAILED);
  EXPECT_EQ(waitFailureProvider.Snapshot().contained, 1U);
  EXPECT_EQ(waitFailureProvider.RemoveTerminal(waitReservation.reservation),
            RendererCompletionProviderStatus::INVALID_STATE);
  EXPECT_EQ(g_observation.deletes, 0U);
}

TEST(OpenGLLibplaceboCompletionProviderTest, ExactContextAndWorkKindKeepNativeRecordsIndependent)
{
  g_observation = {};
  Backend backend;
  COpenGLLibplaceboCompletionProvider provider{backend, 2, Api()};
  const auto render = provider.Reserve(RendererCompletionKey::Render(Work()), Context(), Domain());
  const auto presentation =
      provider.Reserve(RendererCompletionKey::Presentation(PresentationUse()), Context(), Domain());
  ASSERT_TRUE(render.IsAccepted());
  ASSERT_TRUE(presentation.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(render.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_EQ(provider.AttachAfterIssue(presentation.reservation),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(g_observation.fences, 2U);

  g_observation.waitResults = {GL_CONDITION_SATISFIED, GL_TIMEOUT_EXPIRED};
  const auto firstPoll = provider.Poll(Context(), Domain());
  ASSERT_EQ(firstPoll.results.size(), 2U);
  EXPECT_EQ(firstPoll.results[0].reservation.key.kind, RendererCompletionWorkKind::RENDER);
  EXPECT_EQ(firstPoll.results[0].disposition, RendererCompletionPollDisposition::COMPLETE);
  EXPECT_EQ(firstPoll.results[1].reservation.key.kind, RendererCompletionWorkKind::PRESENTATION);
  EXPECT_EQ(firstPoll.results[1].disposition, RendererCompletionPollDisposition::PENDING);
  ASSERT_EQ(provider.RemoveTerminal(render.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(g_observation.deletes, 1U);

  backend.snapshot.executionContext = Context(62);
  EXPECT_EQ(provider.Poll(Context(), Domain()).status,
            RendererCompletionProviderStatus::STALE_CONTEXT);
  EXPECT_EQ(provider.RemoveTerminal(presentation.reservation),
            RendererCompletionProviderStatus::STALE_CONTEXT);
  EXPECT_EQ(g_observation.deletes, 1U);
  backend.snapshot.ready = false;
  EXPECT_EQ(provider.Poll(Context(), Domain()).status,
            RendererCompletionProviderStatus::BACKEND_LOST);
  EXPECT_EQ(provider.Snapshot().attachedPending, 1U);
  EXPECT_EQ(g_observation.deletes, 1U);
}
