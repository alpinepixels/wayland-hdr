#include "../VulkanRuntimeGenerationController.h"
#include "VulkanNativeGraphTestFixture.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "windowing/wayland/WaylandRuntimeStateProtocol.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>
#include <vector>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VulkanNativeRuntimeSnapshot Snapshot(uint64_t generation)
{
  VulkanNativeRuntimeSnapshot snapshot;
  snapshot.surfaceIdentity = {1};
  snapshot.drawableGeneration = {generation};
  snapshot.geometry = {{64, 36}, {64, 36}, {64, 36}, 1.0,
                       KODI::WINDOWING::PresentationGeneration{generation},
                       snapshot.drawableGeneration};
  return snapshot;
}

class DeterministicRuntimeHost final : public VulkanRuntimeGenerationHost
{
public:
  std::optional<VulkanNativeRuntimeSnapshot> current{Snapshot(1)};
  VulkanRuntimeGenerationController* controller{};
  std::vector<std::string> calls;
  std::vector<uint64_t> builds;
  std::vector<VulkanRuntimeBundle*> attached;
  std::vector<VulkanRuntimeBundle*> retired;
  std::vector<std::string> candidatePublicationEvents;
  uint64_t changeGenerationDuringNextBuild{};
  bool failBuild{};
  bool failAttach{};
  bool failActivate{};
  CandidatePublicationReadiness candidatePublicationReadiness{
      CandidatePublicationReadiness::READY};
  bool activeWasVisibleDuringActivate{};
  bool publishedCandidateWasActive{};
  bool shutdownDuringNextBuild{};
  bool shutdownDuringNextHostCommit{};
  unsigned int baseRenderCalls{};
  uint64_t hostTicketGeneration{};
  VulkanRuntimeBundle* staged{};

  std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    calls.emplace_back("snapshot");
    return current;
  }

  VulkanNativeRuntimeBuilderResult BuildCandidate(const VulkanNativeRuntimeRecipe&,
                                                   const VulkanNativeRuntimeSnapshot& snapshot,
                                                   VulkanRuntimeBundle*)
      noexcept override
  {
    calls.emplace_back("build");
    builds.push_back(snapshot.drawableGeneration.value);
    if (shutdownDuringNextBuild && controller)
    {
      shutdownDuringNextBuild = false;
      controller->RequestShutdown();
    }
    if (changeGenerationDuringNextBuild)
    {
      current = Snapshot(changeGenerationDuringNextBuild);
      changeGenerationDuringNextBuild = 0;
    }
    if (failBuild)
      return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};

    auto candidate = std::make_unique<VulkanRuntimeBundle>();
    VulkanRuntimeCapabilities capabilities;
    capabilities.vendor = std::to_string(snapshot.drawableGeneration.value);
    const auto realizationKey = MakeVulkanRuntimeRealizationKey(snapshot);
    if (!realizationKey || !candidate->SetRealizationKey(*realizationKey))
      return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
    if (!candidate->MarkReady(std::move(capabilities)))
      return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
    return {VulkanNativeRuntimeBuilderStatus::SUCCESS, std::move(candidate), {}, {}};
  }

  CandidatePublicationReadiness PrepareCandidatePublication(VulkanRuntimeBundle&) noexcept override
  {
    candidatePublicationEvents.emplace_back("prepare");
    return candidatePublicationReadiness;
  }

  void CancelCandidatePublication(VulkanRuntimeBundle&) noexcept override
  {
    candidatePublicationEvents.emplace_back("cancel");
  }

  std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("host_prepare");
    if (failAttach || staged || !runtime.PrepareActivation())
      return std::nullopt;
    if (failActivate)
    {
      runtime.CancelPreparedActivation();
      return std::nullopt;
    }
    staged = &runtime;
    return HostActivationTicket{++hostTicketGeneration, &runtime};
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    calls.emplace_back("host_commit");
    if (shutdownDuringNextHostCommit && controller)
    {
      shutdownDuringNextHostCommit = false;
      controller->RequestShutdown();
    }
    activeWasVisibleDuringActivate = controller && controller->ActiveRuntime() == ticket.candidate;
    if (!staged || staged != ticket.candidate || !ticket.IsValid())
      return;
    staged->CommitPreparedActivation();
    attached.push_back(staged);
    staged = nullptr;
  }

  void CancelHostActivation(HostActivationTicket ticket) noexcept override
  {
    calls.emplace_back("host_cancel");
    if (staged && ticket.candidate == staged)
      staged->CancelPreparedActivation();
    staged = nullptr;
  }

  bool Attach(VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("attach");
    if (failAttach)
      return false;
    attached.push_back(&runtime);
    return true;
  }

  bool Activate(VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("activate");
    activeWasVisibleDuringActivate = controller && controller->ActiveRuntime() == &runtime;
    return !failActivate && runtime.Activate();
  }

  void RuntimePublished(VulkanRuntimeBundle& runtime) noexcept override
  {
    candidatePublicationEvents.emplace_back("published");
    publishedCandidateWasActive = controller && controller->IsActive() &&
                                  controller->ActiveRuntime() == &runtime;
  }

  bool Retire(VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("retire");
    if (!runtime.BeginRetire() || !runtime.FinishRetire())
      return false;
    retired.push_back(&runtime);
    return true;
  }

  void Detach(VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("detach");
    const auto it = std::find(attached.begin(), attached.end(), &runtime);
    if (it != attached.end())
      attached.erase(it);
  }

  bool BeginBaseRender() noexcept override
  {
    ++baseRenderCalls;
    return true;
  }
};

struct VulkanRuntimeGenerationControllerTest : testing::Test
{
  DeterministicRuntimeHost host;
  VulkanRuntimeGenerationController controller{host};

  void SetUp() override
  {
    host.controller = &controller;
    ASSERT_TRUE(controller.SetRecipe({}));
  }

