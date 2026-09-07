/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"

#include <gtest/gtest.h>

#include <functional>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
class CTestWaylandGuiCompositeGlLifecycleAccess
{
public:
  using WinSystem = CWinSystemWaylandEGLContextGL;

  static void SetHooks(WinSystem& system, WinSystem::GuiCompositeBackendTestHooks hooks)
  {
    system.SetGuiCompositeBackendTestHooks(std::move(hooks));
  }

  static bool Prepare(WinSystem& system,
                      const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.PrepareModernGuiCandidate(request, CSizeInt{64, 64});
  }

  static bool PrepareAtSize(
      WinSystem& system,
      const KODI::VIDEO::GuiCompositePreparationRequest& request,
      CSizeInt size)
  {
    return system.PrepareModernGuiCandidate(request, size);
  }

  static bool Begin(WinSystem& system,
                    const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.BeginModernGuiComposite(request, false);
  }

  static bool BeginExecuted(WinSystem& system,
                            const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.BeginModernGuiComposite(request, true);
  }

  static void End(WinSystem& system) { system.EndModernGuiComposite(); }

  static GuiCompositeRenderDisposition BeginProduction(WinSystem& system)
  {
    return system.BeginGuiComposite(false);
  }

  static void SetModernRequest(WinSystem& system,
                               const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    std::scoped_lock lock(system.m_modernGuiPreparationMutex);
    system.m_modernGuiPreparation = request;
    system.m_guiCompositingRequested.store(
        request.contract.encoding != KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT,
        std::memory_order_release);
  }

  static std::optional<uint64_t> ActiveGeneration(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->identity.generation;
  }

  static std::optional<KODI::VIDEO::GuiSemanticState> SemanticState(const WinSystem& system)
  {
    return system.GetModernGuiSemanticState();
  }

  static std::optional<KODI::VIDEO::GuiContentValidity>
  ContentValidity(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->contentValidity;
  }

  static std::optional<KODI::VIDEO::GuiProducerCompletion>
  ProducerCompletion(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->producerCompletion;
  }

  static void ObserveRenderExecution(WinSystem& system, bool executed)
  {
    system.ObserveGuiRenderExecution(executed);
  }

  static void SetContent(WinSystem& system, KODI::VIDEO::GuiContentKind content)
  {
    ASSERT_TRUE(system.m_activeModernGuiResource);
    system.m_activeModernGuiResource->semantics.content = content;
  }

  static void SetGuiElementCount(WinSystem& system, unsigned int count)
  {
    system.m_GUIElementCount = count;
  }

  static std::optional<uint64_t> CandidateGeneration(const WinSystem& system)
  {
    if (!system.m_candidateModernGuiResource)
      return std::nullopt;
    return system.m_candidateModernGuiResource->identity.generation;
  }

  static bool ShouldProduceCandidate(
      const std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>& participant,
      const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return WinSystem::ShouldProduceModernGuiCandidate(participant, request);
  }

  static void Synchronize(WinSystem& system) { system.SynchronizeModernGuiActivation(); }
  static void ContextDestroyed(WinSystem& system) { system.DestroyModernGuiResourcesForContext(); }
  static bool RetireForWindowShutdown(WinSystem& system)
  {
    return system.RetireGuiCompositeResourcesForWindowDestruction();
  }
  static void RequestOutputTeardown(WinSystem& system) { system.RequestModernGuiOutputTeardown(); }
  static void AdoptDirectGuiOutputContract(WinSystem& system)
  {
    system.AdoptDirectGuiOutputContract();
  }

  static void InitializeRecreatedDefaultFramebufferOpaque(WinSystem& system,
                                                           CSizeInt attachedBuffer,
                                                           bool hdr)
  {
    system.InitializeDefaultFramebufferOpaque(attachedBuffer, hdr);
  }

  static WinSystem::HdrSurfaceIsolationGeometry SurfaceIsolationGeometry(
      CSizeInt logicalSurface, CSizeInt attachedBuffer)
  {
    return WinSystem::GetHdrSurfaceIsolationGeometry(logicalSurface, attachedBuffer);
  }

  static void SetOpaqueDefaultFramebufferInitializationHook(
      WinSystem& system, std::function<void(CSizeInt)> hook)
  {
    system.m_guiCompositeBackendTestHooks->initializeOpaqueDefaultFramebuffer = std::move(hook);
  }

