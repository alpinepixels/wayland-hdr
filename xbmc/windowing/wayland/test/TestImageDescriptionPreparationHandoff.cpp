/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ImageDescriptionPreparationHandoff.h"

#include <condition_variable>
#include <thread>

#include <gtest/gtest.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
using KODI::VIDEO::OutputColorPrimaries;
using KODI::VIDEO::OutputColorRange;
using KODI::VIDEO::OutputColorTransfer;
using KODI::VIDEO::OutputPreparationAvailability;
using KODI::VIDEO::OutputPreparationPublicationResult;
using KODI::VIDEO::OutputPreparationPublicationStatus;
using KODI::VIDEO::OutputSurfaceEncoding;
using KODI::VIDEO::VideoOutputPreparationCollector;

WaylandImageDescriptionPreparationRequest Request(uint64_t requestGeneration = 101,
                                                  uint64_t qualificationGeneration = 102,
                                                  uint64_t bindingGeneration = 103,
                                                  uint64_t surfaceToken = 104,
                                                  uint64_t transitionGeneration = 105,
                                                  uint64_t revocationGeneration = 109)
{
  WaylandImageDescriptionPreparationRequest request;
  request.bindingGeneration = bindingGeneration;
  request.surfaceLifetimeToken = surfaceToken;
  request.outputCommandMailboxGeneration = 105;
  request.transitionGeneration = transitionGeneration;
  request.rendererGeneration = 106;
  request.displayGeneration = 107;
  request.settingsGeneration = 108;
  request.revocationGeneration = revocationGeneration;
  request.parameters.encoding = OutputSurfaceEncoding::PQ;
  request.parameters.primaries = OutputColorPrimaries::BT2020;
  request.parameters.transfer = OutputColorTransfer::PQ;
  request.parameters.range = OutputColorRange::FULL;
  request.qualification = {requestGeneration, qualificationGeneration};
  return request;
}

WaylandImageDescriptionPreparationEvent Ready(
    const WaylandImageDescriptionPreparationRequest& request, uint64_t resourceGeneration)
{
  return {WaylandImageDescriptionPreparationEventKind::READY, resourceGeneration, request,
          WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED};
}

WaylandImageDescriptionPreparationEvent Failed(
    const WaylandImageDescriptionPreparationRequest& request, uint64_t resourceGeneration)
{
  return {WaylandImageDescriptionPreparationEventKind::FAILED, resourceGeneration, request,
          WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED};
}

WaylandImageDescriptionPreparationEvent TerminalFailed(
    const WaylandImageDescriptionPreparationRequest& request, uint64_t resourceGeneration)
{
  return {WaylandImageDescriptionPreparationEventKind::FAILED, resourceGeneration, request,
          WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE};
}

bool SameRequest(const WaylandImageDescriptionPreparationRequest& left,
                 const WaylandImageDescriptionPreparationRequest& right)
{
  return left.bindingGeneration == right.bindingGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputCommandMailboxGeneration == right.outputCommandMailboxGeneration &&
         left.transitionGeneration == right.transitionGeneration &&
         left.rendererGeneration == right.rendererGeneration &&
         left.displayGeneration == right.displayGeneration &&
         left.settingsGeneration == right.settingsGeneration &&
         left.revocationGeneration == right.revocationGeneration &&
         left.qualification.requestGeneration == right.qualification.requestGeneration &&
         left.qualification.qualificationGeneration ==
             right.qualification.qualificationGeneration &&
         KODI::VIDEO::HasSameOutputImageDescriptionContract(left.parameters, right.parameters);
}