  void PublishInitial()
  {
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    ASSERT_TRUE(controller.IsActive());
  }
};

class NativeGraphRuntimeHost : public VulkanRuntimeGenerationHost
{
public:
  VulkanNativeRuntimeRecipe recipe{TEST::GuiOnlyRecipe()};
  uint64_t drawableGeneration{1};
  std::vector<std::unique_ptr<TEST::NativeGraphState>> states;
  std::vector<VulkanRuntimeBundle*> attached;
  std::vector<VulkanRuntimeBundle*> retired;
  std::vector<VulkanRuntimeBundle*> detached;
  std::vector<uint64_t> builtDrawableGenerations;
  std::vector<bool> retiredAfterQuiescence;
  VulkanRuntimeGenerationController* controller{};
  unsigned int baseRenderCalls{};
  uint64_t hostTicketGeneration{};
  uint64_t outputActivationTicketGeneration{};
  std::optional<VulkanRuntimeGenerationController::ActivationTransactionPhase>
      phaseObservedAfterRuntimeBeforeOutputCommit;
  VulkanRuntimeBundle* staged{};
  VulkanRuntimeBundle* preparedCandidate{};
  bool returnBusyOnce{};
  bool busyReturned{};
  unsigned int outputActivationCalls{};
  unsigned int hostActivationCommits{};
  unsigned int runtimePublishedCalls{};
  unsigned int outputActivationCommittedCalls{};

  std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    auto snapshot = TEST::GuiOnlySnapshot(recipe, drawableGeneration);
    snapshot.geometry.generation =
        KODI::WINDOWING::PresentationGeneration{drawableGeneration};
    return snapshot;
  }

  VulkanNativeRuntimeBuilderResult BuildCandidate(
      const VulkanNativeRuntimeRecipe& candidateRecipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      VulkanRuntimeBundle* predecessor) noexcept override
  {
    builtDrawableGenerations.push_back(snapshot.drawableGeneration.value);
    states.emplace_back(std::make_unique<TEST::NativeGraphState>());
    return TEST::BuildGuiOnlyRuntime(*states.back(), snapshot.drawableGeneration.value,
                                     candidateRecipe, {64, 36}, predecessor);
  }

  std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle& runtime) noexcept override
  {
    if (staged || !runtime.PrepareActivation())
      return std::nullopt;
    staged = &runtime;
    preparedCandidate = &runtime;
    return HostActivationTicket{++hostTicketGeneration, &runtime};
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    if (!ticket.IsValid() || staged != ticket.candidate)
      return;
    staged->CommitPreparedActivation();
    ++hostActivationCommits;
    attached.push_back(staged);
    staged = nullptr;
  }

  void CancelHostActivation(HostActivationTicket ticket) noexcept override
  {
    if (staged && ticket.candidate == staged)
      staged->CancelPreparedActivation();
    staged = nullptr;
  }

  void RuntimePublished(VulkanRuntimeBundle&) noexcept override { ++runtimePublishedCalls; }

  void OutputActivationCommitted(
      VulkanRuntimeBundle*,
      VulkanRuntimeBundle&,
      const KODI::VIDEO::OutputCoordinatorActivationReservation&) noexcept override
  {
    ++outputActivationCommittedCalls;
  }

  OutputActivationPreparation PrepareOutputActivation(
      VulkanRuntimeBundle& candidate,
      VulkanRuntimeBundle*,
      OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept override
  {
    preparation = {};
    reservation = {};
    const auto correlation = candidate.OutputTransitionProvenance();
    if (!correlation)
      return OutputActivationPreparation::NOT_REQUIRED;
    if (!correlation->IsValid())
      return OutputActivationPreparation::FAILED;

    preparation.correlation = *correlation;
    preparation.deferralBegun = true;
    KODI::VIDEO::OutputCoordinatorActivationTicket activation;
    activation.value = ++outputActivationTicketGeneration;
    activation.transitionGeneration = correlation->transitionGeneration;
    activation.outputGeneration = correlation->transitionGeneration;
    reservation.correlation = *correlation;
    reservation.coordinator = activation;
    reservation.ownerBindings = {
        *correlation, activation, outputActivationTicketGeneration, {}, {}, {}};
    return OutputActivationPreparation::READY;
  }

  KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept override
  {
    ++outputActivationCalls;
    if (returnBusyOnce && !busyReturned)
    {
      busyReturned = true;
      return KODI::VIDEO::OutputActivationCommitGateResult::BUSY;
    }
    if (!reservation.IsValid() || !commitHostAndRuntime || !commitHostAndRuntime(commitContext))
      return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
    if (controller)
      phaseObservedAfterRuntimeBeforeOutputCommit = controller->ActivationPhase();
    return KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED;
  }

  bool Attach(VulkanRuntimeBundle& runtime) noexcept override
  {
    attached.push_back(&runtime);
    return true;
  }

  bool Activate(VulkanRuntimeBundle& runtime) noexcept override
  {
    return runtime.Activate();
  }

  bool Retire(VulkanRuntimeBundle& runtime) noexcept override
  {
    retiredAfterQuiescence.push_back(runtime.IsQuiescent());
    if (!runtime.BeginRetire() || !runtime.FinishRetire())
      return false;
    retired.push_back(&runtime);
    return true;
  }

  void Detach(VulkanRuntimeBundle& runtime) noexcept override
  {
    detached.push_back(&runtime);
    const auto it = std::find(attached.begin(), attached.end(), &runtime);
    if (it != attached.end())
      attached.erase(it);
  }

  bool BeginBaseRender() noexcept override
  {
    ++baseRenderCalls;
    return true;
  }
};

struct VulkanNativeGraphGenerationControllerTest : testing::Test
{
  NativeGraphRuntimeHost host;
  VulkanRuntimeGenerationController controller{host};