  static void SetGuiTargetHooks(
      WinSystem& system,
      std::function<bool(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)> begin,
      std::function<void(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)> clear)
  {
    system.m_guiCompositeBackendTestHooks->beginGuiTarget = std::move(begin);
    system.m_guiCompositeBackendTestHooks->clearGuiTarget = std::move(clear);
  }

  static WinSystem::GuiCompositeGlCandidateBuildResult Failure(
      WinSystem::GuiCompositeGlCandidateBuildResult::Status status, int& cleanupCount)
  {
    auto resource = std::make_unique<WinSystem::GuiCompositeGlResource>();
    resource->cleanupObserver = [&cleanupCount] { ++cleanupCount; };
    return {status, std::move(resource)};
  }

  static WinSystem::GuiCompositeGlCandidateBuildResult Ready(int& cleanupCount)
  {
    auto resource = std::make_unique<WinSystem::GuiCompositeGlResource>();
    resource->cleanupObserver = [&cleanupCount] { ++cleanupCount; };
    return {WinSystem::GuiCompositeGlCandidateBuildResult::Status::READY, std::move(resource)};
  }

  static void SetShaderFailureBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Failure(WinSystem::GuiCompositeGlCandidateBuildResult::Status::SHADER_FAILED, cleanupCount); };
  }

  static void SetFboFailureBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Failure(WinSystem::GuiCompositeGlCandidateBuildResult::Status::FBO_FAILED, cleanupCount); };
  }

  static void SetReadyBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Ready(cleanupCount); };
  }

  static void SetReadyBuildAndCaptureSize(WinSystem& system,
                                          int& cleanupCount,
                                          std::optional<CSizeInt>& requestedSize)
  {
    system.m_guiCompositeBackendTestHooks->build =
        [&cleanupCount, &requestedSize](const auto&, CSizeInt size)
        {
          requestedSize = size;
          return Ready(cleanupCount);
        };
  }
};
} // namespace KODI::WINDOWING::WAYLAND

namespace
{
using namespace KODI::VIDEO;
using KODI::WINDOWING::WAYLAND::CTestWaylandGuiCompositeGlLifecycleAccess;
using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;

OutputPresentationAuthorization Authorization(uint64_t sequence)
{
  return {OutputAuthorizationOwner::PRESENTATION, {1, sequence, 1}, {2, sequence}, 3, 4, 5,
          std::nullopt};
}

GuiCompositePreparationRequest Request(uint64_t sequence, float referenceWhiteNits = 203.0F)
{
  OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = referenceWhiteNits;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 4;
  environment.settingsGeneration = 5;
  return {Authorization(sequence), environment,
          {GuiCompositeEncoding::SDR_IN_PQ, referenceWhiteNits, OutputColorRange::FULL}};
}

struct Fixture
{
  CWinSystemWaylandEGLContextGL system;
  GuiCompositeParticipant participant;
  int cleanupCount{0};
  int readyCount{0};
  int failureCount{0};