class CAtomicAuthorityCommitter final : public IWaylandImageDescriptionPreparationAuthority,
                                        public IWaylandImageDescriptionPreparationCommitter
{
public:
  void SetCurrent(WaylandImageDescriptionPreparationRequest request, uint64_t resourceGeneration)
  {
    std::unique_lock lock(m_mutex);
    m_request = std::move(request);
    m_resourceGeneration = resourceGeneration;
    m_forced.reset();
  }

  void Revoke()
  {
    std::unique_lock lock(m_mutex);
    m_request.reset();
  }

  void Force(WaylandImageDescriptionAuthorityValidation result)
  {
    std::unique_lock lock(m_mutex);
    m_forced = result;
  }

  WaylandImageDescriptionAuthorityValidation Validate(
      const WaylandImageDescriptionPreparationEvent& event) const override
  {
    std::unique_lock lock(m_mutex);
    ++m_validateCount;
    return ValidateLocked(event);
  }

  WaylandImageDescriptionCommitResult Commit(
      const WaylandImageDescriptionPreparationEvent& event,
      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication) override
  {
    std::unique_lock lock(m_mutex);
    ++callCount;
    ++m_validateCount;
    const auto validation = ValidateLocked(event);
    if (validation != WaylandImageDescriptionAuthorityValidation::CURRENT)
      return {MapValidationToCommit(validation), {}};
    if (commitHook)
      commitHook();

    publications.push_back(publication);
    const auto publicationResult =
        forcedResult ? *forcedResult : collector.PublishImageDescription(publication);
    switch (publicationResult.status)
    {
      case OutputPreparationPublicationStatus::PUBLISHED:
        return {WaylandImageDescriptionCommitStatus::PUBLISHED, publicationResult};
      case OutputPreparationPublicationStatus::UNCHANGED:
        return {WaylandImageDescriptionCommitStatus::UNCHANGED, publicationResult};
      case OutputPreparationPublicationStatus::GENERATION_EXHAUSTED:
        return {WaylandImageDescriptionCommitStatus::GENERATION_EXHAUSTED, publicationResult};
      case OutputPreparationPublicationStatus::STALE:
      case OutputPreparationPublicationStatus::INVALID:
      case OutputPreparationPublicationStatus::LIFECYCLE_CLOSED:
        return {WaylandImageDescriptionCommitStatus::PUBLICATION_REJECTED, publicationResult};
    }
    return {WaylandImageDescriptionCommitStatus::INVALID, publicationResult};
  }

  [[nodiscard]] uint32_t ValidationCount() const
  {
    std::unique_lock lock(m_mutex);
    return m_validateCount;
  }

  VideoOutputPreparationCollector collector;
  std::optional<OutputPreparationPublicationResult> forcedResult;
  uint32_t callCount{0};
  std::vector<KODI::VIDEO::OutputImageDescriptionPreparationPublication> publications;
  std::function<void()> commitHook;

private:
  [[nodiscard]] WaylandImageDescriptionAuthorityValidation ValidateLocked(
      const WaylandImageDescriptionPreparationEvent& event) const
  {
    if (m_forced)
      return *m_forced;
    if (!m_request)
      return WaylandImageDescriptionAuthorityValidation::REVOKED;
    if (event.request.revocationGeneration != m_request->revocationGeneration)
      return WaylandImageDescriptionAuthorityValidation::REVOKED;
    if (event.request.bindingGeneration != m_request->bindingGeneration)
      return WaylandImageDescriptionAuthorityValidation::STALE_BINDING;
    if (event.request.surfaceLifetimeToken != m_request->surfaceLifetimeToken)
      return WaylandImageDescriptionAuthorityValidation::STALE_SURFACE;
    if (event.preparedResourceGeneration != m_resourceGeneration)
      return WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE;
    return SameRequest(event.request, *m_request)
               ? WaylandImageDescriptionAuthorityValidation::CURRENT
               : WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION;
  }

  [[nodiscard]] static WaylandImageDescriptionCommitStatus MapValidationToCommit(
      WaylandImageDescriptionAuthorityValidation validation)
  {
    switch (validation)
    {
      case WaylandImageDescriptionAuthorityValidation::CURRENT:
        return WaylandImageDescriptionCommitStatus::PUBLISHED;
      case WaylandImageDescriptionAuthorityValidation::REVOKED:
        return WaylandImageDescriptionCommitStatus::REVOKED;
      case WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION:
        return WaylandImageDescriptionCommitStatus::STALE_QUALIFICATION;
      case WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE:
        return WaylandImageDescriptionCommitStatus::STALE_RESOURCE;
      case WaylandImageDescriptionAuthorityValidation::STALE_BINDING:
        return WaylandImageDescriptionCommitStatus::STALE_BINDING;
      case WaylandImageDescriptionAuthorityValidation::STALE_SURFACE:
        return WaylandImageDescriptionCommitStatus::STALE_SURFACE;
      case WaylandImageDescriptionAuthorityValidation::INVALID:
        return WaylandImageDescriptionCommitStatus::INVALID;
    }
    return WaylandImageDescriptionCommitStatus::INVALID;
  }

  mutable std::mutex m_mutex;
  std::optional<WaylandImageDescriptionPreparationRequest> m_request;
  uint64_t m_resourceGeneration{0};
  std::optional<WaylandImageDescriptionAuthorityValidation> m_forced;
  mutable uint32_t m_validateCount{0};
};