  void SetUp() override
  {
    host.controller = &controller;
    ASSERT_TRUE(controller.SetRecipe(host.recipe));
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    ASSERT_TRUE(controller.IsActive());
    ASSERT_TRUE(controller.ActiveRuntime()->HasNativeGraph());
  }

  bool AcceptGuiFrame(VulkanRuntimeBundle& bundle)
  {
    auto& frame = bundle.GuiGraph()->Frame();
    return frame.BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
           frame.EndFrame() == VulkanGuiFrameStatus::SUCCESS;
  }

  bool DrainUntilGeneration(uint64_t generation)
  {
    for (unsigned int i = 0; i < 96; ++i)
    {
      if (controller.IsActive() && controller.AdmittedGeneration() == generation)
        return true;
      if (!host.states.empty())
      {
        auto& state = *host.states.back();
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      }
      const auto progress = controller.Progress();
      if (progress == VulkanRuntimeGenerationProgress::UNAVAILABLE ||
          progress == VulkanRuntimeGenerationProgress::SHUTDOWN)
        return false;
    }
    return controller.IsActive() && controller.AdmittedGeneration() == generation;
  }
};

class FractionalScaleNativeGraphRuntimeHost final : public NativeGraphRuntimeHost
{
public:
  Actor::Protocol protocol{"VulkanWaylandRuntimeGenerationTest"};
  TEST::NativeGraphState nativeState;
  KODI::WINDOWING::PresentationGeneration presentationGeneration{2};
  KODI::WINDOWING::PresentationDrawableGeneration waylandDrawableGeneration{2};
  CSizeInt logicalExtent{2259, 1271};
  double scale{1.0};
  unsigned int consumedBufferScaleMessages{};
  std::vector<unsigned int> consumedMessagesAtSnapshot;

  std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    consumedMessagesAtSnapshot.push_back(consumedBufferScaleMessages);
    auto snapshot = TEST::GuiOnlySnapshot(recipe, waylandDrawableGeneration.value);
    const auto scaledExtent =
        KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol::ScaleExtent(logicalExtent, scale);
    const VkExtent2D drawableExtent{static_cast<uint32_t>(scaledExtent.Width()),
                                    static_cast<uint32_t>(scaledExtent.Height())};
    snapshot.drawableGeneration = waylandDrawableGeneration;
    snapshot.geometry = {logicalExtent, logicalExtent,
                         {static_cast<int>(drawableExtent.width),
                          static_cast<int>(drawableExtent.height)},
                         scale, presentationGeneration, waylandDrawableGeneration};
    snapshot.guiExtent = drawableExtent;
    return snapshot;
  }

  void ProgressRuntimeStateBeforeRender() noexcept override
  {
    Actor::Message* message{};
    while (protocol.ReceiveOutMessage(&message))
    {
      double newScale{scale};
      if (KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol::ReadBufferScale(
              *message, true, newScale) &&
          newScale != scale)
      {
        ++consumedBufferScaleMessages;
        scale = newScale;
        ++presentationGeneration.value;
        ++waylandDrawableGeneration.value;
      }
      message->Release();
    }
  }

  VulkanNativeRuntimeBuilderResult BuildCandidate(
      const VulkanNativeRuntimeRecipe& candidateRecipe,
      const VulkanNativeRuntimeSnapshot& snapshot,
      VulkanRuntimeBundle* predecessor) noexcept override
  {
    builtDrawableGenerations.push_back(snapshot.drawableGeneration.value);
    TEST::g_nativeGraphState = &nativeState;
    TEST::g_state = &nativeState.draw;
    nativeState.surfaceExtent = snapshot.guiExtent;
    nativeState.draw.maxImageExtent = {snapshot.guiExtent.width, snapshot.guiExtent.height, 1};
    return VulkanNativeRuntimeBuilder::CreateFromRecipe(
        candidateRecipe, snapshot, TEST::GuiOnlyOutputResolver(), TEST::NativeApis(), predecessor);
  }
};

struct VulkanWaylandFractionalScaleRuntimeIntegrationTest : testing::Test
{
  FractionalScaleNativeGraphRuntimeHost host;
  VulkanRuntimeGenerationController controller{host};

  void SetUp() override
  {
    host.controller = &controller;
    ASSERT_TRUE(controller.SetRecipe(host.recipe));
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    ASSERT_TRUE(controller.IsActive());
  }
};
} // namespace