  Fixture()
  {
    CTestWaylandGuiCompositeGlLifecycleAccess::SetHooks(
        system,
        {.build = {},
         .report = [this](const auto& request, GuiCompositeBackendPreparationResult result,
                          std::optional<GuiCompositeResourceIdentity> resource)
         {
           if (result == GuiCompositeBackendPreparationResult::READY)
             ++readyCount;
           else
             ++failureCount;
           return participant.ReportPreparation(request, result, resource);
         },
         .snapshot = [this] { return std::optional{participant.GetSnapshot()}; },
         .complete = [this](const auto& resource, auto completion)
         { return participant.CompleteRetirement(resource, completion); },
         .markUnavailable = [this](const auto& resource)
         { return participant.MarkActivePhysicalUnavailable(resource); },
         .revoke = [this](const auto& candidate) { return participant.RevokeCandidate(candidate); },
         .initializeOpaqueDefaultFramebuffer = {},
         .beginGuiTarget = {},
         .clearGuiTarget = {}});
  }
};

void Activate(Fixture& fixture,
              const GuiCompositePreparationRequest& request,
              CSizeInt size = CSizeInt{64, 64})
{
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(
      CTestWaylandGuiCompositeGlLifecycleAccess::PrepareAtSize(fixture.system, request, size));
  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, request.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     SemanticStateFollowsActiveResourceAndObservesIndependentFrameFacts)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);

  auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->composition, GuiCompositionRequirement::REQUIRED);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetContent(fixture.system,
                                                         GuiContentKind::VALID);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 0);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_TRUE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_TRUE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     ExecutedModernPassClearsBeforeTraversalAndPublishesFullValidityAtEnd)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);

  std::vector<int> sequence;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system,
      [&sequence](const auto&, CSizeInt)
      {
        sequence.push_back(1);
        return true;
      },
      [&sequence](const auto&, CSizeInt) { sequence.push_back(2); });
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  EXPECT_EQ(sequence, std::vector<int>({1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  EXPECT_EQ(sequence, std::vector<int>({1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  EXPECT_EQ(sequence, std::vector<int>({1, 2, 1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  const auto validity = CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system);
  ASSERT_TRUE(validity);
  const auto activeGeneration =
      CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(activeGeneration);
  EXPECT_EQ(validity->resource.generation, *activeGeneration);
  EXPECT_EQ(validity->content, GuiContentKind::VALID);
  ASSERT_EQ(validity->validRegion.rectangles.size(), 1U);
  EXPECT_EQ(validity->validRegion.rectangles.front(), (CRectInt{0, 0, 64, 64}));
  const auto completion = CTestWaylandGuiCompositeGlLifecycleAccess::ProducerCompletion(fixture.system);
  ASSERT_TRUE(completion);
  EXPECT_TRUE(completion->completed);
  EXPECT_EQ(completion->resource.generation, *activeGeneration);
}

TEST(TestWaylandGuiCompositeGlLifecycle, FullValidityRetainsOddPhysicalBackingExtent)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request, {3840, 2161});

  std::optional<CSizeInt> clearedExtent;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system,
      [](const auto&, CSizeInt) { return true; },
      [&clearedExtent](const auto&, CSizeInt extent) { clearedExtent = extent; });

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  ASSERT_TRUE(clearedExtent);
  EXPECT_EQ(*clearedExtent, (CSizeInt{3840, 2161}));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);

  const auto validity = CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system);
  ASSERT_TRUE(validity);
  ASSERT_EQ(validity->validRegion.rectangles.size(), 1U);
  EXPECT_EQ(validity->validRegion.rectangles.front(), (CRectInt{0, 0, 3840, 2161}));
}

TEST(TestWaylandGuiCompositeGlLifecycle, NewActiveResourceStartsWithUndefinedContent)
{
  Fixture fixture;
  const auto first = Request(1);
  Activate(fixture, first);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetContent(fixture.system,
                                                         GuiContentKind::VALID);

  const auto successor = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(successor), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, successor));
  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, successor.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, successor.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);

  const auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     OutputTeardownClearsRetiringModernAuthorityBeforeIdleDirectRendering)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));

  // This is the same common-authority state produced by surface replacement:
  // the old HDR GUI contract is no longer active but has an exact physical
  // retirement obligation.
  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);
  CTestWaylandGuiCompositeGlLifecycleAccess::AdoptDirectGuiOutputContract(fixture.system);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::DIRECT);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::ABSENT);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     WindowShutdownCompletesExactRetirementBeforeOwnerAdmissionCloses)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  const auto identity = CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(identity);

  // This is the exact common transition performed by the shutdown close
  // boundary before the current-context hook runs.
  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::RetireForWindowShutdown(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::ABSENT);
  EXPECT_TRUE(snapshot.retiring.empty());
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     WindowShutdownRetainsTheExactRetiringIdentityUntilItsCompletionArrives)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  const auto identity = CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(identity);

  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);
  // Hold the exact completion as a deterministic shutdown barrier. The local
  // GL bundle may be deleted, but common retirement remains live until its
  // matching identity is completed.
  CTestWaylandGuiCompositeGlLifecycleAccess::SetHooks(
      fixture.system,
      {.build = {},
       .report = {},
       .snapshot = {},
       .complete = [](const auto&, auto) { return GuiCompositeParticipantStatus::RETIRING; },
       .markUnavailable = {},
       .revoke = {},
       .initializeOpaqueDefaultFramebuffer = {},
       .beginGuiTarget = {},
       .clearGuiTarget = {}});

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::RetireForWindowShutdown(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);
  ASSERT_EQ(fixture.participant.GetSnapshot().retiring.size(), 1U);
  EXPECT_EQ(fixture.participant.GetSnapshot().retiring.front().candidate.resource.generation,
            *identity);

  EXPECT_EQ(fixture.participant.CompleteRetirement(GuiCompositeResourceIdentity{*identity + 1},
                                                    GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
  EXPECT_EQ(fixture.participant.CompleteRetirement(GuiCompositeResourceIdentity{*identity},
                                                    GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::ABSENT);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ShaderFailureReportsTypedFailureWithoutIdentity)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetShaderFailureBuild(fixture.system,
                                                                    fixture.cleanupCount);

  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.failureCount, 1);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.active);
  EXPECT_TRUE(snapshot.retiring.empty());
}