struct Fixture
{
  Fixture()
    : authority(std::make_shared<CAtomicAuthorityCommitter>()),
      sink(authority),
      handoff(authority, authority)
  {
  }

  std::shared_ptr<CAtomicAuthorityCommitter> authority;
  std::shared_ptr<CAtomicAuthorityCommitter> sink;
  CWaylandImageDescriptionPreparationHandoff handoff;
};

WaylandImageDescriptionHandoffResult Deliver(CWaylandImageDescriptionPreparationHandoff& handoff,
                                             WaylandImageDescriptionPreparationEvent event)
{
  handoff.Post(std::move(event));
  return handoff.DrainOne();
}
} // namespace

TEST(TestWaylandImageDescriptionPreparationHandoff, ExactReadyPublishesThroughExternalSink)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  EXPECT_EQ(Deliver(fixture.handoff, Ready(request, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);

  ASSERT_EQ(fixture.sink->publications.size(), 1U);
  EXPECT_EQ(fixture.sink->publications[0].availability, OutputPreparationAvailability::AVAILABLE);
  EXPECT_EQ(fixture.sink->publications[0].preparedResourceGeneration, 41U);
  EXPECT_NE(fixture.sink->publications[0].publicationGeneration, 41U);
  EXPECT_EQ(fixture.authority->ValidationCount(), 2U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, ReadyQueueingWakesOwnerWithoutCommittingInline)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  size_t wakeCount{0};
  fixture.handoff.SetReadyProgressionWake([&wakeCount] { ++wakeCount; });

  fixture.handoff.Post(Ready(request, 41));
  EXPECT_EQ(wakeCount, 1U);
  EXPECT_EQ(fixture.handoff.PendingCount(), 1U);
  EXPECT_TRUE(fixture.sink->publications.empty())
      << "READY callback only queues and wakes; owner-thread drain performs publication";

  EXPECT_EQ(fixture.handoff.DrainOne(), WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->publications.size(), 1U);
  EXPECT_EQ(wakeCount, 1U) << "draining an accepted event must not schedule another wake";
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     LateCallbackAfterAuthorityAndCommitterDestructionIsRevokedWithoutPublication)
{
  auto authority = std::make_shared<CAtomicAuthorityCommitter>();
  auto committer = std::make_shared<CAtomicAuthorityCommitter>();
  CWaylandImageDescriptionPreparationHandoff handoff(authority, committer);
  const auto request = Request();
  authority->SetCurrent(request, 41);

  authority.reset();
  committer.reset();
  handoff.Post(Ready(request, 41));

  EXPECT_EQ(handoff.DrainOne(), WaylandImageDescriptionHandoffResult::REVOKED);
  EXPECT_TRUE(handoff.GetAcceptedHistory().empty());
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     ReadyTerminalFailureDispositionIsRejectedBeforeExternalCalls)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  auto malformed = Ready(request, 41);
  malformed.failureDisposition =
      WaylandImageDescriptionFailureDisposition::TERMINAL_PHYSICAL_COMPLETE;

  EXPECT_EQ(Deliver(fixture.handoff, malformed),
            WaylandImageDescriptionHandoffResult::INVALID_EVENT);
  EXPECT_EQ(fixture.authority->ValidationCount(), 0U);
  EXPECT_EQ(fixture.sink->callCount, 0U);
  EXPECT_TRUE(fixture.handoff.GetAcceptedHistory().empty());

  EXPECT_EQ(Deliver(fixture.handoff, Ready(request, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  ASSERT_EQ(fixture.sink->publications.size(), 1U);
  EXPECT_EQ(fixture.sink->publications[0].publicationGeneration, 1U);
  EXPECT_EQ(fixture.handoff.GetAcceptedHistory().size(), 1U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, FailedCleanupDispositionRemainsValid)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  EXPECT_EQ(Deliver(fixture.handoff, Failed(request, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, FailedTerminalDispositionRemainsValid)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  EXPECT_EQ(Deliver(fixture.handoff, TerminalFailed(request, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     RevocationImmediatelyBeforeAtomicCommitLeavesCollectorUnchanged)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);
  fixture.handoff.SetBeforeCommitHookForTest([&] { fixture.authority->Revoke(); });
  EXPECT_EQ(Deliver(fixture.handoff, Ready(request, 41)),
            WaylandImageDescriptionHandoffResult::REVOKED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
  EXPECT_TRUE(fixture.sink->publications.empty());
  EXPECT_TRUE(fixture.handoff.GetAcceptedHistory().empty());
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     SupersessionImmediatelyBeforeAtomicCommitRejectsOldAndAcceptsNew)
{
  Fixture fixture;
  const auto oldRequest = Request();
  const auto newRequest = Request(201, 202, 203, 204, 205, 209);
  fixture.authority->SetCurrent(oldRequest, 41);
  fixture.handoff.SetBeforeCommitHookForTest([&]
                                             { fixture.authority->SetCurrent(newRequest, 42); });
  EXPECT_EQ(Deliver(fixture.handoff, Ready(oldRequest, 41)),
            WaylandImageDescriptionHandoffResult::REVOKED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
  EXPECT_TRUE(fixture.sink->publications.empty());

  fixture.handoff.SetBeforeCommitHookForTest({});
  EXPECT_EQ(Deliver(fixture.handoff, Ready(newRequest, 42)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->callCount, 2U);
  ASSERT_EQ(fixture.sink->publications.size(), 1U);
  EXPECT_EQ(fixture.sink->publications[0].publicationGeneration, 1U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     CollectorBackedSinkPreservesSemanticGenerationForNewResource)
{
  Fixture fixture;
  const auto first = Request();
  fixture.authority->SetCurrent(first, 41);
  ASSERT_EQ(Deliver(fixture.handoff, Ready(first, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  const auto firstHistory = fixture.handoff.GetAcceptedHistory();

  auto second = Request(201, 202, 203, 204, 205, 209);
  second.parameters = first.parameters;
  fixture.authority->SetCurrent(second, 42);
  ASSERT_EQ(Deliver(fixture.handoff, Ready(second, 42)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  const auto history = fixture.handoff.GetAcceptedHistory();
  ASSERT_EQ(history.size(), 2U);
  EXPECT_EQ(history[0].sinkResult.semanticGeneration, history[1].sinkResult.semanticGeneration);
  EXPECT_EQ(history[1].publication.preparedResourceGeneration, 42U);
  EXPECT_NE(history[0].publication.publicationGeneration,
            history[1].publication.publicationGeneration);
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     CollectorBackedSinkAdvancesChangedSemanticsIndependently)
{
  Fixture fixture;
  const auto first = Request();
  fixture.authority->SetCurrent(first, 41);
  ASSERT_EQ(Deliver(fixture.handoff, Ready(first, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);

  auto changed = Request(201, 202, 203, 204, 205, 209);
  changed.parameters.encoding = OutputSurfaceEncoding::HLG;
  changed.parameters.transfer = OutputColorTransfer::HLG;
  fixture.authority->SetCurrent(changed, 90);
  ASSERT_EQ(Deliver(fixture.handoff, Ready(changed, 90)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  const auto history = fixture.handoff.GetAcceptedHistory();
  EXPECT_EQ(history[1].sinkResult.semanticGeneration, history[0].sinkResult.semanticGeneration + 1);
  EXPECT_NE(history[1].sinkResult.semanticGeneration,
            history[1].publication.preparedResourceGeneration);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, SinkRejectionIsFailureAtomic)
{
  Fixture fixture;
  const auto first = Request();
  fixture.authority->SetCurrent(first, 41);
  fixture.sink->forcedResult = OutputPreparationPublicationResult{
      OutputPreparationPublicationStatus::GENERATION_EXHAUSTED, 77};
  EXPECT_EQ(Deliver(fixture.handoff, Ready(first, 41)),
            WaylandImageDescriptionHandoffResult::GENERATION_EXHAUSTED);
  EXPECT_TRUE(fixture.handoff.GetAcceptedHistory().empty());

  fixture.sink->forcedResult.reset();
  fixture.authority->SetCurrent(first, 41);
  EXPECT_EQ(Deliver(fixture.handoff, Ready(first, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  ASSERT_EQ(fixture.sink->publications.size(), 2U);
  EXPECT_EQ(fixture.sink->publications[0].publicationGeneration,
            fixture.sink->publications[1].publicationGeneration);
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     SingleDrainClaimPreventsDuplicateCommitAndReordering)
{
  Fixture fixture;
  fixture.authority->Force(WaylandImageDescriptionAuthorityValidation::CURRENT);
  fixture.handoff.Post(Ready(Request(), 41));
  fixture.handoff.Post(Ready(Request(201, 202, 203, 204, 205, 209), 42));

  std::mutex barrierMutex;
  std::condition_variable barrier;
  bool entered{false};
  bool release{false};
  fixture.handoff.SetBeforeCommitHookForTest(
      [&]
      {
        std::unique_lock lock(barrierMutex);
        entered = true;
        barrier.notify_all();
        barrier.wait(lock, [&] { return release; });
      });

  WaylandImageDescriptionHandoffResult firstResult{
      WaylandImageDescriptionHandoffResult::INVALID_EVENT};
  std::thread firstDrainer([&] { firstResult = fixture.handoff.DrainOne(); });
  {
    std::unique_lock lock(barrierMutex);
    barrier.wait(lock, [&] { return entered; });
  }
  EXPECT_EQ(fixture.handoff.DrainOne(), WaylandImageDescriptionHandoffResult::DRAIN_BUSY);
  {
    std::unique_lock lock(barrierMutex);
    release = true;
  }
  barrier.notify_all();
  firstDrainer.join();
  EXPECT_EQ(firstResult, WaylandImageDescriptionHandoffResult::ACCEPTED);

  fixture.handoff.SetBeforeCommitHookForTest({});
  EXPECT_EQ(fixture.handoff.DrainOne(), WaylandImageDescriptionHandoffResult::ACCEPTED);
  const auto history = fixture.handoff.GetAcceptedHistory();
  ASSERT_EQ(history.size(), 2U);
  EXPECT_EQ(history[0].publication.publicationGeneration, 1U);
  EXPECT_EQ(history[1].publication.publicationGeneration, 2U);
  EXPECT_EQ(fixture.sink->callCount, 2U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff,
     AtomicCommitSerializesCollectorMutationAgainstRevocation)
{
  Fixture fixture;
  const auto request = Request();
  fixture.authority->SetCurrent(request, 41);

  std::mutex barrierMutex;
  std::condition_variable barrier;
  bool commitEntered{false};
  bool releaseCommit{false};
  bool revocationStarted{false};
  fixture.authority->commitHook = [&]
  {
    std::unique_lock lock(barrierMutex);
    commitEntered = true;
    barrier.notify_all();
    barrier.wait(lock, [&] { return releaseCommit; });
  };

  fixture.handoff.Post(Ready(request, 41));
  WaylandImageDescriptionHandoffResult commitResult{
      WaylandImageDescriptionHandoffResult::INVALID_EVENT};
  std::thread drainer([&] { commitResult = fixture.handoff.DrainOne(); });
  {
    std::unique_lock lock(barrierMutex);
    barrier.wait(lock, [&] { return commitEntered; });
  }

  std::thread revoker(
      [&]
      {
        {
          std::unique_lock lock(barrierMutex);
          revocationStarted = true;
        }
        barrier.notify_all();
        fixture.authority->Revoke();
      });
  {
    std::unique_lock lock(barrierMutex);
    barrier.wait(lock, [&] { return revocationStarted; });
    releaseCommit = true;
  }
  barrier.notify_all();
  drainer.join();
  revoker.join();

  EXPECT_EQ(commitResult, WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
  ASSERT_EQ(fixture.handoff.GetAcceptedHistory().size(), 1U);

  fixture.authority->commitHook = {};
  EXPECT_EQ(Deliver(fixture.handoff, Ready(request, 41)),
            WaylandImageDescriptionHandoffResult::REVOKED);
  EXPECT_EQ(fixture.sink->callCount, 1U);
  EXPECT_EQ(fixture.handoff.GetAcceptedHistory().size(), 1U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, TerminalDeduplicationIsExactResourceScoped)
{
  Fixture fixture;
  fixture.authority->Force(WaylandImageDescriptionAuthorityValidation::CURRENT);
  const auto oldRequest = Request();
  const auto newRequest = Request(201, 202, 203, 204, 205, 209);
  ASSERT_EQ(Deliver(fixture.handoff, Ready(oldRequest, 41)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(Deliver(fixture.handoff, Ready(oldRequest, 41)),
            WaylandImageDescriptionHandoffResult::DUPLICATE);
  EXPECT_EQ(Deliver(fixture.handoff, Failed(oldRequest, 41)),
            WaylandImageDescriptionHandoffResult::CLEANUP_ONLY);
  EXPECT_EQ(Deliver(fixture.handoff, Failed(newRequest, 42)),
            WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.sink->callCount, 2U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, TypedAuthorityResultsPassThrough)
{
  Fixture fixture;
  const auto event = Ready(Request(), 41);
  const std::vector<
      std::pair<WaylandImageDescriptionAuthorityValidation, WaylandImageDescriptionHandoffResult>>
      cases{{WaylandImageDescriptionAuthorityValidation::REVOKED,
             WaylandImageDescriptionHandoffResult::REVOKED},
            {WaylandImageDescriptionAuthorityValidation::STALE_QUALIFICATION,
             WaylandImageDescriptionHandoffResult::STALE_QUALIFICATION},
            {WaylandImageDescriptionAuthorityValidation::STALE_RESOURCE,
             WaylandImageDescriptionHandoffResult::STALE_RESOURCE},
            {WaylandImageDescriptionAuthorityValidation::STALE_BINDING,
             WaylandImageDescriptionHandoffResult::STALE_BINDING},
            {WaylandImageDescriptionAuthorityValidation::STALE_SURFACE,
             WaylandImageDescriptionHandoffResult::STALE_SURFACE},
            {WaylandImageDescriptionAuthorityValidation::INVALID,
             WaylandImageDescriptionHandoffResult::INVALID_EVENT}};
  for (const auto& [authorityResult, expected] : cases)
  {
    fixture.authority->Force(authorityResult);
    EXPECT_EQ(Deliver(fixture.handoff, event), expected);
  }
  EXPECT_EQ(fixture.sink->callCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparationHandoff, PostOnlyQueuesCopiedEvent)
{
  Fixture fixture;
  fixture.authority->Force(WaylandImageDescriptionAuthorityValidation::CURRENT);
  {
    auto event = Ready(Request(), 41);
    fixture.handoff.Post(std::move(event));
  }
  EXPECT_EQ(fixture.handoff.PendingCount(), 1U);
  EXPECT_EQ(fixture.authority->ValidationCount(), 0U);
  EXPECT_EQ(fixture.sink->callCount, 0U);
  EXPECT_EQ(fixture.handoff.DrainOne(), WaylandImageDescriptionHandoffResult::ACCEPTED);
  EXPECT_EQ(fixture.handoff.DrainOne(), WaylandImageDescriptionHandoffResult::EMPTY);
}

} // namespace KODI::WINDOWING::WAYLAND