TEST_F(VulkanWaylandFractionalScaleRuntimeIntegrationTest,
       QueuedBufferScaleProgressesBeforeSnapshotAndReplacesSameDomainRuntime)
{
  auto* initialRuntime = controller.ActiveRuntime();
  ASSERT_NE(initialRuntime, nullptr);
  ASSERT_TRUE(initialRuntime->RealizationKey());
  EXPECT_EQ(initialRuntime->RealizationKey()->drawable.value, 2U);
  EXPECT_EQ(initialRuntime->WaylandTarget()->Geometry().logicalSurfaceExtent,
            (CSizeInt{2259, 1271}));
  EXPECT_EQ(initialRuntime->WaylandTarget()->Geometry().scale, 1.0);
  EXPECT_EQ(initialRuntime->WaylandTarget()->Geometry().drawableExtent,
            (CSizeInt{2259, 1271}));

  const auto executionIdentity = initialRuntime->Foundation()->Device().ExecutionContext();
  const auto foundationDomain = initialRuntime->FoundationDomain();
  const auto surfaceDomain = initialRuntime->WaylandTarget()->SurfaceDomain();
  const auto initialSwapchain =
      initialRuntime->WaylandTarget()->Target().Swapchain()->Swapchain();
  ASSERT_NE(initialSwapchain, VK_NULL_HANDLE);

  KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol::QueueBufferScale(host.protocol, 1.7);
  EXPECT_EQ(host.consumedBufferScaleMessages, 0U);

  // The controller's normal render entry first invokes the host progression hook, then acquires
  // the snapshot used for realization-key freshness and replacement.
  static_cast<void>(controller.BeginRender());
  ASSERT_EQ(host.consumedBufferScaleMessages, 1U);
  ASSERT_GT(host.consumedMessagesAtSnapshot.size(), 1U);
  EXPECT_EQ(host.consumedMessagesAtSnapshot.back(), 1U);
  EXPECT_DOUBLE_EQ(host.scale, 1.7);
  EXPECT_EQ(host.presentationGeneration.value, 3U);
  EXPECT_EQ(host.waylandDrawableGeneration.value, 3U);
  const auto drawableWidth = static_cast<int>(std::round(2259.0 * 1.7));
  const auto drawableHeight = static_cast<int>(std::round(1271.0 * 1.7));
  EXPECT_EQ(drawableWidth, 3840);
  EXPECT_EQ(drawableHeight, 2161);

  for (unsigned int attempt = 0; attempt < 32 &&
                                  (!controller.IsActive() ||
                                   controller.AdmittedGeneration() != 3);
       ++attempt)
    static_cast<void>(controller.BeginRender());

  ASSERT_TRUE(controller.IsActive());
  ASSERT_EQ(controller.AdmittedGeneration(), 3U);
  ASSERT_EQ(controller.RuntimeInstanceGeneration(), 2U);
  ASSERT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{2, 3}));

  auto* replacement = controller.ActiveRuntime();
  ASSERT_NE(replacement, nullptr);
  ASSERT_TRUE(replacement->RealizationKey());
  EXPECT_EQ(replacement->RealizationKey()->drawable.value, 3U);
  EXPECT_EQ(replacement->WaylandTarget()->Geometry().logicalSurfaceExtent,
            (CSizeInt{2259, 1271}));
  EXPECT_DOUBLE_EQ(replacement->WaylandTarget()->Geometry().scale, 1.7);
  EXPECT_EQ(replacement->WaylandTarget()->Geometry().drawableExtent,
            (CSizeInt{drawableWidth, drawableHeight}));
  EXPECT_EQ(replacement->Foundation()->Device().ExecutionContext(), executionIdentity);
  EXPECT_EQ(replacement->FoundationDomain(), foundationDomain);
  EXPECT_EQ(replacement->WaylandTarget()->SurfaceDomain(), surfaceDomain);

  const auto successorSwapchain =
      replacement->WaylandTarget()->Target().Swapchain()->Swapchain();
  EXPECT_NE(successorSwapchain, VK_NULL_HANDLE);
  EXPECT_NE(successorSwapchain, initialSwapchain);
  EXPECT_EQ(host.nativeState.instanceCreates, 1U);
  EXPECT_EQ(host.nativeState.deviceCreates, 1U);
  EXPECT_EQ(host.nativeState.surfaceCreates, 1U);
  ASSERT_EQ(host.nativeState.createdSwapchains.size(), 2U);
  ASSERT_EQ(host.nativeState.oldSwapchains.size(), 2U);
  EXPECT_EQ(host.nativeState.oldSwapchains[0], VK_NULL_HANDLE);
  EXPECT_EQ(host.nativeState.oldSwapchains[1], initialSwapchain);
}

TEST_F(VulkanRuntimeGenerationControllerTest, InitialPublicationUsesRealBundleAndHidesCandidateUntilActive)
{
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.ActiveRuntime(), nullptr);
  EXPECT_EQ(controller.ActiveRuntime()->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_FALSE(host.activeWasVisibleDuringActivate);
  EXPECT_EQ(host.calls[0], "snapshot");
  EXPECT_EQ(host.calls[1], "build");
  const auto hostPrepare = std::find(host.calls.begin(), host.calls.end(), "host_prepare");
  ASSERT_NE(hostPrepare, host.calls.end());
  const auto finalValidation = std::next(hostPrepare);
  ASSERT_NE(finalValidation, host.calls.end());
  EXPECT_EQ(*finalValidation, "snapshot");
  const auto hostCommit = std::next(finalValidation);
  ASSERT_NE(hostCommit, host.calls.end());
  EXPECT_EQ(*hostCommit, "host_commit");
  EXPECT_EQ(controller.AdmittedGeneration(), 1u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 1u);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "published"}));
  EXPECT_TRUE(host.publishedCandidateWasActive);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ProvisionalGeometryCanActivateBeforeNaturalFractionalScaleReplacement)
{
  host.current->geometry = {{3840, 2160}, {3840, 2160}, {3840, 2160}, 1.0,
                            KODI::WINDOWING::PresentationGeneration{1},
                            KODI::WINDOWING::PresentationDrawableGeneration{1}};
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.ActiveRuntime(), nullptr);
  const auto provisionalKey = controller.ActiveRuntime()->RealizationKey();
  ASSERT_TRUE(provisionalKey);
  EXPECT_EQ(provisionalKey->presentation.value, 1U);
  EXPECT_EQ(provisionalKey->drawable.value, 1U);

  // Wayland's fractional-scale/configure update arrives after initial admission.
  // The next ordinary snapshot observation is sufficient to request replacement;
  // startup does not need a synchronous geometry-settlement roundtrip.
  auto fractional = Snapshot(2);
  fractional.geometry = {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                          KODI::WINDOWING::PresentationGeneration{2},
                          KODI::WINDOWING::PresentationDrawableGeneration{2}};
  host.current = fractional;

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);

  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.ActiveRuntime(), nullptr);
  const auto fractionalKey = controller.ActiveRuntime()->RealizationKey();
  ASSERT_TRUE(fractionalKey);
  const auto expectedKey = MakeVulkanRuntimeRealizationKey(*host.current);
  ASSERT_TRUE(expectedKey);
  EXPECT_EQ(*fractionalKey, *expectedKey);
  EXPECT_NE(*fractionalKey, *provisionalKey);
  EXPECT_EQ(fractionalKey->presentation.value, 2U);
  EXPECT_EQ(fractionalKey->drawable.value, 2U);
  EXPECT_EQ(controller.AdmittedGeneration(), 2U);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 2U);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2}));
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       CandidatePublicationBindingIsCancelledWhenHostActivationFails)
{
  host.failActivate = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "cancel"}));
  EXPECT_FALSE(host.publishedCandidateWasActive);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ShutdownCancelsPartiallyPreparedCandidatePublicationAfterWaiting)
{
  host.candidatePublicationReadiness = CandidatePublicationReadiness::WAITING;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::PREPARING);
  EXPECT_EQ(host.candidatePublicationEvents, (std::vector<std::string>{"prepare"}));

  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "cancel"}));
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       StaleCandidateNeverReservesOutputOwnerPublication)
{
  host.changeGenerationDuringNextBuild = 2;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_TRUE(host.candidatePublicationEvents.empty());
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "published"}));
}