TEST(TestWaylandGuiCompositeGlLifecycle, FboFailureCleansPartialCandidateWithoutIdentity)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetFboFailureBuild(fixture.system,
                                                                 fixture.cleanupCount);

  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.failureCount, 1);
  EXPECT_FALSE(fixture.participant.GetSnapshot().ready);
}

TEST(TestWaylandGuiCompositeGlLifecycle, BackendCandidateFailuresPreserveTheActiveLkg)
{
  Fixture fixture;
  const auto a = Request(1);
  Activate(fixture, a);
  ASSERT_TRUE(fixture.participant.GetSnapshot().active);
  EXPECT_EQ(fixture.participant.GetSnapshot().active->resource.generation, 1U);

  const auto shaderFailure = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(shaderFailure), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetShaderFailureBuild(fixture.system,
                                                                    fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, shaderFailure));
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_FALSE(snapshot.ready);

  const auto fboFailure = Request(3, 205.0F);
  ASSERT_EQ(fixture.participant.Request(fboFailure), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetFboFailureBuild(fixture.system,
                                                                 fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, fboFailure));
  snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 2);
}

TEST(TestWaylandGuiCompositeGlLifecycle, SupersededReadyCandidateIsRetiredBeforeNewReadyAuthority)
{
  Fixture fixture;
  Activate(fixture, Request(1));

  const auto b = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  const auto bReady = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(bReady);
  EXPECT_EQ(bReady->resource.generation, 2U);

  const auto c = Request(3, 205.0F);
  fixture.participant.InvalidateForNewerOutput(c.authorization);
  ASSERT_EQ(fixture.participant.Request(c), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, c));

  const auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  ASSERT_TRUE(snapshot.ready);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_EQ(snapshot.ready->resource.generation, 3U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 1);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossReconcilesReadyCandidateAndPreservesActiveContract)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.ready);
  const auto candidate = *snapshot.ready;

  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.preparing);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.participant.CompleteRetirement(candidate.resource,
                                                   GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossInvalidatesPreparingRequestBeforeItCanBuild)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);

  // The exact request is logical-only at this boundary: no GL bundle and no
  // physical generation exist. Context destruction must invalidate it rather
  // than permit an old-context request to allocate after recreation.
  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.preparing);
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.active);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.failureCount, 1);
  EXPECT_EQ(fixture.cleanupCount, 0);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  EXPECT_EQ(fixture.readyCount, 0);
  EXPECT_EQ(fixture.cleanupCount, 0);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossRetainsSemanticActiveButRequiresFreshPreparation)
{
  Fixture fixture;
  const auto a = Request(1);
  ASSERT_EQ(fixture.participant.Request(a), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, a));
  auto candidate = *fixture.participant.GetSnapshot().ready;
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(candidate, a.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, a.authorization), GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);

  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_FALSE(snapshot.activePhysicalResourceAvailable);
  EXPECT_EQ(fixture.cleanupCount, 1);

  // No fresh PREPARING authority means recreation cannot fabricate resource 2.
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, a));
  EXPECT_EQ(fixture.readyCount, 1);

  const auto b = Request(2);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.ready);
  EXPECT_EQ(snapshot.ready->resource.generation, 2U);
  EXPECT_EQ(fixture.readyCount, 2);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ModernPreparingRequestBlocksDefaultFramebufferRendering)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);

  // BeginGuiComposite follows the production dispatch path. This fixture has
  // no live coordinator snapshot source, so the logical PREPARING request
  // remains PREPARING. It still must not permit default-framebuffer rendering
  // before the participant has committed an exact resource ACTIVE.
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::CandidateGeneration(fixture.system));
  EXPECT_TRUE(fixture.participant.GetSnapshot().preparing);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ReadyCandidateBlocksUntilExactPromotionThenRendersActive)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, request.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     SameContractPhysicalGenerationSuccessorRequiresCandidateProduction)
{
  Fixture fixture;
  const auto a = Request(1);

  ASSERT_EQ(fixture.participant.Request(a), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, a));

  const auto aReady = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(aReady);

  GuiCompositePromotionLease aLease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*aReady, a.authorization, aLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(aLease, a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);
  ASSERT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);

  // Same GUI representation, but a new renderer physical-preparation lifetime.
  // This must not requalify A as B's physical resource.
  auto b = Request(2);
  ++b.authorization.rendererGeneration;

  ASSERT_TRUE(b.IsValid());
  EXPECT_TRUE(HasSameGuiCompositeContract(a.contract, b.contract));
  EXPECT_FALSE(HasSameGuiCompositePhysicalPreparation(a, b));

  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);

  const auto pending = fixture.participant.GetSnapshot();
  ASSERT_TRUE(pending.active);
  ASSERT_TRUE(pending.preparing);
  EXPECT_FALSE(pending.ready);
  EXPECT_EQ(pending.active->resource.generation, 1U);

  // The old ACTIVE resource remains the LKG, but PREPARING B independently
  // obligates the backend producer to construct an exact READY candidate.
  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::ShouldProduceCandidate(pending, b));
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
}