TEST_F(VulkanRuntimeGenerationControllerTest, IdleReplacementRetainsPredecessorUntilCommit)
{
  PublishInitial();
  host.calls.clear();
  host.current = Snapshot(2);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING); // Begin quiesce
  ASSERT_EQ(host.attached.size(), 1u);
  // With no accepted frame work, BeginQuiesce can establish QUIESCENT immediately.
  EXPECT_EQ(host.attached.front()->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front()->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 2u);
  ASSERT_EQ(host.attached.size(), 1u);
  ASSERT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(controller.ActiveRuntime()->Capabilities().vendor, "2");
}

TEST_F(VulkanRuntimeGenerationControllerTest, StaleGenerationClosesBeginRenderAdmissionBeforeBaseHook)
{
  PublishInitial();
  EXPECT_TRUE(controller.BeginRender());
  EXPECT_EQ(host.baseRenderCalls, 1u);
  host.current = Snapshot(2);
  EXPECT_FALSE(controller.BeginRender());
  EXPECT_FALSE(controller.CanBeginRender(1));
  EXPECT_FALSE(controller.CanBeginRender(2));
  EXPECT_EQ(host.baseRenderCalls, 1u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, GenerationCoalescesWhileOldBundleDrains)
{
  PublishInitial();
  host.current = Snapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  host.current = Snapshot(3);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.LatestRequestedGeneration(), 3u);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 3}));
}

TEST_F(VulkanRuntimeGenerationControllerTest, CandidateThatTurnsStaleIsDiscardedAndRetriedOnNextCall)
{
  PublishInitial();
  host.current = Snapshot(2);
  static_cast<void>(controller.Progress());
  static_cast<void>(controller.Progress());
  host.changeGenerationDuringNextBuild = 3;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(controller.AdmittedGeneration(), 3u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, RepeatedStaleCandidatesAreBoundedToOneBuildPerCall)
{
  PublishInitial();
  host.current = Snapshot(2);
  static_cast<void>(controller.Progress());
  static_cast<void>(controller.Progress());
  host.changeGenerationDuringNextBuild = 3;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(host.builds.size(), 2u);
  host.changeGenerationDuringNextBuild = 4;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(host.builds.size(), 3u);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds.size(), 4u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, BuilderFailureAfterRetirementDoesNotResurrectOldRuntime)
{
  PublishInitial();
  host.current = Snapshot(2);
  static_cast<void>(controller.Progress());
  static_cast<void>(controller.Progress());
  host.failBuild = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::UNAVAILABLE);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_FALSE(controller.CanBeginRender(1));
}

TEST_F(VulkanRuntimeGenerationControllerTest, HostPreparationFailureDoesNotPublishCandidate)
{
  host.failAttach = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_NE(std::find(host.calls.begin(), host.calls.end(), "host_prepare"), host.calls.end());
  EXPECT_EQ(host.attached.size(), 0u);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::UNAVAILABLE);
}

TEST_F(VulkanRuntimeGenerationControllerTest, CandidateActivationPreparationFailureIsCancelled)
{
  host.failActivate = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_NE(std::find(host.calls.begin(), host.calls.end(), "host_prepare"), host.calls.end());
  EXPECT_EQ(host.attached.size(), 0u);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "cancel"}));
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 0u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, ShutdownWhileQuiescingDrainsAndNeverBuildsReplacement)
{
  PublishInitial();
  host.current = Snapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
}

TEST_F(VulkanRuntimeGenerationControllerTest, ShutdownDuringBuildDiscardsUnpublishedCandidate)
{
  host.shutdownDuringNextBuild = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_EQ(host.attached.size(), 0u);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ShutdownAfterCommitBeginsWaitsForCoherentPublication)
{
  host.shutdownDuringNextHostCommit = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(controller.ActiveRuntime()->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_TRUE(host.publishedCandidateWasActive);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_EQ(host.retired.size(), 1u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, TwoCompleteReplacementTransactionsAdvanceRuntimeIdentityTwice)
{
  PublishInitial();
  for (uint64_t generation : {2u, 3u})
  {
    host.current = Snapshot(generation);
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  }
  EXPECT_EQ(controller.AdmittedGeneration(), 3u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3u);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       OutputTransitionCorrelationSurvivesRecipeSupersessionDuringReplacement)
{
  const KODI::VIDEO::OutputTransitionCorrelation first{{81}, 4};
  auto firstRecipe = host.recipe;
  firstRecipe.outputTransitionCorrelation = first;
  ASSERT_TRUE(controller.SetRecipe(firstRecipe));
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);

  // The latest committed output transition can arrive while the current runtime is draining.
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  const KODI::VIDEO::OutputTransitionCorrelation latest{{81}, 5};
  auto latestRecipe = host.recipe;
  latestRecipe.outputTransitionCorrelation = latest;
  ASSERT_TRUE(controller.SetRecipe(latestRecipe));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_NE(controller.ActiveRuntime(), nullptr);
  ASSERT_TRUE(controller.ActiveRuntime()->OutputTransitionProvenance());
  ASSERT_TRUE(host.phaseObservedAfterRuntimeBeforeOutputCommit);
  EXPECT_EQ(*host.phaseObservedAfterRuntimeBeforeOutputCommit,
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  EXPECT_FALSE(controller.ActivationPhase());
  EXPECT_EQ(*controller.ActiveRuntime()->OutputTransitionProvenance(), latest);
  EXPECT_NE(*controller.ActiveRuntime()->OutputTransitionProvenance(), first);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       BusyOutputActivationGateRetainsCommittedPresentationTransaction)
{
  const auto predecessor = controller.ActiveRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_EQ(host.states.size(), 1u);
  const auto initialSwapchainCreates = host.states.front()->swapchainCreates;
  const auto initialHostActivationCommits = host.hostActivationCommits;
  const auto initialRuntimePublishedCalls = host.runtimePublishedCalls;
  const auto initialOutputActivationCommittedCalls = host.outputActivationCommittedCalls;

  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.drawableGeneration = 2;
  host.returnBusyOnce = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);

  // The presentation rollover is committed before the output activation gate returns BUSY.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(host.outputActivationCalls, 1u);
  EXPECT_TRUE(host.busyReturned);
  EXPECT_EQ(host.hostActivationCommits, initialHostActivationCommits);
  EXPECT_EQ(host.runtimePublishedCalls, initialRuntimePublishedCalls);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputActivationCommittedCalls);
  EXPECT_NE(host.preparedCandidate, nullptr);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  ASSERT_EQ(host.states.size(), 2u);
  EXPECT_EQ(initialSwapchainCreates, 1u);
  EXPECT_EQ(host.states.back()->swapchainCreates, 1u);

  // Retrying the existing gate publishes the already prepared candidate without rebuilding or
  // recommitting presentation.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(host.outputActivationCalls, 2u);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(host.states.back()->swapchainCreates, 1u);
  EXPECT_EQ(host.hostActivationCommits, initialHostActivationCommits + 1);
  EXPECT_EQ(host.runtimePublishedCalls, initialRuntimePublishedCalls + 1);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputActivationCommittedCalls + 1);
  ASSERT_NE(controller.ActiveRuntime(), nullptr);
  EXPECT_NE(controller.ActiveRuntime(), predecessor);
  ASSERT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.retired.front(), predecessor);
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       TwoCompleteNativeReplacementCyclesDrainGuiAndClearThenLoad)
{
  for (uint64_t generation : {2u, 3u})
  {
    auto* oldRuntime = controller.ActiveRuntime();
    ASSERT_NE(oldRuntime, nullptr);
    auto& oldState = *host.states.back();
    oldState.autoComplete = false;
    ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));
    host.drawableGeneration = generation;
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    EXPECT_EQ(oldRuntime->State(), VulkanRuntimeState::QUIESCING);
    EXPECT_EQ(host.builtDrawableGenerations.size(), generation - 1);
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    ASSERT_EQ(host.attached.size(), 1u);
    EXPECT_EQ(host.attached.front(), oldRuntime);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), generation - 1);
    ASSERT_TRUE(DrainUntilGeneration(generation))
        << "state=" << static_cast<int>(controller.CurrentState())
        << " admitted=" << controller.AdmittedGeneration()
        << " requested=" << controller.LatestRequestedGeneration()
        << " runtimes=" << host.states.size()
        << " attached=" << host.attached.size();
    EXPECT_EQ(host.states.size(), generation);
    EXPECT_EQ(controller.AdmittedGeneration(), generation);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), generation);
    EXPECT_EQ(host.retired.size(), generation - 1);
    EXPECT_EQ(host.detached.size(), generation - 1);
    EXPECT_EQ(host.builtDrawableGenerations.back(), generation);
    EXPECT_FALSE(controller.ActiveRuntime()->OutputGraph()->Publication().Current());

    if (generation == 2)
    {
      auto* replacement = controller.ActiveRuntime();
      auto& replacementState = *host.states.back();
      auto& gui = replacement->GuiGraph()->Frame();
      ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
      EXPECT_EQ(replacementState.draw.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
      ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
      for (unsigned int i = 0; i < 32 &&
                               !replacement->ObserveOutstandingOwnership().Empty();
           ++i)
      {
        replacement->ProgressNativeFrameWork();
        static_cast<void>(replacement->PresentCompletedNativeFrame());
      }
      ASSERT_TRUE(replacement->ObserveOutstandingOwnership().Empty());
      ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
      EXPECT_EQ(replacementState.draw.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_LOAD);
      ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
      for (unsigned int i = 0; i < 32 &&
                               !replacement->ObserveOutstandingOwnership().Empty();
           ++i)
      {
        replacement->ProgressNativeFrameWork();
        static_cast<void>(replacement->PresentCompletedNativeFrame());
      }
      ASSERT_TRUE(replacement->ObserveOutstandingOwnership().Empty());
    }
  }

  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
  EXPECT_EQ(host.detached.size(), 2u);
  EXPECT_EQ(controller.AdmittedGeneration(), 3u);
  EXPECT_EQ(controller.LatestRequestedGeneration(), 3u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3u);
  EXPECT_TRUE(controller.ActiveRuntime()->HasNativeGraph());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ProductionBeginRenderDrivesTwoRealReplacementCycles)
{
  for (uint64_t generation : {2u, 3u})
  {
    const auto baseRenderCallsBefore = host.baseRenderCalls;
    auto* oldRuntime = controller.ActiveRuntime();
    ASSERT_NE(oldRuntime, nullptr);
    auto& oldState = *host.states.back();
    oldState.autoComplete = false;
    ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));

    host.drawableGeneration = generation;
    EXPECT_FALSE(controller.BeginRender());
    EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
    EXPECT_EQ(controller.AdmittedGeneration(), generation - 1);
    EXPECT_EQ(host.baseRenderCalls, baseRenderCallsBefore);
    ASSERT_EQ(host.attached.size(), 1u);
    EXPECT_EQ(host.attached.front(), oldRuntime);
    EXPECT_TRUE(oldRuntime->ObserveOutstandingOwnership().gui);

    bool replacementFrameAdmitted = false;
    bool sawRealizing = false;
    for (unsigned int i = 0; i < 96; ++i)
    {
      oldState.completedValue =
          std::max(oldState.completedValue, oldState.lastTimelineSignalValue);
      replacementFrameAdmitted = controller.BeginRender();
      if (controller.IsActive() && controller.AdmittedGeneration() == generation)
        break;
      EXPECT_FALSE(replacementFrameAdmitted);
      EXPECT_EQ(host.baseRenderCalls, baseRenderCallsBefore);
      EXPECT_TRUE(controller.CurrentState() == VulkanRuntimeGenerationState::State::QUIESCING ||
                  controller.CurrentState() == VulkanRuntimeGenerationState::State::REALIZING);
      sawRealizing |=
          controller.CurrentState() == VulkanRuntimeGenerationState::State::REALIZING;
    }

    ASSERT_TRUE(controller.IsActive());
    EXPECT_EQ(controller.AdmittedGeneration(), generation);
    EXPECT_EQ(controller.LatestRequestedGeneration(), generation);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), generation);
    EXPECT_TRUE(replacementFrameAdmitted);
    EXPECT_TRUE(sawRealizing);
    EXPECT_EQ(host.baseRenderCalls, baseRenderCallsBefore + 1);
    EXPECT_EQ(host.builtDrawableGenerations.back(), generation);
    EXPECT_EQ(host.retired.size(), generation - 1);
    EXPECT_EQ(host.detached.size(), generation - 1);
    EXPECT_TRUE(host.retiredAfterQuiescence.back());
    EXPECT_TRUE(controller.ActiveRuntime()->HasNativeGraph());
  }

  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
  EXPECT_EQ(host.detached.size(), 2u);
  EXPECT_EQ(host.baseRenderCalls, 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RuntimeReplacementDoesNotWaitForPresentationRetirementAdmission)
{
  using namespace KODI::VIDEO;

  // First reach an active generation-2 native runtime through the production controller.
  host.drawableGeneration = 2;
  bool generation2Admitted = false;
  for (unsigned int i = 0; i < 96 && !generation2Admitted; ++i)
    generation2Admitted = controller.BeginRender();
  ASSERT_TRUE(generation2Admitted);
  ASSERT_EQ(controller.AdmittedGeneration(), 2U);

  PresentationTargetAuthority presentationAuthority;
  VideoColorPolicyAuthority colorPolicyAuthority;
  VideoOutputPreparationAuthority outputPreparationAuthority;
  CDVDClock clock;
  CRenderManager renderManager(clock, nullptr, presentationAuthority, colorPolicyAuthority,
                              outputPreparationAuthority);

  const auto target1 = TEST::PresentationIdentity({1}, {1});
  const auto target2 = TEST::PresentationIdentity({1}, {2});
  const auto target3 = TEST::PresentationIdentity({1}, {3});
  ASSERT_EQ(presentationAuthority.PublishSemanticTarget(target1),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(presentationAuthority.PublishSemanticTarget(target2),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(presentationAuthority.PublishSemanticTarget(target3),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);

  auto targets = presentationAuthority.Snapshot();
  ASSERT_TRUE(targets.preparing);
  ASSERT_TRUE(targets.active);
  ASSERT_TRUE(targets.retiring);
  ASSERT_EQ(targets.preparing->identity, target3);
  ASSERT_EQ(targets.active->identity, target2);
  ASSERT_EQ(targets.retiring->identity, target1);

  auto* oldRuntime = controller.ActiveRuntime();
  ASSERT_NE(oldRuntime, nullptr);
  auto& oldState = *host.states.back();
  oldState.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));
  host.drawableGeneration = 3;

  // As in Wayland Vulkan, BeginRender drives one bounded runtime-owner step and closes fresh
  // admission while the old accepted GUI submission is draining.
  EXPECT_FALSE(controller.BeginRender());
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_TRUE(oldRuntime->ObserveOutstandingOwnership().gui);
  EXPECT_EQ(presentationAuthority.Snapshot().retiring->generation,
            targets.retiring->generation);

  bool generation3Admitted = false;
  bool observedRealizing = false;
  for (unsigned int i = 0; i < 96 && !generation3Admitted; ++i)
  {
    oldState.completedValue = std::max(oldState.completedValue, oldState.lastTimelineSignalValue);
    observedRealizing |=
        controller.CurrentState() == VulkanRuntimeGenerationState::State::REALIZING;
    generation3Admitted = controller.BeginRender();
    EXPECT_EQ(presentationAuthority.Snapshot().retiring->generation,
              targets.retiring->generation);
  }

  ASSERT_TRUE(generation3Admitted);
  EXPECT_TRUE(observedRealizing);
  EXPECT_EQ(controller.AdmittedGeneration(), 3U);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3U);
  EXPECT_TRUE(controller.IsActive());

  // Runtime replacement completes without synthesizing presentation completion. The shared
  // authority still correctly holds the legal triple state; normal RenderManager reconciliation
  // remains responsible for advancing it when ordinary rendering resumes.
  const auto afterReplacement = presentationAuthority.Snapshot();
  ASSERT_TRUE(afterReplacement.preparing);
  ASSERT_TRUE(afterReplacement.active);
  ASSERT_TRUE(afterReplacement.retiring);
  EXPECT_EQ(afterReplacement.preparing->generation, targets.preparing->generation);
  EXPECT_EQ(afterReplacement.active->generation, targets.active->generation);
  EXPECT_EQ(afterReplacement.retiring->generation, targets.retiring->generation);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ProductionBeginRenderDrainsBeforeShutdownWithoutBuildingReplacement)
{
  auto* oldRuntime = controller.ActiveRuntime();
  ASSERT_NE(oldRuntime, nullptr);
  auto& state = *host.states.back();
  state.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));

  host.drawableGeneration = 2;
  EXPECT_FALSE(controller.BeginRender());
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  controller.RequestShutdown();

  VulkanRuntimeGenerationProgress progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 96 && progress == VulkanRuntimeGenerationProgress::WAITING; ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    EXPECT_FALSE(controller.BeginRender());
    progress = controller.CurrentState() == VulkanRuntimeGenerationState::State::NO_RUNTIME
                   ? VulkanRuntimeGenerationProgress::SHUTDOWN
                   : VulkanRuntimeGenerationProgress::WAITING;
  }

  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_FALSE(controller.IsActive());
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1}));
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.detached.size(), 1u);
  EXPECT_TRUE(host.retiredAfterQuiescence.front());
  EXPECT_EQ(host.baseRenderCalls, 0u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       PresentationInFlightBlocksReplacementUntilRealDrainCompletes)
{
  auto* oldRuntime = controller.ActiveRuntime();
  auto& state = *host.states.back();
  state.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));
  for (unsigned int i = 0; i < 32 && state.presents == 0; ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    oldRuntime->ProgressNativeFrameWork();
    static_cast<void>(oldRuntime->PresentCompletedNativeFrame());
  }
  ASSERT_EQ(state.presents, 1u);
  ASSERT_TRUE(oldRuntime->PresentationGraph()->Coordinator().IsPending());

  host.drawableGeneration = 2;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), oldRuntime);
  EXPECT_TRUE(oldRuntime->ObserveOutstandingOwnership().presentation);
  EXPECT_EQ(host.builtDrawableGenerations.size(), 1u);
  EXPECT_TRUE(DrainUntilGeneration(2));
  EXPECT_EQ(state.presents, 1u);
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.detached.size(), 1u);
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       OutputBackpressureDrainsBeforeControllerReplacement)
{
  auto* oldRuntime = controller.ActiveRuntime();
  auto& state = *host.states.back();
  state.autoComplete = false;
  const auto input = [oldRuntime]() {
    VulkanRuntimeFrameInput value;
    value.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                      KODI::VIDEO::GuiColorPrimaries::BT709,
                      KODI::VIDEO::GuiColorTransfer::LINEAR,
                      KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
    value.guiReferenceWhiteIsSdr = true;
    value.guiPremultipliedAlpha = true;
    value.compositionMode = VulkanCompositionMode::GUI_ONLY;
    value.outputTransform = TEST::OutputContract(
        oldRuntime->CompositionGraph()->ExecutionContext());
    value.outputTransformGeneration =
        value.outputTransform.generations.renderTargetAdapterGeneration;
    value.realizationGeneration = oldRuntime->SwapchainGeneration();
    return value;
  };
  const auto submitGuiAndStartComposition = [&]() {
    auto& frame = oldRuntime->GuiGraph()->Frame();
    if (frame.BeginFrame() != VulkanGuiFrameStatus::SUCCESS ||
        frame.EndFrame() != VulkanGuiFrameStatus::SUCCESS)
      return false;
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    if (frame.Poll() != VulkanGuiConsumerStatus::RECORDED)
      return false;
    return oldRuntime->FrameCoordinator()->Advance(input()) ==
           VulkanRuntimeFrameCoordinatorStatus::PENDING;
  };
  const auto completeComposition = [&]() {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    return oldRuntime->FrameCoordinator()->Reconcile();
  };

  ASSERT_TRUE(submitGuiAndStartComposition());
  EXPECT_EQ(completeComposition(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  EXPECT_EQ(oldRuntime->FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(oldRuntime->OutputGraph()->Publication().Current());
  ASSERT_TRUE(submitGuiAndStartComposition());
  EXPECT_EQ(completeComposition(), VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_TRUE(oldRuntime->FrameCoordinator()->HasRetainedComposition());

  const auto& native = oldRuntime->WaylandTarget()->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &oldRuntime->OutputGraph()->Publication();
  request.targetIdentity = TEST::PresentationIdentity(native.surface, native.drawable);
  request.targetGeneration = {native.presentationGeneration};
  request.geometry = oldRuntime->WaylandTarget()->Geometry();
  request.surfaceIdentity = native.surface;
  request.drawableGeneration = native.drawable;
  request.realization = oldRuntime->WaylandTarget()->Realization();
  request.executionContext = oldRuntime->CompositionGraph()->ExecutionContext();
  request.realizationGeneration = native.swapchainGeneration;
  request.semaphoreIndex = 0;
  EXPECT_EQ(oldRuntime->PresentationGraph()->Coordinator().Present(request).result,
            VulkanSdrWaylandPresentationResult::PRESENTED);
  ASSERT_TRUE(oldRuntime->BeginQuiesce());
  host.drawableGeneration = 2;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), oldRuntime);
  EXPECT_TRUE(oldRuntime->FrameCoordinator()->HasRetainedComposition());
  EXPECT_EQ(state.outputDrawCalls, 1u);
  EXPECT_TRUE(DrainUntilGeneration(2));
  EXPECT_EQ(state.outputDrawCalls, 2u);
  EXPECT_EQ(state.presents, 2u);
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest, ShutdownDuringRealGuiDrainNeverBuildsReplacement)
{
  auto* oldRuntime = controller.ActiveRuntime();
  auto& state = *host.states.back();
  state.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*oldRuntime));
  host.drawableGeneration = 2;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), oldRuntime);
  EXPECT_EQ(host.builtDrawableGenerations.size(), 1u);

  VulkanRuntimeGenerationProgress progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 96 && progress == VulkanRuntimeGenerationProgress::WAITING; ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    progress = controller.Progress();
  }
  EXPECT_EQ(progress, VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.ActiveRuntime(), nullptr);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1}));
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.detached.size(), 1u);
}