TEST(TestWaylandGuiCompositeGlLifecycle, IncompatibleActiveResourceBlocksUntilReplacementIsActive)
{
  Fixture fixture;
  const auto a = Request(1);
  Activate(fixture, a);
  ASSERT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);

  const auto b = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, b);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::CandidateGeneration(fixture.system), 2U);
  const auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->composition, GuiCompositionRequirement::REQUIRED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::BLOCKED);

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, b.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, b.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 2U);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     PhysicalGuiPreparationPropagatesExactRequestedExtent)
{
  Fixture fixture;
  const auto request = Request(1);
  const CSizeInt physicalExtent{3840, 2161};
  std::optional<CSizeInt> backendSize;

  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuildAndCaptureSize(
      fixture.system, fixture.cleanupCount, backendSize);

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::PrepareAtSize(
      fixture.system, request, physicalExtent));

  ASSERT_TRUE(backendSize);
  EXPECT_EQ(*backendSize, physicalExtent);

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  EXPECT_EQ(fixture.readyCount, 1);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     RecreatedSurfacesInitializeOpaqueFramebufferBeforeAnyGuiComposite)
{
  // Explicit fractional-scale geometry: logical Wayland coordinates are
  // smaller than the physical framebuffer backing the presentation target.
  const CSizeInt logicalSurface{2259, 1271};
  const CSizeInt attachedBuffer{3840, 2161};
  const auto geometry = CTestWaylandGuiCompositeGlLifecycleAccess::SurfaceIsolationGeometry(
      logicalSurface, attachedBuffer);
  EXPECT_EQ(geometry.logicalSurface, logicalSurface);
  EXPECT_EQ(geometry.attachedBuffer, attachedBuffer);

  for (const bool hdr : {false, true})
  {
    Fixture fixture;
    std::optional<CSizeInt> initialized;
    CTestWaylandGuiCompositeGlLifecycleAccess::SetOpaqueDefaultFramebufferInitializationHook(
        fixture.system, [&initialized](CSizeInt size) { initialized = size; });

    // A newly current surface must be initialized even when no modern GUI
    // resource is active yet. This is the exact first-visible-frame boundary.
    CTestWaylandGuiCompositeGlLifecycleAccess::InitializeRecreatedDefaultFramebufferOpaque(
        fixture.system, attachedBuffer, hdr);

    ASSERT_TRUE(initialized);
    EXPECT_EQ(*initialized, attachedBuffer);
    EXPECT_NE(*initialized, logicalSurface);
  }
}
} // namespace
